#include "expr.hpp"
#include "arb_util.hpp"
#include "jacobi_eval.hpp"
#include <flint/acb.h>
#include <flint/acb_hypgeom.h>
#include <flint/acb_elliptic.h>
#include <flint/arb_hypgeom.h>
#include <flint/arb_fmpz_poly.h>
#include <flint/fmpq.h>
#include <flint/fmpz_poly.h>
#include <flint/fmpz_poly_factor.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <vector>

namespace gp {

namespace {

constexpr double PI_D = 3.141592653589793238462643383279502884;

IVal none_val() { IVal v; v.def = DEF_NONE; return v; }
IVal partial_entire() { IVal v; v.a = Arb::entire(); v.def = DEF_PARTIAL; return v; }
IVal make_val(Arb a, Def d) { IVal v; v.a = std::move(a); v.def = d; return v; }

// ---- real-domain helpers ---------------------------------------------------
// Restricts `x` to the closed real interval [lo, hi]. Returns false when the
// argument lies entirely outside the domain (the function has no real value
// anywhere on it, so the relation is definitely false); otherwise stores the
// (possibly clipped) argument in `out`, marked partial when clipping happened
// so that a box straddling the domain boundary stays uncertain.
inline bool clip_to_domain(const IVal &x, double lo, double hi, IVal &out) {
    double a, b; bounds_d(x.a.raw(), a, b);
    if (b < lo || a > hi) return false;
    if (a < lo || b > hi) {
        out = make_val(make_interval(std::max(a, lo), std::min(b, hi)), DEF_PARTIAL);
        return true;
    }
    out = x;
    return true;
}

// Same as clip_to_domain but with an open lower bound (x > lo), used for
// functions whose domain excludes the endpoint (e.g. K_n and Y_n at x = 0).
inline bool clip_to_domain_gt(const IVal &x, double lo, double hi, IVal &out) {
    double a, b; bounds_d(x.a.raw(), a, b);
    if (b <= lo || a > hi) return false;
    if (a <= lo || b > hi) {
        out = make_val(make_interval(lo, std::min(b, hi)), DEF_PARTIAL);
        return true;
    }
    out = x;
    return true;
}

constexpr double PI_2_RD = 1.5707963267948966; // pi/2, rounded down.

// Domain of the incomplete elliptic integrals, following upstream
// arb_interval_set_ops/elliptic.rs (elliptic_inc_point_domain). Returns
// 2 = certainly defined, 1 = uncertain, 0 = certainly undefined.
// kind: 0 = F, 1 = E, 2 = Pi. phi must be >= 0.
static int elliptic_inc_point_domain(double phi, double m, int kind, double n) {
    if (kind == 2 && n == 1.0 && phi > PI_2_RD) return 0;
    if (m < 1.0 || phi == 0.0) return 2;
    if (m == 1.0) return (kind == 1 || phi <= PI_2_RD) ? 2 : 0;
    if (phi > PI_2_RD || std::isinf(m)) return 0;
    double s = std::sin(phi);
    double t = m * s * s;
    return t <= 1.0 ? 2 : 0;
}

// True if [p_lo, p_hi] (subset of [0, +inf)) may contain a pole of the integrand of
// Pi(n, phi, m) with n > 1, i.e. a point where sin^2(theta) = 1/n.
static bool pi_may_contain_pole(const IVal &n, double p_lo, double p_hi) {
    if (p_hi - p_lo >= PI_D || p_hi > 1e15) return true;
    double nlo, nhi; bounds_d(n.a.raw(), nlo, nhi);
    double th_lo = std::asin(1.0 / std::sqrt(nhi));
    double th_hi = std::asin(1.0 / std::sqrt(nlo));
    double k0 = std::floor(p_lo / PI_D) - 1.0;
    for (int j = 0; j < 3; ++j) {
        double k = k0 + j;
        if (k < 0.0) continue;
        double a1 = k * PI_D + th_lo, a2 = k * PI_D + th_hi;
        double b1 = (k + 1.0) * PI_D - th_hi, b2 = (k + 1.0) * PI_D - th_lo;
        if (a2 >= p_lo && a1 <= p_hi) return true;
        if (b2 >= p_lo && b1 <= p_hi) return true;
    }
    return false;
}

// Minimal RAII wrapper for FLINT's complex ball type (acb).
struct Acb {
    acb_t v;
    Acb() { acb_init(v); }
    Acb(const Acb &o) { acb_init(v); acb_set(v, o.v); }
    Acb(Acb &&o) noexcept { acb_init(v); acb_swap(v, o.v); }
    ~Acb() { acb_clear(v); }
    Acb &operator=(const Acb &o) { if (this != &o) acb_set(v, o.v); return *this; }
    Acb &operator=(Acb &&o) noexcept { if (this != &o) acb_swap(v, o.v); return *this; }
    acb_ptr raw() { return v; }
    acb_srcptr raw() const { return v; }
};

// Point evaluation of an incomplete elliptic integral (kind 0=F, 1=E, 2=Pi) at
// phi with the given m and (for Pi) n.  Returns false when FLINT cannot
// produce a real enclosure.
static bool elliptic_inc_point_eval(int kind, arb_srcptr n, arb_srcptr m, double phi,
                                    double &lo, double &hi) {
    Acb cphi, cm, cn, out;
    Arb tp;
    arb_set_d(tp.raw(), phi); acb_set_arb(cphi.raw(), tp.raw());
    acb_set_arb(cm.raw(), m);
    if (kind == 2) acb_set_arb(cn.raw(), n);
    if (kind == 0) acb_elliptic_f(out.raw(), cphi.raw(), cm.raw(), 0, PREC);
    else if (kind == 1) acb_elliptic_e_inc(out.raw(), cphi.raw(), cm.raw(), 0, PREC);
    else acb_elliptic_pi_inc(out.raw(), cn.raw(), cphi.raw(), cm.raw(), 0, PREC);
    if (!acb_is_finite(out.raw())) return false;
    // The real part is the Cauchy principal value where the integral is improper.
    Arb re; acb_get_real(re.raw(), out.raw());
    if (!arb_valid(re.raw())) return false;
    bounds_d(re.raw(), lo, hi);
    return true;
}

CVal cval_none() { CVal z; z.re = none_val(); z.im = none_val(); return z; }
CVal cval_from_ival(const IVal &x) { CVal z; z.re = x; z.im.a = Arb(0.0); z.im.def = x.def; return z; }
CVal cval_from_acb(const acb_t c, Def d) {
    CVal z;
    arb_t re, im; arb_init(re); arb_init(im);
    acb_get_real(re, c); acb_get_imag(im, c);
    bool ok = arb_valid(re) && arb_valid(im);
    arb_clear(re); arb_clear(im);
    if (!ok || !acb_is_finite(c)) {
        z.re = partial_entire(); z.im = partial_entire();
        return z;
    }
    acb_get_real(z.re.a.raw(), c); acb_get_imag(z.im.a.raw(), c);
    z.re.def = d; z.im.def = d;
    return z;
}
void cval_to_acb(acb_t out, const CVal &z) {
    acb_set_arb_arb(out, z.re.a.raw(), z.im.a.raw());
}
Def cval_def(const CVal &z) {
    if (z.re.def == DEF_NONE || z.im.def == DEF_NONE) return DEF_NONE;
    return (Def)std::min((int)z.re.def, (int)z.im.def);
}
Def min_def(Def a, Def b) { return (Def)std::min((int)a, (int)b); }

const Arb &c_pi() { static const Arb v = Arb::pi(); return v; }
const Arb &c_e() { static const Arb v = Arb::e(); return v; }
const Arb &c_euler() { static const Arb v = Arb::euler(); return v; }

bool get_int(arb_srcptr x, fmpz_t z) { return arb_get_unique_fmpz(z, x) != 0; }
bool interval_has_integer(const Arb &x) {
    double lo, hi; bounds_d(x.raw(), lo, hi);
    if (!std::isfinite(lo) || !std::isfinite(hi)) return true;
    return std::ceil(lo) <= std::floor(hi) + 1e-9;
}
bool has_nonpositive_integer_pole(const Arb &x) {
    double lo, hi; bounds_d(x.raw(), lo, hi);
    if (hi < 0.0) { double c = std::ceil(lo); return c <= hi + 1e-12; }
    return lo <= 0.0;
}
bool contains_one(const Arb &x) {
    Arb one(1.0); return interval_overlaps(x.raw(), one.raw());
}

// One real root of a polynomial, with its multiplicity.
struct PolyRoot { Arb x; long mult; };

// Interval evaluation of a polynomial with the given coefficients.
void poly_eval_interval(Arb &acc, const std::vector<Arb> &cs, const Arb &x) {
    arb_set(acc.raw(), cs.back().raw());
    for (slong i = (slong)cs.size() - 2; i >= 0; --i) {
        arb_mul(acc.raw(), acc.raw(), x.raw(), PREC);
        arb_add(acc.raw(), acc.raw(), cs[i].raw(), PREC);
    }
}


// Real roots of a polynomial with double coefficients (ascending order), simple
// roots only; a double root may be missed, in which case the caller falls back.
void double_poly_roots(const std::vector<double> &c, std::vector<double> &roots) {
    size_t n = c.size();
    while (n > 1 && c[n - 1] == 0.0) --n;
    if (n < 2) return;
    auto eval = [&](double x) {
        double r = c[n - 1];
        for (size_t i = n - 1; i-- > 0;) r = r * x + c[i];
        return r;
    };
    double lead = std::fabs(c[n - 1]);
    double bound = 0.0;
    for (size_t i = 0; i + 1 < n; ++i) bound = std::max(bound, std::fabs(c[i] / lead));
    bound += 1.0;
    if (!std::isfinite(bound)) return;
    const int N = 256;
    double px = -bound, pf = eval(px);
    if (pf == 0.0) roots.push_back(px);
    for (int i = 1; i <= N; ++i) {
        double x = -bound + 2.0 * bound * i / N;
        double f = eval(x);
        if (f == 0.0) { roots.push_back(x); px = x; pf = f; continue; }
        if (pf * f < 0.0) {
            double a = px, b = x, fa = pf;
            for (int k = 0; k < 80; ++k) {
                double m = 0.5 * (a + b);
                double fm = eval(m);
                if (fm == 0.0) { a = b = m; break; }
                if ((fa < 0) == (fm < 0)) { a = m; fa = fm; } else b = m;
            }
            roots.push_back(0.5 * (a + b));
        }
        px = x; pf = f;
    }
    std::sort(roots.begin(), roots.end());
}

// Encloses the root of the polynomial family p(y) = sum cs[i] y^i with interval
// coefficients near the candidate root y0, using interval Newton steps on the
// interval polynomial.  Returns false when the iteration does not contract.
bool root_newton_enclosure(const std::vector<Arb> &cs, const std::vector<Arb> &dc,
                           double y0, Arb &out) {
    Arb yv; arb_set_d(yv.raw(), y0);
    Arb fy, dy; poly_eval_interval(fy, cs, yv); poly_eval_interval(dy, dc, yv);
    if (!arb_valid(fy.raw()) || !arb_valid(dy.raw()) || contains_zero(dy.raw())) return false;
    double flo, fhi, dlo, dhi; bounds_d(fy.raw(), flo, fhi); bounds_d(dy.raw(), dlo, dhi);
    double fmax = std::max(std::fabs(flo), std::fabs(fhi));
    double dmin = std::min(std::fabs(dlo), std::fabs(dhi));
    if (!(dmin > 0.0)) return false;
    double w = std::max(1e-9 * std::max(1.0, std::fabs(y0)), 2.0 * fmax / dmin + 1e-12);
    if (!std::isfinite(w) || w > 1e6) return false;
    Arb Y = make_interval(y0 - w, y0 + w);
    for (int iter = 0; iter < 6; ++iter) {
        Arb mid; arb_set_d(mid.raw(), y0);
        Arb fy2, dy2; poly_eval_interval(fy2, cs, Y); poly_eval_interval(dy2, dc, Y);
        if (!arb_valid(fy2.raw()) || !arb_valid(dy2.raw()) || contains_zero(dy2.raw())) return false;
        Arb q; arb_div(q.raw(), fy2.raw(), dy2.raw(), PREC);
        Arb N; arb_sub(N.raw(), mid.raw(), q.raw(), PREC);
        Arb inter;
        if (!arb_intersection(inter.raw(), N.raw(), Y.raw(), PREC)) return false;
        Y = inter;
        double l, h; bounds_d(Y.raw(), l, h);
        double nm = 0.5 * (l + h);
        if (nm == y0 || !std::isfinite(nm)) break;
        y0 = nm;
    }
    out = Y;
    return true;
}

// All real roots of a polynomial with exact rational coefficients. Returns
// false when some coefficient is not an exact rational number.
bool polynomial_real_roots_exact(const std::vector<Arb> &cs, std::vector<PolyRoot> &out) {
    slong n = (slong)cs.size();
    for (auto &c : cs) if (!arb_is_exact(c.raw())) return false;
    fmpz_t den; fmpz_init(den); fmpz_one(den);
    fmpq_t q; fmpq_init(q);
    for (auto &c : cs) {
        arf_get_fmpq(q, arb_midref(c.raw()));
        fmpz_lcm(den, den, fmpq_denref(q));
    }
    fmpz_poly_t poly; fmpz_poly_init(poly);
    fmpz_t c; fmpz_init(c);
    for (slong i = 0; i < n; i++) {
        arf_get_fmpq(q, arb_midref(cs[i].raw()));
        fmpz_mul(c, den, fmpq_numref(q));
        fmpz_divexact(c, c, fmpq_denref(q));
        fmpz_poly_set_coeff_fmpz(poly, i, c);
    }
    _fmpz_poly_normalise(poly);
    if (fmpz_poly_degree(poly) >= 1) {
        fmpz_poly_factor_t fac; fmpz_poly_factor_init(fac);
        fmpz_poly_factor_squarefree(fac, poly);
        for (slong j = 0; j < fac->num; j++) {
            slong deg = fmpz_poly_degree(fac->p + j);
            if (deg < 1) continue;
            arb_ptr roots = _arb_vec_init(deg);
            slong cnt = arb_fmpz_poly_real_roots(roots, fac->p + j, ARB_FMPZ_POLY_ROOTS_RATIONAL, PREC);
            for (slong i = 0; i < cnt; i++) {
                Arb r; arb_set(r.raw(), roots + i);
                out.push_back({std::move(r), (long)fac->exp[j]});
            }
            _arb_vec_clear(roots, deg);
        }
        fmpz_poly_factor_clear(fac);
    }
    fmpz_clear(c); fmpz_poly_clear(poly); fmpz_clear(den); fmpq_clear(q);
    std::sort(out.begin(), out.end(), [](const PolyRoot &a, const PolyRoot &b) {
        return arf_cmp(arb_midref(a.x.raw()), arb_midref(b.x.raw())) < 0;
    });
    return true;
}

IVal mul_vals(const IVal &a, const IVal &b) {
    if (a.def == DEF_NONE || b.def == DEF_NONE) return none_val();
    Arb r; arb_mul(r.raw(), a.a.raw(), b.a.raw(), PREC);
    if (!arb_valid(r.raw())) return partial_entire();
    Def d = min_def(a.def, b.def);
    return make_val(std::move(r), d);
}
IVal add_vals(const IVal &a, const IVal &b) {
    if (a.def == DEF_NONE || b.def == DEF_NONE) return none_val();
    Arb r; arb_add(r.raw(), a.a.raw(), b.a.raw(), PREC);
    if (!arb_valid(r.raw())) return partial_entire();
    return make_val(std::move(r), min_def(a.def, b.def));
}
IVal sub_vals(const IVal &a, const IVal &b) {
    if (a.def == DEF_NONE || b.def == DEF_NONE) return none_val();
    Arb r; arb_sub(r.raw(), a.a.raw(), b.a.raw(), PREC);
    if (!arb_valid(r.raw())) return partial_entire();
    return make_val(std::move(r), min_def(a.def, b.def));
}
// Enclosure of a / b when b contains zero. If b is one-signed, the result is
// an unbounded half-line (instead of the overly pessimistic entire interval),
// which is essential to resolve rows away from a vertical asymptote.
IVal div_by_interval_containing_zero(const IVal &a, const IVal &b) {
    if (is_exact_zero(a.a.raw())) return make_val(Arb(0.0), DEF_PARTIAL);
    double alo, ahi, blo, bhi;
    bounds_d(a.a.raw(), alo, ahi);
    bounds_d(b.a.raw(), blo, bhi);
    if (!(std::isfinite(alo) && std::isfinite(ahi) && std::isfinite(blo) && std::isfinite(bhi))) return partial_entire();
    Def d = min_def(a.def, b.def);
    if (d == DEF_FULL) d = DEF_PARTIAL;
    bool a_nonneg = alo >= 0.0;
    bool a_nonpos = ahi <= 0.0;
    if (!(a_nonneg || a_nonpos)) return partial_entire();
    constexpr double BIG = 1e9;
    if (blo >= 0.0) {
        if (bhi <= 0.0) return none_val();
        if (a_nonneg) return make_val(make_interval(alo / bhi, BIG), d);
        return make_val(make_interval(-BIG, ahi / bhi), d);
    }
    if (bhi <= 0.0) {
        if (a_nonneg) return make_val(make_interval(-BIG, alo / blo), d);
        return make_val(make_interval(ahi / blo, BIG), d);
    }
    return partial_entire();
}

IVal inv_val(const IVal &a) {
    if (a.def == DEF_NONE) return none_val();
    if (is_exact_zero(a.a.raw())) return none_val();
    if (!contains_zero(a.a.raw())) {
        Arb r; arb_inv(r.raw(), a.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), a.def);
    }
    return div_by_interval_containing_zero(make_val(Arb(1.0), DEF_FULL), a);
}
IVal div_vals(const IVal &a, const IVal &b) {
    if (a.def == DEF_NONE || b.def == DEF_NONE) return none_val();
    if (is_exact_zero(b.a.raw())) return none_val();
    if (contains_zero(b.a.raw())) return div_by_interval_containing_zero(a, b);
    Arb r; arb_div(r.raw(), a.a.raw(), b.a.raw(), PREC);
    if (!arb_valid(r.raw())) return partial_entire();
    return make_val(std::move(r), min_def(a.def, b.def));
}

IVal apply_arb_unary(const IVal &x, void (*fn)(arb_t, const arb_t, slong)) {
    if (x.def == DEF_NONE) return none_val();
    Arb r; fn(r.raw(), x.a.raw(), PREC);
    if (!arb_valid(r.raw())) return partial_entire();
    return make_val(std::move(r), x.def);
}

IVal gamma_val(const IVal &x) {
    if (x.def == DEF_NONE) return none_val();
    if (has_nonpositive_integer_pole(x.a)) return partial_entire();
    Arb r; arb_hypgeom_gamma(r.raw(), x.a.raw(), PREC);
    if (!arb_valid(r.raw())) return partial_entire();
    return make_val(std::move(r), x.def);
}

IVal log_val(const IVal &x) {
    if (x.def == DEF_NONE) return none_val();
    double lo, hi; bounds_d(x.a.raw(), lo, hi);
    if (!(hi > 0.0)) return none_val();
    if (!(lo > 0.0)) {
        // x includes the nonpositive side and some positive values: the real
        // log is defined on (0, hi], with range (-inf, log(hi)].
        Arb hb(hi), r;
        arb_log(r.raw(), hb.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        double rlo, rhi; bounds_d(r.raw(), rlo, rhi);
        return make_val(make_interval(-1e9, rhi), DEF_PARTIAL);
    }
    Arb r; arb_log(r.raw(), x.a.raw(), PREC);
    if (!arb_valid(r.raw())) return partial_entire();
    return make_val(std::move(r), x.def);
}

IVal sqrt_val(const IVal &x) {
    if (x.def == DEF_NONE) return none_val();
    double lo, hi; bounds_d(x.a.raw(), lo, hi);
    if (hi < 0.0) return none_val();
    if (lo >= 0.0) {
        Arb r; arb_sqrt(r.raw(), x.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), x.def);
    }
    // Domain partially negative: range is [0, sqrt(hi)].
    if (!std::isfinite(hi)) return partial_entire();
    Arb p(hi), r, z(0.0), u;
    arb_sqrt(r.raw(), p.raw(), PREC);
    if (!arb_valid(r.raw())) return partial_entire();
    arb_union(u.raw(), z.raw(), r.raw(), PREC);
    return make_val(std::move(u), DEF_PARTIAL);
}

IVal asin_val(const IVal &x) {
    if (x.def == DEF_NONE) return none_val();
    double lo, hi; bounds_d(x.a.raw(), lo, hi);
    if (hi < -1.0 || lo > 1.0) return none_val();
    if (lo >= -1.0 && hi <= 1.0) {
        Arb r; arb_asin(r.raw(), x.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), x.def);
    }
    double alo = std::max(lo, -1.0), ahi = std::min(hi, 1.0);
    Arb pa(alo), pb(ahi), ra, rb;
    arb_asin(ra.raw(), pa.raw(), PREC); arb_asin(rb.raw(), pb.raw(), PREC);
    if (!arb_valid(ra.raw()) || !arb_valid(rb.raw())) return partial_entire();
    Arb u; arb_union(u.raw(), ra.raw(), rb.raw(), PREC);
    return make_val(std::move(u), DEF_PARTIAL);
}
IVal acos_val(const IVal &x) {
    if (x.def == DEF_NONE) return none_val();
    double lo, hi; bounds_d(x.a.raw(), lo, hi);
    if (hi < -1.0 || lo > 1.0) return none_val();
    if (lo >= -1.0 && hi <= 1.0) {
        Arb r; arb_acos(r.raw(), x.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), x.def);
    }
    double alo = std::max(lo, -1.0), ahi = std::min(hi, 1.0);
    Arb pa(alo), pb(ahi), ra, rb;
    arb_acos(ra.raw(), pa.raw(), PREC); arb_acos(rb.raw(), pb.raw(), PREC);
    if (!arb_valid(ra.raw()) || !arb_valid(rb.raw())) return partial_entire();
    Arb u; arb_union(u.raw(), ra.raw(), rb.raw(), PREC);
    return make_val(std::move(u), DEF_PARTIAL);
}
IVal atan_val(const IVal &x) {
    return apply_arb_unary(x, arb_atan);
}
IVal acosh_val(const IVal &x) {
    if (x.def == DEF_NONE) return none_val();
    double lo, hi; bounds_d(x.a.raw(), lo, hi);
    if (hi < 1.0) return none_val();
    if (lo >= 1.0) {
        Arb r; arb_acosh(r.raw(), x.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), x.def);
    }
    if (!std::isfinite(hi)) return partial_entire();
    Arb pb(hi), rb, z(0.0), u;
    arb_acosh(rb.raw(), pb.raw(), PREC);
    if (!arb_valid(rb.raw())) return partial_entire();
    arb_union(u.raw(), z.raw(), rb.raw(), PREC);
    return make_val(std::move(u), DEF_PARTIAL);
}
IVal atanh_val(const IVal &x) {
    if (x.def == DEF_NONE) return none_val();
    double lo, hi; bounds_d(x.a.raw(), lo, hi);
    if (lo >= 1.0 || hi <= -1.0) return none_val();
    if (lo > -1.0 && hi < 1.0) {
        Arb r; arb_atanh(r.raw(), x.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), x.def);
    }
    // Pole at +/-1: return a half-line / finite large surrogate so rendering
    // near the asymptote can still decide pixels away from the curve.
    const double BIG = 1e9;
    double rlo = -BIG, rhi = BIG;
    if (hi >= 1.0) {
        double a = std::max(lo, -1.0);
        if (a > -1.0) { Arb p(a), r; arb_atanh(r.raw(), p.raw(), PREC); double l, h; bounds_d(r.raw(), l, h); rlo = l; }
        rhi = BIG;
    } else if (lo <= -1.0) {
        double b = std::min(hi, 1.0);
        if (b < 1.0) { Arb p(b), r; arb_atanh(r.raw(), p.raw(), PREC); double l, h; bounds_d(r.raw(), l, h); rhi = h; }
        rlo = -BIG;
    }
    return make_val(make_interval(rlo, rhi), DEF_PARTIAL);
}

