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
#include <cstring>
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

// Multiply an acb ball by a real double constant.
inline void acb_mul_dbl(acb_t r, const acb_t x, double d, slong prec) {
    Arb t; arb_set_d(t.raw(), d); acb_mul_arb(r, x, t.raw(), prec);
}
inline void acb_div_dbl(acb_t r, const acb_t x, double d, slong prec) {
    Arb t; arb_set_d(t.raw(), d); acb_div_arb(r, x, t.raw(), prec);
}

// Tight ball evaluation of the digamma function via argument shift to
// Re(w) >= 12 and the asymptotic series. FLINT's acb_digamma loses tightness
// for inexact negative-real-part inputs (its reflection formula amplifies the
// ball far beyond the true derivative); recurrence + asymptotic stays linear
// in the input radius. Returns false on poles or non-finite results.
static bool acb_digamma_ball(acb_t out, const acb_t z, slong prec) {
    if (!acb_is_finite(z)) return false;
    Arb zr; acb_get_real(zr.raw(), z);
    double zlo, zhi; bounds_d(zr.raw(), zlo, zhi);
    if (!std::isfinite(zlo) || !std::isfinite(zhi)) return false;
    long N = 0;
    if (zlo < 12.0) N = (long)std::ceil(12.0 - zlo);
    if (N > 200) return false;
    Acb sum; acb_zero(sum.raw());
    for (long j = 0; j < N; ++j) {
        Acb den, inv;
        acb_add_si(den.raw(), z, j, prec);
        if (acb_contains_zero(den.raw())) return false;
        acb_inv(inv.raw(), den.raw(), prec);
        if (!acb_is_finite(inv.raw())) return false;
        acb_add(sum.raw(), sum.raw(), inv.raw(), prec);
    }
    Acb w; acb_add_si(w.raw(), z, N, prec);
    if (acb_contains_zero(w.raw())) return false;
    Acb res; acb_log(res.raw(), w.raw(), prec);
    if (!acb_is_finite(res.raw())) return false;
    Acb invw; acb_inv(invw.raw(), w.raw(), prec);
    Acb t; acb_mul_dbl(t.raw(), invw.raw(), 0.5, prec);
    acb_sub(res.raw(), res.raw(), t.raw(), prec);
    Acb invw2; acb_mul(invw2.raw(), invw.raw(), invw.raw(), prec);
    Acb pw; acb_set(pw.raw(), invw2.raw());
    static const double c[10] = {
        1.0 / 12.0, -1.0 / 120.0, 1.0 / 252.0, -1.0 / 240.0, 1.0 / 132.0,
        -691.0 / 32760.0, 1.0 / 12.0, -3617.0 / 8160.0, 43867.0 / 14364.0,
        -174611.0 / 6600.0
    };
    for (int k = 0; k < 10; ++k) {
        acb_mul_dbl(t.raw(), pw.raw(), c[k], prec);
        acb_sub(res.raw(), res.raw(), t.raw(), prec);
        acb_mul(pw.raw(), pw.raw(), invw2.raw(), prec);
    }
    acb_sub(res.raw(), res.raw(), sum.raw(), prec);
    if (!acb_is_finite(res.raw())) return false;
    acb_set(out, res.raw());
    return true;
}

// Tight ball evaluation of polygamma(n, z) for a nonnegative integer order n.
static bool acb_polygamma_ball(acb_t out, long n, const acb_t z, slong prec) {
    if (n == 0) return acb_digamma_ball(out, z, prec);
    if (n < 0 || n > 20) return false;
    if (!acb_is_finite(z)) return false;
    Arb zr; acb_get_real(zr.raw(), z);
    double zlo, zhi; bounds_d(zr.raw(), zlo, zhi);
    if (!std::isfinite(zlo) || !std::isfinite(zhi)) return false;
    long N = 0;
    if (zlo < 12.0) N = (long)std::ceil(12.0 - zlo);
    if (N > 200) return false;
    double fact_n = 1.0;
    for (long k = 2; k <= n; ++k) fact_n *= (double)k;
    double sign_rec = (n % 2 == 1) ? 1.0 : -1.0; // (-1)^(n+1)
    Acb sum; acb_zero(sum.raw());
    for (long j = 0; j < N; ++j) {
        Acb den, inv, pw;
        acb_add_si(den.raw(), z, j, prec);
        if (acb_contains_zero(den.raw())) return false;
        acb_inv(inv.raw(), den.raw(), prec);
        acb_pow_ui(pw.raw(), inv.raw(), (ulong)(n + 1), prec);
        if (!acb_is_finite(pw.raw())) return false;
        acb_add(sum.raw(), sum.raw(), pw.raw(), prec);
    }
    Acb w; acb_add_si(w.raw(), z, N, prec);
    if (acb_contains_zero(w.raw())) return false;
    Acb invw; acb_inv(invw.raw(), w.raw(), prec);
    if (!acb_is_finite(invw.raw())) return false;
    // Asymptotic expansion at w.
    Acb res, t;
    acb_pow_ui(res.raw(), invw.raw(), (ulong)n, prec);
    acb_mul_dbl(res.raw(), res.raw(), (n % 2 == 1 ? 1.0 : -1.0) * fact_n / (double)n, prec);
    // (-1)^(n-1)*(n-1)! / w^n = (-1)^(n-1) * n!/n
    acb_pow_ui(t.raw(), invw.raw(), (ulong)(n + 1), prec);
    acb_mul_dbl(t.raw(), t.raw(), sign_rec * fact_n * 0.5, prec);
    acb_add(res.raw(), res.raw(), t.raw(), prec);
    // Series terms: (-1)^(n+1) * c_k * (2k+n-1)! * w^{-(2k+n)}
    Acb invw2; acb_mul(invw2.raw(), invw.raw(), invw.raw(), prec);
    Acb pw; acb_pow_ui(pw.raw(), invw.raw(), (ulong)(n + 1), prec);
    acb_mul(pw.raw(), pw.raw(), invw.raw(), prec); // w^{-(n+2)}? for k=1 exponent n+2
    static const double b[12] = {
        1.0 / 6.0, -1.0 / 30.0, 1.0 / 42.0, -1.0 / 30.0, 5.0 / 66.0,
        -691.0 / 2730.0, 7.0 / 6.0, -3617.0 / 510.0, 43867.0 / 798.0,
        -174611.0 / 330.0, 854513.0 / 138.0, -236364091.0 / 2730.0
    };
    for (int k = 1; k <= 12; ++k) {
        // B_{2k} * (2k+n-1)!/(2k)! = B_{2k} * product_{j=1}^{n-1} (2k+j)
        double ratio = 1.0;
        for (int j = 1; j <= n - 1; ++j) ratio *= (double)(2 * k + j);
        double coeff = sign_rec * b[k - 1] * ratio;
        acb_mul_dbl(t.raw(), pw.raw(), coeff, prec);
        acb_add(res.raw(), res.raw(), t.raw(), prec);
        acb_mul(pw.raw(), pw.raw(), invw2.raw(), prec);
    }
    // Recurrence contribution: (-1)^(n+1) * n! * sum
    acb_mul_dbl(t.raw(), sum.raw(), sign_rec * fact_n, prec);
    acb_add(res.raw(), res.raw(), t.raw(), prec);
    if (!acb_is_finite(res.raw())) return false;
    acb_set(out, res.raw());
    return true;
}

static bool acb_box_info(const acb_t x, double &cr, double &ci, double &hr, double &hi);
static void acb_mid_c(const acb_t x, double &re, double &im);
static void acb_pt_d_d(acb_t out, double re, double im);

