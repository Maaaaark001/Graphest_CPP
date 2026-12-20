#include "expr.hpp"
#include "arb_util.hpp"
#include <flint/acb.h>
#include <flint/acb_elliptic.h>
#include <flint/arb_hypgeom.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace gp {

namespace {

constexpr double PI_D = 3.141592653589793238462643383279502884;

IVal none_val() { IVal v; v.def = DEF_NONE; return v; }
IVal partial_entire() { IVal v; v.a = Arb::entire(); v.def = DEF_PARTIAL; return v; }
IVal make_val(Arb a, Def d) { IVal v; v.a = std::move(a); v.def = d; return v; }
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

Tri eval_bool_impl(const Expr &e, const Args &args) {
    switch (e.op) {
    case Op::BoolConst:
        return (e.literal == "true") ? TRI_TRUE : TRI_FALSE;
    case Op::Not: return (Tri)(2 - (int)eval_bool_impl(*e.args[0], args));
    case Op::And: {
        Tri a = eval_bool_impl(*e.args[0], args), b = eval_bool_impl(*e.args[1], args);
        return (Tri)std::min((int)a, (int)b);
    }
    case Op::Or: {
        Tri a = eval_bool_impl(*e.args[0], args), b = eval_bool_impl(*e.args[1], args);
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
        bool all_true = false, all_false = false, neq = false;
        switch (e.op) {
        case Op::Eq: all_true = arb_exact_equal(a.a.raw(), b.a.raw()); all_false = !interval_overlaps(a.a.raw(), b.a.raw()); break;
        case Op::Ne: neq = true; all_true = !interval_overlaps(a.a.raw(), b.a.raw()); all_false = arb_exact_equal(a.a.raw(), b.a.raw()); break;
        case Op::Lt: all_true = arb_lt_all(a.a.raw(), b.a.raw()); all_false = arb_ge_all(a.a.raw(), b.a.raw()); break;
        case Op::Le: all_true = arb_le_all(a.a.raw(), b.a.raw()); all_false = arb_gt_all(a.a.raw(), b.a.raw()); break;
        case Op::Gt: all_true = arb_gt_all(a.a.raw(), b.a.raw()); all_false = arb_le_all(a.a.raw(), b.a.raw()); break;
        case Op::Ge: all_true = arb_ge_all(a.a.raw(), b.a.raw()); all_false = arb_lt_all(a.a.raw(), b.a.raw()); break;
        default: break;
        }
        (void)neq;
        bool full = a.def == DEF_FULL && b.def == DEF_FULL;
        if (all_true && full) return TRI_TRUE;
        if (all_false) return TRI_FALSE;
        return TRI_UNCERTAIN;
    }
    default: return TRI_UNCERTAIN;
    }
}

IVal eval_real_impl(const Expr &e, const Args &args) {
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
    case Op::Abs: { IVal x = arg(0); if (x.def == DEF_NONE) return none_val(); Arb r; arb_abs(r.raw(), x.a.raw()); return make_val(std::move(r), x.def); }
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
    case Op::ErfInv: return apply_arb_unary(arg(0), arb_hypgeom_erfinv);
    case Op::ErfcInv: return apply_arb_unary(arg(0), arb_hypgeom_erfcinv);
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
    case Op::Digamma: {
        IVal x = arg(0); if (x.def == DEF_NONE) return none_val();
        if (e.args.size() == 1) {
            if (has_nonpositive_integer_pole(x.a)) return partial_entire();
            Arb r; arb_digamma(r.raw(), x.a.raw(), PREC);
            if (!arb_valid(r.raw())) return partial_entire();
            return make_val(std::move(r), x.def);
        }
        return partial_entire();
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
    case Op::GammaInc: case Op::GammaIncLower: case Op::GammaIncReg: case Op::GammaIncLowerReg: {
        IVal s = arg(0), z = arg(1);
        if (s.def == DEF_NONE || z.def == DEF_NONE) return none_val();
        if (has_nonpositive_integer_pole(s.a)) return partial_entire();
        Arb r;
        if (e.op == Op::GammaInc || e.op == Op::GammaIncReg) arb_hypgeom_gamma_upper(r.raw(), s.a.raw(), z.a.raw(), e.op == Op::GammaIncReg ? 1 : 0, PREC);
        else arb_hypgeom_gamma_lower(r.raw(), s.a.raw(), z.a.raw(), e.op == Op::GammaIncLowerReg ? 1 : 0, PREC);
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), min_def(s.def, z.def));
    }
    case Op::BesselJ: case Op::BesselY: case Op::BesselI: case Op::BesselK: {
        IVal nu = arg(0), z = arg(1);
        if (nu.def == DEF_NONE || z.def == DEF_NONE) return none_val();
        Arb r;
        switch (e.op) {
        case Op::BesselJ: arb_hypgeom_bessel_j(r.raw(), nu.a.raw(), z.a.raw(), PREC); break;
        case Op::BesselY: arb_hypgeom_bessel_y(r.raw(), nu.a.raw(), z.a.raw(), PREC); break;
        case Op::BesselI: arb_hypgeom_bessel_i(r.raw(), nu.a.raw(), z.a.raw(), PREC); break;
        default: arb_hypgeom_bessel_k(r.raw(), nu.a.raw(), z.a.raw(), PREC); break;
        }
        if (!arb_valid(r.raw())) return partial_entire();
        return make_val(std::move(r), min_def(nu.def, z.def));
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
        acb_t in, out; acb_init(in); acb_init(out);
        acb_set_arb(in, x.a.raw());
        if (e.op == Op::EllipticK) acb_elliptic_k(out, in, PREC); else acb_elliptic_e(out, in, PREC);
        Arb re; acb_get_real(re.raw(), out);
        acb_clear(in); acb_clear(out);
        if (!arb_valid(re.raw())) return partial_entire();
        return make_val(std::move(re), (hi >= 1.0) ? DEF_PARTIAL : x.def);
    }
    case Op::LambertW: {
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

} // namespace

IVal eval_real(const Expr &e, const Args &args) { return eval_real_impl(e, args); }
Tri eval_bool(const Expr &e, const Args &args) { return eval_bool_impl(e, args); }

} // namespace gp