IVal pow_vals(const IVal &base, const IVal &ex, bool real_branch) {
    if (base.def == DEF_NONE || ex.def == DEF_NONE) return none_val();
    Def d0 = min_def(base.def, ex.def);
    // Integer exponent: valid for negative bases as well.
    long ei = 0;
    if (ex.a.raw() && is_exact_si(ex.a.raw(), ei)) {
        Arb r;
        if (ei >= 0) arb_pow_ui(r.raw(), base.a.raw(), (ulong)ei, PREC);
        else { Arb invb; arb_inv(invb.raw(), base.a.raw(), PREC); arb_pow_ui(r.raw(), invb.raw(), (ulong)(-ei), PREC); }
        if (ei < 0 && contains_zero(base.a.raw())) {
            if (is_exact_zero(base.a.raw())) return none_val();
            return partial_entire();
        }
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), d0);
    }
    // Real-root branch for x^^(p/q), q odd, if the exponent is close to a rational p/q.
    if (real_branch) {
        double xlo, xhi, elo, ehi; bounds_d(base.a.raw(), xlo, xhi); bounds_d(ex.a.raw(), elo, ehi);
        if (std::isfinite(elo) && std::isfinite(ehi) && (ehi - elo) < 1e-12) {
            double ev = 0.5 * (elo + ehi);
            long bestp = 0, bestq = 1; double best_err = 1e-11;
            for (long q = 1; q <= 64; q += 2) {
                long p = (long)std::llround(ev * (double)q);
                if (p == 0) continue;
                double err = std::fabs(ev - (double)p / (double)q);
                if (err < best_err) { best_err = err; bestp = p; bestq = q; }
            }
            if (bestq > 1 && xhi < 0.0) {
                Arb absb; arb_neg(absb.raw(), base.a.raw()); arb_abs(absb.raw(), absb.raw());
                Arb root; arb_root_ui(root.raw(), absb.raw(), (ulong)bestq, PREC);
                Arb r;
                ulong ap = (ulong)std::labs(bestp);
                arb_pow_ui(r.raw(), root.raw(), ap, PREC);
                if (bestp < 0) { Arb invr; arb_inv(invr.raw(), r.raw(), PREC); r = std::move(invr); }
                if ((bestp & 1) != 0) arb_neg(r.raw(), r.raw());
                if (!arb_valid(r.raw())) return partial_entire();
                return make_val(std::move(r), d0);
            }
        }
    }
    double lo, hi; bounds_d(base.a.raw(), lo, hi);
    if (arb_is_nonnegative(base.a.raw())) {
        Def d = base.def;
        if (lo <= 0.0) {
            double el, eh; bounds_d(ex.a.raw(), el, eh);
            if (!(el > 0.0)) d = DEF_PARTIAL;
        }
        Arb r; arb_pow(r.raw(), base.a.raw(), ex.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), min_def(d, ex.def));
    }
    if (hi < 0.0) {
        // Negative base with a non-integer exponent: undefined for the principal real power.
        return none_val();
    }
    // Interval mixes negative and non-negative bases; be conservative.
    return partial_entire();
}