// Tight ball enclosure for polygamma(n, z) for exact nonnegative integer n.
// For small boxes this uses a centered quadratic Taylor enclosure with the
// exact derivatives psi^(n+1) and psi^(n+2), avoiding interval dependency
// growth of the direct recurrence/asymptotic ball evaluation.
static bool acb_polygamma_ball_tight(acb_t out, long n, const acb_t z, slong prec) {
    if (n < 0 || n > 20) return false;
    double zr, zi, hr, hi;
    if (!acb_box_info(z, zr, zi, hr, hi)) return false;
    double r = std::max(hr, hi);
    if (r <= 1e-12) return acb_polygamma_ball(out, n, z, prec);
    double rlo = zr - hr, rhi = zr + hr;
    double ilo = zi - hi, ihi = zi + hi;
    if (ilo <= 0.0 && ihi >= 0.0 && rlo <= 0.0) {
        double k = std::ceil(rlo);
        if (k <= rhi && k <= 0.0) return false;
    }
    if (r > 0.75 || n + 2 > 20) return acb_polygamma_ball(out, n, z, prec);
    double pr = (zr <= 0.0) ? std::floor(zr + 0.5) : 0.0;
    if (pr > 0.0) pr = 0.0;
    double dnear = std::hypot(zr - pr, zi);
    if (r > 0.35 * dnear) return false;
    Acb z0, f0, f1, f2;
    acb_pt_d_d(z0.raw(), zr, zi);
    if (!acb_polygamma_ball(f0.raw(), n, z0.raw(), prec)) return false;
    if (!acb_polygamma_ball(f1.raw(), n + 1, z0.raw(), prec)) return false;
    if (!acb_polygamma_ball(f2.raw(), n + 2, z0.raw(), prec)) return false;
    double f1r, f1i, f2r, f2i;
    acb_mid_c(f1.raw(), f1r, f1i);
    acb_mid_c(f2.raw(), f2r, f2i);
    double lin_re = std::fabs(f1r) * hr + std::fabs(f1i) * hi;
    double lin_im = std::fabs(f1i) * hr + std::fabs(f1r) * hi;
    double rs2 = hr * hr + hi * hi;
    double quad = 0.5 * std::hypot(f2r, f2i) * rs2;
    double err = std::max(lin_re, lin_im) + 4.0 * quad;
    if (!std::isfinite(err)) return false;
    acb_set(out, f0.raw());
    if (err > 0.0) {
        Arb e; arb_set_d(e.raw(), err);
        acb_add_error_arb(out, e.raw());
    }
    return acb_is_finite(out) != 0;
}

// Tight ball evaluation of Gamma(z) / logGamma(z). FLINT's acb_gamma and
// acb_hypgeom_lgamma lose tightness on inexact balls in the left half-plane
// (reflection/logarithm cancellation).  For small boxes we use a centered
// quadratic Taylor enclosure with exact derivatives; for point inputs we call
// FLINT directly.
static bool acb_gamma_lgamma_ball(acb_t out, const acb_t z, bool is_lgamma, slong prec) {
    if (!acb_is_finite(z)) return false;
    double zr, zi, hr, hi;
    if (!acb_box_info(z, zr, zi, hr, hi)) return false;
    double r = std::max(hr, hi);
    if (r <= 1e-12) {
        if (is_lgamma) acb_hypgeom_lgamma(out, z, prec);
        else acb_gamma(out, z, prec);
        return acb_is_finite(out) != 0;
    }
    // Poles of Gamma at 0, -1, -2, ...
    double rlo = zr - hr, rhi = zr + hr;
    double ilo = zi - hi, ihi = zi + hi;
    bool pole_possible = false;
    if (ilo <= 0.0 && ihi >= 0.0 && rlo <= 0.0) {
        double k = std::ceil(rlo);
        if (k <= rhi && k <= 0.0) pole_possible = true;
    }
    if (pole_possible) return false;
    if (is_lgamma) {
        // Branch cut along the non-positive real axis.
        if (ilo <= 0.0 && ihi >= 0.0 && rlo <= 0.0) return false;
    }
    if (std::max(hr, hi) > 0.75) {
        if (is_lgamma) acb_hypgeom_lgamma(out, z, prec);
        else acb_gamma(out, z, prec);
        return acb_is_finite(out) != 0;
    }
    // Guard against proximity to poles / branch cut where a quadratic Taylor
    // bound would not be reliable.
    double dnear;
    {
        double pr = zr <= 0.0 ? std::floor(zr + 0.5) : 0.0;
        if (pr > 0.0) pr = 0.0;
        double dr = zr - pr, di = zi;
        dnear = std::hypot(dr, di);
    }
    if (is_lgamma && rlo < 0.0) dnear = std::min(dnear, std::hypot(zr, zi));
    if (std::max(hr, hi) > 0.35 * dnear) return false;
    Acb z0, f0, psi, psi1;
    acb_pt_d_d(z0.raw(), zr, zi);
    if (is_lgamma) {
        acb_hypgeom_lgamma(f0.raw(), z0.raw(), prec);
    } else {
        acb_gamma(f0.raw(), z0.raw(), prec);
    }
    if (!acb_is_finite(f0.raw())) return false;
    if (!acb_digamma_ball(psi.raw(), z0.raw(), prec)) return false;
    if (!acb_polygamma_ball(psi1.raw(), 1, z0.raw(), prec)) return false;
    Acb f1, f2;
    if (is_lgamma) {
        acb_set(f1.raw(), psi.raw());
        acb_set(f2.raw(), psi1.raw());
    } else {
        Acb psq;
        acb_mul(psq.raw(), psi.raw(), psi.raw(), prec);
        acb_mul(f1.raw(), f0.raw(), psi.raw(), prec);
        acb_add(f2.raw(), psq.raw(), psi1.raw(), prec);
        acb_mul(f2.raw(), f2.raw(), f0.raw(), prec);
    }
    if (!acb_is_finite(f1.raw()) || !acb_is_finite(f2.raw())) return false;
    double f1r, f1i, f2r, f2i;
    acb_mid_c(f1.raw(), f1r, f1i);
    acb_mid_c(f2.raw(), f2r, f2i);
    double lin_re = std::fabs(f1r) * hr + std::fabs(f1i) * hi;
    double lin_im = std::fabs(f1i) * hr + std::fabs(f1r) * hi;
    double rs2 = hr * hr + hi * hi;
    double quad = 0.5 * std::hypot(f2r, f2i) * rs2;
    double err = std::max(lin_re, lin_im) + 4.0 * quad;
    if (!std::isfinite(err)) return false;
    acb_set(out, f0.raw());
    if (err > 0.0) {
        Arb e; arb_set_d(e.raw(), err);
        acb_add_error_arb(out, e.raw());
    }
    return acb_is_finite(out) != 0;
}

// Tight ball evaluation of the Hurwitz zeta function via Euler-Maclaurin
// summation after shifting a to the right half-plane. FLINT's
// acb_hurwitz_zeta blows up interval widths badly for Re(s) < 0.
// Extract center and half-widths of an acb rectangular ball.
static bool acb_box_info(const acb_t x, double &cr, double &ci, double &hr, double &hi) {
    Arb re, im; acb_get_real(re.raw(), x); acb_get_imag(im.raw(), x);
    double rlo, rhi, ilo, ihi;
    bounds_d(re.raw(), rlo, rhi); bounds_d(im.raw(), ilo, ihi);
    if (!std::isfinite(rlo) || !std::isfinite(rhi) || !std::isfinite(ilo) || !std::isfinite(ihi))
        return false;
    cr = 0.5 * (rlo + rhi); hr = 0.5 * (rhi - rlo);
    ci = 0.5 * (ilo + ihi); hi = 0.5 * (ihi - ilo);
    return true;
}
static void acb_mid_c(const acb_t x, double &re, double &im) {
    re = arf_get_d(arb_midref(acb_realref(x)), ARF_RND_NEAR);
    im = arf_get_d(arb_midref(acb_imagref(x)), ARF_RND_NEAR);
}
static void acb_pt_d_d(acb_t out, double re, double im) { acb_set_d_d(out, re, im); }

