#pragma once
#include <flint/arb.h>
#include <flint/arf.h>
#include <flint/fmpz.h>
#include <flint/fmpq.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

namespace gp {

constexpr slong PREC = 80;

struct Arb {
    arb_t v;
    Arb() { arb_init(v); }
    explicit Arb(double d) { arb_init(v); arb_set_d(v, d); }
    Arb(const Arb &o) { arb_init(v); arb_set(v, o.v); }
    Arb(Arb &&o) noexcept { arb_init(v); arb_swap(v, o.v); }
    ~Arb() { arb_clear(v); }
    Arb &operator=(const Arb &o) { if (this != &o) arb_set(v, o.v); return *this; }
    Arb &operator=(Arb &&o) noexcept { if (this != &o) arb_swap(v, o.v); return *this; }
    arb_ptr raw() { return v; }
    arb_srcptr raw() const { return v; }

    static Arb pi() { Arb r; arb_const_pi(r.v, PREC); return r; }
    static Arb e() { Arb r; arb_const_e(r.v, PREC); return r; }
    static Arb euler() { Arb r; arb_const_euler(r.v, PREC); return r; }
    static Arb zero() { return Arb(); }
    static Arb entire() { Arb r; arb_zero_pm_inf(r.v); return r; }
    static Arb from_string(const std::string &s) {
        Arb r;
        if (arb_set_str(r.v, s.c_str(), PREC) != 0) arb_indeterminate(r.v);
        return r;
    }
};

inline bool arb_valid(arb_srcptr x) {
    arf_t a, b;
    arf_init(a); arf_init(b);
    arb_get_interval_arf(a, b, x, PREC);
    bool ok = !arf_is_nan(a) && !arf_is_nan(b);
    arf_clear(a); arf_clear(b);
    return ok;
}

inline void bounds_d(arb_srcptr x, double &lo, double &hi) {
    arf_t a, b;
    arf_init(a); arf_init(b);
    arb_get_interval_arf(a, b, x, PREC);
    lo = arf_get_d(a, ARF_RND_FLOOR);
    hi = arf_get_d(b, ARF_RND_CEIL);
    arf_clear(a); arf_clear(b);
}

inline Arb make_interval(double lo, double hi) {
    Arb r;
    if (lo > hi) std::swap(lo, hi);
    if (lo == hi) {
        arb_set_d(r.v, lo);
        return r;
    }
    if (!std::isfinite(lo) || !std::isfinite(hi)) {
        if (std::isnan(lo) || std::isnan(hi)) {
            arb_zero_pm_inf(r.v);
            return r;
        }
        arf_t a, b;
        arf_init(a); arf_init(b);
        if (std::isinf(lo) && lo < 0.0) arf_neg_inf(a); else arf_set_d(a, lo);
        if (std::isinf(hi) && hi > 0.0) arf_pos_inf(b); else arf_set_d(b, hi);
        arb_set_interval_arf(r.v, a, b, PREC);
        arf_clear(a); arf_clear(b);
        return r;
    }
    // Build midpoint/radius directly instead of arb_set_interval_arf: the
    // latter stores the radius as a 30-bit mag and rounds it upward, which
    // makes zero-anchored intervals have a tiny negative endpoint and causes
    // spurious domain violations in sqrt/log. Keep lo == 0 / hi == 0 anchored.
    arf_t lo_arf, hi_arf, rad_arf, mid_arf, factor;
    arf_init(lo_arf); arf_init(hi_arf); arf_init(rad_arf); arf_init(mid_arf); arf_init(factor);
    arf_set_d(lo_arf, lo);
    arf_set_d(hi_arf, hi);
    arf_sub(rad_arf, hi_arf, lo_arf, PREC, ARF_RND_CEIL);
    arf_mul_2exp_si(rad_arf, rad_arf, -1);
    arf_set_d(factor, 1.0 + 1.0 / 268435456.0); // 1 + 2^-28 margin over mag rounding
    arf_mul(rad_arf, rad_arf, factor, PREC, ARF_RND_CEIL);
    mag_t radmag;
    mag_init(radmag);
    arf_get_mag(radmag, rad_arf);
    arf_t rad_stored;
    arf_init(rad_stored);
    arf_set_mag(rad_stored, radmag);
    if (lo >= 0.0) {
        arf_set(mid_arf, lo_arf);
        arf_add(mid_arf, mid_arf, rad_stored, PREC, ARF_RND_CEIL);
    } else if (hi <= 0.0) {
        arf_set(mid_arf, hi_arf);
        arf_sub(mid_arf, mid_arf, rad_stored, PREC, ARF_RND_CEIL);
    } else {
        arf_set(mid_arf, lo_arf);
        arf_add(mid_arf, mid_arf, rad_stored, PREC, ARF_RND_FLOOR);
    }
    arf_set(arb_midref(r.v), mid_arf);
    mag_set(arb_radref(r.v), radmag);
    mag_clear(radmag);
    arf_clear(lo_arf); arf_clear(hi_arf); arf_clear(rad_arf); arf_clear(mid_arf); arf_clear(factor); arf_clear(rad_stored);
    return r;
}

inline bool is_exact_si(arb_srcptr x, long &out) {
    fmpz_t z; fmpz_init(z);
    int ok = arb_get_unique_fmpz(z, x);
    if (ok && fmpz_fits_si(z)) out = fmpz_get_si(z);
    else ok = 0;
    fmpz_clear(z);
    return ok != 0;
}

inline bool contains_zero(arb_srcptr x) { return arb_contains_zero(x) != 0; }
inline bool is_nonneg(arb_srcptr x) { return arb_is_nonnegative(x) != 0; }
inline bool is_exact_zero(arb_srcptr x) { return arb_is_zero(x) != 0; }

inline bool arb_lt_all(arb_srcptr a, arb_srcptr b) {
    arf_t al, ah, bl, bh;
    arf_init(al); arf_init(ah); arf_init(bl); arf_init(bh);
    arb_get_interval_arf(al, ah, a, PREC);
    arb_get_interval_arf(bl, bh, b, PREC);
    bool ok = arf_cmp(ah, bl) < 0;
    arf_clear(al); arf_clear(ah); arf_clear(bl); arf_clear(bh);
    return ok;
}
inline bool arb_le_all(arb_srcptr a, arb_srcptr b) {
    arf_t al, ah, bl, bh;
    arf_init(al); arf_init(ah); arf_init(bl); arf_init(bh);
    arb_get_interval_arf(al, ah, a, PREC);
    arb_get_interval_arf(bl, bh, b, PREC);
    bool ok = arf_cmp(ah, bl) <= 0;
    arf_clear(al); arf_clear(ah); arf_clear(bl); arf_clear(bh);
    return ok;
}
inline bool arb_gt_all(arb_srcptr a, arb_srcptr b) { return arb_lt_all(b, a); }
inline bool arb_ge_all(arb_srcptr a, arb_srcptr b) { return arb_le_all(b, a); }

inline bool interval_overlaps(arb_srcptr a, arb_srcptr b) {
    arf_t al, ah, bl, bh;
    arf_init(al); arf_init(ah); arf_init(bl); arf_init(bh);
    arb_get_interval_arf(al, ah, a, PREC);
    arb_get_interval_arf(bl, bh, b, PREC);
    bool ok = arf_cmp(ah, bl) >= 0 && arf_cmp(bh, al) >= 0;
    arf_clear(al); arf_clear(ah); arf_clear(bl); arf_clear(bh);
    return ok;
}

inline bool arb_exact_equal(arb_srcptr a, arb_srcptr b) {
    return arb_is_exact(a) && arb_is_exact(b) && arb_equal(a, b);
}

inline bool arb_clip(Arb &out, arb_srcptr x, arb_srcptr lo, arb_srcptr hi, bool &partial) {
    arf_t xl, xh, lol, loh, hil, hih;
    arf_init(xl); arf_init(xh); arf_init(lol); arf_init(loh); arf_init(hil); arf_init(hih);
    arb_get_interval_arf(xl, xh, x, PREC);
    arb_get_interval_arf(lol, loh, lo, PREC);
    arb_get_interval_arf(hil, hih, hi, PREC);
    arf_t nl, nh;
    arf_init(nl); arf_init(nh);
    arf_set(nl, arf_cmp(xl, lol) > 0 ? xl : lol);
    arf_set(nh, arf_cmp(xh, hih) < 0 ? xh : hih);
    partial = arf_cmp(xl, lol) < 0 || arf_cmp(xh, hih) > 0;
    bool ok = arf_cmp(nl, nh) <= 0 && !arf_is_nan(nl) && !arf_is_nan(nh);
    if (ok) {
        // Build the ball without arb_set_interval_arf's coarse radius rounding:
        // for a clipped [0, h] interval the lower endpoint must stay exactly 0,
        // otherwise sqrt()/asin() on the clipped value see a tiny negative
        // endpoint and collapse to the whole real line.
        arf_t mid, rad, factor, rad_stored, d1, d2, dmax;
        mag_t radmag;
        arf_init(mid); arf_init(rad); arf_init(factor); arf_init(rad_stored);
        arf_init(d1); arf_init(d2); arf_init(dmax); mag_init(radmag);
        arf_set_d(factor, 1.0 + 1.0 / 268435456.0);
        if (arf_cmp(nl, nh) == 0 || arf_is_inf(nl) || arf_is_inf(nh) || (arf_sgn(nl) < 0 && arf_sgn(nh) > 0)) {
            arb_set_interval_arf(out.v, nl, nh, PREC);
        } else if (arf_sgn(nl) >= 0) {
            arf_sub(rad, nh, nl, PREC, ARF_RND_CEIL);
            arf_mul_2exp_si(rad, rad, -1);
            arf_mul(rad, rad, factor, PREC, ARF_RND_CEIL);
            arf_get_mag(radmag, rad);
            arf_set_mag(rad_stored, radmag);
            arf_add(mid, nl, rad_stored, PREC, ARF_RND_FLOOR);
            arf_set(arb_midref(out.v), mid);
            mag_set(arb_radref(out.v), radmag);
        } else if (arf_sgn(nh) <= 0) {
            arf_sub(rad, nh, nl, PREC, ARF_RND_CEIL);
            arf_mul_2exp_si(rad, rad, -1);
            arf_mul(rad, rad, factor, PREC, ARF_RND_CEIL);
            arf_get_mag(radmag, rad);
            arf_set_mag(rad_stored, radmag);
            arf_sub(mid, nh, rad_stored, PREC, ARF_RND_CEIL);
            arf_set(arb_midref(out.v), mid);
            mag_set(arb_radref(out.v), radmag);
        } else {
            arf_add(mid, nl, nh, PREC, ARF_RND_NEAR);
            arf_mul_2exp_si(mid, mid, -1);
            arf_sub(d1, mid, nl, PREC, ARF_RND_CEIL);
            arf_sub(d2, nh, mid, PREC, ARF_RND_CEIL);
            if (arf_cmp(d1, d2) >= 0) arf_set(dmax, d1); else arf_set(dmax, d2);
            arf_mul(rad, dmax, factor, PREC, ARF_RND_CEIL);
            arf_get_mag(radmag, rad);
            arf_set(arb_midref(out.v), mid);
            mag_set(arb_radref(out.v), radmag);
        }
        arf_clear(mid); arf_clear(rad); arf_clear(factor); arf_clear(rad_stored);
        arf_clear(d1); arf_clear(d2); arf_clear(dmax); mag_clear(radmag);
    }
    arf_clear(xl); arf_clear(xh); arf_clear(lol); arf_clear(loh); arf_clear(hil); arf_clear(hih);
    arf_clear(nl); arf_clear(nh);
    return ok;
}

} // namespace gp