IVal eval_real_impl(const Expr &e, const Args &args);
Tri eval_bool_impl(const Expr &e, const Args &args);
IVal eval_real_uncached(const Expr &e, const Args &args);
Tri eval_bool_uncached(const Expr &e, const Args &args);
CVal eval_complex_impl(const Expr &e, const Args &args);

// Per-box memoization. The AST is hash-consed by the parser, so repeated
// subexpressions share pointers and are evaluated once per Args (box/point).
struct EvalCache {
    std::unordered_map<const Expr *, IVal> real;
    std::unordered_map<const Expr *, Tri> boolean;
};
thread_local EvalCache *t_eval_cache = nullptr;

IVal eval_real_impl(const Expr &e, const Args &args) {
    if (t_eval_cache) {
        auto it = t_eval_cache->real.find(&e);
        if (it != t_eval_cache->real.end()) return it->second;
    }
    IVal v = eval_real_uncached(e, args);
    if (t_eval_cache) t_eval_cache->real.emplace(&e, v);
    return v;
}

Tri eval_bool_impl(const Expr &e, const Args &args) {
    if (t_eval_cache) {
        auto it = t_eval_cache->boolean.find(&e);
        if (it != t_eval_cache->boolean.end()) return it->second;
    }
    Tri v = eval_bool_uncached(e, args);
    if (t_eval_cache) t_eval_cache->boolean.emplace(&e, v);
    return v;
}

Tri eval_bool_uncached(const Expr &e, const Args &args) {
    switch (e.op) {
    case Op::BoolConst:
        return (e.literal == "true") ? TRI_TRUE : TRI_FALSE;
    case Op::Not: return (Tri)(2 - (int)eval_bool_impl(*e.args[0], args));
    case Op::And: {
        Tri a = eval_bool_impl(*e.args[0], args);
        if (a == TRI_FALSE) return TRI_FALSE;
        Tri b = eval_bool_impl(*e.args[1], args);
        return (Tri)std::min((int)a, (int)b);
    }
    case Op::Or: {
        Tri a = eval_bool_impl(*e.args[0], args);
        if (a == TRI_TRUE) return TRI_TRUE;
        Tri b = eval_bool_impl(*e.args[1], args);
        return (Tri)std::max((int)a, (int)b);
    }
    case Op::If: {
        Tri c = eval_bool_impl(*e.args[0], args);
        if (e.args[1]->type == ValType::Bool) {
            if (c == TRI_TRUE) return eval_bool_impl(*e.args[1], args);
            if (c == TRI_FALSE) return eval_bool_impl(*e.args[2], args);
            Tri a = eval_bool_impl(*e.args[1], args), b = eval_bool_impl(*e.args[2], args);
            if (a == TRI_TRUE && b == TRI_TRUE) return TRI_TRUE;
            if (a == TRI_FALSE && b == TRI_FALSE) return TRI_FALSE;
            return TRI_UNCERTAIN;
        }
        // Numeric if used as a relation is a type error caught by the parser; be conservative.
        return TRI_UNCERTAIN;
    }
    case Op::Eq: case Op::Ne: case Op::Lt: case Op::Le: case Op::Gt: case Op::Ge: {
        IVal a = eval_real_impl(*e.args[0], args);
        IVal b = eval_real_impl(*e.args[1], args);
        if (a.def == DEF_NONE || b.def == DEF_NONE) return TRI_FALSE;
        bool full = a.def == DEF_FULL && b.def == DEF_FULL;
        bool same_expr = expr_structurally_equal(*e.args[0], *e.args[1]);
        if (same_expr) {
            if (e.op == Op::Ne) return TRI_FALSE;
            if (e.op == Op::Eq) return full ? TRI_TRUE : TRI_UNCERTAIN;
            if (e.op == Op::Le || e.op == Op::Ge) return full ? TRI_TRUE : TRI_UNCERTAIN;
            return TRI_FALSE; // Lt/Gt of a value with itself is always false
        }
        // Eq(A, |A|) is true where A is non-negative, false where A is strictly
        // negative.  This identity is extremely common in GrafEq examples
        // (e.g. Solid Disc) and is exact pointwise, not just at sampled points.
        if (e.op == Op::Eq || e.op == Op::Ne) {
            const Expr *absNode = nullptr; const Expr *otherNode = nullptr;
            if (e.args[0]->op == Op::Abs) { absNode = e.args[0].get(); otherNode = e.args[1].get(); }
            else if (e.args[1]->op == Op::Abs) { absNode = e.args[1].get(); otherNode = e.args[0].get(); }
            if (absNode && otherNode && absNode->args[0] && expr_structurally_equal(*absNode->args[0], *otherNode)) {
                IVal child = eval_real_impl(*absNode->args[0], args);
                if (child.def == DEF_NONE) return TRI_FALSE;
                double lo, hi; bounds_d(child.a.raw(), lo, hi);
                if (child.def == DEF_FULL && lo >= 0.0) return e.op == Op::Eq ? TRI_TRUE : TRI_FALSE;
                if (hi < 0.0) return e.op == Op::Eq ? TRI_FALSE : TRI_TRUE;
                return TRI_UNCERTAIN;
            }
        }
        bool all_true = false, all_false = false;
        switch (e.op) {
        case Op::Eq: all_true = arb_exact_equal(a.a.raw(), b.a.raw()); all_false = !interval_overlaps(a.a.raw(), b.a.raw()); break;
        case Op::Ne: all_true = !interval_overlaps(a.a.raw(), b.a.raw()); all_false = arb_exact_equal(a.a.raw(), b.a.raw()); break;
        case Op::Lt: all_true = arb_lt_all(a.a.raw(), b.a.raw()); all_false = arb_ge_all(a.a.raw(), b.a.raw()); break;
        case Op::Le: all_true = arb_le_all(a.a.raw(), b.a.raw()); all_false = arb_gt_all(a.a.raw(), b.a.raw()); break;
        case Op::Gt: all_true = arb_gt_all(a.a.raw(), b.a.raw()); all_false = arb_le_all(a.a.raw(), b.a.raw()); break;
        case Op::Ge: all_true = arb_ge_all(a.a.raw(), b.a.raw()); all_false = arb_lt_all(a.a.raw(), b.a.raw()); break;
        default: break;
        }
        if (all_true && full) return TRI_TRUE;
        if (all_false) return TRI_FALSE;
        return TRI_UNCERTAIN;
    }
    default: return TRI_UNCERTAIN;
    }
}