// Enclosure of incomplete elliptic integrals F(phi|m), E(phi|m), Pi(n;phi|m)
// over complex boxes. FLINT's acb_elliptic_* on an inexact complex ball loses
// finiteness once the radius exceeds a tiny threshold, so for small boxes use
// a centered Taylor enclosure with the exact point values and phi-derivatives.
static bool acb_elliptic_inc_ball(acb_t out, int kind, const acb_t n, const acb_t phi,
                                  const acb_t m, slong prec) {
    auto core = [&](acb_t r, acb_srcptr ph) -> bool {
        if (kind == 0) acb_elliptic_f(r, ph, m, 0, prec);
        else if (kind == 1) acb_elliptic_e_inc(r, ph, m, 0, prec);
        else acb_elliptic_pi_inc(r, n, ph, m, 0, prec);
        return acb_is_finite(r) != 0;
    };
    auto box_rad = [](const acb_t z, double &cr, double &ci, double &hr, double &hi) -> bool {
        Arb zr, zi;
        acb_get_real(zr.raw(), z); acb_get_imag(zi.raw(), z);
        double rlo, rhi, ilo, ihi;
        bounds_d(zr.raw(), rlo, rhi); bounds_d(zi.raw(), ilo, ihi);
        cr = 0.5 * (rlo + rhi); ci = 0.5 * (ilo + ihi);
        hr = 0.5 * (rhi - rlo); hi = 0.5 * (ihi - ilo);
        return std::isfinite(cr) && std::isfinite(ci) && std::isfinite(hr) && std::isfinite(hi);
    };
    if (!acb_is_finite(phi) || !acb_is_finite(m) || (kind == 2 && !acb_is_finite(n))) return false;
    double cr, ci, hr, hi, mr, mi, mhr, mhi, nhr = 0, nhi = 0;
    if (!box_rad(phi, cr, ci, hr, hi)) return false;
    if (!box_rad(m, mr, mi, mhr, mhi)) return false;
    if (kind == 2) {
        double ncr = 0.0, nci = 0.0;
        if (!box_rad(n, ncr, nci, nhr, nhi)) return false;
    }
    double r = std::max(hr, hi);
    if (r <= 1e-12) return core(out, phi);
    auto wrap = [&]() -> bool { return core(out, phi) && acb_is_finite(out); };
    if (std::max(mhr, mhi) > 1e-6 || (kind == 2 && std::max(nhr, nhi) > 1e-6)) return wrap();
    if (r > 0.5) return false;
    Acb p0, f0, s, c, s2, one, d, sqrd, sc;
    acb_pt_d_d(p0.raw(), cr, ci);
    acb_one(one.raw());
    acb_sin(s.raw(), p0.raw(), prec); acb_cos(c.raw(), p0.raw(), prec);
    if (!acb_is_finite(s.raw()) || !acb_is_finite(c.raw())) return false;
    acb_mul(s2.raw(), s.raw(), s.raw(), prec);
    {
        Acb ms2, bb, sb; acb_mul(ms2.raw(), m, s2.raw(), prec);
        acb_sub(bb.raw(), one.raw(), ms2.raw(), prec);
        acb_sin(sb.raw(), phi, prec);
        acb_mul(s2.raw(), sb.raw(), sb.raw(), prec); // reuse: sin^2 of whole box
        acb_mul(ms2.raw(), m, s2.raw(), prec);
        acb_sub(bb.raw(), one.raw(), ms2.raw(), prec);
        if (acb_contains_zero(bb.raw())) return false;
        if (kind == 2) {
            Acb ns2, ee; acb_mul(ns2.raw(), n, s2.raw(), prec);
            acb_sub(ee.raw(), one.raw(), ns2.raw(), prec);
            if (acb_contains_zero(ee.raw())) return false;
        }
    }
    acb_mul(s2.raw(), s.raw(), s.raw(), prec);
    {
        Acb ms2; acb_mul(ms2.raw(), m, s2.raw(), prec);
        acb_sub(d.raw(), one.raw(), ms2.raw(), prec);
    }
    if (acb_contains_zero(d.raw())) return false;
    acb_sqrt(sqrd.raw(), d.raw(), prec);
    if (!acb_is_finite(sqrd.raw())) return false;
    acb_mul(sc.raw(), s.raw(), c.raw(), prec);
    if (!core(f0.raw(), p0.raw())) return false;
    Acb f1, f2;
    if (kind == 0) {
        Acb invD, invSqrt;
        acb_inv(f1.raw(), sqrd.raw(), prec);
        acb_inv(invD.raw(), d.raw(), prec);
        acb_mul(f2.raw(), m, sc.raw(), prec);
        acb_mul(f2.raw(), f2.raw(), f1.raw(), prec);
        acb_mul(f2.raw(), f2.raw(), invD.raw(), prec);
    } else if (kind == 1) {
        acb_set(f1.raw(), sqrd.raw());
        Acb invSqrt;
        acb_inv(invSqrt.raw(), sqrd.raw(), prec);
        acb_mul(f2.raw(), m, sc.raw(), prec);
        acb_mul(f2.raw(), f2.raw(), invSqrt.raw(), prec);
        acb_neg(f2.raw(), f2.raw());
    } else {
        Acb ns2, e, q, invSqrt, term1, term2, qp, f1sq;
        acb_mul(ns2.raw(), n, s2.raw(), prec);
        acb_sub(e.raw(), one.raw(), ns2.raw(), prec);
        acb_mul(q.raw(), e.raw(), sqrd.raw(), prec);
        if (acb_contains_zero(q.raw())) return false;
        acb_inv(f1.raw(), q.raw(), prec);
        acb_inv(invSqrt.raw(), sqrd.raw(), prec);
        acb_mul(term1.raw(), n, sqrd.raw(), prec);
        acb_mul(term2.raw(), e.raw(), m, prec);
        acb_mul_dbl(term2.raw(), term2.raw(), 0.5, prec);
        acb_mul(term2.raw(), term2.raw(), invSqrt.raw(), prec);
        acb_add(qp.raw(), term1.raw(), term2.raw(), prec);
        acb_mul(qp.raw(), qp.raw(), sc.raw(), prec);
        acb_mul_dbl(qp.raw(), qp.raw(), -2.0, prec);
        acb_mul(f1sq.raw(), f1.raw(), f1.raw(), prec);
        acb_mul(f2.raw(), qp.raw(), f1sq.raw(), prec);
        acb_neg(f2.raw(), f2.raw());
    }
    if (!acb_is_finite(f1.raw()) || !acb_is_finite(f2.raw())) return false;
    Arb r1, i1, af2;
    acb_get_real(r1.raw(), f1.raw()); acb_get_imag(i1.raw(), f1.raw());
    acb_abs(af2.raw(), f2.raw(), prec);
    double a, b, u, v, m2, f2u;
    bounds_d(r1.raw(), a, b); double r1r = std::max(std::fabs(a), std::fabs(b));
    bounds_d(i1.raw(), u, v); double r1i = std::max(std::fabs(u), std::fabs(v));
    bounds_d(af2.raw(), m2, f2u);
    double lin_re = r1r * hr + r1i * hi;
    double lin_im = r1i * hr + r1r * hi;
    double quad = 0.5 * f2u * (hr * hr + hi * hi);
    double err = std::max(lin_re, lin_im) + 4.0 * quad;
    if (!std::isfinite(err)) return false;
    acb_set(out, f0.raw());
    if (err > 0.0) {
        Arb e; arb_set_d(e.raw(), err);
        acb_add_error_arb(out, e.raw());
    }
    return acb_is_finite(out) != 0;
}

