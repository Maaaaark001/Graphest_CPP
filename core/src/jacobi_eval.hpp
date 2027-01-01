#pragma once
// Jacobi elliptic functions sn, cn, dn, ns, nc, nd, sc, sd, cs, cd, ds and dc
// evaluated over real intervals, ported from upstream graphest
// (rust/src/arb_interval_set_ops/jacobi.rs).
//
// The amplitude phi = am(u, m) is obtained by inverting the incomplete elliptic
// integral of the first kind with a Newton iteration followed by a verified
// search (the same scheme as upstream); sin/cos of the reduced amplitude give
// the Jacobi functions, and m >= 1 is handled by the (sqrt(m) u, 1/m)
// transformation (DLMF 22.17).  Divisions that may cross a pole mark the result
// as not certainly defined; callers then downgrade the decoration.
#include "arb_util.hpp"
#include <flint/acb.h>
#include <flint/acb_elliptic.h>
#include <cmath>
#include <cfloat>
#include <limits>
#include <utility>
#include <vector>

namespace gp {

enum class JacP : unsigned char { C, D, N, S };

namespace jacobi_detail {

using std::abs;
using std::isfinite;

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kMinPos = std::numeric_limits<double>::min();

inline Arb interval_d(double lo, double hi) {
    if (isfinite(lo) && isfinite(hi)) return make_interval(lo, hi);
    arf_t a, b;
    arf_init(a); arf_init(b);
    if (lo == -kInf) arf_neg_inf(a); else arf_set_d(a, lo);
    if (hi == kInf) arf_pos_inf(b); else arf_set_d(b, hi);
    Arb r;
    arb_set_interval_arf(r.raw(), a, b, PREC);
    arf_clear(a); arf_clear(b);
    return r;
}

inline Arb point_arb(double x) { return make_interval(x, x); }

inline double mid_d(arb_srcptr x) { return arf_get_d(arb_midref(x), ARF_RND_NEAR); }
inline double lo_d(arb_srcptr x) { double a, b; bounds_d(x, a, b); return a; }
inline double hi_d(arb_srcptr x) { double a, b; bounds_d(x, a, b); return b; }

// F(phi, m) for a point phi and a real ball m.
inline Arb elliptic_f(double phi, const Arb &m) {
    acb_t p, mm, y;
    acb_init(p); acb_init(mm); acb_init(y);
    Arb ph(phi);
    acb_set_arb(p, ph.raw());
    acb_set_arb(mm, m.raw());
    acb_elliptic_f(y, p, mm, 0, PREC);
    Arb r;
    acb_get_real(r.raw(), y);
    acb_clear(p); acb_clear(mm); acb_clear(y);
    return r;
}

// Enclosure of am(r, m) for point r and a narrow real ball m, tight at the
// lower end if `lower` and at the upper end if `upper`.
inline Arb am_fn(const Arb &r, const Arb &m, double x, bool lower, bool upper) {
    Arb fx = elliptic_f(x, m);
    const double m_approx = mid_d(m.raw());
    for (int iter = 0; iter < 8; ++iter) {
        Arb residual;
        arb_sub(residual.raw(), fx.raw(), r.raw(), 2 * PREC);
        const double res_mid = mid_d(residual.raw());
        const double s = std::sin(x);
        const double dx = res_mid * std::sqrt(1.0 - m_approx * s * s);
        if (abs(dx) <= DBL_EPSILON * abs(x)) break;
        x -= dx;
        fx = elliptic_f(x, m);
    }
    auto verified = [&](const Arb &f, bool want_lt) {
        return want_lt ? (arb_lt(f.raw(), r.raw()) != 0) : (arb_gt(f.raw(), r.raw()) != 0);
    };
    auto search = [&](bool tight, double dir, bool want_lt) -> double {
        if (!tight) return dir * kInf;
        if (verified(fx, want_lt)) return x;
        double d = DBL_EPSILON * std::max(abs(x), kMinPos);
        for (int i = 0; i < 4000; ++i) {
            const double phi = x + dir * d;
            if (std::isinf(phi)) return phi;
            if (verified(elliptic_f(phi, m), want_lt)) return phi;
            d *= 2.0;
        }
        return dir * kInf;
    };
    const double lo = search(lower, -1.0, true);
    const double hi = search(upper, 1.0, false);
    // Arb has no half-infinite intervals: a bound that was not requested is set
    // to the requested one, so that only the side the caller reads is meaningful.
    if (lower && upper) return interval_d(lo, hi);
    if (lower) return interval_d(lo, lo);
    if (upper) return interval_d(hi, hi);
    return Arb::entire();
}


enum class Amp : unsigned char { Chi, Phi };

inline Amp shifted(Amp a, long n) {
    if (n % 2 == 0) return a;
    return a == Amp::Chi ? Amp::Phi : Amp::Chi;
}

// Approximation of sc(u, m) = tan am(u, m) for |u| < K(m), k1 = sqrt(1 - m).
inline double sc_approx(double u, double k1) {
    if (k1 > 1.0) return sc_approx(k1 * u, 1.0 / k1) / k1;
    if (k1 < std::ldexp(1.0, -13)) {
        const double s = std::sinh(u);
        const double q = 0.5 * k1 * s;
        return s / (1.0 - q * q);
    }
    double a = 1.0, b = k1, c = std::sqrt(1.0 - k1 * k1);
    std::vector<double> ratios;
    while (c > DBL_EPSILON * a) {
        const double na = 0.5 * (a + b);
        const double nb = std::sqrt(a * b);
        const double nc = 0.5 * (a - b);
        a = na; b = nb; c = nc;
        ratios.push_back(c / a);
    }
    double phi = std::ldexp(a * u, (int)ratios.size());
    for (auto it = ratios.rbegin(); it != ratios.rend(); ++it) {
        const double rr = *it;
        phi = 0.5 * (phi + std::asin(rr * std::sin(phi)));
    }
    return std::tan(phi);
}

struct ReducedAmp {
    long n = 0;
    Arb psi;
};

// Returns the integer n and an enclosure of alpha - n pi/2 for the amplitude
// alpha of (u, m), |alpha - n pi/2| <~ pi/4.
inline bool reduced_amplitude(double u, double m, Amp a, bool lower, bool upper, ReducedAmp &out) {
    if (u == 0.0 || (m == 1.0 && a == Amp::Chi)) {
        out.n = 0; out.psi = Arb(0.0); return true;
    }
    if (!(isfinite(u) && isfinite(m))) return false;
    if (m == 1.0) {
        Arb uu(u), sh, at;
        arb_sinh(sh.raw(), uu.raw(), PREC);
        arb_atan(at.raw(), sh.raw(), PREC);
        out.n = 0; out.psi = std::move(at);
        return true;
    }
    const slong prec = 2 * PREC;
    Arb v, m1, m2, k1, k, q;
    arb_set_d(v.raw(), u);
    arb_set_d(m1.raw(), m);
    arb_sub_ui(k1.raw(), m1.raw(), 1, prec);
    if (m > 1.0) {
        arb_div(k1.raw(), k1.raw(), m1.raw(), prec);
        arb_sqrt(k.raw(), m1.raw(), prec);
        arb_mul(v.raw(), v.raw(), k.raw(), prec);
        arb_inv(m1.raw(), m1.raw(), prec);
    } else {
        arb_neg(k1.raw(), k1.raw());
    }
    arb_div(m2.raw(), m1.raw(), k1.raw(), prec);
    arb_neg(m2.raw(), m2.raw());
    arb_sqrt(k1.raw(), k1.raw(), prec);
    Arb mean;
    arb_one(mean.raw());
    arb_agm(mean.raw(), mean.raw(), k1.raw(), prec);
    arb_const_pi(k.raw(), prec);
    arb_mul_2exp_si(k.raw(), k.raw(), -1);
    arb_div(k.raw(), k.raw(), mean.raw(), prec);
    arb_div(q.raw(), v.raw(), k.raw(), prec);
    const double qd = mid_d(q.raw());
    const double nd = std::round(qd);
    if (abs(nd) >= std::ldexp(1.0, 52)) return false;
    long n = (long)nd;
    const double k1_approx = mid_d(k1.raw());
    Arb x, mu;
    double t = 0.0;
    auto reduce = [&](long nn) {
        arb_set(x.raw(), v.raw());
        arb_submul_si(x.raw(), k.raw(), (slong)nn, prec);
        if (shifted(a, nn) == Amp::Chi) {
            arb_mul(x.raw(), x.raw(), k1.raw(), prec);
            arb_set(mu.raw(), m2.raw());
            t = sc_approx(mid_d(x.raw()), 1.0 / k1_approx);
        } else {
            arb_set(mu.raw(), m1.raw());
            t = sc_approx(mid_d(x.raw()), k1_approx);
        }
    };
    reduce(n);
    if (abs(t) > 1.0) { n += (t > 0.0 ? 1 : -1); reduce(n); }
    out.n = n;
    out.psi = am_fn(x, mu, std::atan(t), lower, upper);
    return true;
}

struct SinCos { Arb s, c; };

// Enclosures of sin alpha and cos alpha for u and m intervals.
inline SinCos sin_cos(const Arb &u, const Arb &m, Amp a) {
    const double ul = lo_d(u.raw()), uh = hi_d(u.raw());
    const double ml = lo_d(m.raw()), mh = hi_d(m.raw());
    if (ul < 0.0) {
        const Arb u_neg = interval_d(std::max(-uh, 0.0), -ul);
        const SinCos r = sin_cos(u_neg, m, a);
        if (uh <= 0.0) {
            SinCos o;
            arb_neg(o.s.raw(), r.s.raw());
            o.c = r.c;
            return o;
        }
        const SinCos r1 = sin_cos(interval_d(0.0, uh), m, a);
        SinCos o;
        Arb ns;
        arb_neg(ns.raw(), r.s.raw());
        arb_union(o.s.raw(), ns.raw(), r1.s.raw(), PREC);
        arb_union(o.c.raw(), r.c.raw(), r1.c.raw(), PREC);
        return o;
    }
    double m_lo, m_hi;
    if (mh > 1.0) { m_lo = ml; m_hi = mh; }
    else { m_lo = mh; m_hi = ml; }
    const bool is_point = arb_is_exact(u.raw()) && arb_is_exact(m.raw());
    ReducedAmp r;
    if (!reduced_amplitude(ul, m_lo, a, true, is_point, r)) {
        SinCos o;
        o.s = interval_d(-1.0, 1.0);
        o.c = interval_d(-1.0, 1.0);
        return o;
    }
    const long n = r.n;
    const double psi_low = lo_d(r.psi.raw());
    double psi_sup;
    if (is_point) {
        psi_sup = hi_d(r.psi.raw());
    } else {
        ReducedAmp r1;
        if (reduced_amplitude(uh, m_hi, a, false, true, r1)) {
            Arb delta, pio2, sum;
            arb_set_si(delta.raw(), (slong)(r1.n - n));
            arb_const_pi(pio2.raw(), PREC);
            arb_mul_2exp_si(pio2.raw(), pio2.raw(), -1);
            arb_mul(delta.raw(), delta.raw(), pio2.raw(), PREC);
            arb_add(sum.raw(), delta.raw(), r1.psi.raw(), PREC);
            psi_sup = hi_d(sum.raw());
        } else {
            psi_sup = kInf;
        }
    }
    const Arb psi = interval_d(psi_low, psi_sup);
    Arb s, c;
    arb_sin(s.raw(), psi.raw(), PREC);
    arb_cos(c.raw(), psi.raw(), PREC);
    SinCos o;
    switch (((n % 4) + 4) % 4) {
        case 0: o.s = s; o.c = c; break;
        case 1: o.s = c; arb_neg(o.c.raw(), s.raw()); break;
        case 2: arb_neg(o.s.raw(), s.raw()); arb_neg(o.c.raw(), c.raw()); break;
        default: arb_neg(o.s.raw(), c.raw()); o.c = s; break;
    }
    return o;
}

struct JPart { Arb y; bool defined = true; };

inline JPart div_part(const Arb &num, const Arb &den) {
    JPart j;
    if (arb_contains_zero(den.raw())) {
        j.y = Arb::entire();
        j.defined = false;
        return j;
    }
    arb_div(j.y.raw(), num.raw(), den.raw(), PREC);
    j.defined = true;
    return j;
}

// Enclosure of pq(u, m) where m is contained in (-inf, 1] or [1, +inf).
inline JPart jacobi_part(const Arb &u, const Arb &m, JacP p, JacP q) {
    const double ml = lo_d(m.raw()), mh = hi_d(m.raw());
    JPart res;
    if (ml == 1.0 && mh == 1.0) {
        // DLMF Table 22.5.4 (m = 1).
        const bool cs = (p == JacP::C || p == JacP::D);
        if ((p == JacP::C && q == JacP::D) || (p == JacP::D && q == JacP::C)) {
            res.y = Arb(1.0);
            return res;
        }
        if (cs && q == JacP::N) {
            Arb ch; arb_cosh(ch.raw(), u.raw(), PREC);
            return div_part(Arb(1.0), ch);
        }
        if (cs && q == JacP::S) {
            Arb sh; arb_sinh(sh.raw(), u.raw(), PREC);
            return div_part(Arb(1.0), sh);
        }
        if (p == JacP::S && (q == JacP::C || q == JacP::D)) {
            arb_sinh(res.y.raw(), u.raw(), PREC);
            return res;
        }
        if (p == JacP::S && q == JacP::N) {
            arb_tanh(res.y.raw(), u.raw(), PREC);
            return res;
        }
        if (p == JacP::N && q == JacP::S) {
            Arb th; arb_tanh(th.raw(), u.raw(), PREC);
            return div_part(Arb(1.0), th);
        }
        if (p == JacP::N && q == JacP::C) {
            arb_cosh(res.y.raw(), u.raw(), PREC);
            return res;
        }
        if (p == JacP::N && q == JacP::D) {
            arb_cosh(res.y.raw(), u.raw(), PREC);
            return res;
        }
        res.y = Arb::entire();
        res.defined = false;
        return res;
    }
    const bool recip = mh > 1.0;
    auto swap = [&](JacP l) -> JacP {
        if (recip) {
            if (l == JacP::C) return JacP::D;
            if (l == JacP::D) return JacP::C;
        }
        return l;
    };
    Arb m_diff;
    if (recip) {
        arb_sub_ui(m_diff.raw(), m.raw(), 1, PREC);
    } else {
        arb_sub(m_diff.raw(), Arb(1.0).raw(), m.raw(), PREC);
    }
    auto sn_cn = [&]() -> SinCos {
        SinCos sc = sin_cos(u, m, Amp::Phi);
        if (recip) {
            Arb sq;
            arb_sqrt(sq.raw(), m.raw(), PREC);
            arb_div(sc.s.raw(), sc.s.raw(), sq.raw(), PREC);
        }
        return sc;
    };
    auto dn_of = [&](const SinCos &sc) -> Arb {
        Arb sn2;
        arb_sqr(sn2.raw(), sc.s.raw(), PREC);
        Arb a, b;
        if (recip) {
            arb_sub(a.raw(), Arb(1.0).raw(), sn2.raw(), PREC);
        } else {
            Arb ms;
            arb_mul(ms.raw(), m.raw(), sn2.raw(), PREC);
            arb_sub(a.raw(), Arb(1.0).raw(), ms.raw(), PREC);
        }
        Arb cn2;
        arb_sqr(cn2.raw(), sc.c.raw(), PREC);
        Arb md;
        arb_mul(md.raw(), m_diff.raw(), sn2.raw(), PREC);
        arb_add(b.raw(), cn2.raw(), md.raw(), PREC);
        Arb inter;
        if (arb_intersection(inter.raw(), a.raw(), b.raw(), PREC)) {
            a = inter;
        } else {
            Arb uni;
            arb_union(uni.raw(), a.raw(), b.raw(), PREC);
            a = uni;
        }
        Arb out;
        arb_sqrt(out.raw(), a.raw(), PREC);
        return out;
    };
    auto sd_of = [&]() -> Arb {
        const SinCos chi = sin_cos(u, m, Amp::Chi);
        Arb sq;
        arb_sqrt(sq.raw(), m_diff.raw(), PREC);
        Arb y;
        arb_div(y.raw(), chi.s.raw(), sq.raw(), PREC);
        if (!(ml == mh)) {
            const SinCos sc = sn_cn();
            const Arb d = dn_of(sc);
            Arb alt;
            arb_div(alt.raw(), sc.s.raw(), d.raw(), PREC);
            Arb inter;
            if (arb_intersection(inter.raw(), y.raw(), alt.raw(), PREC)) {
                y = inter;
            } else {
                Arb uni;
                arb_union(uni.raw(), y.raw(), alt.raw(), PREC);
                y = uni;
            }
        }
        return y;
    };
    const JacP sp = swap(p), sq = swap(q);
    if (sp == JacP::C && sq == JacP::D) {
        const SinCos chi = sin_cos(u, m, Amp::Chi);
        res.y = chi.c;
        return res;
    }
    if (sp == JacP::C && sq == JacP::N) {
        const SinCos sc = sn_cn();
        res.y = sc.c;
        return res;
    }
    if (sp == JacP::C && sq == JacP::S) {
        const SinCos sc = sn_cn();
        return div_part(sc.c, sc.s);
    }
    if (sp == JacP::D && sq == JacP::C) {
        const SinCos chi = sin_cos(u, m, Amp::Chi);
        return div_part(Arb(1.0), chi.c);
    }
    if (sp == JacP::D && sq == JacP::N) {
        const SinCos sc = sn_cn();
        res.y = dn_of(sc);
        return res;
    }
    if (sp == JacP::D && sq == JacP::S) {
        return div_part(Arb(1.0), sd_of());
    }
    if (sp == JacP::S && sq == JacP::C) {
        const SinCos sc = sn_cn();
        return div_part(sc.s, sc.c);
    }
    if (sp == JacP::S && sq == JacP::D) {
        res.y = sd_of();
        return res;
    }
    if (sp == JacP::S && sq == JacP::N) {
        const SinCos sc = sn_cn();
        res.y = sc.s;
        return res;
    }
    if (sp == JacP::N && sq == JacP::S) {
        const SinCos sc = sn_cn();
        return div_part(Arb(1.0), sc.s);
    }
    if (sp == JacP::N && sq == JacP::C) {
        const SinCos sc = sn_cn();
        return div_part(Arb(1.0), sc.c);
    }
    if (sp == JacP::N && sq == JacP::D) {
        const SinCos sc = sn_cn();
        return div_part(Arb(1.0), dn_of(sc));
    }
    res.y = Arb::entire();
    res.defined = false;
    return res;
}

// Enclosure of pq(u, m) for real intervals u and m; `defined` is false if the
// result is not certainly finite (poles).
inline bool jacobi_eval(const Arb &u, const Arb &m, JacP p, JacP q, Arb &out, bool &defined) {
    const double ml = lo_d(m.raw()), mh = hi_d(m.raw());
    if (!(isfinite(ml) && isfinite(mh))) return false;
    const bool has_low = (ml < 1.0) || (ml == 1.0 && mh == 1.0);
    const bool has_high = mh > 1.0;
    bool any = false;
    defined = true;
    if (has_low) {
        const Arb mr = interval_d(ml, std::min(mh, 1.0));
        const JPart r = jacobi_part(u, mr, p, q);
        out = r.y;
        any = true;
        defined = defined && r.defined;
    }
    if (has_high) {
        const Arb mr = interval_d(std::max(ml, 1.0), mh);
        const JPart r = jacobi_part(u, mr, p, q);
        if (!any) {
            out = r.y;
        } else {
            Arb uni;
            arb_union(uni.raw(), out.raw(), r.y.raw(), PREC);
            out = uni;
        }
        any = true;
        defined = defined && r.defined;
    }
    return any;
}



// ---------------------------------------------------------------------------
// Inverse Jacobi elliptic functions (upstream graphest f4bab6d, DLMF 22.15(ii))
//
// pq(u, m) is inverted through u = R_F(cs², ds², ns²) (DLMF 19.25.31), as
// upstream does; pq⁻¹ over a box is enclosed by evaluating the corner
// function at the two corners at which the inverse attains its extrema.
// ---------------------------------------------------------------------------

struct InvDef { bool certain = false; bool possible = false; };

struct Tern { bool t; bool p; };
inline Tern tk_and(Tern a, Tern b) { return {a.t && b.t, a.p && b.p}; }
inline Tern tk_or(Tern a, Tern b) { return {a.t || b.t, a.p || b.p}; }
inline Tern tk_le(const Arb &x, double y) { double a, b; bounds_d(x.raw(), a, b); return {b <= y, a <= y}; }
inline Tern tk_lt(const Arb &x, double y) { double a, b; bounds_d(x.raw(), a, b); return {b < y, a < y}; }
inline Tern tk_ge(const Arb &x, double y) { double a, b; bounds_d(x.raw(), a, b); return {a >= y, b >= y}; }
inline Tern tk_gt(const Arb &x, double y) { double a, b; bounds_d(x.raw(), a, b); return {a > y, b > y}; }

inline Arb jabs(const Arb &x) { Arb r; arb_abs(r.raw(), x.raw()); return r; }
inline Arb jsqr(const Arb &x) { Arb r; arb_sqr(r.raw(), x.raw(), PREC); return r; }
inline Arb jadd(const Arb &a, const Arb &b) { Arb r; arb_add(r.raw(), a.raw(), b.raw(), PREC); return r; }
inline Arb jsub(const Arb &a, const Arb &b) { Arb r; arb_sub(r.raw(), a.raw(), b.raw(), PREC); return r; }
inline Arb jmul(const Arb &a, const Arb &b) { Arb r; arb_mul(r.raw(), a.raw(), b.raw(), PREC); return r; }
inline Arb jdiv(const Arb &a, const Arb &b) { Arb r; arb_div(r.raw(), a.raw(), b.raw(), PREC); return r; }
inline Arb jneg(const Arb &a) { Arb r; arb_neg(r.raw(), a.raw()); return r; }
inline Arb junion(const Arb &a, const Arb &b) { Arb r; arb_union(r.raw(), a.raw(), b.raw(), PREC); return r; }
inline Arb jmaxd(const Arb &a, double v) { Arb r; arb_max(r.raw(), a.raw(), Arb(v).raw(), PREC); return r; }
inline Arb jadd_d(const Arb &a, double v) { return jadd(a, Arb(v)); }
inline Arb jsub_d(const Arb &a, double v) { return jsub(a, Arb(v)); }
inline Arb jmul_d(const Arb &a, double v) { return jmul(a, Arb(v)); }
inline bool jempty(const Arb &a) { double l, h; bounds_d(a.raw(), l, h); return !(l <= h); }

// Intersects a with [lo, hi]; returns false if the intersection is empty.
inline bool intersect_iv(const Arb &a, double lo, double hi, Arb &out) {
    double a1, a2;
    bounds_d(a.raw(), a1, a2);
    const double l = std::max(a1, lo);
    const double h = std::min(a2, hi);
    if (!(l <= h)) return false;
    out = make_interval(l, h);
    return true;
}

// Carlson symmetric integral R_F(cs², ds², ns²) of DLMF 19.25.31.
inline Arb rf3(const Arb &a, const Arb &b, const Arb &c) {
    acb_t aa, bb, cc, y;
    acb_init(aa); acb_init(bb); acb_init(cc); acb_init(y);
    acb_set_arb(aa, a.raw()); acb_set_arb(bb, b.raw()); acb_set_arb(cc, c.raw());
    acb_elliptic_rf(y, aa, bb, cc, 0, PREC);
    Arb r;
    acb_get_real(r.raw(), y);
    acb_clear(aa); acb_clear(bb); acb_clear(cc); acb_clear(y);
    return r;
}

inline double diffd(double m, JacP r, JacP t) {
    if (r == JacP::C && t == JacP::D) return m - 1.0;
    if (r == JacP::C && t == JacP::N) return -1.0;
    if (r == JacP::D && t == JacP::C) return 1.0 - m;
    if (r == JacP::D && t == JacP::N) return -m;
    if (r == JacP::N && t == JacP::C) return 1.0;
    if (r == JacP::N && t == JacP::D) return m;
    return 0.0;
}

// Enclosure of pq⁻¹ at the corner (x, m), or of its limit there if undefined.
inline Arb inv_corner(double x, double m, JacP p, JacP q, double min_c, double min_d, double min_n) {
    if (x < 0.0) {
        // pq(2K - u, m) = -pq(u, m) for p != s.
        const double pq_k = (q == JacP::D && m > 1.0) ? kInf : 0.0;
        const Arb k = inv_corner(pq_k, m, p, q, min_c, min_d, min_n);
        const Arb u = inv_corner(-x, m, p, q, min_c, min_d, min_n);
        return jsub(jmul_d(k, 2.0), u);
    }
    const double pq_0 = (p == JacP::S) ? 0.0 : 1.0;
    if (x == pq_0) return Arb(0.0);
    if (!isfinite(m) && ((p == JacP::C && q == JacP::D) || (p == JacP::D && q == JacP::N))) return Arb(0.0);
    const Arb X(x), M(m);
    const Arb x2 = jsqr(X);
    JacP tl = JacP::C;
    Arb ts2;
    if (p == JacP::S) {
        tl = q;
        ts2 = jdiv(Arb(1.0), x2);
    } else {
        const Arb qs2 = jdiv(Arb(diffd(m, p, q)), jsub(x2, Arb(1.0)));
        if (x < 1.0) { tl = p; ts2 = jmul(x2, qs2); } else { tl = q; ts2 = qs2; }
    }
    const double mind[3] = {min_c, min_d, min_n};
    const JacP rr[3] = {JacP::C, JacP::D, JacP::N};
    Arb sq[3];
    for (int i = 0; i < 3; ++i) {
        const Arb rs2 = jadd(ts2, Arb(diffd(m, rr[i], tl)));
        sq[i] = jmaxd(rs2, mind[i]);
        double lo, hi; bounds_d(sq[i].raw(), lo, hi);
        if (hi == kInf) return Arb(0.0);
    }
    Arb u = rf3(sq[0], sq[1], sq[2]);
    double lo, hi; bounds_d(u.raw(), lo, hi);
    if (!(hi >= 0.0)) return Arb(0.0);
    return jmaxd(u, 0.0);
}

// Enclosure of pq⁻¹ over the box x × m on which pq⁻¹ is monotone in each
// variable (increasing in x if inc_x, in m if inc_m).
inline Arb inv_box(const Arb &x, const Arb &m, JacP p, JacP q, bool inc_x, bool inc_m) {
    double xa, xb, ma, mb;
    bounds_d(x.raw(), xa, xb);
    bounds_d(m.raw(), ma, mb);
    const double x_lo = inc_x ? xa : xb;
    const double x_hi = inc_x ? xb : xa;
    const double m_lo = inc_m ? ma : mb;
    const double m_hi = inc_m ? mb : ma;
    double min_ds2 = 0.0;
    if (p == JacP::D) { const double s = std::max(xa, 0.0); min_ds2 = s * s; }
    const double min_c = std::max(ma - 1.0, 0.0);
    const double min_d = std::max(1.0 - mb, min_ds2);
    const double min_n = std::max(ma, 1.0);
    const Arb y_lo = inv_corner(x_lo, m_lo, p, q, min_c, min_d, min_n);
    const Arb y_hi = (x_hi == x_lo && m_hi == m_lo) ? y_lo : inv_corner(x_hi, m_hi, p, q, min_c, min_d, min_n);
    double a, b, c, d;
    bounds_d(y_lo.raw(), a, b);
    bounds_d(y_hi.raw(), c, d);
    return make_interval(a, d);
}

// Enclosure of f over x, where f is odd and f(-x) = -f(x) for x >= 0.
template <class F>
inline Arb odd_from_nonneg(const Arb &x, F f) {
    double a, b; bounds_d(x.raw(), a, b);
    if (a >= 0.0) return f(x);
    if (b <= 0.0) return jneg(f(jneg(x)));
    const Arb neg = jneg(f(make_interval(0.0, -a)));
    const Arb pos = f(make_interval(0.0, b));
    return junion(neg, pos);
}

// Whether pq⁻¹ is defined on the whole box (certain) and anywhere on it
// (possible), from the domain predicates of upstream graphest.
inline InvDef inv_domain(const Arb &x, const Arb &m, JacP p, JacP q) {
    const Arb ax = jabs(x);
    Tern ok{false, false};
    switch (p) {
    case JacP::C:
        if (q == JacP::D) {
            ok = tk_or(tk_and(tk_le(ax, 1.0), tk_lt(m, 1.0)),
                       tk_and(tk_ge(ax, 1.0), tk_gt(m, 1.0)));
        } else if (q == JacP::N) {
            const Arb v = jmul(m, jsub(Arb(1.0), jsqr(x)));
            ok = tk_and(tk_le(ax, 1.0),
                        tk_or(tk_lt(m, 1.0), tk_and(tk_gt(x, 0.0), tk_le(v, 1.0))));
        }
        break;
    case JacP::D: {
        const Arb t = jadd(jsqr(x), m);
        ok = tk_or(tk_and(tk_and(tk_lt(m, 0.0), tk_ge(x, 1.0)), tk_le(t, 1.0)),
                   tk_and(tk_and(tk_gt(m, 0.0), tk_le(ax, 1.0)),
                          tk_or(tk_and(tk_gt(x, 0.0), tk_ge(t, 1.0)), tk_gt(m, 1.0))));
        break;
    }
    case JacP::S:
        if (q == JacP::C) {
            ok = tk_le(jmul(jsub(m, Arb(1.0)), jsqr(x)), 1.0);
        } else if (q == JacP::D) {
            ok = tk_le(jmul(jsub(Arb(1.0), m), jsqr(x)), 1.0);
        } else {
            ok = tk_or(tk_and(tk_lt(ax, 1.0), tk_le(jmul(m, jsqr(x)), 1.0)),
                       tk_and(tk_le(ax, 1.0), tk_lt(m, 1.0)));
        }
        break;
    default:
        break;
    }
    return InvDef{ok.t, ok.p};
}

// Enclosure of pq⁻¹ over x × m; returns false if the box lies outside the
// domain of pq⁻¹ (the result is then empty).
inline bool inv_eval(const Arb &x, const Arb &m, JacP p, JacP q, Arb &out) {
    Arb y;
    bool any = false;
    auto add = [&](const Arb &v) {
        if (jempty(v)) return;
        y = any ? junion(y, v) : v;
        any = true;
    };
    Arb part;
    auto part_of = [&](const Arb &v, double lo, double hi) { return intersect_iv(v, lo, hi, part); };
    double ma, mb;
    bounds_d(m.raw(), ma, mb);
    switch (p) {
    case JacP::C:
        if (q == JacP::D) {
            Arb mm;
            if (ma < 1.0 && part_of(x, -1.0, 1.0) && intersect_iv(m, -kInf, 1.0, mm)) {
                add(inv_box(part, mm, JacP::C, JacP::D, false, true));
            }
            if (mb > 1.0 && intersect_iv(m, 1.0, kInf, mm)) {
                if (part_of(x, -kInf, -1.0)) add(inv_box(part, mm, JacP::C, JacP::D, true, false));
                if (part_of(x, 1.0, kInf)) add(inv_box(part, mm, JacP::C, JacP::D, true, false));
            }
        } else if (q == JacP::N) {
            const double x_min = (ma < 1.0) ? -1.0 : 0.0;
            if (part_of(x, x_min, 1.0)) add(inv_box(part, m, JacP::C, JacP::N, false, true));
        }
        break;
    case JacP::D: {
        Arb mm;
        if (ma < 0.0 && intersect_iv(m, -kInf, 0.0, mm) && part_of(x, 1.0, kInf)) {
            add(inv_box(part, mm, JacP::D, JacP::N, true, true));
        }
        if (mb > 0.0 && intersect_iv(m, 0.0, kInf, mm)) {
            const double x_min = (mb > 1.0) ? -1.0 : 0.0;
            if (part_of(x, x_min, 1.0)) add(inv_box(part, mm, JacP::D, JacP::N, false, false));
        }
        break;
    }
    case JacP::S: {
        const bool inc_m = (q != JacP::D);
        add(odd_from_nonneg(x, [&](const Arb &xx) { return inv_box(xx, m, JacP::S, q, true, inc_m); }));
        break;
    }
    default:
        break;
    }
    if (!any) { out = Arb(); return false; }
    out = y;
    return true;
}

} // namespace jacobi_detail

// Complex-argument Jacobi elliptic functions, ported from upstream
// rust/src/interval_set_ops/complex/jacobi.rs.  The parameter is moved into
// |mu| <= 3/2, Re mu <= 1/2 by an anharmonic transformation, q is expanded in
// the nome l = mu / (2 (1 + k')(1 + sqrt(k'))^2), and pq is evaluated as a
// quotient of theta series (DLMF 22.2).  Arithmetic is done with acb balls so
// the result remains a rigorous enclosure over a box.
namespace jacobi_complex {

struct Cx {
    acb_t v;
    Cx() { acb_init(v); }
    Cx(const Cx &o) { acb_init(v); acb_set(v, o.v); }
    Cx(Cx &&o) noexcept { acb_init(v); acb_swap(v, o.v); }
    ~Cx() { acb_clear(v); }
    Cx &operator=(const Cx &o) { if (this != &o) acb_set(v, o.v); return *this; }
    Cx &operator=(Cx &&o) noexcept { if (this != &o) acb_swap(v, o.v); return *this; }
    acb_ptr raw() { return v; }
    acb_srcptr raw() const { return v; }
};

constexpr double JC_PI = 3.141592653589793238462643383279502884;
inline Cx c_long(long n) { Cx r; acb_set_si(r.v, n); return r; }
inline Cx c_double(double d) { Cx r; acb_set_d(r.v, d); return r; }
inline Cx c_one() { return c_long(1); }
inline Cx c_i() { Cx r; acb_set_d_d(r.v, 0.0, 1.0); return r; }
inline Cx c_neg_i() { Cx r; acb_set_d_d(r.v, 0.0, -1.0); return r; }
inline Cx operator+(const Cx &a, const Cx &b) { Cx r; acb_add(r.v, a.v, b.v, PREC); return r; }
inline Cx operator-(const Cx &a, const Cx &b) { Cx r; acb_sub(r.v, a.v, b.v, PREC); return r; }
inline Cx operator-(const Cx &a) { Cx r; acb_neg(r.v, a.v); return r; }
inline Cx operator*(const Cx &a, const Cx &b) { Cx r; acb_mul(r.v, a.v, b.v, PREC); return r; }
inline Cx operator*(const Cx &a, double k) { Cx r; acb_mul(r.v, a.v, c_double(k).v, PREC); return r; }
inline Cx operator*(double k, const Cx &a) { return a * k; }
inline Cx operator/(const Cx &a, const Cx &b) { Cx r; acb_div(r.v, a.v, b.v, PREC); return r; }
inline Cx &operator+=(Cx &a, const Cx &b) { acb_add(a.v, a.v, b.v, PREC); return a; }

inline double c_mid_re(const Cx &a) { return arf_get_d(arb_midref(acb_realref(a.v)), ARF_RND_NEAR); }
inline double c_mid_im(const Cx &a) { return arf_get_d(arb_midref(acb_imagref(a.v)), ARF_RND_NEAR); }

inline bool c_abs_upper(const Cx &a, double &hi) {
    Arb r; acb_abs(r.raw(), a.v, PREC);
    double lo = 0.0;
    bounds_d(r.raw(), lo, hi);
    return std::isfinite(hi);
}

struct Nome {
    Cx q;
    Cx sq[3]; // q^(1), q^(4), q^(9)
    Cx pr[3]; // q^(2), q^(6), q^(12)
};

struct Param {
    Nome nome;
    Cx omega;
    Cx sqrt_q;
    Cx half_ln_q;
    bool has_half = false;
    int l1 = 3, l2 = 3; // exchanged letters (C=0,D=1,N=2,S=3)
    Cx w[4]; // weights for C, D, N, S
    double qabs = 0.0;
};

inline bool theta_norm(const Nome &nm, int l, const Cx &cos2, Cx &out) {
    Cx one = c_one();
    Cx c1 = (l == 0 || l == 1) ? cos2 : -cos2;
    Cx c2 = (c1 * c1) * 2 - one;
    Cx c3 = (c1 * c2) * 2 - c1;
    Cx cs[3] = { c1, c2, c3 };
    Cx sum = one;
    if (l == 1 || l == 2) {
        for (int k = 0; k < 3; ++k) sum += (nm.sq[k] * cs[k]) * 2;
    } else {
        Cx a = one;
        for (int k = 0; k < 3; ++k) {
            a = cs[k] * 2 - a;
            sum += nm.pr[k] * a;
        }
    }
    out = sum;
    return acb_is_finite(out.v) != 0;
}

inline bool build_param(const Cx &m, Param &P) {
    double a = c_mid_re(m), b = c_mid_im(m);
    if (!std::isfinite(a) || !std::isfinite(b)) return false;
    Cx mu, lambda;
    int l1 = 3, l2 = 3;
    bool negative = false;
    if (std::hypot(a, b) <= 1.5 && a <= 0.5) {
        mu = m; lambda = c_one(); l1 = 3; l2 = 3; negative = a < 0.0;
    } else if (std::hypot(a - 1.0, b) <= 1.5) {
        mu = c_one() - m; lambda = c_i(); l1 = 0; l2 = 2; negative = a > 1.0;
    } else {
        negative = a < 0.0;
        Cx sqrt_m;
        if (negative) {
            Cx nm = -m;
            acb_sqrt(sqrt_m.v, nm.v, PREC);
            acb_mul_onei(sqrt_m.v, sqrt_m.v);
        } else {
            acb_sqrt(sqrt_m.v, m.v, PREC);
        }
        if (!acb_is_finite(sqrt_m.v)) return false;
        mu = c_one() / m;
        lambda = sqrt_m;
        l1 = 0; l2 = 1;
    }
    Cx one = c_one();
    Cx k1;
    acb_sqrt(k1.v, (one - mu).v, PREC);
    if (!acb_is_finite(k1.v)) return false;
    Cx sk1;
    acb_sqrt(sk1.v, k1.v, PREC);
    if (!acb_is_finite(sk1.v)) return false;
    Cx denom = ((one + k1) * ((one + sk1) * (one + sk1))) * 2;
    if (acb_contains_zero(denom.v)) return false;
    Cx l = mu / denom;
    double x = 0.0;
    if (!c_abs_upper(l, x) || 2.0 * x > 0.24) return false;
    // q = l + 2 l^5 + 15 l^9 + 150 l^13 + 1707 l^17 + O(l^21)
    Cx ell2 = l * l;
    Cx ell4 = ell2 * ell2;
    Cx q = c_long(0);
    const long cs[5] = { 1707, 150, 15, 2, 1 };
    for (int idx = 0; idx < 5; ++idx) {
        q = q * ell4 + c_long(cs[idx]);
    }
    q = q * l;
    if (!acb_is_finite(q.v)) return false;
    double qabs = 0.0;
    if (!c_abs_upper(q, qabs) || qabs > 0.135) return false;
    P.qabs = qabs;
    P.nome.q = q;
    Cx q2 = q * q, q4 = q2 * q2, q6 = q4 * q2;
    P.nome.sq[0] = q; P.nome.sq[1] = q4; P.nome.sq[2] = (q6 * q2) * q;
    P.nome.pr[0] = q2; P.nome.pr[1] = q6; P.nome.pr[2] = q6 * q6;
    // sqrt_q and log(q) with the branch determined by the midpoint of m.
    Cx sqrt_q;
    if (negative) {
        Cx nq = -q;
        acb_sqrt(sqrt_q.v, nq.v, PREC);
        acb_mul_onei(sqrt_q.v, sqrt_q.v);
    } else {
        acb_sqrt(sqrt_q.v, q.v, PREC);
    }
    if (!acb_is_finite(sqrt_q.v)) return false;
    P.sqrt_q = sqrt_q;
    Cx lnq;
    acb_log(lnq.v, q.v, PREC);
    if (negative) {
        Cx ipi; acb_set_d_d(ipi.v, 0.0, JC_PI);
        lnq = lnq + ipi;
    }
    if (!acb_is_finite(lnq.v)) return false;
    P.half_ln_q = lnq * 0.5;
    P.has_half = true;
    // Theta functions at 0: psi = theta2(0)/(2 q^(1/4)), theta3, theta4.
    Cx cos0 = c_one();
    Cx psi, theta3, theta4;
    if (!theta_norm(P.nome, 0, cos0, psi)) return false;
    if (!theta_norm(P.nome, 1, cos0, theta3)) return false;
    if (!theta_norm(P.nome, 2, cos0, theta4)) return false;
    P.l1 = l1; P.l2 = l2;
    P.w[0] = theta3 * theta4;
    P.w[1] = psi * theta4;
    P.w[2] = psi * theta3;
    Cx t3sq = theta3 * theta3;
    if (acb_contains_zero(lambda.v)) return false;
    P.w[3] = t3sq / lambda;
    P.omega = lambda / t3sq;
    return acb_is_finite(P.omega.v) != 0;
}

inline int exch_letter(int l, int l1, int l2) {
    if (l == l1) return l2;
    if (l == l2) return l1;
    return l;
}

// Evaluates pq(z | m) for complex balls z and m. p,q use the upstream letter
// indices: C=0, D=1, N=2, S=3. Returns false if a pole may be present or the
// theta series cannot be evaluated tightly (callers treat the result as
// uncertain, never as a definite value).
inline bool jacobi_eval_complex_core(const Cx &z, const Cx &m, int p, int q, Cx &out) {
    if (!acb_is_finite(z.v) || !acb_is_finite(m.v)) return false;
    Param P;
    // The elliptic parameter is usually constant across all boxes of a plot;
    // cache the (moderately expensive) nome/theta transformation per thread.
    Arb mr, mi;
    acb_get_real(mr.raw(), m.v); acb_get_imag(mi.raw(), m.v);
    double mrlo, mrhi, milo, mihi;
    bounds_d(mr.raw(), mrlo, mrhi); bounds_d(mi.raw(), milo, mihi);
    double mrad = std::max(mrhi - mrlo, mihi - milo);
    struct ParamCacheEntry {
        double rlo, rhi, ilo, ihi;
        Param P;
    };
    thread_local std::vector<ParamCacheEntry> pcache;
    bool have = false;
    if (std::isfinite(mrad) && mrad <= 1e-9) {
        for (const auto &ent : pcache) {
            if (ent.rlo == mrlo && ent.rhi == mrhi && ent.ilo == milo && ent.ihi == mihi) {
                P = ent.P;
                have = true;
                break;
            }
        }
    }
    if (!have) {
        if (!build_param(m, P)) return false;
        if (std::isfinite(mrad) && mrad <= 1e-9) {
            if (pcache.size() >= 32) pcache.clear();
            pcache.push_back(ParamCacheEntry{mrlo, mrhi, milo, mihi, P});
        }
    }
    Cx wz = P.omega * z;
    double n = 0.0;
    if (P.has_half) {
        double imw = c_mid_im(wz), reh = c_mid_re(P.half_ln_q);
        if (std::isfinite(imw) && std::isfinite(reh) && reh != 0.0)
            n = std::round(-imw / reh);
    }
    if (!std::isfinite(n) || std::fabs(n) > 1e15) return false;
    long long ni = (long long)std::llround(n);
    Cx zeta = wz;
    if (n != 0.0) {
        Cx term = P.half_ln_q * c_i() * (double)ni;
        zeta = wz + term;
    }
    // Convergence guard: |q|^2 exp(2 |Im zeta|) <= 1.
    double qabs = P.qabs;
    Arb imz; acb_get_imag(imz.raw(), zeta.v);
    double imlo, imhi; bounds_d(imz.raw(), imlo, imhi);
    double maxy = std::max(std::fabs(imlo), std::fabs(imhi));
    if (!std::isfinite(maxy) || maxy > 340.0) return false;
    double w = std::exp(2.0 * maxy);
    if (qabs * (qabs * w) > 1.0) return false;
    Cx cosz, sinz;
    acb_sin_cos(sinz.v, cosz.v, zeta.v, PREC);
    if (!acb_is_finite(cosz.v) || !acb_is_finite(sinz.v)) return false;
    Cx cos2 = (cosz * cosz) * 2.0 - c_one();
    if (!acb_is_finite(cos2.v)) return false;
    auto is_odd = [&]() { return (ni % 2) != 0; };
    auto factor = [&](int l, int &out_l, Cx &coef) -> bool {
        int le = exch_letter(l, P.l1, P.l2);
        out_l = le;
        coef = P.w[le];
        if (!is_odd()) return true;
        switch (le) {
        case 0: out_l = 1; coef = coef * c_neg_i(); break;
        case 1: out_l = 0; coef = coef * P.sqrt_q * c_long(-4) * c_i(); break;
        case 2: out_l = 3; coef = coef * P.sqrt_q * c_long(4); break;
        default: out_l = 2; break;
        }
        return acb_is_finite(coef.v) != 0;
    };
    int pf, qf; Cx a, b;
    if (!factor(p, pf, a)) return false;
    if (!factor(q, qf, b)) return false;
    Cx tp, tq_theta;
    if (!theta_norm(P.nome, pf, cos2, tp)) return false;
    if (!theta_norm(P.nome, qf, cos2, tq_theta)) return false;
    Cx numt = c_one(), dent = c_one();
    if (pf == 0) numt = cosz; else if (pf == 3) numt = sinz;
    if (qf == 0) dent = cosz; else if (qf == 3) dent = sinz;
    if (acb_contains_zero(dent.v)) return false;
    Cx tq = numt / dent;
    Cx num = a * tp;
    Cx den = b * tq_theta;
    if (acb_contains_zero(den.v)) return false;
    Cx f = (tq * num) / den;
    bool negated = (((ni % 4) + 4) % 4) >= 2 && ((pf == 0 || pf == 1) != (qf == 0 || qf == 1));
    if (negated) f = -f;
    if (!acb_is_finite(f.v)) return false;
    out = f;
    return true;
}

// Evaluate pq(z | m) over a small complex box using a centered quadratic
// Taylor enclosure built from point evaluations of the core theta routine.
// This removes most interval dependency overestimation on pixels near a
// level curve, which otherwise leaves many pixels unresolved.
inline bool jacobi_eval_complex(const Cx &z, const Cx &m, int p, int q, Cx &out) {
    if (!acb_is_finite(z.v) || !acb_is_finite(m.v)) return false;
    Arb zr, zi;
    acb_get_real(zr.raw(), z.v); acb_get_imag(zi.raw(), z.v);
    double rlo, rhi, ilo, ihi;
    bounds_d(zr.raw(), rlo, rhi); bounds_d(zi.raw(), ilo, ihi);
    double hr = 0.5 * (rhi - rlo), hi = 0.5 * (ihi - ilo);
    double r = std::max(hr, hi);
    if (!std::isfinite(r)) return false;
    if (r <= 1e-8 || r > 0.15) return jacobi_eval_complex_core(z, m, p, q, out);
    Cx zc = c_double(0.5 * (rlo + rhi)) + c_i() * c_double(0.5 * (ilo + ihi));
    Cx f0, fp, fm;
    if (!jacobi_eval_complex_core(zc, m, p, q, f0)) return false;
    double h = 1e-3;
    Cx hc = c_double(h);
    Cx zp = zc + hc, zm = zc - hc;
    if (!jacobi_eval_complex_core(zp, m, p, q, fp) ||
        !jacobi_eval_complex_core(zm, m, p, q, fm))
        return jacobi_eval_complex_core(z, m, p, q, out);
    double f0r = c_mid_re(f0), f0i = c_mid_im(f0);
    double fpr = c_mid_re(fp), fpi = c_mid_im(fp);
    double fmr = c_mid_re(fm), fmi = c_mid_im(fm);
    if (!std::isfinite(fpr) || !std::isfinite(fpi) || !std::isfinite(fmr) || !std::isfinite(fmi))
        return jacobi_eval_complex_core(z, m, p, q, out);
    // Complex derivative via central difference; analytic second derivative.
    double f1r = (fpr - fmr) / (2.0 * h), f1i = (fpi - fmi) / (2.0 * h);
    double f2r = (fpr - 2.0 * f0r + fmr) / (h * h);
    double f2i = (fpi - 2.0 * f0i + fmi) / (h * h);
    double lin_re = std::fabs(f1r) * hr + std::fabs(f1i) * hi;
    double lin_im = std::fabs(f1i) * hr + std::fabs(f1r) * hi;
    double rs2 = hr * hr + hi * hi;
    double quad = 0.5 * std::hypot(f2r, f2i) * rs2;
    double err = std::max(lin_re, lin_im) + 4.0 * quad;
    if (!std::isfinite(err)) return jacobi_eval_complex_core(z, m, p, q, out);
    acb_set(out.v, f0.v);
    if (err > 0.0) {
        Arb e; arb_set_d(e.raw(), err);
        acb_add_error_arb(out.v, e.raw());
    }
    return acb_is_finite(out.v) != 0;
}

} // namespace jacobi_complex
} // namespace gp