IVal eval_real_uncached(const Expr &e, const Args &args) {
    auto arg = [&](int i) { return eval_real_impl(*e.args[i], args); };
    switch (e.op) {
    case Op::Number: return make_val(e.number, DEF_FULL);
    case Op::Pi: return make_val(c_pi(), DEF_FULL);
    case Op::E: return make_val(c_e(), DEF_FULL);
    case Op::EulerGamma: return make_val(c_euler(), DEF_FULL);
    case Op::Var: {
        switch (e.var) {
        case VarId::X: if (!args.has_x) return none_val(); return make_val(args.x, DEF_FULL);
        case VarId::Y: if (!args.has_y) return none_val(); return make_val(args.y, DEF_FULL);
        case VarId::T: if (!args.has_t) return none_val(); return make_val(args.t, DEF_FULL);
        case VarId::M: if (!args.has_m) return none_val(); return make_val(args.m, DEF_FULL);
        case VarId::N: if (!args.has_n) return none_val(); return make_val(args.n, DEF_FULL);
        default: return none_val();
        }
    }
    case Op::Add: return add_vals(arg(0), arg(1));
    case Op::Sub: return sub_vals(arg(0), arg(1));
    case Op::Mul: return mul_vals(arg(0), arg(1));
    case Op::Div: return div_vals(arg(0), arg(1));
    case Op::Neg: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); Arb r; arb_neg(r.raw(), x.a.raw()); return make_val(std::move(r), x.def); }
    case Op::Pow: return pow_vals(arg(0), arg(1), false);
    case Op::RealPow: return pow_vals(arg(0), arg(1), true);
    case Op::Abs: {
        if (e.args[0]->type == ValType::Complex) {
            CVal z = eval_complex_impl(*e.args[0], args);
            Def d = cval_def(z);
            if (d == DEF_NONE) return none_val();
            Acb c; cval_to_acb(c.raw(), z);
            Arb r; acb_abs(r.raw(), c.raw(), PREC);
            if (!arb_valid(r.raw())) return partial_entire();
            return make_val(std::move(r), d);
        }
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); Arb r; arb_abs(r.raw(), x.a.raw()); return make_val(std::move(r), x.def);
    }
    case Op::ComplexI: return none_val();
    case Op::Re: {
        if (e.args[0]->type == ValType::Complex) {
            CVal z = eval_complex_impl(*e.args[0], args);
            if (z.re.def == DEF_NONE) return none_val();
            return z.re;
        }
        return arg(0);
    }
    case Op::Im: {
        if (e.args[0]->type == ValType::Complex) {
            CVal z = eval_complex_impl(*e.args[0], args);
            if (z.im.def == DEF_NONE) return none_val();
            return z.im;
        }
        return make_val(Arb(0.0), DEF_FULL);
    }
    case Op::Arg: {
        if (e.args[0]->type == ValType::Complex) {
            CVal z = eval_complex_impl(*e.args[0], args);
            Def d = cval_def(z);
            if (d == DEF_NONE) return none_val();
            Acb c; cval_to_acb(c.raw(), z);
            Arb r; acb_arg(r.raw(), c.raw(), PREC);
            if (!arb_valid(r.raw())) return partial_entire();
            return make_val(std::move(r), d);
        }
        IVal x = arg(0);
        if (x.def == DEF_NONE) return none_val();
        double lo, hi; bounds_d(x.a.raw(), lo, hi);
        if (lo > 0.0) return make_val(Arb(0.0), x.def);
        if (hi < 0.0) return make_val(c_pi(), x.def);
        if (lo == 0.0 && hi == 0.0) return none_val();
        return make_val(make_interval(-PI_D, PI_D), DEF_PARTIAL);
    }
    case Op::Conj: {
        return arg(0);
    }
    case Op::Sqrt: return sqrt_val(arg(0));
    case Op::Exp: return apply_arb_unary(arg(0), arb_exp);
    case Op::Log: return log_val(arg(0));
    case Op::LogBase: {
        IVal base = arg(0), x = arg(1);
        IVal lnx = log_val(x), lnb = log_val(base);
        if (base.def != DEF_NONE && contains_one(base.a)) return partial_entire();
        return div_vals(lnx, lnb);
    }
    case Op::Sin: return apply_arb_unary(arg(0), arb_sin);
    case Op::Cos: return apply_arb_unary(arg(0), arb_cos);
    case Op::Tan: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        IVal s = apply_arb_unary(x, arb_sin);
        IVal c = apply_arb_unary(x, arb_cos);
        return div_vals(s, c);
    }
    case Op::Cot: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        IVal s = apply_arb_unary(x, arb_sin);
        IVal c = apply_arb_unary(x, arb_cos);
        return div_vals(c, s);
    }
    case Op::Sec: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        IVal c = apply_arb_unary(x, arb_cos);
        return inv_val(c);
    }
    case Op::Csc: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        IVal s = apply_arb_unary(x, arb_sin);
        return inv_val(s);
    }
    case Op::Asin: return asin_val(arg(0));
    case Op::Acos: return acos_val(arg(0));
    case Op::Atan: return atan_val(arg(0));
    case Op::Acsc: { IVal x = arg(0); return asin_val(inv_val(x)); }
    case Op::Asec: { IVal x = arg(0); return acos_val(inv_val(x)); }
    case Op::Acot: { IVal x = arg(0); return atan_val(inv_val(x)); }
    case Op::Atan2: {
        IVal y = arg(0), x = arg(1);
        if (y.def == DEF_NONE || x.def == DEF_NONE) return none_val();
        bool both_zero = contains_zero(y.a.raw()) && contains_zero(x.a.raw());
        Arb r; arb_atan2(r.raw(), y.a.raw(), x.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), both_zero ? DEF_PARTIAL : min_def(y.def, x.def));
    }
    case Op::Sinh: return apply_arb_unary(arg(0), arb_sinh);
    case Op::Cosh: return apply_arb_unary(arg(0), arb_cosh);
    case Op::Tanh: return apply_arb_unary(arg(0), arb_tanh);
    case Op::Csch: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); Arb s; arb_sinh(s.raw(), x.a.raw(), PREC); if (!arb_valid(s.raw())) return partial_entire(); return inv_val(make_val(std::move(s), x.def)); }
    case Op::Sech: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); Arb s; arb_cosh(s.raw(), x.a.raw(), PREC); if (!arb_valid(s.raw())) return partial_entire(); return inv_val(make_val(std::move(s), x.def)); }
    case Op::Coth: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); Arb s; arb_tanh(s.raw(), x.a.raw(), PREC); if (!arb_valid(s.raw())) return partial_entire(); return inv_val(make_val(std::move(s), x.def)); }
    case Op::Asinh: return apply_arb_unary(arg(0), arb_asinh);
    case Op::Acosh: return acosh_val(arg(0));
    case Op::Atanh: return atanh_val(arg(0));
    case Op::Acsch: { IVal x = arg(0); return apply_arb_unary(inv_val(x), arb_asinh); }
    case Op::Asech: { IVal x = arg(0); return acosh_val(inv_val(x)); }
    case Op::Acoth: { IVal x = arg(0); return atanh_val(inv_val(x)); }
    case Op::Floor: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); Arb r; arb_floor(r.raw(), x.a.raw(), PREC); if (!arb_valid(r.raw())) return partial_entire(); return make_val(std::move(r), x.def); }
    case Op::Ceil: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); Arb r; arb_ceil(r.raw(), x.a.raw(), PREC); if (!arb_valid(r.raw())) return partial_entire(); return make_val(std::move(r), x.def); }
    case Op::Round: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); Arb h(0.5), t, r; arb_add(t.raw(), x.a.raw(), h.raw(), PREC); arb_floor(r.raw(), t.raw(), PREC); if (!arb_valid(r.raw())) return partial_entire(); return make_val(std::move(r), x.def); }
    case Op::Sign: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        double lo, hi; bounds_d(x.a.raw(), lo, hi);
        if (lo > 0.0) return make_val(Arb(1.0), x.def);
        if (hi < 0.0) return make_val(Arb(-1.0), x.def);
        if (lo == 0.0 && hi == 0.0) return make_val(Arb(0.0), x.def);
        return make_val(make_interval(-1.0, 1.0), x.def);
    }
    case Op::Mod: {
        IVal x = arg(0), y = arg(1);
        if (x.def == DEF_NONE || y.def == DEF_NONE) return none_val();
        if (is_exact_zero(y.a.raw())) return none_val();
        Def d = min_def(x.def, y.def);
        if (contains_zero(y.a.raw())) d = DEF_PARTIAL;
        IVal q = div_vals(x, y);
        if (q.def == DEF_NONE) return none_val();
        Arb fq; arb_floor(fq.raw(), q.a.raw(), PREC);
        if (!arb_valid(fq.raw())) return partial_entire();
        IVal fl = make_val(std::move(fq), q.def);
        IVal r = sub_vals(x, mul_vals(y, fl));
        r.def = min_def(r.def, d);
        return r;
    }
    case Op::Gcd: case Op::Lcm: {
        bool is_lcm = e.op == Op::Lcm;
        std::vector<IVal> vs; for (auto &a : e.args) vs.push_back(eval_real_impl(*a, args));
        Def d = DEF_FULL;
        for (auto &v : vs) { if (v.def == DEF_NONE) return none_val(); d = min_def(d, v.def); }
        bool all_int = true;
        for (auto &v : vs) { fmpz_t z; fmpz_init(z); bool ok = get_int(v.a.raw(), z); fmpz_clear(z); if (!ok) { all_int = false; break; } }
        if (!all_int) {
            for (auto &v : vs) if (!interval_has_integer(v.a)) return none_val();
            return partial_entire();
        }
        fmpz_t g; fmpz_init(g); get_int(vs[0].a.raw(), g);
        for (size_t i = 1; i < vs.size(); ++i) {
            fmpz_t z; fmpz_init(z); get_int(vs[i].a.raw(), z);
            if (is_lcm) fmpz_lcm(g, g, z); else fmpz_gcd(g, g, z);
            fmpz_clear(z);
        }
        Arb r; arb_set_fmpz(r.raw(), g); fmpz_clear(g);
        return make_val(std::move(r), d);
    }
    case Op::Max: case Op::Min: {
        bool is_max = e.op == Op::Max;
        std::vector<IVal> vs; for (auto &a : e.args) vs.push_back(eval_real_impl(*a, args));
        Def d = DEF_FULL; double lo = is_max ? -INFINITY : INFINITY, hi = lo;
        for (size_t i = 0; i < vs.size(); ++i) {
            if (vs[i].def == DEF_NONE) return none_val();
            d = min_def(d, vs[i].def);
            double l, h; bounds_d(vs[i].a.raw(), l, h);
            if (i == 0) { lo = l; hi = h; }
            else if (is_max) { lo = std::max(lo, l); hi = std::max(hi, h); }
            else { lo = std::min(lo, l); hi = std::min(hi, h); }
        }
        if (std::isinf(lo) || std::isinf(hi)) return make_val(Arb::entire(), d);
        return make_val(make_interval(lo, hi), d);
    }
    case Op::Hypot: { IVal x = arg(0), y = arg(1); if (x.def == DEF_NONE || y.def == DEF_NONE) return none_val(); Arb r; arb_hypot(r.raw(), x.a.raw(), y.a.raw(), PREC); if (!arb_valid(r.raw())) return partial_entire(); return make_val(std::move(r), min_def(x.def, y.def)); }
    case Op::Sinc: return apply_arb_unary(arg(0), arb_sinc);
    case Op::Erf: return apply_arb_unary(arg(0), arb_hypgeom_erf);
    case Op::Erfc: return apply_arb_unary(arg(0), arb_hypgeom_erfc);
    case Op::Erfi: return apply_arb_unary(arg(0), arb_hypgeom_erfi);
    case Op::ErfInv: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); IVal c; if (!clip_to_domain(x, -1.0, 1.0, c)) return none_val(); return apply_arb_unary(c, arb_hypgeom_erfinv); }
    case Op::ErfcInv: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); IVal c; if (!clip_to_domain(x, 0.0, 2.0, c)) return none_val(); return apply_arb_unary(c, arb_hypgeom_erfcinv); }
    case Op::Gamma: {
        IVal x = arg(0);
        if (e.args.size() == 2) {
            IVal s = x, z = arg(1); if (s.def == DEF_NONE || z.def == DEF_NONE) return none_val();
            if (has_nonpositive_integer_pole(s.a)) return partial_entire();
            Arb r; arb_hypgeom_gamma_upper(r.raw(), s.a.raw(), z.a.raw(), 0, PREC);
            if (!arb_valid(r.raw())) return partial_entire();
            return make_val(std::move(r), min_def(s.def, z.def));
        }
        return gamma_val(x);
    }
    case Op::LnGamma: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        double lo, hi; bounds_d(x.a.raw(), lo, hi);
        if (!(hi > 0.0)) return none_val();
        if (!(lo > 0.0)) return partial_entire();
        Arb r; arb_hypgeom_lgamma(r.raw(), x.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), x.def);
    }
    case Op::Digamma: case Op::PolyGamma: {
        if (e.args.size() == 2) {
            // psi(n, x): n-th polygamma; FLINT acb_polygamma(res, s=n, z=x).
            IVal n = arg(0), x = arg(1);
            if (n.def == DEF_NONE || x.def == DEF_NONE) return none_val();
            {
                // For even n >= 2, psi^(n) is increasing on each branch between the
                // poles 0, -1, -2, ...  Use the tight endpoint enclosure there.
                long ni = -1;
                if (is_exact_si(n.a.raw(), ni) && ni >= 2 && (ni % 2 == 0)) {
                    double a, b; bounds_d(x.a.raw(), a, b);
                    double ia = std::ceil(a), ib = std::floor(b);
                    if (!(ia <= ib && ia <= 0.0) && std::isfinite(a) && std::isfinite(b)) {
                        auto pg_point = [ni](double t, double &lo, double &hi) -> bool {
                            Arb ta, sa; arb_set_d(ta.raw(), t); arb_set_si(sa.raw(), ni);
                            Acb cn, cz, out; acb_set_arb(cn.raw(), sa.raw()); acb_set_arb(cz.raw(), ta.raw());
                            acb_polygamma(out.raw(), cn.raw(), cz.raw(), PREC);
                            if (!acb_is_finite(out.raw())) return false;
                            Arb re, im; acb_get_real(re.raw(), out.raw()); acb_get_imag(im.raw(), out.raw());
                            if (!contains_zero(im.raw()) || !arb_valid(re.raw())) return false;
                            bounds_d(re.raw(), lo, hi);
                            return true;
                        };
                        double lo = 0, hi = 0, lo2 = 0, hi2 = 0;
                        if (pg_point(a, lo, hi) && pg_point(b, lo2, hi2))
                            return make_val(make_interval(lo, hi2), min_def(n.def, x.def));
                    }
                }
            }
            Acb cn, cx, out;
            acb_set_arb(cn.raw(), n.a.raw()); acb_set_arb(cx.raw(), x.a.raw());
            acb_polygamma(out.raw(), cn.raw(), cx.raw(), PREC);
            if (!acb_is_finite(out.raw())) return partial_entire();
            Arb re, im; acb_get_real(re.raw(), out.raw()); acb_get_imag(im.raw(), out.raw());
            if (!contains_zero(im.raw()) || !arb_valid(re.raw())) return partial_entire();
            return make_val(std::move(re), min_def(n.def, x.def));
        }
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        {
            // psi is increasing on each branch between the poles 0, -1, -2, ...
            // Over a pole-free interval the tight enclosure is [psi(a), psi(b)].
            double a, b; bounds_d(x.a.raw(), a, b);
            double ia = std::ceil(a), ib = std::floor(b);
            if (ia <= ib && ia <= 0.0) return partial_entire();
            if (std::isfinite(a) && std::isfinite(b)) {
                auto psi_point = [](double t, double &lo, double &hi) -> bool {
                    Arb ta, r; arb_set_d(ta.raw(), t);
                    arb_digamma(r.raw(), ta.raw(), PREC);
                    if (!arb_valid(r.raw())) return false;
                    bounds_d(r.raw(), lo, hi);
                    return true;
                };
                double lo = 0, hi = 0;
                if (psi_point(a, lo, hi)) {
                    double lo2, hi2;
                    if (psi_point(b, lo2, hi2)) return make_val(make_interval(lo, hi2), x.def);
                }
            }
        }
        if (has_nonpositive_integer_pole(x.a)) return partial_entire();
        Arb r; arb_digamma(r.raw(), x.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), x.def);
    }
    case Op::Zeta: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        Def d = x.def; if (contains_one(x.a)) d = DEF_PARTIAL;
        Arb r; arb_zeta(r.raw(), x.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), d);
    }
    case Op::Beta: {
        IVal a = arg(0), b = arg(1);
        IVal ga = gamma_val(a), gb = gamma_val(b), gab = gamma_val(add_vals(a, b));
        return div_vals(mul_vals(ga, gb), gab);
    }
    case Op::BetaInc: case Op::BetaIncReg: {
        // Beta(x, a, b) / I_x(a, b); FLINT takes (a, b, x).
        IVal x = arg(0), a = arg(1), b = arg(2);
        if (x.def == DEF_NONE || a.def == DEF_NONE || b.def == DEF_NONE) return none_val();
        // Real domain of the incomplete beta function: x in [0, 1].
        IVal xc; if (!clip_to_domain(x, 0.0, 1.0, xc)) return none_val();
        if (has_nonpositive_integer_pole(a.a)) return partial_entire();
        Arb r;
        arb_hypgeom_beta_lower(r.raw(), a.a.raw(), b.a.raw(), xc.a.raw(), e.op == Op::BetaIncReg ? 1 : 0, PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), min_def(xc.def, min_def(a.def, b.def)));
    }
    case Op::GammaInc: case Op::GammaIncLower: case Op::GammaIncReg: case Op::GammaIncLowerReg: {
        IVal s = arg(0), z = arg(1);
        if (s.def == DEF_NONE || z.def == DEF_NONE) return none_val();
        // Real domain: z >= 0 (the incomplete gamma has a branch cut on z < 0).
        IVal zc; if (!clip_to_domain(z, 0.0, INFINITY, zc)) return none_val();
        // Upstream gamma.rs/gamma_inc.rs: Γ(a, x) is decreasing on x >= 0 for every
        // real a, including a = 0, -1, -2, ... (where Γ(a, x) -> +inf as x -> 0+),
        // so FLINT's continued-fraction/recurrence evaluation is used as-is.
        Arb r;
        if (e.op == Op::GammaInc || e.op == Op::GammaIncReg) arb_hypgeom_gamma_upper(r.raw(), s.a.raw(), zc.a.raw(), e.op == Op::GammaIncReg ? 1 : 0, PREC);
        else arb_hypgeom_gamma_lower(r.raw(), s.a.raw(), zc.a.raw(), e.op == Op::GammaIncLowerReg ? 1 : 0, PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), min_def(s.def, zc.def));
    }
    case Op::InverseGammaIncReg: case Op::InverseGammaIncLowerReg: {
        // Q^-1(a, y) and P^-1(a, y): the argument order matches the upstream
        // functions `Q⁻¹(a, y)` and `P⁻¹(a, y)`, while FLINT takes (s, p/q).
        IVal a = arg(0), y = arg(1);
        if (a.def == DEF_NONE || y.def == DEF_NONE) return none_val();
        if (has_nonpositive_integer_pole(a.a)) return partial_entire();
        double ylo, yhi; bounds_d(y.a.raw(), ylo, yhi);
        if (yhi < 0.0 || ylo > 1.0) return none_val();
        Arb yc = y.a;
        Def d = min_def(a.def, y.def);
        if (ylo < 0.0 || yhi > 1.0) {
            yc = make_interval(std::max(ylo, 0.0), std::min(yhi, 1.0));
            d = DEF_PARTIAL;
        }
        Arb r;
        if (e.op == Op::InverseGammaIncReg) arb_hypgeom_gamma_upper_inv(r.raw(), a.a.raw(), yc.raw(), PREC);
        else arb_hypgeom_gamma_lower_inv(r.raw(), a.a.raw(), yc.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), d);
    }
    case Op::InverseBetaIncReg: {
        // I^-1(y, a, b): FLINT takes (a, b, p).
        IVal y = arg(0), a = arg(1), b = arg(2);
        if (y.def == DEF_NONE || a.def == DEF_NONE || b.def == DEF_NONE) return none_val();
        if (has_nonpositive_integer_pole(a.a) || has_nonpositive_integer_pole(b.a)) return partial_entire();
        double ylo, yhi; bounds_d(y.a.raw(), ylo, yhi);
        if (yhi < 0.0 || ylo > 1.0) return none_val();
        Arb yc = y.a;
        Def d = min_def(y.def, min_def(a.def, b.def));
        if (ylo < 0.0 || yhi > 1.0) {
            yc = make_interval(std::max(ylo, 0.0), std::min(yhi, 1.0));
            d = DEF_PARTIAL;
        }
        Arb r;
        arb_hypgeom_beta_lower_inv(r.raw(), a.a.raw(), b.a.raw(), yc.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), d);
    }
    case Op::JacobiSN: case Op::JacobiCN: case Op::JacobiDN: case Op::JacobiNS:
    case Op::JacobiNC: case Op::JacobiND: case Op::JacobiSC: case Op::JacobiSD:
    case Op::JacobiCS: case Op::JacobiCD: case Op::JacobiDS: case Op::JacobiDC: {
        IVal u = arg(0), m = arg(1);
        if (u.def == DEF_NONE || m.def == DEF_NONE) return none_val();
        JacP p = JacP::S, q = JacP::N;
        switch (e.op) {
        case Op::JacobiSN: p = JacP::S; q = JacP::N; break;
        case Op::JacobiCN: p = JacP::C; q = JacP::N; break;
        case Op::JacobiDN: p = JacP::D; q = JacP::N; break;
        case Op::JacobiNS: p = JacP::N; q = JacP::S; break;
        case Op::JacobiNC: p = JacP::N; q = JacP::C; break;
        case Op::JacobiND: p = JacP::N; q = JacP::D; break;
        case Op::JacobiSC: p = JacP::S; q = JacP::C; break;
        case Op::JacobiSD: p = JacP::S; q = JacP::D; break;
        case Op::JacobiCS: p = JacP::C; q = JacP::S; break;
        case Op::JacobiCD: p = JacP::C; q = JacP::D; break;
        case Op::JacobiDS: p = JacP::D; q = JacP::S; break;
        default: p = JacP::D; q = JacP::C; break;
        }
        Arb out; bool defined = true;
        if (!jacobi_detail::jacobi_eval(u.a, m.a, p, q, out, defined)) return partial_entire();
        Def d = defined ? min_def(u.def, m.def) : DEF_PARTIAL;
        return make_val(std::move(out), d);
    }
    case Op::InverseJacobiCD: case Op::InverseJacobiCN: case Op::InverseJacobiDN:
    case Op::InverseJacobiSC: case Op::InverseJacobiSD: case Op::InverseJacobiSN: {
        IVal x = arg(0), m = arg(1);
        if (x.def == DEF_NONE || m.def == DEF_NONE) return none_val();
        JacP p = JacP::C, q = JacP::D;
        switch (e.op) {
        case Op::InverseJacobiCD: p = JacP::C; q = JacP::D; break;
        case Op::InverseJacobiCN: p = JacP::C; q = JacP::N; break;
        case Op::InverseJacobiDN: p = JacP::D; q = JacP::N; break;
        case Op::InverseJacobiSC: p = JacP::S; q = JacP::C; break;
        case Op::InverseJacobiSD: p = JacP::S; q = JacP::D; break;
        default: p = JacP::S; q = JacP::N; break;
        }
        jacobi_detail::InvDef dd = jacobi_detail::inv_domain(x.a, m.a, p, q);
        if (!dd.possible) return none_val();
        Def d = dd.certain ? min_def(x.def, m.def) : DEF_PARTIAL;
        Arb out;
        if (!jacobi_detail::inv_eval(x.a, m.a, p, q, out)) return none_val();
        return make_val(std::move(out), d);
    }
    case Op::BesselJ: case Op::BesselY: case Op::BesselI: case Op::BesselK: {
        IVal nu = arg(0), z = arg(1);
        if (nu.def == DEF_NONE || z.def == DEF_NONE) return none_val();
        // Real domain, following upstream arb_interval_set_ops/bessel.rs:
        //   J/I: integer order accepts every x; half-integer order needs
        //        x >= 0 when n > 0 and x > 0 when n < 0.
        //   Y:   x > 0, except non-integer negative order which needs x >= 0.
        //   K:   x > 0.
        double nlo = 0.0, nhi = 0.0; bounds_d(nu.a.raw(), nlo, nhi);
        long nu_i = 0; bool int_order = is_exact_si(nu.a.raw(), nu_i);
        bool need_ge0 = false, need_gt0 = false;
        if (e.op == Op::BesselK) need_gt0 = true;
        else if (e.op == Op::BesselY) { if (nlo < 0.0 && !int_order) need_ge0 = true; else need_gt0 = true; }
        else if (!int_order) { if (nhi < 0.0) need_gt0 = true; else need_ge0 = true; }
        IVal zc = z;
        if (need_gt0) { if (!clip_to_domain_gt(z, 0.0, INFINITY, zc)) return none_val(); }
        else if (need_ge0) { if (!clip_to_domain(z, 0.0, INFINITY, zc)) return none_val(); }
        Arb r;
        switch (e.op) {
        case Op::BesselJ: arb_hypgeom_bessel_j(r.raw(), nu.a.raw(), zc.a.raw(), PREC); break;
        case Op::BesselY: arb_hypgeom_bessel_y(r.raw(), nu.a.raw(), zc.a.raw(), PREC); break;
        case Op::BesselI: arb_hypgeom_bessel_i(r.raw(), nu.a.raw(), zc.a.raw(), PREC); break;
        default: arb_hypgeom_bessel_k(r.raw(), nu.a.raw(), zc.a.raw(), PREC); break;
        }
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), min_def(nu.def, zc.def));
    }
    case Op::AiryAi: case Op::AiryAiP: case Op::AiryBi: case Op::AiryBiP: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        Arb ai, aip, bi, bip; arb_hypgeom_airy(ai.raw(), aip.raw(), bi.raw(), bip.raw(), x.a.raw(), PREC);
        Arb *sel = nullptr;
        if (e.op == Op::AiryAi) sel = &ai; else if (e.op == Op::AiryAiP) sel = &aip; else if (e.op == Op::AiryBi) sel = &bi; else sel = &bip;
        if (!arb_valid(sel->raw())) return partial_entire();
        return make_val(*sel, x.def);
    }
    case Op::EllipticK: case Op::EllipticE: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        double lo, hi; bounds_d(x.a.raw(), lo, hi);
        if (hi >= 1.0) { if (lo >= 1.0) return none_val(); }
        Acb in, out;
        acb_set_arb(in.raw(), x.a.raw());
        if (e.op == Op::EllipticK) acb_elliptic_k(out.raw(), in.raw(), PREC); else acb_elliptic_e(out.raw(), in.raw(), PREC);
        if (!acb_is_finite(out.raw())) return partial_entire();
        Arb re, im; acb_get_real(re.raw(), out.raw()); acb_get_imag(im.raw(), out.raw());
        if (!contains_zero(im.raw()) || !arb_valid(re.raw())) return partial_entire();
        return make_val(std::move(re), (hi >= 1.0) ? DEF_PARTIAL : x.def);
    }
    case Op::EllipticF: case Op::EllipticEInc: case Op::EllipticPiInc: {
        // F(phi,m), E(phi,m), Pi(n,phi,m); times_pi = 0 (arguments in radians).
        // Domain semantics follow upstream arb_interval_set_ops/elliptic.rs:
        //   m < 1: always defined; m == 1: E everywhere, F/Pi for |phi| <= pi/2;
        //   m > 1: defined for |phi| <= pi/2 with m sin^2(phi) <= 1.
        // For n > 1 the real part of the acb result is the Cauchy principal value.
        IVal n, phi, m;
        if (e.op == Op::EllipticPiInc) { n = arg(0); phi = arg(1); m = arg(2); }
        else { phi = arg(0); m = arg(1); }
        if (phi.def == DEF_NONE || m.def == DEF_NONE || (e.op == Op::EllipticPiInc && n.def == DEF_NONE)) return none_val();
        int kind = (e.op == Op::EllipticF) ? 0 : (e.op == Op::EllipticEInc ? 1 : 2);
        double plo, phi_hi, mlo, mhi, nlo = 0.0, nhi = 0.0;
        bounds_d(phi.a.raw(), plo, phi_hi); bounds_d(m.a.raw(), mlo, mhi);
        if (kind == 2) bounds_d(n.a.raw(), nlo, nhi);
        double p_lo = (plo >= 0.0) ? plo : (phi_hi <= 0.0 ? -phi_hi : 0.0);
        double p_hi = std::max(std::fabs(plo), std::fabs(phi_hi));
        bool no_poles = true;
        if (kind == 2) {
            if (nhi < 1.0) no_poles = true;
            else if (nlo == 1.0 && nhi == 1.0) no_poles = true;
            else if (nlo > 1.0) no_poles = !pi_may_contain_pole(n, p_lo, p_hi);
            else no_poles = false;   // n contains 1 -> divergent
        }
        int cert = elliptic_inc_point_domain(p_hi, mhi, kind, nhi);
        int poss = elliptic_inc_point_domain(p_lo, mlo, kind, nlo);
        bool certainly = no_poles && cert == 2;
        bool possibly = poss != 0;
        if (!possibly) return none_val();
        Def d = min_def(phi.def, m.def);
        if (kind == 2) d = min_def(d, n.def);
        if (!certainly) d = DEF_PARTIAL;
        // Tight enclosure by monotonicity when the parameters are points: F and E
        // increase in phi, and Pi increases in phi on every branch on which its
        // integrand is positive (decreases where it is negative).  The enclosure is
        // then the hull of the endpoint values.
        if (cert == 2 && (kind != 2 || nlo == nhi) &&
            std::isfinite(plo) && std::isfinite(phi_hi) &&
            std::isfinite(mlo) && std::isfinite(mhi)) {
            // Poles of the integrand of Pi(n, phi, m): phi = k*pi +/- asin(1/sqrt(n))
            // for n > 1, and phi = pi/2 + k*pi for n = 1.
            auto pole_in = [&](double a, double b) -> bool {
                if (kind != 2 || nhi < 1.0) return false;
                double th = (nhi > 1.0) ? std::asin(1.0 / std::sqrt(nhi)) : PI_D / 2.0;
                if (b - a >= PI_D) return true;
                double k0 = std::floor(a / PI_D) - 1.0;
                for (int j = 0; j < 4; ++j) {
                    double k = k0 + j;
                    if (k * PI_D + th >= a && k * PI_D + th <= b) return true;
                    if (k * PI_D - th >= a && k * PI_D - th <= b) return true;
                }
                return false;
            };
            // Whether the integrand of Pi(n, phi, m) is positive on [a, b] (no pole inside).
            auto increasing = [&](double a, double b) -> bool {
                if (kind != 2 || nhi < 1.0 || nhi == 1.0) return true;
                double th = std::asin(1.0 / std::sqrt(nhi));
                double t = std::fmod(0.5 * (a + b), PI_D);
                if (t < 0.0) t += PI_D;
                return t < th || t > PI_D - th;
            };
            // The value at an endpoint phi with the whole m interval is a bound
            // for every m in the interval, so no monotonicity in m is needed.
            auto seg = [&](double a, double b, double &lo, double &hi) -> bool {
                bool incr = increasing(a, b);
                double pl = incr ? a : b;      // phi at which the infimum is attained
                double ph = incr ? b : a;      // phi at which the supremum is attained
                double l1, h1, l2, h2;
                if (!elliptic_inc_point_eval(kind, n.a.raw(), m.a.raw(), pl, l1, h1)) return false;
                if (a == b) { lo = l1; hi = h1; return lo <= hi; }
                if (!elliptic_inc_point_eval(kind, n.a.raw(), m.a.raw(), ph, l2, h2)) return false;
                lo = l1; hi = h2;
                return lo <= hi;
            };
            // The integrand is even in phi, so the integral is odd.
            double lo = 0.0, hi = 0.0;
            bool ok = !pole_in(plo, phi_hi) && !pole_in(-phi_hi, -plo);
            if (ok) {
                if (plo >= 0.0) ok = seg(plo, phi_hi, lo, hi);
                else if (phi_hi <= 0.0) { double l, h; ok = seg(-phi_hi, -plo, l, h); lo = -h; hi = -l; }
                else {
                    double l1, h1, l2, h2;
                    ok = seg(0.0, -plo, l1, h1) && seg(0.0, phi_hi, l2, h2);
                    if (ok) { lo = std::min(-h1, l2); hi = std::max(-l1, h2); }
                }
            }
            if (!ok) return partial_entire();
            return make_val(make_interval(lo, hi), d);
        }
        Acb cn, cphi, cm, out;
        acb_set_arb(cphi.raw(), phi.a.raw()); acb_set_arb(cm.raw(), m.a.raw());
        if (kind == 2) acb_set_arb(cn.raw(), n.a.raw());
        if (kind == 0) acb_elliptic_f(out.raw(), cphi.raw(), cm.raw(), 0, PREC);
        else if (kind == 1) acb_elliptic_e_inc(out.raw(), cphi.raw(), cm.raw(), 0, PREC);
        else acb_elliptic_pi_inc(out.raw(), cn.raw(), cphi.raw(), cm.raw(), 0, PREC);
        if (!acb_is_finite(out.raw())) return partial_entire();
        Arb re; acb_get_real(re.raw(), out.raw());
        if (!arb_valid(re.raw())) return partial_entire();
        return make_val(std::move(re), d);
    }
    case Op::EllipticPi: {
        // Complete third kind. Domain: m < 1, n != 1 (upstream
        // elliptic_pi_complete_domain). For n > 1 the reported value is the real
        // part, i.e. the Cauchy principal value.
        IVal n = arg(0), m = arg(1);
        if (n.def == DEF_NONE || m.def == DEF_NONE) return none_val();
        double nlo, nhi, mlo, mhi;
        bounds_d(n.a.raw(), nlo, nhi); bounds_d(m.a.raw(), mlo, mhi);
        if (mlo >= 1.0) return none_val();            // m must be < 1
        Def d = min_def(n.def, m.def);
        if (mhi >= 1.0) d = DEF_PARTIAL;
        if (nlo == 1.0 && nhi == 1.0) return none_val();  // Pi(1, m) diverges
        if (nlo <= 1.0 && nhi >= 1.0) return partial_entire(); // n may be 1
        IVal mc; clip_to_domain(m, -INFINITY, 1.0, mc);   // restrict to m < 1
        Acb cn, cm, out;
        acb_set_arb(cn.raw(), n.a.raw()); acb_set_arb(cm.raw(), mc.a.raw());
        if (nlo > 1.0) {
            // FLINT's acb_elliptic_pi recurses without bound for real n > 1: its
            // real_n_gt_1 reduction re-enters acb_elliptic_pi, and the reduced
            // call is again inaccurate, so the recursion never terminates
            // (stack overflow). DLMF 19.6.5 gives the principal value directly,
            // Pi(n, m) = K(m) - Pi(m/n, m), with m/n < 1 so this terminates.
            Acb k, mn, p;
            acb_elliptic_k(k.raw(), cm.raw(), PREC);
            acb_div(mn.raw(), cm.raw(), cn.raw(), PREC);
            acb_elliptic_pi(p.raw(), mn.raw(), cm.raw(), PREC);
            acb_sub(out.raw(), k.raw(), p.raw(), PREC);
        } else {
            acb_elliptic_pi(out.raw(), cn.raw(), cm.raw(), PREC);
        }
        if (!acb_is_finite(out.raw())) return partial_entire();
        Arb re; acb_get_real(re.raw(), out.raw());
        if (!arb_valid(re.raw())) return partial_entire();
        return make_val(std::move(re), d);
    }
    case Op::ExpIntegralE: {
        IVal n = arg(0), x = arg(1);
        if (n.def == DEF_NONE || x.def == DEF_NONE) return none_val();
        // E_n(x) has a branch cut on x < 0.
        IVal xc; if (!clip_to_domain(x, 0.0, INFINITY, xc)) return none_val();
        Arb r; arb_hypgeom_expint(r.raw(), n.a.raw(), xc.a.raw(), PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), min_def(n.def, xc.def));
    }
    case Op::LambertW: {
        if (e.args.size() == 2) {
            // W(k, x), k must be 0 or -1.
            IVal k = arg(0), x = arg(1);
            if (k.def == DEF_NONE || x.def == DEF_NONE) return none_val();
            long ki = 0;
            if (!is_exact_si(k.a.raw(), ki) || (ki != 0 && ki != -1)) return partial_entire();
            double lo, hi; bounds_d(x.a.raw(), lo, hi);
            double minx = -1.0 / std::exp(1.0);
            // Upstream exp_log.rs: W_0 needs x >= -1/e, W_{-1} needs -1/e <= x < 0.
            if (ki == 0) { if (hi < minx) return none_val(); }
            else { if (hi <= minx || lo >= 0.0) return none_val(); }
            Acb cx, out; fmpz_t kz; fmpz_init(kz); fmpz_set_si(kz, ki);
            acb_set_arb(cx.raw(), x.a.raw());
            acb_lambertw(out.raw(), cx.raw(), kz, 0, PREC);
            fmpz_clear(kz);
            if (!acb_is_finite(out.raw())) return partial_entire();
            Arb re, im; acb_get_real(re.raw(), out.raw()); acb_get_imag(im.raw(), out.raw());
            if (!contains_zero(im.raw()) || !arb_valid(re.raw())) return partial_entire();
            Def d = x.def;
            if (ki == -1 && (lo < minx || hi >= 0.0)) d = DEF_PARTIAL;
            if (ki == 0 && lo < minx) d = DEF_PARTIAL;
            return make_val(std::move(re), d);
        }
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        double lo, hi; bounds_d(x.a.raw(), lo, hi);
        double minx = -1.0 / std::exp(1.0);
        if (hi < minx) return none_val();
        Def d = x.def; if (lo < minx) d = DEF_PARTIAL;
        Arb r; arb_lambertw(r.raw(), x.a.raw(), 0, PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), d);
    }
    case Op::FresnelS: case Op::FresnelC: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        Arb s, c; arb_hypgeom_fresnel(s.raw(), c.raw(), x.a.raw(), 1, PREC);
        Arb &sel = (e.op == Op::FresnelS) ? s : c;
        if (!arb_valid(sel.raw())) return partial_entire();
        return make_val(sel, x.def);
    }
    case Op::Si: return apply_arb_unary(arg(0), arb_hypgeom_si);
    case Op::Ci: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        double lo, hi; bounds_d(x.a.raw(), lo, hi);
        if (!(hi > 0.0)) return none_val();
        if (!(lo > 0.0)) return partial_entire();
        return apply_arb_unary(x, arb_hypgeom_ci);
    }
    case Op::Shi: return apply_arb_unary(arg(0), arb_hypgeom_shi);
    case Op::Chi: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        double lo, hi; bounds_d(x.a.raw(), lo, hi);
        if (!(hi > 0.0)) return none_val();
        if (!(lo > 0.0)) return partial_entire();
        return apply_arb_unary(x, arb_hypgeom_chi);
    }
    case Op::Ei: return apply_arb_unary(arg(0), arb_hypgeom_ei);
    case Op::Li: {
        if (e.args.size() == 2) {
            // Li_n(x): polylogarithm, order 1 (x) and argument 2 (x). FLINT's
            // acb_polylog takes (s, z).
            IVal s = arg(0), x = arg(1);
            if (s.def == DEF_NONE || x.def == DEF_NONE) return none_val();
            // Li_s(x) for non-positive integer s is a rational function defined for
            // every x != 1 (x = 1 is a pole); upstream's domain there is ne!(x, 1.0),
            // so x > 1 must be drawn as well.  It is evaluated with tight double
            // interval arithmetic: ball arithmetic collapses to NaN for (1-x)^k as
            // soon as the box is close to 1.
            {
                long si = 0;
                double xl = 0.0, xh = 0.0;
                bounds_d(x.a.raw(), xl, xh);
                if (is_exact_si(s.a.raw(), si) && si <= 0 && si >= -14 &&
                    std::isfinite(xl) && std::isfinite(xh) && !contains_one(x.a)) {
                    struct DIv { double lo, hi; };
                    auto imul = [](DIv a, DIv b) {
                        double p1 = a.lo * b.lo, p2 = a.lo * b.hi, p3 = a.hi * b.lo, p4 = a.hi * b.hi;
                        return DIv{ std::nextafter(std::min(std::min(p1, p2), std::min(p3, p4)), -INFINITY),
                                    std::nextafter(std::max(std::max(p1, p2), std::max(p3, p4)),  INFINITY) };
                    };
                    auto iadd = [](DIv a, DIv b) {
                        return DIv{ std::nextafter(a.lo + b.lo, -INFINITY),
                                    std::nextafter(a.hi + b.hi,  INFINITY) };
                    };
                    const unsigned long n = si == 0 ? 0UL : (unsigned long)(-si);
                    const DIv X{xl, xh}, Den{1.0 - xh, 1.0 - xl};
                    DIv Num{0.0, 0.0};
                    if (si == 0) {
                        Num = X;                                   // Li_0(x) = x/(1-x)
                    } else {
                        // Eulerian numbers A(n,k) for 0 <= k < n; A(0,0) = 1.
                        std::vector<std::vector<long long>> A(n + 1, std::vector<long long>(n + 1, 0));
                        A[0][0] = 1;
                        for (unsigned long m = 1; m <= n; ++m)
                            for (unsigned long k = 0; k < m; ++k)
                                A[m][k] = (long long)(m - k) * (k > 0 ? A[m - 1][k - 1] : 0LL) + (long long)(k + 1) * A[m - 1][k];
                        // Li_{-n}(x) = (sum_k A(n,k) x^{n-k}) / (1-x)^{n+1}
                        DIv P{1.0, 1.0};
                        for (unsigned long e = 1; e <= n; ++e) {
                            P = imul(P, X);
                            const long long a_nk = A[n][n - e];
                            if (a_nk != 0) {
                                double c = (double)a_nk, tlo = c * P.lo, thi = c * P.hi;
                                if (c < 0.0) std::swap(tlo, thi);
                                Num = iadd(Num, DIv{ std::nextafter(tlo, -INFINITY), std::nextafter(thi, INFINITY) });
                            }
                        }
                    }
                    DIv D{1.0, 1.0};
                    for (unsigned long i = 0; i <= n; ++i) D = imul(D, Den);
                    if (!(D.lo <= 0.0 && D.hi >= 0.0)) {
                        double p1 = Num.lo / D.lo, p2 = Num.lo / D.hi, p3 = Num.hi / D.lo, p4 = Num.hi / D.hi;
                        double rlo = std::nextafter(std::min(std::min(p1, p2), std::min(p3, p4)), -INFINITY);
                        double rhi = std::nextafter(std::max(std::max(p1, p2), std::max(p3, p4)), INFINITY);
                        if (std::isfinite(rlo) && std::isfinite(rhi))
                            return make_val(make_interval(rlo, rhi), min_def(s.def, x.def));
                    }
                }
            }
            // Li_s(x) has a branch cut on the real axis for x > 1.
            IVal xc; if (!clip_to_domain(x, -INFINITY, 1.0, xc)) return none_val();
            {
                // For s > 0, Li_s is increasing on (-inf, 1].  A tight enclosure
                // comes from evaluating the endpoints instead of the whole interval.
                double sa, sb; bounds_d(s.a.raw(), sa, sb);
                double a, b; bounds_d(xc.a.raw(), a, b);
                if (sa > 0.0 && std::isfinite(a) && std::isfinite(b)) {
                    auto li_point = [&](double t, double &lo, double &hi) -> bool {
                        Arb ta; arb_set_d(ta.raw(), t);
                        Acb cs, cz, out;
                        acb_set_arb(cs.raw(), s.a.raw()); acb_set_arb(cz.raw(), ta.raw());
                        acb_polylog(out.raw(), cs.raw(), cz.raw(), PREC);
                        if (!acb_is_finite(out.raw())) return false;
                        Arb re, im; acb_get_real(re.raw(), out.raw()); acb_get_imag(im.raw(), out.raw());
                        if (!contains_zero(im.raw()) || !arb_valid(re.raw())) return false;
                        bounds_d(re.raw(), lo, hi);
                        return true;
                    };
                    double lo = 0, hi = 0, lo2 = 0, hi2 = 0;
                    if (li_point(a, lo, hi) && li_point(b, lo2, hi2))
                        return make_val(make_interval(lo, hi2), min_def(s.def, xc.def));
                }
            }
            Acb cs, cx, out;
            acb_set_arb(cs.raw(), s.a.raw()); acb_set_arb(cx.raw(), xc.a.raw());
            acb_polylog(out.raw(), cs.raw(), cx.raw(), PREC);
            if (!acb_is_finite(out.raw())) return partial_entire();
            Arb r, im; acb_get_real(r.raw(), out.raw()); acb_get_imag(im.raw(), out.raw());
            if (!contains_zero(im.raw())) return partial_entire();
            Arb re; acb_get_real(re.raw(), out.raw());
            if (!arb_valid(re.raw())) return partial_entire();
            return make_val(std::move(re), min_def(s.def, xc.def));
        }
        if (e.args.empty()) return none_val();
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        double lo, hi; bounds_d(x.a.raw(), lo, hi);
        if (hi <= 0.0) return none_val();
        if (lo <= 0.0) return partial_entire();
        return apply_arb_unary(x, [](arb_t r, const arb_t a, slong p) { arb_hypgeom_li(r, a, 0, p); });
    }
    case Op::List: return none_val();
    case Op::RankedMin: case Op::RankedMax: {
        const Expr &lst = *e.args[0];
        IVal k = arg(1); if (k.def == DEF_NONE) return none_val();
        long ki = 0; if (!is_exact_si(k.a.raw(), ki)) return partial_entire();
        long n = (long)lst.args.size();
        if (ki < 1 || ki > n) return none_val();
        std::vector<double> los, his; Def d = k.def;
        for (auto &a : lst.args) {
            IVal v = eval_real_impl(*a, args); if (v.def == DEF_NONE) return none_val();
            d = min_def(d, v.def); double l, h; bounds_d(v.a.raw(), l, h); los.push_back(l); his.push_back(h);
        }
        std::sort(los.begin(), los.end()); std::sort(his.begin(), his.end());
        double lo = los[ki - 1], hi = his[ki - 1];
        if (!std::isfinite(lo) || !std::isfinite(hi)) return make_val(Arb::entire(), d);
        return make_val(make_interval(lo, hi), d);
    }
    case Op::Root: {
        // The k-th smallest real root of a polynomial, counted with multiplicity.
        const Expr &lst = *e.args[0];
        IVal k = arg(1); if (k.def == DEF_NONE) return none_val();
        long ki = 0; if (!is_exact_si(k.a.raw(), ki) || ki < 1) return none_val();
        std::vector<Arb> cs; Def d = k.def; bool all_exact = true;
        for (auto &a : lst.args) {
            IVal v = eval_real_impl(*a, args); if (v.def == DEF_NONE) return none_val();
            d = min_def(d, v.def);
            double lo, hi; bounds_d(v.a.raw(), lo, hi);
            if (!std::isfinite(lo) || !std::isfinite(hi)) return partial_entire();
            if (!arb_is_exact(v.a.raw())) all_exact = false;
            cs.push_back(v.a);
        }
        while (!cs.empty() && is_exact_zero(cs.back().raw())) cs.pop_back();
        long deg = (long)cs.size() - 1;
        if (deg < 1 || ki > deg) return none_val();
        std::vector<PolyRoot> roots;
        if (all_exact) {
            polynomial_real_roots_exact(cs, roots);
        } else {
            std::vector<double> cd, rd;
            for (auto &c : cs) cd.push_back(arf_get_d(arb_midref(c.raw()), ARF_RND_NEAR));
            double_poly_roots(cd, rd);
            for (double t : rd) { PolyRoot pr; arb_set_d(pr.x.raw(), t); pr.mult = 1; roots.push_back(std::move(pr)); }
        }
        long pos = 0;
        std::vector<Arb> cands;
        for (auto &r : roots) {
            long mult = r.mult > 0 ? r.mult : 1;
            if (pos < ki && ki <= pos + mult) cands.push_back(r.x);
            pos += mult;
        }
        if (!all_exact && deg == 2) {
            // The midpoint polynomial may have no real root while other members of
            // the family do (and vice versa).  For a quadratic the discriminant
            // settles it: if it is definitely negative, no member has a real root.
            Arb disc, t1, t2, four(4.0);
            arb_mul(t1.raw(), cs[1].raw(), cs[1].raw(), PREC);
            arb_mul(t2.raw(), cs[0].raw(), cs[2].raw(), PREC);
            arb_mul(t2.raw(), t2.raw(), four.raw(), PREC);
            arb_sub(disc.raw(), t1.raw(), t2.raw(), PREC);
            if (arb_valid(disc.raw()) && arb_is_negative(disc.raw())) return none_val();
        }
        if (!all_exact && deg == 3 && cands.empty()) {
            // Cubic family: a strictly negative discriminant means every member of
            // the coefficient family has exactly one real root, so k >= 2 has no
            // root at all.  Without this test the whole line stays uncertain.
            Arb a = cs[3], b = cs[2], c = cs[1], d = cs[0];
            Arb t, t2, disc;
            arb_mul(t.raw(), a.raw(), b.raw(), PREC);
            arb_mul(t.raw(), t.raw(), c.raw(), PREC);
            arb_mul(t.raw(), t.raw(), d.raw(), PREC);
            arb_mul_si(disc.raw(), t.raw(), 18, PREC);
            arb_pow_ui(t.raw(), b.raw(), 3, PREC);
            arb_mul(t.raw(), t.raw(), d.raw(), PREC);
            arb_mul_si(t.raw(), t.raw(), -4, PREC);
            arb_add(disc.raw(), disc.raw(), t.raw(), PREC);
            arb_mul(t.raw(), b.raw(), b.raw(), PREC);
            arb_mul(t2.raw(), c.raw(), c.raw(), PREC);
            arb_mul(t.raw(), t.raw(), t2.raw(), PREC);
            arb_add(disc.raw(), disc.raw(), t.raw(), PREC);
            arb_pow_ui(t.raw(), c.raw(), 3, PREC);
            arb_mul(t.raw(), t.raw(), a.raw(), PREC);
            arb_mul_si(t.raw(), t.raw(), -4, PREC);
            arb_add(disc.raw(), disc.raw(), t.raw(), PREC);
            arb_mul(t.raw(), a.raw(), a.raw(), PREC);
            arb_mul(t2.raw(), d.raw(), d.raw(), PREC);
            arb_mul(t.raw(), t.raw(), t2.raw(), PREC);
            arb_mul_si(t.raw(), t.raw(), -27, PREC);
            arb_add(disc.raw(), disc.raw(), t.raw(), PREC);
            if (arb_valid(disc.raw()) && arb_is_negative(disc.raw())) return none_val();
        }
        if (cands.empty()) return all_exact ? none_val() : partial_entire();
        if (all_exact) {
            if (!arb_is_finite(cands[0].raw())) return partial_entire();
            return make_val(std::move(cands[0]), d);
        }
        // Interval coefficients: enclose the k-th root of the coefficient family by
        // bisection with definite-sign tests on the interval polynomial.  A sign
        // change across the bracket certifies a root for every coefficient choice,
        // so the bisection shrinks onto the actual spread of the roots.
        auto poly_sign_at = [&cs](double t) -> int {
            Arb x; arb_set_d(x.raw(), t);
            Arb val; poly_eval_interval(val, cs, x);
            if (!arb_valid(val.raw())) return 0;
            if (arb_is_positive(val.raw())) return 1;
            if (arb_is_negative(val.raw())) return -1;
            return 0;
        };
        std::vector<Arb> dc;
        for (size_t i = 1; i < cs.size(); ++i) { Arb t; arb_mul_si(t.raw(), cs[i].raw(), (slong)i, PREC); dc.push_back(std::move(t)); }
        std::vector<Arb> verified;
        for (auto &cand : cands) {
            double cl, ch; bounds_d(cand.raw(), cl, ch);
            if (!std::isfinite(cl) || !std::isfinite(ch)) continue;
            Arb newton;
            if (root_newton_enclosure(cs, dc, 0.5 * (cl + ch), newton)) { verified.push_back(std::move(newton)); continue; }
            double w = std::max(ch - cl, 1e-15 * std::max(1.0, std::fabs(cl)));
            double lo = cl - w, hi = ch + w; int slo = 0, shi = 0; bool bracketed = false;
            for (int attempt = 0; attempt < 64; ++attempt) {
                slo = poly_sign_at(lo); shi = poly_sign_at(hi);
                if (slo != 0 && shi != 0 && slo != shi) { bracketed = true; break; }
                w *= 2.0; lo = cl - w; hi = ch + w;
                if (!std::isfinite(lo) || !std::isfinite(hi)) break;
            }
            if (!bracketed) continue;
            for (int iter = 0; iter < 48; ++iter) {
                double mid = 0.5 * (lo + hi);
                if (!(mid > lo && mid < hi)) break;
                int sm = poly_sign_at(mid);
                if (sm == 0) break;
                if (sm == slo) lo = mid; else hi = mid;
            }
            verified.push_back(make_interval(lo, hi));
        }
        if (verified.empty()) return partial_entire();
        if (verified.size() == 1) {
            if (!arb_is_finite(verified[0].raw())) return partial_entire();
            return make_val(std::move(verified[0]), d);
        }
        Arb hull; arb_set(hull.raw(), verified[0].raw());
        for (size_t i = 1; i < verified.size(); ++i) arb_union(hull.raw(), hull.raw(), verified[i].raw(), PREC);
        return make_val(std::move(hull), d);
    }
    case Op::If: {
        Tri c = eval_bool_impl(*e.args[0], args);
        if (c == TRI_TRUE) return arg(1);
        if (c == TRI_FALSE) return arg(2);
        IVal a = arg(1), b = arg(2);
        if (a.def == DEF_NONE && b.def == DEF_NONE) return none_val();
        if (a.def == DEF_NONE) { b.def = DEF_PARTIAL; return b; }
        if (b.def == DEF_NONE) { a.def = DEF_PARTIAL; return a; }
        Arb r; arb_union(r.raw(), a.a.raw(), b.a.raw(), PREC);
        Def d = (a.def == DEF_FULL && b.def == DEF_FULL) ? DEF_FULL : DEF_PARTIAL;
        return make_val(std::move(r), d);
    }
    default: return partial_entire();
    }
}