static bool acb_hurwitz_zeta_em(acb_t out, const acb_t s, const acb_t a, slong prec) {
    if (!acb_is_finite(s) || !acb_is_finite(a)) return false;
    Acb sm1; acb_sub_si(sm1.raw(), s, 1, prec);
    if (acb_contains_zero(sm1.raw())) return false;
    Arb sabs; acb_abs(sabs.raw(), s, prec);
    double slo, shi; bounds_d(sabs.raw(), slo, shi);
    Arb ar; acb_get_real(ar.raw(), a);
    double alo, ahi; bounds_d(ar.raw(), alo, ahi);
    if (!std::isfinite(shi) || !std::isfinite(alo)) return false;
    double desired = std::max(6.0, 0.5 * shi + 6.0);
    long N = (long)std::ceil(desired - alo);
    if (N < 0) N = 0;
    if (N > 200) return false;
    Acb sum, base, lb, z, term;
    acb_zero(sum.raw());
    for (long k = 0; k < N; ++k) {
        acb_add_si(base.raw(), a, k, prec);
        if (acb_contains_zero(base.raw())) return false;
        acb_log(lb.raw(), base.raw(), prec);
        if (!acb_is_finite(lb.raw())) return false;
        acb_mul(z.raw(), s, lb.raw(), prec);
        acb_neg(z.raw(), z.raw());
        acb_exp(term.raw(), z.raw(), prec);
        if (!acb_is_finite(term.raw())) return false;
        acb_add(sum.raw(), sum.raw(), term.raw(), prec);
    }
    Acb w, lw, wms, w1ms, t1, t2, invw, invw2, wp, rise, t, nextterm, f1, f2, r2;
    acb_add_si(w.raw(), a, N, prec);
    if (acb_contains_zero(w.raw())) return false;
    acb_log(lw.raw(), w.raw(), prec);
    if (!acb_is_finite(lw.raw())) return false;
    acb_mul(z.raw(), s, lw.raw(), prec);
    acb_neg(z.raw(), z.raw());
    acb_exp(wms.raw(), z.raw(), prec); // w^{-s}
    if (!acb_is_finite(wms.raw())) return false;
    acb_mul(w1ms.raw(), w.raw(), wms.raw(), prec); // w^{1-s}
    acb_div(t1.raw(), w1ms.raw(), sm1.raw(), prec);
    acb_add(sum.raw(), sum.raw(), t1.raw(), prec);
    acb_mul_dbl(t2.raw(), wms.raw(), 0.5, prec);
    acb_add(sum.raw(), sum.raw(), t2.raw(), prec);
    acb_inv(invw.raw(), w.raw(), prec);
    if (!acb_is_finite(invw.raw())) return false;
    acb_mul(invw2.raw(), invw.raw(), invw.raw(), prec);
    acb_mul(wp.raw(), wms.raw(), invw.raw(), prec); // w^{-s-1}
    acb_set(rise.raw(), s); // (s)_1
    static const double c[12] = {
        0.08333333333333333, -0.001388888888888889, 3.3068783068783064e-05,
        -8.267195767195768e-07, 2.08767569878681e-08, -5.284190138687493e-10,
        1.338253653068468e-11, -3.3896802963225827e-13, 8.586062056277845e-15,
        -2.174868698558062e-16, 5.5090028283602295e-18, -1.3954464685812525e-19
    };
    const int M = 10;
    for (int k = 1; k <= M + 1; ++k) {
        acb_mul(t.raw(), rise.raw(), wp.raw(), prec);
        acb_mul_dbl(t.raw(), t.raw(), c[k - 1], prec);
        if (k <= M) {
            acb_add(sum.raw(), sum.raw(), t.raw(), prec);
            // advance (s)_{2k-1} -> (s)_{2k+1}
            acb_add_si(f1.raw(), s, 2 * k - 1, prec);
            acb_add_si(f2.raw(), s, 2 * k, prec);
            acb_mul(r2.raw(), rise.raw(), f1.raw(), prec);
            acb_mul(rise.raw(), r2.raw(), f2.raw(), prec);
            acb_mul(wp.raw(), wp.raw(), invw2.raw(), prec);
        } else {
            acb_set(nextterm.raw(), t.raw());
        }
    }
    Arb nabs; acb_abs(nabs.raw(), nextterm.raw(), prec);
    double nlo, nhi; bounds_d(nabs.raw(), nlo, nhi);
    if (!std::isfinite(nhi)) return false;
    if (nhi > 0.0) {
        Arb err; arb_set_d(err.raw(), 4.0 * nhi);
        acb_add_error_arb(sum.raw(), err.raw());
    }
    if (!acb_is_finite(sum.raw())) return false;
    acb_set(out, sum.raw());
    return true;
}

// Point evaluation of Li_s(z). For |z| >= 1/2 and non-integer s this uses
// the Hurwitz-zeta representation
//   Li_s(z) = Gamma(1-s) * ((i/2pi)^(1-s) zeta(1-s, a1)
//                         + (-i/2pi)^(1-s) zeta(1-s, a2)),
//   a1,2 = 1/2 +/- log(-z)/(2pi i),
// with our fast Euler-Maclaurin Hurwitz zeta and cached s-dependent
// constants. Small |z| and integer/near-singular cases fall back to FLINT.
static bool acb_polylog_point_fast(acb_t out, const acb_t s, const acb_t z, slong prec) {
    double sr, si, zr, zi;
    acb_mid_c(s, sr, si); acb_mid_c(z, zr, zi);
    double az = std::hypot(zr, zi);
    bool fallback = false;
    if (!std::isfinite(sr) || !std::isfinite(si) || !std::isfinite(zr) ||
        !std::isfinite(zi) || az < 0.5) {
        fallback = true;
    } else if (std::hypot(zr - 1.0, zi) < 1e-8) {
        fallback = true;
    } else if (si == 0.0 && std::fabs(sr - std::round(sr)) < 1e-12) {
        if (sr == 1.0) {
            // Li_1(z) = -log(1-z)
            Acb one, omz;
            acb_one(one.raw());
            acb_sub(omz.raw(), one.raw(), z, prec);
            if (acb_contains_zero(omz.raw())) { fallback = true; }
            else {
                acb_log(out, omz.raw(), prec);
                acb_neg(out, out);
                return acb_is_finite(out) != 0;
            }
        } else if (sr == 0.0) {
            // Li_0(z) = z / (1-z)
            Acb one, omz;
            acb_one(one.raw());
            acb_sub(omz.raw(), one.raw(), z, prec);
            if (acb_contains_zero(omz.raw())) { fallback = true; }
            else {
                acb_div(out, z, omz.raw(), prec);
                return acb_is_finite(out) != 0;
            }
        } else if (sr == 2.0) {
            acb_hypgeom_dilog(out, z, prec);
            return acb_is_finite(out) != 0;
        } else {
            fallback = true;
        }
    }
    if (fallback) {
        acb_polylog(out, s, z, prec);
        return acb_is_finite(out) != 0;
    }
    struct PCoeff { double sr, si; Acb gam, e1, e2; };
    thread_local std::vector<PCoeff> cache;
    Acb gam, e1, e2;
    bool found = false;
    for (auto &c : cache) {
        if (c.sr == sr && c.si == si) {
            acb_set(gam.raw(), c.gam.raw());
            acb_set(e1.raw(), c.e1.raw());
            acb_set(e2.raw(), c.e2.raw());
            found = true;
            break;
        }
    }
    if (!found) {
        Acb v, base, pi;
        acb_set_d_d(v.raw(), 1.0 - sr, -si);
        acb_gamma(gam.raw(), v.raw(), prec);
        acb_const_pi(pi.raw(), prec);
        acb_onei(base.raw());
        acb_div(base.raw(), base.raw(), pi.raw(), prec);
        acb_mul_2exp_si(base.raw(), base.raw(), -1); // i/(2pi)
        acb_pow(e1.raw(), base.raw(), v.raw(), prec);
        acb_conj(base.raw(), base.raw());
        acb_pow(e2.raw(), base.raw(), v.raw(), prec);
        if (!acb_is_finite(gam.raw()) || !acb_is_finite(e1.raw()) ||
            !acb_is_finite(e2.raw())) {
            acb_polylog(out, s, z, prec);
            return acb_is_finite(out) != 0;
        }
        if (cache.size() >= 64) cache.clear();
        PCoeff c{sr, si, gam, e1, e2};
        cache.push_back(std::move(c));
    }
    Acb v, negz, logmz, u, pi_i, a1, a2, z1, z2;
    acb_set_d_d(v.raw(), 1.0 - sr, -si);
    acb_neg(negz.raw(), z);
    acb_log(logmz.raw(), negz.raw(), prec);
    if (!acb_is_finite(logmz.raw())) {
        acb_polylog(out, s, z, prec);
        return acb_is_finite(out) != 0;
    }
    acb_const_pi(pi_i.raw(), prec);
    acb_mul_onei(pi_i.raw(), pi_i.raw());
    acb_div(u.raw(), logmz.raw(), pi_i.raw(), prec);
    acb_one(a1.raw()); acb_add(a1.raw(), a1.raw(), u.raw(), prec);
    acb_mul_2exp_si(a1.raw(), a1.raw(), -1);
    acb_one(a2.raw()); acb_sub(a2.raw(), a2.raw(), u.raw(), prec);
    acb_mul_2exp_si(a2.raw(), a2.raw(), -1);
    if (!acb_hurwitz_zeta_em(z1.raw(), v.raw(), a1.raw(), prec) ||
        !acb_hurwitz_zeta_em(z2.raw(), v.raw(), a2.raw(), prec)) {
        acb_polylog(out, s, z, prec);
        return acb_is_finite(out) != 0;
    }
    Acb t1, t2, sum;
    acb_mul(t1.raw(), e1.raw(), z1.raw(), prec);
    acb_mul(t2.raw(), e2.raw(), z2.raw(), prec);
    acb_add(sum.raw(), t1.raw(), t2.raw(), prec);
    acb_mul(out, gam.raw(), sum.raw(), prec);
    if (!acb_is_finite(out)) {
        acb_polylog(out, s, z, prec);
        return acb_is_finite(out) != 0;
    }
    if (si == 0.0 && zi == 0.0 && zr < 1.0) {
        arb_t zero; arb_init(zero); arb_zero(zero);
        arb_set(acb_imagref(out), zero);
        arb_clear(zero);
    }
    return true;
}