CVal eval_complex_impl(const Expr &e, const Args &args) {
    if (e.type == ValType::Real) {
        return cval_from_ival(eval_real_impl(e, args));
    }
    if (e.type != ValType::Complex) return cval_none();
    auto sub = [&](int i) -> CVal {
        const Expr &a = *e.args[i];
        if (a.type == ValType::Real) return cval_from_ival(eval_real_impl(a, args));
        return eval_complex_impl(a, args);
    };
    auto unary = [&](auto fn) -> CVal {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb a, out; cval_to_acb(a.raw(), x);
        fn(out.raw(), a.raw(), PREC);
        return cval_from_acb(out.raw(), d);
    };
    auto binary = [&](auto fn) -> CVal {
        CVal a = sub(0), b = sub(1); Def d = cval_def(a);
        if (d == DEF_NONE) return cval_none();
        d = (Def)std::min((int)d, (int)cval_def(b));
        if (d == DEF_NONE) return cval_none();
        Acb ca, cb, out; cval_to_acb(ca.raw(), a); cval_to_acb(cb.raw(), b);
        fn(out.raw(), ca.raw(), cb.raw(), PREC);
        return cval_from_acb(out.raw(), d);
    };
    switch (e.op) {
    case Op::ComplexI: {
        CVal z; z.re = make_val(Arb(0.0), DEF_FULL); z.im = make_val(Arb(1.0), DEF_FULL); return z;
    }
    case Op::Add: return binary(acb_add);
    case Op::Sub: return binary(acb_sub);
    case Op::Mul: return binary(acb_mul);
    case Op::Div: {
        CVal b = sub(1);
        if (cval_def(b) == DEF_NONE) return cval_none();
        if (arb_is_zero(b.re.a.raw()) && arb_is_zero(b.im.a.raw())) return cval_none();
        return binary(acb_div);
    }
    case Op::Neg: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb a; cval_to_acb(a.raw(), x); acb_neg(a.raw(), a.raw());
        return cval_from_acb(a.raw(), d);
    }
    case Op::Pow: case Op::RealPow: return binary(acb_pow);
    case Op::Sqrt: return unary(acb_sqrt);
    case Op::Exp: return unary(acb_exp);
    case Op::Log: return unary(acb_log);
    case Op::LogBase: {
        CVal base = sub(0), x = sub(1);
        Def d = (Def)std::min((int)cval_def(base), (int)cval_def(x));
        if (d == DEF_NONE) return cval_none();
        Acb cb, cx, lx, lb, out;
        cval_to_acb(cb.raw(), base); cval_to_acb(cx.raw(), x);
        acb_log(lx.raw(), cx.raw(), PREC); acb_log(lb.raw(), cb.raw(), PREC);
        acb_div(out.raw(), lx.raw(), lb.raw(), PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::Sin: return unary(acb_sin);
    case Op::Cos: return unary(acb_cos);
    case Op::Tan: return unary(acb_tan);
    case Op::Cot: return unary(acb_cot);
    case Op::Sec: return unary(acb_sec);
    case Op::Csc: return unary(acb_csc);
    case Op::Asin: return unary(acb_asin);
    case Op::Acos: return unary(acb_acos);
    case Op::Atan: return unary(acb_atan);
    case Op::Asinh: return unary(acb_asinh);
    case Op::Acosh: return unary(acb_acosh);
    case Op::Atanh: return unary(acb_atanh);
    case Op::Sech: return unary(acb_sech);
    case Op::Csch: return unary(acb_csch);
    case Op::Acsc: case Op::Asec: case Op::Acot: case Op::Acsch: case Op::Asech: case Op::Acoth: {
        CVal x = unary(acb_inv); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb a, out; cval_to_acb(a.raw(), x);
        if (e.op == Op::Acsc) acb_asin(out.raw(), a.raw(), PREC);
        else if (e.op == Op::Asec) acb_acos(out.raw(), a.raw(), PREC);
        else if (e.op == Op::Acot) acb_atan(out.raw(), a.raw(), PREC);
        else if (e.op == Op::Acsch) acb_asinh(out.raw(), a.raw(), PREC);
        else if (e.op == Op::Asech) acb_acosh(out.raw(), a.raw(), PREC);
        else acb_atanh(out.raw(), a.raw(), PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::Sinh: return unary(acb_sinh);
    case Op::Cosh: return unary(acb_cosh);
    case Op::Tanh: return unary(acb_tanh);
    case Op::Coth: return unary(acb_coth);
    case Op::Abs: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb a; cval_to_acb(a.raw(), x);
        Arb r; acb_abs(r.raw(), a.raw(), PREC);
        CVal z; z.re = arb_valid(r.raw()) ? make_val(std::move(r), d) : partial_entire(); z.im = make_val(Arb(0.0), d);
        return z;
    }
    case Op::Re: {
        CVal x = sub(0); if (cval_def(x) == DEF_NONE) return cval_none();
        CVal z = x; z.im = make_val(Arb(0.0), x.re.def); return z;
    }
    case Op::Im: {
        CVal x = sub(0); if (cval_def(x) == DEF_NONE) return cval_none();
        CVal z; z.re = x.im; z.im = make_val(Arb(0.0), x.im.def); return z;
    }
    case Op::Arg: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb a; cval_to_acb(a.raw(), x);
        Arb r; acb_arg(r.raw(), a.raw(), PREC);
        CVal z; z.re = arb_valid(r.raw()) ? make_val(std::move(r), d) : partial_entire(); z.im = make_val(Arb(0.0), d);
        return z;
    }
    case Op::Conj: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb a; cval_to_acb(a.raw(), x); acb_conj(a.raw(), a.raw());
        return cval_from_acb(a.raw(), d);
    }
    case Op::Sign: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb a, out; cval_to_acb(a.raw(), x); acb_sgn(out.raw(), a.raw(), PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::If: {
        Tri c = eval_bool_impl(*e.args[0], args);
        if (c == TRI_TRUE) return sub(1);
        if (c == TRI_FALSE) return sub(2);
        CVal a = sub(1), b = sub(2);
        if (cval_def(a) == DEF_NONE && cval_def(b) == DEF_NONE) return cval_none();
        if (cval_def(a) == DEF_NONE) { b.re.def = DEF_PARTIAL; b.im.def = DEF_PARTIAL; return b; }
        if (cval_def(b) == DEF_NONE) { a.re.def = DEF_PARTIAL; a.im.def = DEF_PARTIAL; return a; }
        CVal z; Arb r;
        arb_union(r.raw(), a.re.a.raw(), b.re.a.raw(), PREC); z.re = make_val(std::move(r), DEF_PARTIAL);
        arb_union(r.raw(), a.im.a.raw(), b.im.a.raw(), PREC); z.im = make_val(std::move(r), DEF_PARTIAL);
        return z;
    }
    case Op::Gamma: {
        if (e.args.size() == 2) {
            CVal s = sub(0), z = sub(1); Def d = (Def)std::min((int)cval_def(s), (int)cval_def(z));
            if (d == DEF_NONE) return cval_none();
            Acb cs, cz, out; cval_to_acb(cs.raw(), s); cval_to_acb(cz.raw(), z);
            acb_hypgeom_gamma_upper(out.raw(), cs.raw(), cz.raw(), 0, PREC);
            return cval_from_acb(out.raw(), d);
        }
        return unary(acb_gamma);
    }
    case Op::GammaInc: case Op::GammaIncReg: case Op::GammaIncLower: case Op::GammaIncLowerReg: {
        CVal s = sub(0), z = sub(1); Def d = (Def)std::min((int)cval_def(s), (int)cval_def(z));
        if (d == DEF_NONE) return cval_none();
        Acb cs, cz, out; cval_to_acb(cs.raw(), s); cval_to_acb(cz.raw(), z);
        bool upper = (e.op == Op::GammaInc || e.op == Op::GammaIncReg);
        int reg = (e.op == Op::GammaIncReg || e.op == Op::GammaIncLowerReg) ? 1 : 0;
        if (upper) acb_hypgeom_gamma_upper(out.raw(), cs.raw(), cz.raw(), reg, PREC);
        else acb_hypgeom_gamma_lower(out.raw(), cs.raw(), cz.raw(), reg, PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::LnGamma: return unary(acb_hypgeom_lgamma);
    case Op::Digamma: return unary(acb_digamma);
    case Op::PolyGamma: {
        CVal n = sub(0), x = sub(1); Def d = (Def)std::min((int)cval_def(n), (int)cval_def(x));
        if (d == DEF_NONE) return cval_none();
        Acb cn, cx, out; cval_to_acb(cn.raw(), n); cval_to_acb(cx.raw(), x);
        acb_polygamma(out.raw(), cn.raw(), cx.raw(), PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::Zeta: return unary(acb_zeta);
    case Op::Beta: case Op::BetaInc: case Op::BetaIncReg: {
        if (e.args.size() == 2) {
            CVal a = sub(0), b = sub(1); Def d = (Def)std::min((int)cval_def(a), (int)cval_def(b));
            if (d == DEF_NONE) return cval_none();
            Acb ca, cb, g1, g2, g3, out; cval_to_acb(ca.raw(), a); cval_to_acb(cb.raw(), b);
            acb_gamma(g1.raw(), ca.raw(), PREC); acb_gamma(g2.raw(), cb.raw(), PREC);
            acb_add(g3.raw(), ca.raw(), cb.raw(), PREC); acb_gamma(g3.raw(), g3.raw(), PREC);
            acb_mul(out.raw(), g1.raw(), g2.raw(), PREC); acb_div(out.raw(), out.raw(), g3.raw(), PREC);
            return cval_from_acb(out.raw(), d);
        }
        CVal x = sub(0), a = sub(1), b = sub(2);
        Def d = (Def)std::min((int)cval_def(x), (int)std::min((int)cval_def(a), (int)cval_def(b)));
        if (d == DEF_NONE) return cval_none();
        Acb cx, ca, cb, out; cval_to_acb(cx.raw(), x); cval_to_acb(ca.raw(), a); cval_to_acb(cb.raw(), b);
        acb_hypgeom_beta_lower(out.raw(), ca.raw(), cb.raw(), cx.raw(), e.op == Op::BetaIncReg ? 1 : 0, PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::Erf: return unary(acb_hypgeom_erf);
    case Op::Erfc: return unary(acb_hypgeom_erfc);
    case Op::Erfi: return unary(acb_hypgeom_erfi);
    case Op::Si: return unary(acb_hypgeom_si);
    case Op::Ci: return unary(acb_hypgeom_ci);
    case Op::Shi: return unary(acb_hypgeom_shi);
    case Op::Chi: return unary(acb_hypgeom_chi);
    case Op::Ei: return unary(acb_hypgeom_ei);
    case Op::ExpIntegralE: {
        CVal s = sub(0), z = sub(1); Def d = (Def)std::min((int)cval_def(s), (int)cval_def(z));
        if (d == DEF_NONE) return cval_none();
        Acb cs, cz, out; cval_to_acb(cs.raw(), s); cval_to_acb(cz.raw(), z);
        acb_hypgeom_expint(out.raw(), cs.raw(), cz.raw(), PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::Li: {
        if (e.args.size() == 2) {
            CVal s = sub(0), x = sub(1); Def d = (Def)std::min((int)cval_def(s), (int)cval_def(x));
            if (d == DEF_NONE) return cval_none();
            Acb cs, cx, out; cval_to_acb(cs.raw(), s); cval_to_acb(cx.raw(), x);
            acb_polylog(out.raw(), cs.raw(), cx.raw(), PREC);
            return cval_from_acb(out.raw(), d);
        }
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb a, out; cval_to_acb(a.raw(), x);
        acb_hypgeom_li(out.raw(), a.raw(), 0, PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::BesselJ: return binary(acb_hypgeom_bessel_j);
    case Op::BesselY: return binary(acb_hypgeom_bessel_y);
    case Op::BesselI: return binary(acb_hypgeom_bessel_i);
    case Op::BesselK: return binary(acb_hypgeom_bessel_k);
    case Op::AiryAi: case Op::AiryAiP: case Op::AiryBi: case Op::AiryBiP: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb z, ai, aip, bi, bip; cval_to_acb(z.raw(), x);
        acb_hypgeom_airy(ai.raw(), aip.raw(), bi.raw(), bip.raw(), z.raw(), PREC);
        if (e.op == Op::AiryAi) return cval_from_acb(ai.raw(), d);
        if (e.op == Op::AiryAiP) return cval_from_acb(aip.raw(), d);
        if (e.op == Op::AiryBi) return cval_from_acb(bi.raw(), d);
        return cval_from_acb(bip.raw(), d);
    }
    case Op::FresnelS: case Op::FresnelC: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb z, s, c; cval_to_acb(z.raw(), x);
        acb_hypgeom_fresnel(s.raw(), c.raw(), z.raw(), 1, PREC);
        return cval_from_acb(e.op == Op::FresnelS ? s.raw() : c.raw(), d);
    }
    case Op::EllipticK: return unary(acb_elliptic_k);
    case Op::EllipticE: return unary(acb_elliptic_e);
    case Op::EllipticF: case Op::EllipticEInc: {
        CVal phi = sub(0), m = sub(1); Def d = (Def)std::min((int)cval_def(phi), (int)cval_def(m));
        if (d == DEF_NONE) return cval_none();
        Acb cp, cm, out; cval_to_acb(cp.raw(), phi); cval_to_acb(cm.raw(), m);
        if (e.op == Op::EllipticF) acb_elliptic_f(out.raw(), cp.raw(), cm.raw(), 0, PREC);
        else acb_elliptic_e_inc(out.raw(), cp.raw(), cm.raw(), 0, PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::EllipticPi: return binary(acb_elliptic_pi);
    case Op::EllipticPiInc: {
        CVal n = sub(0), phi = sub(1), m = sub(2);
        Def d = (Def)std::min((int)cval_def(n), (int)std::min((int)cval_def(phi), (int)cval_def(m)));
        if (d == DEF_NONE) return cval_none();
        Acb cn, cp, cm, out; cval_to_acb(cn.raw(), n); cval_to_acb(cp.raw(), phi); cval_to_acb(cm.raw(), m);
        acb_elliptic_pi_inc(out.raw(), cn.raw(), cp.raw(), cm.raw(), 0, PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::LambertW: {
        CVal x; long ki = 0; Def d;
        if (e.args.size() == 2) {
            CVal k = sub(0); x = sub(1); d = (Def)std::min((int)cval_def(k), (int)cval_def(x));
            if (d == DEF_NONE) return cval_none();
            if (!is_exact_si(k.re.a.raw(), ki) || !is_exact_zero(k.im.a.raw())) return cval_none();
        } else { x = sub(0); d = cval_def(x); if (d == DEF_NONE) return cval_none(); }
        Acb cx, out; cval_to_acb(cx.raw(), x);
        fmpz_t kz; fmpz_init(kz); fmpz_set_si(kz, ki);
        acb_lambertw(out.raw(), cx.raw(), kz, 0, PREC);
        fmpz_clear(kz);
        return cval_from_acb(out.raw(), d);
    }
    case Op::Sinc: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb z, s, out; cval_to_acb(z.raw(), x);
        if (acb_is_zero(z.raw())) { CVal one; one.re = make_val(Arb(1.0), d); one.im = make_val(Arb(0.0), d); return one; }
        acb_sin(s.raw(), z.raw(), PREC); acb_div(out.raw(), s.raw(), z.raw(), PREC);
        return cval_from_acb(out.raw(), d);
    }
    case Op::Number: case Op::Pi: case Op::E: case Op::EulerGamma: case Op::Var:
        return cval_from_ival(eval_real_impl(e, args));
    default: {
        // Complex special function not yet wired to FLINT: return a wide
        // enclosure (rendered as uncertain) instead of failing the relation.
        CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
    }
    }
}

} // namespace

IVal eval_real(const Expr &e, const Args &args) {
    if (t_eval_cache) return eval_real_impl(e, args);
    EvalCache cache;
    t_eval_cache = &cache;
    IVal v = eval_real_impl(e, args);
    t_eval_cache = nullptr;
    return v;
}
Tri eval_bool(const Expr &e, const Args &args) {
    if (t_eval_cache) return eval_bool_impl(e, args);
    EvalCache cache;
    t_eval_cache = &cache;
    Tri v = eval_bool_impl(e, args);
    t_eval_cache = nullptr;
    return v;
}
CVal eval_complex(const Expr &e, const Args &args) {
    if (t_eval_cache) return eval_complex_impl(e, args);
    EvalCache cache;
    t_eval_cache = &cache;
    CVal v = eval_complex_impl(e, args);
    t_eval_cache = nullptr;
    return v;
}

} // namespace gp