// Centered linearization for small boxes avoids the dependency blow-up of
// Euler-Maclaurin terms when Re(s) < 0. Large boxes fall back to a natural
// interval enclosure so that higher-order terms are always covered.
static bool acb_hurwitz_zeta_ball(acb_t out, const acb_t s, const acb_t a, slong prec) {
    double sr, si, shr, shi, ar, ai, ahr, ahi;
    if (!acb_box_info(s, sr, si, shr, shi)) return false;
    if (!acb_box_info(a, ar, ai, ahr, ahi)) return false;
    double s_rad = std::max(shr, shi), a_rad = std::max(ahr, ahi);
    if (s_rad <= 1e-12 && a_rad <= 1e-12)
        return acb_hurwitz_zeta_em(out, s, a, prec);
    if (s_rad > 0.05 || a_rad > 0.05)
        return acb_hurwitz_zeta_em(out, s, a, prec);
    Acb s0, a0; acb_pt_d_d(s0.raw(), sr, si); acb_pt_d_d(a0.raw(), ar, ai);
    Acb f0;
    if (!acb_hurwitz_zeta_em(f0.raw(), s0.raw(), a0.raw(), prec)) return false;
    double f0r, f0i; acb_mid_c(f0.raw(), f0r, f0i);
    // Derivatives with respect to s by central differences.
    double fsr = 0.0, fsi = 0.0, frr = 0.0, fri = 0.0;
    bool s_varies = s_rad > 1e-12;
    if (s_varies) {
        double h = 1e-3;
        Acb sp, sm;
        acb_pt_d_d(sp.raw(), sr + h, si);
        acb_pt_d_d(sm.raw(), sr - h, si);
        Acb fp, fm;
        if (!acb_hurwitz_zeta_em(fp.raw(), sp.raw(), a0.raw(), prec)) return false;
        if (!acb_hurwitz_zeta_em(fm.raw(), sm.raw(), a0.raw(), prec)) return false;
        double fpr, fpi, fmr, fmi;
        acb_mid_c(fp.raw(), fpr, fpi); acb_mid_c(fm.raw(), fmr, fmi);
        fsr = (fpr - fmr) / (2.0 * h);
        fsi = (fpi - fmi) / (2.0 * h);
        frr = (fpr - 2.0 * f0r + fmr) / (h * h);
        fri = (fpi - 2.0 * f0i + fmi) / (h * h);
    }
    // Derivatives with respect to a: fa = -s ζ(s+1,a), faa = s(s+1) ζ(s+2,a).
    double far = 0.0, fai = 0.0, farr = 0.0, fari = 0.0;
    double fsar = 0.0, fsai = 0.0;
    bool a_varies = a_rad > 1e-12;
    if (a_varies) {
        Acb s1, s2, g1, g2;
        acb_add_si(s1.raw(), s0.raw(), 1, prec);
        acb_add_si(s2.raw(), s0.raw(), 2, prec);
        if (!acb_hurwitz_zeta_em(g1.raw(), s1.raw(), a0.raw(), prec)) return false;
        if (!acb_hurwitz_zeta_em(g2.raw(), s2.raw(), a0.raw(), prec)) return false;
        double g1r, g1i, g2r, g2i;
        acb_mid_c(g1.raw(), g1r, g1i); acb_mid_c(g2.raw(), g2r, g2i);
        // fa = -s * g1
        far = -(sr * g1r - si * g1i);
        fai = -(sr * g1i + si * g1r);
        // faa = s(s+1) g2
        double f_r = sr * (sr + 1.0) - si * si;
        double f_i = si * (2.0 * sr + 1.0);
        farr = f_r * g2r - f_i * g2i;
        fari = f_r * g2i + f_i * g2r;
        if (s_varies) {
            // fsa = -g1 + s(s+1) g2
            fsar = -g1r + farr;
            fsai = -g1i + fari;
        }
    }
    double rs2 = shr * shr + shi * shi;
    double ra2 = ahr * ahr + ahi * ahi;
    double rs = std::sqrt(rs2), ra = std::sqrt(ra2);
    double lin_re = std::fabs(fsr) * shr + std::fabs(fsi) * shi +
                    std::fabs(far) * ahr + std::fabs(fai) * ahi;
    double lin_im = std::fabs(fsi) * shr + std::fabs(fsr) * shi +
                    std::fabs(fai) * ahr + std::fabs(far) * ahi;
    double fss_abs = std::hypot(frr, fri);
    double faa_abs = std::hypot(farr, fari);
    double fsa_abs = std::hypot(fsar, fsai);
    double quad = 0.5 * (fss_abs * rs2 + 2.0 * fsa_abs * rs * ra + faa_abs * ra2);
    double err = std::max(lin_re, lin_im) + 8.0 * quad;
    if (!std::isfinite(err)) return false;
    acb_set(out, f0.raw());
    if (err > 0.0) {
        Arb e; arb_set_d(e.raw(), err);
        acb_add_error_arb(out, e.raw());
    }
    return acb_is_finite(out) != 0;
}

// Polylogarithm Li_s(z) over complex balls. FLINT's acb_polylog is tight at
// points but its interval propagation is extremely wide (even for small
// boxes), so small boxes are evaluated with a centered linearization around
// the midpoint; larger boxes fall back to the natural interval extension.
static bool acb_polylog_ball(acb_t out, const acb_t s, const acb_t z, slong prec) {
    if (!acb_is_finite(s) || !acb_is_finite(z)) return false;
    double sr, si, shr, shi, zr, zi, zhr, zhi;
    if (!acb_box_info(s, sr, si, shr, shi)) return false;
    if (!acb_box_info(z, zr, zi, zhr, zhi)) return false;
    double s_rad = std::max(shr, shi), z_rad = std::max(zhr, zhi);
    if (s_rad <= 1e-12 && z_rad <= 1e-12) {
        struct PLKey {
            double sr, si, zr, zi;
            bool operator==(const PLKey &o) const {
                return sr == o.sr && si == o.si && zr == o.zr && zi == o.zi;
            }
        };
        struct PLHash {
            size_t operator()(const PLKey &k) const {
                auto mix = [](size_t h, double d) {
                    uint64_t b; std::memcpy(&b, &d, sizeof(b));
                    return h ^ (std::hash<uint64_t>()(b) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2));
                };
                size_t h = 0;
                h = mix(h, k.sr); h = mix(h, k.si); h = mix(h, k.zr); h = mix(h, k.zi);
                return h;
            }
        };
        struct PLVal { double rlo, rhi, ilo, ihi; };
        thread_local std::unordered_map<PLKey, PLVal, PLHash> cache;
        double csr, csi, czr, czi;
        acb_mid_c(s, csr, csi); acb_mid_c(z, czr, czi);
        PLKey key{csr, csi, czr, czi};
        auto it = cache.find(key);
        if (it != cache.end()) {
            const PLVal &v = it->second;
            acb_set_d_d(out, 0.5 * (v.rlo + v.rhi), 0.5 * (v.ilo + v.ihi));
            double er = 0.5 * (v.rhi - v.rlo), ei = 0.5 * (v.ihi - v.ilo);
            double em = std::max(er, ei);
            if (em > 0.0) { Arb e; arb_set_d(e.raw(), em); acb_add_error_arb(out, e.raw()); }
            return true;
        }
        if (!acb_polylog_point_fast(out, s, z, prec)) return false;
        Arb rre, rim; acb_get_real(rre.raw(), out); acb_get_imag(rim.raw(), out);
        double rlo, rhi, ilo, ihi;
        bounds_d(rre.raw(), rlo, rhi); bounds_d(rim.raw(), ilo, ihi);
        if (std::isfinite(rlo) && std::isfinite(rhi) && std::isfinite(ilo) && std::isfinite(ihi)) {
            if (cache.size() > 16384) cache.clear();
            cache.emplace(key, PLVal{rlo, rhi, ilo, ihi});
        }
        return true;
    }
    if (s_rad > 0.75 || z_rad > 0.75) {
        acb_polylog(out, s, z, prec);
        return acb_is_finite(out) != 0;
    }
    Acb s0, z0; acb_pt_d_d(s0.raw(), sr, si); acb_pt_d_d(z0.raw(), zr, zi);
    Acb f0;
    if (!acb_polylog_point_fast(f0.raw(), s0.raw(), z0.raw(), prec)) return false;
    bool s_varies = s_rad > 1e-12, z_varies = z_rad > 1e-12;
    if (z_varies && std::hypot(zr, zi) < 1e-6) {
        acb_polylog(out, s, z, prec);
        return acb_is_finite(out) != 0;
    }
    // First and second derivatives at the midpoint.
    double fsr = 0.0, fsi = 0.0, fzr = 0.0, fzi = 0.0;
    double fssr = 0.0, fssi = 0.0;
    double fszr = 0.0, fszi = 0.0;
    double h = 1e-3;
    Acb g;
    if (z_varies) {
        // g = Li_{s-1}(z), f_z = g / z
        Acb sm1;
        acb_sub_si(sm1.raw(), s0.raw(), 1, prec);
        if (!acb_polylog_point_fast(g.raw(), sm1.raw(), z0.raw(), prec)) return false;
        Acb fz;
        acb_div(fz.raw(), g.raw(), z0.raw(), prec);
        if (!acb_is_finite(fz.raw())) return false;
        acb_mid_c(fz.raw(), fzr, fzi);
    }
    if (s_varies) {
        Acb sp, sm, fp, fm;
        acb_pt_d_d(sp.raw(), sr + h, si);
        acb_pt_d_d(sm.raw(), sr - h, si);
        if (!acb_polylog_point_fast(fp.raw(), sp.raw(), z0.raw(), prec) ||
            !acb_polylog_point_fast(fm.raw(), sm.raw(), z0.raw(), prec)) return false;
        double fpr, fpi, fmr, fmi;
        acb_mid_c(fp.raw(), fpr, fpi); acb_mid_c(fm.raw(), fmr, fmi);
        double f0r, f0i; acb_mid_c(f0.raw(), f0r, f0i);
        fsr = (fpr - fmr) / (2.0 * h);
        fsi = (fpi - fmi) / (2.0 * h);
        fssr = (fpr - 2.0 * f0r + fmr) / (h * h);
        fssi = (fpi - 2.0 * f0i + fmi) / (h * h);
        // Mixed derivative is covered by the curvature safety bound below.
    }
    double rs2 = shr * shr + shi * shi;
    double rz2 = zhr * zhr + zhi * zhi;
    double lin_re = std::fabs(fsr) * shr + std::fabs(fsi) * shi +
                    std::fabs(fzr) * zhr + std::fabs(fzi) * zhi;
    double lin_im = std::fabs(fsi) * shr + std::fabs(fsr) * shi +
                    std::fabs(fzi) * zhr + std::fabs(fzr) * zhi;
    double rs = std::sqrt(rs2), rz = std::sqrt(rz2);
    double fss_abs = std::hypot(fssr, fssi);
    double fsz_abs = std::hypot(fszr, fszi);
    double az = std::hypot(zr, zi);
    double dsing = std::min(az, std::hypot(zr - 1.0, zi));
    double logz_abs = std::hypot(std::log(std::max(az, 1e-300)),
                                 std::atan2(zi, zr));
    double kcurv = (2.0 + logz_abs) / std::max(0.02, dsing);
    double fz_abs = std::hypot(fzr, fzi);
    double fs_abs = std::hypot(fsr, fsi);
    double fzz_abs = kcurv * fz_abs;
    if (fsz_abs == 0.0) fsz_abs = kcurv * fs_abs;
    double quad = 0.5 * (fss_abs * rs2 + 2.0 * fsz_abs * rs * rz + fzz_abs * rz2);
    double err = std::max(lin_re, lin_im) + 4.0 * quad;
    if (!std::isfinite(err)) return false;
    acb_set(out, f0.raw());
    if (err > 0.0) {
        Arb e; arb_set_d(e.raw(), err);
        acb_add_error_arb(out, e.raw());
    }
    return acb_is_finite(out) != 0;
}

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
    case Op::HurwitzZeta: {
        IVal s = arg(0), a = arg(1);
        if (s.def == DEF_NONE || a.def == DEF_NONE) return none_val();
        double slo, shi, alo, ahi;
        bounds_d(s.a.raw(), slo, shi);
        bounds_d(a.a.raw(), alo, ahi);
        long si = 0;
        bool s_int_const = is_exact_si(s.a.raw(), si);
        // Real Hurwitz zeta: undefined when s = 1, or a < 0 unless s is an
        // integer constant (upstream guide, Hurwitz zeta domain).
        if (shi == 1.0 && slo == 1.0) return none_val();
        if (ahi < 0.0 && !s_int_const) return none_val();
        Def d = min_def(s.def, a.def);
        if (alo < 0.0 && !s_int_const) {
            // Only the part a >= 0 is in the real domain.
            IVal ac;
            if (!clip_to_domain(a, 0.0, INFINITY, ac)) return none_val();
            a = ac; d = min_def(d, ac.def);
            bounds_d(a.a.raw(), alo, ahi);
        }
        if (slo <= 1.0 && shi >= 1.0) d = DEF_PARTIAL;
        if (slo >= 0.0 && has_nonpositive_integer_pole(a.a)) {
            // a = 0, -1, -2, ... is singular on Re s >= 0.
            if (alo == ahi) return none_val();
            return partial_entire();
        }
        Arb r;
        if (alo == 0.5 && ahi == 0.5 && std::isfinite(slo) && std::isfinite(shi)) {
            // ζ(s, 1/2) = (2^s - 1) ζ(s), much tighter than direct evaluation.
            Arb z; arb_zeta(z.raw(), s.a.raw(), PREC);
            double zlo, zhi; bounds_d(z.raw(), zlo, zhi);
            if (!arb_valid(z.raw()) || !std::isfinite(zlo) || !std::isfinite(zhi)) return partial_entire();
            Arb p2, fac, ln2, prod;
            arb_const_log2(ln2.raw(), PREC);
            arb_mul(p2.raw(), s.a.raw(), ln2.raw(), PREC);
            arb_exp(p2.raw(), p2.raw(), PREC);
            arb_sub_ui(fac.raw(), p2.raw(), 1, PREC);
            arb_mul(prod.raw(), fac.raw(), z.raw(), PREC);
            if (!arb_valid(prod.raw())) return partial_entire();
            double plo, phi; bounds_d(prod.raw(), plo, phi);
            if (!std::isfinite(plo) || !std::isfinite(phi)) return partial_entire();
            return make_val(std::move(prod), d);
        }
        {
            Acb cs, ca, co;
            Arb zero;
            acb_set_arb_arb(cs.raw(), s.a.raw(), zero.raw());
            acb_set_arb_arb(ca.raw(), a.a.raw(), zero.raw());
            if (!acb_hurwitz_zeta_ball(co.raw(), cs.raw(), ca.raw(), PREC)) return partial_entire();
            Arb re; acb_get_real(re.raw(), co.raw());
            double rlo, rhi; bounds_d(re.raw(), rlo, rhi);
            if (!arb_valid(re.raw()) || !std::isfinite(rlo) || !std::isfinite(rhi)) return partial_entire();
            arb_set(r.raw(), re.raw());
        }
        return make_val(std::move(r), d);
    }
    case Op::Undefined: return none_val();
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
        // For variable n with fixed phi > pi/2 and m < 1, Pi(n, phi, m) is
        // piecewise monotone in n (PV real part for n > 1):
        //   increasing on (-inf,1) and (1,1/sin^2 phi), decreasing afterwards,
        // with singularities at n = 1 and n = 1/sin^2(phi).
        if (kind == 2 && cert == 2 && plo > PI_2_RD &&
            std::fabs(phi_hi - plo) <= 1e-12 &&
            std::isfinite(nlo) && std::isfinite(nhi) &&
            std::isfinite(mlo) && std::isfinite(mhi) && mhi < 1.0) {
            double pv = 0.5 * (plo + phi_hi);
            double sn = std::sin(pv);
            double s2 = sn * sn;
            double nstar = (s2 > 0.0 && s2 < 1.0) ? 1.0 / s2 : INFINITY;
            if (nlo <= 1.0 && nhi >= 1.0) return partial_entire();
            auto eval_n = [&](double nv, double &lo, double &hi) -> bool {
                Arb ta; arb_set_d(ta.raw(), nv);
                return elliptic_inc_point_eval(kind, ta.raw(), m.a.raw(), pv, lo, hi);
            };
            Def dd = min_def(phi.def, min_def(m.def, n.def));
            if (std::isfinite(nstar) && nlo <= nstar && nhi >= nstar) {
                double lower = INFINITY;
                bool ok = true;
                if (nlo < nstar - 1e-13) {
                    double l, h;
                    if (!eval_n(nlo, l, h)) ok = false;
                    else lower = std::min(lower, l);
                }
                if (nhi > nstar + 1e-13) {
                    double l, h;
                    if (!eval_n(nhi, l, h)) ok = false;
                    else lower = std::min(lower, l);
                }
                if (!ok || !std::isfinite(lower)) return partial_entire();
                return make_val(make_interval(lower, 1e300), DEF_PARTIAL);
            }
            bool increasing = (nhi < 1.0) ||
                (nlo > 1.0 && (!std::isfinite(nstar) || nhi < nstar));
            bool decreasing = std::isfinite(nstar) && nlo > nstar;
            if (increasing || decreasing) {
                double l1, h1, l2, h2;
                if (!eval_n(nlo, l1, h1) || !eval_n(nhi, l2, h2)) return partial_entire();
                double lo_v = increasing ? l1 : l2;
                double hi_v = increasing ? h2 : h1;
                if (lo_v <= hi_v) return make_val(make_interval(lo_v, hi_v), dd);
                return partial_entire();
            }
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
                // On 0 < y < 1, Li_s(y) is increasing in y and decreasing in s
                // (all series terms y^k / k^s are positive and their s-derivative
                // is non-positive for k >= 2).  This gives a tight monotone range
                // enclosure over a rectangle in (s, y), even when both vary.
                double sa, sb; bounds_d(s.a.raw(), sa, sb);
                double a, b; bounds_d(xc.a.raw(), a, b);
                if (std::isfinite(sa) && std::isfinite(sb) && sa <= sb &&
                    std::isfinite(a) && std::isfinite(b) &&
                    a >= 0.0 && b <= 1.0 + 1e-6 && a < 1.0) {
                    double beff = std::min(b, 1.0);
                    auto li_point = [&](double ss, double yy, double &lo, double &hi) -> bool {
                        if (yy == 0.0) { lo = 0.0; hi = 0.0; return true; }
                        if (yy == 1.0) {
                            if (ss <= 1.0) return false;
                            Arb ta, res;
                            arb_set_d(ta.raw(), ss);
                            arb_zeta(res.raw(), ta.raw(), PREC);
                            if (!arb_valid(res.raw())) return false;
                            bounds_d(res.raw(), lo, hi);
                            return std::isfinite(lo) && std::isfinite(hi);
                        }
                        Acb cs, cz, out;
                        acb_set_d(cs.raw(), ss); acb_set_d(cz.raw(), yy);
                        if (!acb_polylog_point_fast(out.raw(), cs.raw(), cz.raw(), PREC)) return false;
                        Arb re, im; acb_get_real(re.raw(), out.raw()); acb_get_imag(im.raw(), out.raw());
                        if (!contains_zero(im.raw()) || !arb_valid(re.raw())) return false;
                        bounds_d(re.raw(), lo, hi);
                        return std::isfinite(lo) && std::isfinite(hi);
                    };
                    double minlo = 0.0, maxhi = 0.0, dummy = 0.0;
                    bool ok = true;
                    if (a > 0.0) {
                        if (!li_point(sb, a, minlo, dummy)) ok = false;
                    }
                    if (ok) {
                        if (beff < 1.0) {
                            if (!li_point(sa, beff, dummy, maxhi)) ok = false;
                        } else if (sa > 1.0) {
                            if (!li_point(sa, 1.0, dummy, maxhi)) ok = false;
                        } else {
                            // Li_s(y) -> +inf as y -> 1- for s <= 1.  Enclose all
                            // double-representable y < 1 using the largest one
                            // (the endpoint y = 1 itself is a pole/branch point;
                            // the box is already marked partial by domain clipping).
                            double ytop = std::nextafter(1.0, 0.0);
                            if (!li_point(sa, ytop, dummy, maxhi)) ok = false;
                        }
                    }
                    if (ok && minlo <= maxhi) {
                        return make_val(make_interval(minlo, maxhi), min_def(s.def, xc.def));
                    }
                }
            }
            Acb cs, cx, out;
            acb_set_arb(cs.raw(), s.a.raw()); acb_set_arb(cx.raw(), xc.a.raw());
            if (!acb_polylog_ball(out.raw(), cs.raw(), cx.raw(), PREC)) return partial_entire();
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
        if (e.args.size() < 3) return none_val();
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
        if (e.args.size() < 3) return cval_none();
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
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb cx, out; cval_to_acb(cx.raw(), x);
        if (!acb_gamma_lgamma_ball(out.raw(), cx.raw(), false, PREC)) {
            CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
        }
        return cval_from_acb(out.raw(), d);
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
    case Op::LnGamma: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb cx, out; cval_to_acb(cx.raw(), x);
        if (!acb_gamma_lgamma_ball(out.raw(), cx.raw(), true, PREC)) {
            CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
        }
        return cval_from_acb(out.raw(), d);
    }
    case Op::Digamma: {
        CVal x = sub(0); Def d = cval_def(x);
        if (d == DEF_NONE) return cval_none();
        Acb cx, out; cval_to_acb(cx.raw(), x);
        if (!acb_digamma_ball(out.raw(), cx.raw(), PREC)) {
            CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
        }
        return cval_from_acb(out.raw(), d);
    }
    case Op::PolyGamma: {
        CVal n = sub(0), x = sub(1); Def d = (Def)std::min((int)cval_def(n), (int)cval_def(x));
        if (d == DEF_NONE) return cval_none();
        Acb cn, cx, out; cval_to_acb(cn.raw(), n); cval_to_acb(cx.raw(), x);
        Arb nim; acb_get_imag(nim.raw(), cn.raw());
        Arb nre; acb_get_real(nre.raw(), cn.raw());
        double nlo, nhi, nilo, nihi;
        bounds_d(nre.raw(), nlo, nhi); bounds_d(nim.raw(), nilo, nihi);
        bool int_order = (nlo == nhi) && std::floor(nlo) == nlo && nlo >= 0.0 && nlo <= 20.0 &&
                         nilo == 0.0 && nihi == 0.0;
        if (int_order) {
            if (!acb_polygamma_ball_tight(out.raw(), (long)nlo, cx.raw(), PREC)) {
                CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
            }
        } else {
            acb_polygamma(out.raw(), cn.raw(), cx.raw(), PREC);
        }
        return cval_from_acb(out.raw(), d);
    }
    case Op::Zeta: return unary(acb_zeta);
    case Op::HurwitzZeta: {
        CVal s = sub(0), a = sub(1);
        Def d = (Def)std::min((int)cval_def(s), (int)cval_def(a));
        if (d == DEF_NONE) return cval_none();
        Acb cs, ca, out;
        cval_to_acb(cs.raw(), s); cval_to_acb(ca.raw(), a);
        if (acb_hurwitz_zeta_ball(out.raw(), cs.raw(), ca.raw(), PREC))
            return cval_from_acb(out.raw(), d);
        CVal z; z.re = partial_entire(); z.im = partial_entire();
        return z;
    }
    case Op::Undefined: return cval_none();
    case Op::Beta: case Op::BetaInc: case Op::BetaIncReg: {
        if (e.args.size() == 2) {
            CVal a = sub(0), b = sub(1); Def d = (Def)std::min((int)cval_def(a), (int)cval_def(b));
            if (d == DEF_NONE) return cval_none();
            Acb ca, cb, g1, g2, g3, out; cval_to_acb(ca.raw(), a); cval_to_acb(cb.raw(), b);
            // Fast centered Taylor enclosure when one argument is constant.
            {
                double ar, ai, ahr, ahi, br, bi, bhr, bhi;
                bool oka = acb_box_info(ca.raw(), ar, ai, ahr, ahi);
                bool okb = acb_box_info(cb.raw(), br, bi, bhr, bhi);
                if (oka && okb) {
                    bool ac = std::max(ahr, ahi) <= 1e-9;
                    bool bc = std::max(bhr, bhi) <= 1e-9;
                    if ((ac && !bc) || (!ac && bc)) {
                        Acb z, w; double zr, zi, zhr, zhi, wr, wi;
                        if (!ac) {
                            acb_set(z.raw(), ca.raw()); zr = ar; zi = ai; zhr = ahr; zhi = ahi;
                            acb_set(w.raw(), cb.raw()); wr = br; wi = bi;
                        } else {
                            acb_set(z.raw(), cb.raw()); zr = br; zi = bi; zhr = bhr; zhi = bhi;
                            acb_set(w.raw(), ca.raw()); wr = ar; wi = ai;
                        }
                        double r = std::max(zhr, zhi);
                        if (r <= 0.5) {
                            const slong p = 53;
                            Acb z0, w0, gz, gw, gzw, sum, psiz, psizw, p1z, p1zw, f0, dz, az, azz;
                            acb_pt_d_d(z0.raw(), zr, zi);
                            acb_pt_d_d(w0.raw(), wr, wi);
                            acb_gamma(gz.raw(), z0.raw(), p);
                            acb_add(sum.raw(), z0.raw(), w0.raw(), p);
                            acb_gamma(gzw.raw(), sum.raw(), p);
                            // Cache Gamma(w) for a constant second argument.
                            struct GWCache { bool valid = false; double rlo=0,rhi=0,ilo=0,ihi=0; Acb g; };
                            thread_local GWCache gwc;
                            Arb wrb, wib; acb_get_real(wrb.raw(), w.raw()); acb_get_imag(wib.raw(), w.raw());
                            double rlo, rhi, ilo, ihi; bounds_d(wrb.raw(), rlo, rhi); bounds_d(wib.raw(), ilo, ihi);
                            if (gwc.valid && gwc.rlo == rlo && gwc.rhi == rhi && gwc.ilo == ilo && gwc.ihi == ihi) {
                                acb_set(gw.raw(), gwc.g.raw());
                            } else {
                                acb_gamma(gw.raw(), w0.raw(), p);
                                if (acb_is_finite(gw.raw())) {
                                    gwc.valid = true; gwc.rlo = rlo; gwc.rhi = rhi; gwc.ilo = ilo; gwc.ihi = ihi;
                                    acb_set(gwc.g.raw(), gw.raw());
                                }
                            }
                            if (!acb_is_finite(gz.raw()) || !acb_is_finite(gw.raw()) || !acb_is_finite(gzw.raw())) {
                                CVal zz; zz.re = partial_entire(); zz.im = partial_entire(); return zz;
                            }
                            acb_mul(f0.raw(), gz.raw(), gw.raw(), p);
                            acb_div(f0.raw(), f0.raw(), gzw.raw(), p);
                            if (!acb_digamma_ball(psiz.raw(), z0.raw(), p) ||
                                !acb_digamma_ball(psizw.raw(), sum.raw(), p) ||
                                !acb_polygamma_ball(p1z.raw(), 1, z0.raw(), p) ||
                                !acb_polygamma_ball(p1zw.raw(), 1, sum.raw(), p)) {
                                CVal zz; zz.re = partial_entire(); zz.im = partial_entire(); return zz;
                            }
                            acb_sub(dz.raw(), psiz.raw(), psizw.raw(), p);
                            acb_mul(az.raw(), f0.raw(), dz.raw(), p);
                            Acb dz2, p1d;
                            acb_mul(dz2.raw(), dz.raw(), dz.raw(), p);
                            acb_sub(p1d.raw(), p1z.raw(), p1zw.raw(), p);
                            acb_add(azz.raw(), dz2.raw(), p1d.raw(), p);
                            acb_mul(azz.raw(), azz.raw(), f0.raw(), p);
                            if (!acb_is_finite(az.raw()) || !acb_is_finite(azz.raw())) {
                                CVal zz; zz.re = partial_entire(); zz.im = partial_entire(); return zz;
                            }
                            Arb azr, azi, a2; acb_get_real(azr.raw(), az.raw()); acb_get_imag(azi.raw(), az.raw());
                            acb_abs(a2.raw(), azz.raw(), p);
                            double x1, x2, x3, x4, x5, x6;
                            bounds_d(azr.raw(), x1, x2); bounds_d(azi.raw(), x3, x4); bounds_d(a2.raw(), x5, x6);
                            double f1r = std::max(std::fabs(x1), std::fabs(x2));
                            double f1i = std::max(std::fabs(x3), std::fabs(x4));
                            double lin_re = f1r * zhr + f1i * zhi;
                            double lin_im = f1i * zhr + f1r * zhi;
                            double quad = 0.5 * x6 * (zhr * zhr + zhi * zhi);
                            double err = std::max(lin_re, lin_im) + 4.0 * quad;
                            if (std::isfinite(err)) {
                                acb_set(out.raw(), f0.raw());
                                if (err > 0.0) {
                                    Arb e; arb_set_d(e.raw(), err);
                                    acb_add_error_arb(out.raw(), e.raw());
                                }
                                return cval_from_acb(out.raw(), d);
                            }
                        }
                    }
                }
            }
            if (!acb_gamma_lgamma_ball(g1.raw(), ca.raw(), false, 53) ||
                !acb_gamma_lgamma_ball(g2.raw(), cb.raw(), false, 53)) {
                CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
            }
            Acb sum; acb_add(sum.raw(), ca.raw(), cb.raw(), 53);
            if (!acb_gamma_lgamma_ball(g3.raw(), sum.raw(), false, 53)) {
                CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
            }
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
            if (!acb_polylog_ball(out.raw(), cs.raw(), cx.raw(), PREC)) {
                CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
            }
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
        Acb cp, cm, out, dummy; cval_to_acb(cp.raw(), phi); cval_to_acb(cm.raw(), m);
        int kind = (e.op == Op::EllipticF) ? 0 : 1;
        if (!acb_elliptic_inc_ball(out.raw(), kind, dummy.raw(), cp.raw(), cm.raw(), 53)) {
            CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
        }
        return cval_from_acb(out.raw(), d);
    }
    case Op::EllipticPi: return binary(acb_elliptic_pi);
    case Op::EllipticPiInc: {
        CVal n = sub(0), phi = sub(1), m = sub(2);
        Def d = (Def)std::min((int)cval_def(n), (int)std::min((int)cval_def(phi), (int)cval_def(m)));
        if (d == DEF_NONE) return cval_none();
        Acb cn, cp, cm, out; cval_to_acb(cn.raw(), n); cval_to_acb(cp.raw(), phi); cval_to_acb(cm.raw(), m);
        if (!acb_elliptic_inc_ball(out.raw(), 2, cn.raw(), cp.raw(), cm.raw(), 53)) {
            CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
        }
        return cval_from_acb(out.raw(), d);
    }
    case Op::JacobiSN: case Op::JacobiCN: case Op::JacobiDN: case Op::JacobiNS:
    case Op::JacobiNC: case Op::JacobiND: case Op::JacobiSC: case Op::JacobiSD:
    case Op::JacobiCS: case Op::JacobiCD: case Op::JacobiDS: case Op::JacobiDC: {
        CVal zu = sub(0), zm = sub(1);
        Def d = (Def)std::min((int)cval_def(zu), (int)cval_def(zm));
        if (d == DEF_NONE) return cval_none();
        int p = 3, q = 2; // S, N
        switch (e.op) {
        case Op::JacobiSN: p = 3; q = 2; break;
        case Op::JacobiCN: p = 0; q = 2; break;
        case Op::JacobiDN: p = 1; q = 2; break;
        case Op::JacobiNS: p = 2; q = 3; break;
        case Op::JacobiNC: p = 2; q = 0; break;
        case Op::JacobiND: p = 2; q = 1; break;
        case Op::JacobiSC: p = 3; q = 0; break;
        case Op::JacobiSD: p = 3; q = 1; break;
        case Op::JacobiCS: p = 0; q = 3; break;
        case Op::JacobiCD: p = 0; q = 1; break;
        case Op::JacobiDS: p = 1; q = 3; break;
        default: p = 1; q = 0; break;
        }
        jacobi_complex::Cx cz, cm, out;
        cval_to_acb(cz.raw(), zu); cval_to_acb(cm.raw(), zm);
        if (!jacobi_complex::jacobi_eval_complex(cz, cm, p, q, out)) {
            CVal z; z.re = partial_entire(); z.im = partial_entire(); return z;
        }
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
