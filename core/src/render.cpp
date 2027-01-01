#include "render.hpp"
#include "arb_util.hpp"
#include "image.hpp"
#include <zlib.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace gp {

namespace {

using Clock = std::chrono::steady_clock;

void put_be32(std::vector<unsigned char> &v, uint32_t x) {
    v.push_back((unsigned char)(x >> 24)); v.push_back((unsigned char)(x >> 16));
    v.push_back((unsigned char)(x >> 8)); v.push_back((unsigned char)x);
}
void add_chunk(std::vector<unsigned char> &png, const char type[4], const unsigned char *data, size_t len) {
    put_be32(png, (uint32_t)len);
    size_t pos = png.size();
    png.insert(png.end(), type, type + 4);
    if (len) png.insert(png.end(), data, data + len);
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, png.data() + pos, (uInt)(len + 4));
    put_be32(png, (uint32_t)crc);
}

struct Box { double x0, x1, y0, y1; };

std::vector<const Expr *> flatten_and(const Expr &e) {
    std::vector<const Expr *> out;
    std::function<void(const Expr &)> rec = [&](const Expr &x) {
        if (x.op == Op::And) { rec(*x.args[0]); rec(*x.args[1]); }
        else out.push_back(&x);
    };
    rec(e);
    return out;
}

bool continuous_on_box(const Expr &e, const Args &args) {
    auto all_continuous = [&]() { for (auto &a : e.args) if (!a || !continuous_on_box(*a, args)) return false; return true; };
    auto positive = [&](const Expr &x) {
        IVal v = eval_real(x, args);
        if (v.def != DEF_FULL) return false;
        double lo, hi; bounds_d(v.a.raw(), lo, hi);
        return lo > 0.0;
    };
    auto nonneg = [&](const Expr &x) {
        IVal v = eval_real(x, args);
        if (v.def != DEF_FULL) return false;
        return arb_is_nonnegative(v.a.raw()) != 0;
    };
    auto nonzero = [&](const Expr &x) {
        IVal v = eval_real(x, args);
        return v.def == DEF_FULL && !contains_zero(v.a.raw());
    };
    auto arg_bounds = [&](double &lo, double &hi) {
        if (e.args.empty() || !e.args[0]) return false;
        IVal v = eval_real(*e.args[0], args);
        if (v.def != DEF_FULL) return false;
        bounds_d(v.a.raw(), lo, hi);
        return true;
    };
    if (e.type == ValType::Complex) {
        if (e.op == Op::ComplexI) return true;
        if (!all_continuous()) return false;
        if (e.op == Op::Div || e.op == Op::Sqrt || e.op == Op::Log || e.op == Op::Pow || e.op == Op::RealPow || e.op == Op::LogBase) {
            CVal z = eval_complex(e, args);
            return z.re.def == DEF_FULL && z.im.def == DEF_FULL;
        }
        return true;
    }
    switch (e.op) {
    case Op::Number: case Op::Pi: case Op::E: case Op::EulerGamma: case Op::Var:
        return true;
    case Op::ComplexI:
        return true;
    case Op::Re: case Op::Im: case Op::Conj:
        return all_continuous();
    case Op::Arg: {
        if (e.args[0]->type == ValType::Complex) {
            if (!all_continuous()) return false;
            CVal z = eval_complex(*e.args[0], args);
            if (z.re.def == DEF_NONE || z.im.def == DEF_NONE) return false;
            double rlo, rhi, ilo, ihi;
            bounds_d(z.re.a.raw(), rlo, rhi); bounds_d(z.im.a.raw(), ilo, ihi);
            if (!std::isfinite(rlo) || !std::isfinite(rhi) || !std::isfinite(ilo) || !std::isfinite(ihi)) return false;
            // arg is continuous on C minus the non-positive real axis; boxes in
            // the open right half-plane or strictly above/below the real axis work.
            return rlo > 0.0 || ilo > 0.0 || ihi < 0.0;
        }
        if (!all_continuous()) return false;
        IVal v = eval_real(*e.args[0], args);
        if (v.def != DEF_FULL) return false;
        double lo, hi; bounds_d(v.a.raw(), lo, hi);
        return lo > 0.0 || hi < 0.0;
    }
    case Op::Neg: case Op::Abs: case Op::Sin: case Op::Cos: case Op::Exp: case Op::Atan:
    case Op::Sinh: case Op::Cosh: case Op::Tanh: case Op::Asinh: case Op::Erf: case Op::Erfc: case Op::Erfi: case Op::Sinc:
    case Op::List:
        return all_continuous();
    case Op::Add: case Op::Sub: case Op::Mul: case Op::Min: case Op::Max: case Op::Hypot:
    case Op::RankedMin: case Op::RankedMax:
        return all_continuous();
    case Op::Div:
        return all_continuous() && nonzero(*e.args[1]);
    case Op::Sqrt:
        return continuous_on_box(*e.args[0], args) && nonneg(*e.args[0]);
    case Op::Asin: case Op::Acos: {
        if (!all_continuous()) return false;
        double lo, hi; if (!arg_bounds(lo, hi)) return false;
        return lo >= -1.0 && hi <= 1.0;
    }
    case Op::Atanh: {
        if (!all_continuous()) return false;
        double lo, hi; if (!arg_bounds(lo, hi)) return false;
        return lo > -1.0 && hi < 1.0;
    }
    case Op::Acosh: {
        if (!all_continuous()) return false;
        double lo, hi; if (!arg_bounds(lo, hi)) return false;
        return lo >= 1.0;
    }
    case Op::Acsc: case Op::Asec: {
        if (!all_continuous() || e.args.empty() || !nonzero(*e.args[0])) return false;
        IVal v = eval_real(*e.args[0], args);
        double lo, hi; bounds_d(v.a.raw(), lo, hi);
        if (lo < 0.0 && hi > 0.0) return false;
        double alo = 1.0 / hi, ahi = 1.0 / lo; if (alo > ahi) std::swap(alo, ahi);
        return alo >= -1.0 && ahi <= 1.0;
    }
    case Op::Acot: case Op::Csch: case Op::Coth:
        return all_continuous() && e.args.size() == 1 && nonzero(*e.args[0]);
    case Op::Sech:
        return all_continuous();
    case Op::LogBase:
        return all_continuous() && e.args.size() == 2 && positive(*e.args[0]) && positive(*e.args[1]);
    case Op::Log:
        return continuous_on_box(*e.args[0], args) && positive(*e.args[0]);
    case Op::Tan: {
        IVal x = eval_real(*e.args[0], args);
        Arb c; arb_cos(c.raw(), x.a.raw(), PREC);
        return x.def == DEF_FULL && arb_valid(c.raw()) && !contains_zero(c.raw());
    }
    case Op::Cot: {
        IVal x = eval_real(*e.args[0], args);
        Arb s; arb_sin(s.raw(), x.a.raw(), PREC);
        return x.def == DEF_FULL && arb_valid(s.raw()) && !contains_zero(s.raw());
    }
    case Op::Sec: {
        IVal x = eval_real(*e.args[0], args);
        Arb c; arb_cos(c.raw(), x.a.raw(), PREC);
        return x.def == DEF_FULL && arb_valid(c.raw()) && !contains_zero(c.raw());
    }
    case Op::Csc: {
        IVal x = eval_real(*e.args[0], args);
        Arb s; arb_sin(s.raw(), x.a.raw(), PREC);
        return x.def == DEF_FULL && arb_valid(s.raw()) && !contains_zero(s.raw());
    }
    case Op::Atan2: {
        if (!all_continuous()) return false;
        IVal y = eval_real(*e.args[0], args), x = eval_real(*e.args[1], args);
        if (y.def != DEF_FULL || x.def != DEF_FULL) return false;
        if (contains_zero(y.a.raw()) && contains_zero(x.a.raw())) return false;
        double xlo, xhi; bounds_d(x.a.raw(), xlo, xhi);
        if (contains_zero(y.a.raw()) && xlo <= 0.0) return false;
        return true;
    }
    case Op::BesselJ: case Op::BesselY: case Op::BesselI: case Op::BesselK: {
        if (!all_continuous()) return false;
        long n = 0;
        bool integer_order = is_exact_si(eval_real(*e.args[0], args).a.raw(), n);
        if (e.op == Op::BesselJ || e.op == Op::BesselI) {
            return integer_order ? true : positive(*e.args[1]);
        }
        return positive(*e.args[1]);
    }
    case Op::If: {
        Tri c = eval_bool(*e.args[0], args);
        if (c == TRI_TRUE) return continuous_on_box(*e.args[1], args);
        if (c == TRI_FALSE) return continuous_on_box(*e.args[2], args);
        return false; // branch boundary inside the box: not known continuous
    }
    case Op::Floor: case Op::Ceil: case Op::Round: {
        if (!all_continuous() || e.args.empty() || !e.args[0]) return false;
        IVal v = eval_real(*e.args[0], args);
        if (v.def != DEF_FULL) return false;
        double lo, hi; bounds_d(v.a.raw(), lo, hi);
        if (!std::isfinite(lo) || !std::isfinite(hi)) return false;
        if (e.op == Op::Round) { lo += 0.5; hi += 0.5; }
        double fl = std::floor(lo), fh = std::floor(hi);
        return fl == fh; // argument does not cross an integer: locally constant
    }
    case Op::Sign: {
        if (!all_continuous() || e.args.empty() || !e.args[0]) return false;
        IVal v = eval_real(*e.args[0], args);
        if (v.def != DEF_FULL) return false;
        double lo, hi; bounds_d(v.a.raw(), lo, hi);
        return lo > 0.0 || hi < 0.0 || (lo == 0.0 && hi == 0.0);
    }
    case Op::Mod: {
        if (!all_continuous() || e.args.size() != 2 || !e.args[0] || !e.args[1]) return false;
        IVal den = eval_real(*e.args[1], args);
        if (den.def != DEF_FULL) return false;
        double dlo, dhi; bounds_d(den.a.raw(), dlo, dhi);
        if (!std::isfinite(dlo) || !std::isfinite(dhi) || dlo != dhi || dlo == 0.0) return false;
        IVal num = eval_real(*e.args[0], args);
        if (num.def != DEF_FULL) return false;
        double nlo, nhi; bounds_d(num.a.raw(), nlo, nhi);
        if (!std::isfinite(nlo) || !std::isfinite(nhi)) return false;
        double q0 = nlo / dlo, q1 = nhi / dlo;
        if (q0 > q1) std::swap(q0, q1);
        // mod(x, d) = x - d*floor(x/d); continuous whenever floor(x/d) is constant.
        return std::floor(q0) == std::floor(q1);
    }
    case Op::Pow: {
        if (!continuous_on_box(*e.args[0], args) || !continuous_on_box(*e.args[1], args)) return false;
        long ei;
        if (is_exact_si(eval_real(*e.args[1], args).a.raw(), ei)) {
            // Negative base is fine for integer powers; 1/x has a pole at zero, excluded by nonzero base check below.
            IVal base = eval_real(*e.args[0], args);
            if (ei >= 0) return base.def == DEF_FULL;
            return base.def == DEF_FULL && !contains_zero(base.a.raw());
        }
        return positive(*e.args[0]);
    }
    default: {
        // For the remaining analytic special functions, a real interval that
        // evaluates full confirms the function is finite on the whole box;
        // treat it as continuous so IVT can certify crossings.
        if (e.type == ValType::Real && !e.args.empty()) {
            if (!all_continuous()) return false;
            IVal v = eval_real(e, args);
            return v.def == DEF_FULL;
        }
        return false;
    }
    }
}

struct ImplicitRenderer {
    Relation &rel;
    const RenderOptions &opt;
    bool has_fixed_t = false, has_fixed_m = false, has_fixed_n = false;
    double fixed_t = 0.0, fixed_m = 0.0, fixed_n = 0.0;
    int w = 0, h = 0;
    double xmin = 0, xmax = 0, ymin = 0, ymax = 0, dx = 0, dy = 0;
    double xoff = 0, yoff = 0;
    uint64_t eval_count = 0;
    bool timed_out = false;
    Clock::time_point deadline;
    // 0 = uncertain, 1 = true, 2 = false
    std::vector<unsigned char> state;
    std::vector<std::pair<int,int>> pending;
    std::vector<std::pair<int,int>> unresolved;
    const Expr *explicit_f = nullptr; // f for explicit y = f(x), if applicable
    int nodes_used = 0;
    int max_nodes = 0;
    int timeout_ms = 2000;
    Clock::time_point start_time;
    static constexpr int MAX_DEPTH = 12;
    static constexpr int MAX_NODES_PER_PIXEL = 32;

    ImplicitRenderer(Relation &r, const RenderOptions &o,
                     bool ft_flag = false, double ft_value = 0.0,
                     bool fm_flag = false, double fm_value = 0.0,
                     bool fn_flag = false, double fn_value = 0.0)
        : rel(r), opt(o), has_fixed_t(ft_flag), has_fixed_m(fm_flag), has_fixed_n(fn_flag),
          fixed_t(ft_value), fixed_m(fm_value), fixed_n(fn_value) {
        w = o.width; h = o.height;
        xmin = o.xmin; xmax = o.xmax; ymin = o.ymin; ymax = o.ymax;
        dx = (xmax - xmin) / w; dy = (ymax - ymin) / h;
        // Nudge the sampling grid by a tiny fraction of a pixel so curves that
        // coincide with simple coordinates (y = 0, x = 0, tan poles, ...) fall
        // inside a pixel cell instead of exactly on a cell boundary, which
        // would otherwise leave that row/column permanently uncertain.
        xoff = dx * 1.0e-4; yoff = dy * 2.7e-4;
        state.assign((size_t)w * (size_t)h, 0);
        if (rel.type == RelationType::ExplicitX && rel.ast && rel.ast->op == Op::Eq) {
            const Expr &a = *rel.ast->args[0], &b = *rel.ast->args[1];
            if (a.op == Op::Var && a.var == VarId::Y) explicit_f = &b;
            else if (b.op == Op::Var && b.var == VarId::Y) explicit_f = &a;
        }
        timeout_ms = o.timeout_ms > 0 ? o.timeout_ms : 2000;
        start_time = Clock::now();
        deadline = start_time + std::chrono::milliseconds(timeout_ms);
        max_nodes = MAX_NODES_PER_PIXEL;
    }

    bool expired() {
        if (timed_out) return true;
        if (Clock::now() >= deadline) { timed_out = true; return true; }
        return false;
    }

    Args box_args(const Box &b) const {
        Args a; a.has_x = true; a.has_y = true;
        a.x = make_interval(b.x0, b.x1);
        a.y = make_interval(b.y0, b.y1);
        if (has_fixed_t) { a.has_t = true; a.t = Arb(fixed_t); }
        if (has_fixed_m) { a.has_m = true; a.m = Arb(fixed_m); }
        if (has_fixed_n) { a.has_n = true; a.n = Arb(fixed_n); }
        return a;
    }
    Args point_args(double x, double y) const {
        Args a; a.has_x = true; a.has_y = true;
        a.x = Arb(x); a.y = Arb(y);
        if (has_fixed_t) { a.has_t = true; a.t = Arb(fixed_t); }
        if (has_fixed_m) { a.has_m = true; a.m = Arb(fixed_m); }
        if (has_fixed_n) { a.has_n = true; a.n = Arb(fixed_n); }
        return a;
    }
    Tri eval_at(const Expr &e, const Args &a) { ++eval_count; return eval_bool(e, a); }

    Box world_box(int j0, int j1, int i0, int i1) const {
        Box b;
        b.x0 = xmin + dx * j0 + xoff; b.x1 = xmin + dx * j1 + xoff;
        b.y1 = ymax - dy * i0 - yoff; b.y0 = ymax - dy * i1 - yoff;
        return b;
    }

    void mark_rect(int j0, int j1, int i0, int i1, unsigned char val) {
        j0 = std::max(0, j0); i0 = std::max(0, i0);
        j1 = std::min(w, j1); i1 = std::min(h, i1);
        for (int i = i0; i < i1; ++i) {
            unsigned char *row = state.data() + (size_t)i * w;
            for (int j = j0; j < j1; ++j) row[j] = val;
        }
    }

    bool point_true(double x, double y) {
        Args a = point_args(x, y);
        return eval_at(*rel.ast, a) == TRI_TRUE;
    }

    // Sign of L-R at a point; 0 if not strictly one sign or undefined.
    int eq_sign(const Expr &eq, double x, double y) {
        Args a = point_args(x, y);
        IVal l = eval_real(*eq.args[0], a), r = eval_real(*eq.args[1], a);
        if (l.def != DEF_FULL || r.def != DEF_FULL) return 0;
        Arb diff; arb_sub(diff.raw(), l.a.raw(), r.a.raw(), PREC);
        if (!arb_valid(diff.raw())) return 0;
        Arb zero(0.0);
        if (arb_lt_all(diff.raw(), zero.raw())) return -1;
        if (arb_gt_all(diff.raw(), zero.raw())) return 1;
        return 0;
    }

    bool signs_at_points(const Expr &eq, const Box &b) {
        double mx = 0.5 * (b.x0 + b.x1), my = 0.5 * (b.y0 + b.y1);
        double pts[5][2] = {
            {b.x0, b.y0}, {b.x1, b.y0}, {b.x0, b.y1}, {b.x1, b.y1}, {mx, my}
        };
        bool neg = false, pos = false;
        for (auto &p : pts) {
            int s = eq_sign(eq, p[0], p[1]);
            if (s < 0) neg = true; else if (s > 0) pos = true;
            if (neg && pos) return true;
        }
        return false;
    }

    bool check_ivt(const Expr &e, const Box &b) {
        Args ba = box_args(b);
        if (e.op == Op::Or) return check_ivt(*e.args[0], b) || check_ivt(*e.args[1], b);
        if (e.op == Op::If) {
            Tri c = eval_at(*e.args[0], ba);
            if (c == TRI_TRUE) return check_ivt(*e.args[1], b);
            if (c == TRI_FALSE) return check_ivt(*e.args[2], b);
            return false;
        }
        if (e.op == Op::Eq) {
            if (!continuous_on_box(*e.args[0], ba) || !continuous_on_box(*e.args[1], ba)) return false;
            return signs_at_points(e, b);
        }
        if (e.op == Op::And) {
            std::vector<const Expr *> cs = flatten_and(e);
            for (size_t i = 0; i < cs.size(); ++i) {
                if (cs[i]->op != Op::Eq) continue;
                if (!continuous_on_box(*cs[i]->args[0], ba) || !continuous_on_box(*cs[i]->args[1], ba)) continue;
                bool others_true = true;
                for (size_t k = 0; k < cs.size(); ++k) {
                    if (k == i) continue;
                    if (eval_at(*cs[k], ba) != TRI_TRUE) { others_true = false; break; }
                }
                if (others_true && signs_at_points(*cs[i], b)) return true;
            }
            return false;
        }
        return false;
    }

    bool sample_true_or_ivt(const Box &b) {
        // For a plain equation, the corner sign test is cheaper than testing the
        // center point, so try the IVT first.
        if (rel.ast->op == Op::Eq && check_ivt(*rel.ast, b)) return true;
        if (point_true(0.5 * (b.x0 + b.x1), 0.5 * (b.y0 + b.y1))) return true;
        if (rel.ast->op != Op::Eq && check_ivt(*rel.ast, b)) return true;
        return false;
    }

    void pass1(int j0, int j1, int i0, int i1) {
        if (expired()) return;
        Box b = world_box(j0, j1, i0, i1);
        Tri t = eval_at(*rel.ast, box_args(b));
        if (t == TRI_TRUE) { mark_rect(j0, j1, i0, i1, 1); return; }
        if (t == TRI_FALSE) { mark_rect(j0, j1, i0, i1, 2); return; }
        if (j1 - j0 == 1 && i1 - i0 == 1) { pending.push_back({j0, i0}); return; }
        if (j1 - j0 >= i1 - i0 && j1 - j0 > 1) {
            int jm = (j0 + j1) / 2;
            pass1(j0, jm, i0, i1); pass1(jm, j1, i0, i1);
        } else {
            int im = (i0 + i1) / 2;
            pass1(j0, j1, i0, im); pass1(j0, j1, im, i1);
        }
    }

    // Returns 0 = no solution in box, 1 = solution found, 2 = unresolved.
    int refine_box(const Box &b, int depth, bool known_uncertain = false) {
        if (expired()) return 2;
        if (++nodes_used > max_nodes) return 2;
        if (!known_uncertain) {
            Tri t = eval_at(*rel.ast, box_args(b));
            if (t == TRI_TRUE) return 1;
            if (t == TRI_FALSE) return 0;
        }
        if (sample_true_or_ivt(b)) return 1;
        if (depth >= MAX_DEPTH) return 2;
        // Use an asymmetric split so that domain boundaries at simple coordinates (for
        // example x = 0) do not coincide with the split line of every nested box.
        double xm = b.x0 + 0.47 * (b.x1 - b.x0), ym = b.y0 + 0.47 * (b.y1 - b.y0);
        if (xm == b.x0 || xm == b.x1 || ym == b.y0 || ym == b.y1) return 2;
        Box q[4] = {
            {b.x0, xm, b.y0, ym}, {xm, b.x1, b.y0, ym},
            {b.x0, xm, ym, b.y1}, {xm, b.x1, ym, b.y1}
        };
        int unc = 0;
        for (int k = 0; k < 4; ++k) {
            int r = refine_box(q[k], depth + 1);
            if (r == 1) return 1;
            if (r == 2) { unc = 2; if (timed_out) return 2; }
        }
        return unc;
    }

    void refine_pixel(int j, int i) {
        Box b = world_box(j, j + 1, i, i + 1);
        size_t idx = (size_t)i * w + j;
        if (explicit_f) {
            Args ba = box_args(b);
            IVal fv = eval_real(*explicit_f, ba);
            ++eval_count;
            if (fv.def == DEF_NONE) { state[idx] = 2; return; }
            if (fv.def == DEF_PARTIAL) {
                double ylo, yhi; bounds_d(fv.a.raw(), ylo, yhi);
                // A genuine interior pole/domain singularity gives a two-sided
                // unbounded value range. Do not spend the per-pixel budget
                // subdividing it forever: leave the pixel undecided.
                if (std::isnan(ylo) || std::isnan(yhi) || (ylo <= -1e150 && yhi >= 1e150)) { state[idx] = 0; return; }
                // One-sided vertical asymptotes: fill the pixels between the
                // finite bound and the divergence, matching the reference
                // renderer's treatment of such columns.
                if ((yhi >= 1e150 || ylo <= -1e150) && !(yhi < b.y0 || ylo > b.y1)) {
                    state[idx] = 1; return;
                }
            }
        }
        nodes_used = 0;
        int r = refine_box(b, 0, true);
        if (r == 1) state[idx] = 1;
        else if (r == 0) state[idx] = 2;
        else {
            state[idx] = 0; unresolved.push_back({j, i});
        }
    }

    void run(RenderResult &res) {
        pass1(0, w, 0, h);
        if (!timed_out) {
            for (auto &p : pending) {
                if (expired()) break;
                refine_pixel(p.first, p.second);
            }
        }
        // Cheap relations usually finish the first pixel pass in a few
        // milliseconds. Give their few remaining boundary pixels a larger
        // refinement budget (and a short secondary deadline) so isolated
        // origin/pole/tangent pixels can still be resolved. Expensive
        // relations keep the smaller budget and stay well inside their
        // overall time limit.
        if (!timed_out && !unresolved.empty()) {
            auto now = Clock::now();
            double elapsed = std::chrono::duration<double, std::milli>(now - start_time).count();
            double allowance = std::min(100.0, 0.05 * (double)timeout_ms);
            if (elapsed < allowance) {
                auto second_deadline = std::min(deadline, now + std::chrono::milliseconds((long long)std::max(10.0, 0.25 * (double)timeout_ms)));
                max_nodes = 256;
                for (auto &p : unresolved) {
                    if (Clock::now() >= second_deadline) break;
                    nodes_used = 0;
                    Box b = world_box(p.first, p.first + 1, p.second, p.second + 1);
                    int r = refine_box(b, 0);
                    size_t idx = (size_t)p.second * w + p.first;
                    if (r == 1) state[idx] = 1;
                    else if (r == 0) state[idx] = 2;
                    else state[idx] = 0;
                }
                max_nodes = MAX_NODES_PER_PIXEL;
            }
        }
        int nt = 0, nf = 0, nu = 0;
        for (unsigned char s : state) { if (s == 1) ++nt; else if (s == 2) ++nf; else ++nu; }
        res.width = w; res.height = h;
        res.pixels = w * h; res.pixels_true = nt; res.pixels_uncertain = nu;
        res.pixels_complete = nt + nf;
        res.complete = (nu == 0);
        res.eval_count = eval_count;
        res.timed_out = timed_out;
        res.type = relation_type_name(rel.type);
        res.rgba.assign((size_t)w * h * 4, 0);
        for (int i = 0; i < h; ++i) for (int j = 0; j < w; ++j) {
            unsigned char s = state[(size_t)i * w + j];
            size_t p = ((size_t)i * w + j) * 4;
            if (s == 1) { res.rgba[p] = 0; res.rgba[p+1] = 0; res.rgba[p+2] = 0; res.rgba[p+3] = 255; }
            else if (s == 0) { res.rgba[p] = 0; res.rgba[p+1] = 0; res.rgba[p+2] = 0; res.rgba[p+3] = 105; }
        }
    }
};

struct ParametricRenderer {
    Relation &rel;
    const RenderOptions &opt;
    int w = 0, h = 0;
    double xmin = 0, xmax = 0, ymin = 0, ymax = 0;
    uint64_t eval_count = 0;
    bool timed_out = false;
    Clock::time_point deadline;
    // 0 = uncertain, 1 = true, 2 = false
    std::vector<unsigned char> state;
    bool has_m = false, has_n = false, has_t = true;
    double m_lo = 0, m_hi = 0, n_lo = 0, n_hi = 0;

    ParametricRenderer(Relation &r, const RenderOptions &o) : rel(r), opt(o) {
        w = o.width; h = o.height; xmin = o.xmin; xmax = o.xmax; ymin = o.ymin; ymax = o.ymax;
        state.assign((size_t)w * (size_t)h, 2);
        int ms = o.timeout_ms > 0 ? o.timeout_ms : 2000;
        deadline = Clock::now() + std::chrono::milliseconds(ms);
        has_m = r.has_m; has_n = r.has_n;
        m_lo = r.m_min; m_hi = r.m_max; n_lo = r.n_min; n_hi = r.n_max;
        has_t = expr_contains_var(*rel.fx, VarId::T) || expr_contains_var(*rel.fy, VarId::T) ||
                (rel.predicate && expr_contains_var(*rel.predicate, VarId::T));
    }
    bool expired() { if (timed_out) return true; if (Clock::now() >= deadline) { timed_out = true; return true; } return false; }

    void mark_pixels(double x0, double x1, double y0, double y1, unsigned char val) {
        x0 = std::max(x0, xmin); x1 = std::min(x1, xmax); y0 = std::max(y0, ymin); y1 = std::min(y1, ymax);
        if (!(x0 <= x1 && y0 <= y1)) return;
        double dx = (xmax - xmin) / w, dy = (ymax - ymin) / h;
        int j0 = (int)std::floor((x0 - xmin) / dx); int j1 = (int)std::floor((x1 - xmin) / dx);
        int i0 = (int)std::floor((ymax - y1) / dy); int i1 = (int)std::floor((ymax - y0) / dy);
        j0 = std::max(0, std::min(w - 1, j0)); j1 = std::max(0, std::min(w - 1, j1));
        i0 = std::max(0, std::min(h - 1, i0)); i1 = std::max(0, std::min(h - 1, i1));
        for (int i = i0; i <= i1; ++i) for (int j = j0; j <= j1; ++j) {
            unsigned char &s = state[(size_t)i * w + j];
            if (val == 1) s = 1;
            else if (val == 0 && s != 1) s = 0;
        }
    }

    // ---- integer parameter subdivision (upstream block.rs) ----
    static double subdiv_point_int(double a, double b) {
        if (a == -INFINITY) {
            if (b < 0.0) return std::max(2.0 * b, -std::numeric_limits<double>::max());
            if (b == 0.0) return -1.0;
            return 0.0;
        }
        if (b == INFINITY) {
            if (a < 0.0) return 0.0;
            if (a == 0.0) return 1.0;
            return std::min(2.0 * a, std::numeric_limits<double>::max());
        }
        return std::round(0.5 * (a + b));
    }
    static bool int_subdivisible(double a, double b) {
        double mid = subdiv_point_int(a, b);
        return a != mid && b != mid;
    }
    static std::vector<std::pair<double, double>> subdivide0_int(double a, double b) {
        std::vector<std::pair<double, double>> out;
        auto push = [&](double l, double h) {
            if (!std::isfinite(l) || !std::isfinite(h)) return;
            if (!(l <= h)) return;
            if (h - l == 1.0) return;
            if (!out.empty() && out.back().first == l && out.back().second == h) return;
            out.push_back({l, h});
        };
        push(a, a); push(a, b); push(b, b);
        if (out.empty()) out.push_back({0.0, 0.0});
        return out;
    }
    static std::vector<std::pair<double, double>> subdivide1_int(double a, double b) {
        double mid = subdiv_point_int(a, b);
        std::vector<std::pair<double, double>> out;
        auto push = [&](double l, double h) {
            double wd = h - l;
            if (wd == 1.0) return;
            if (wd == 2.0 && int_subdivisible(l, h)) { double mm = 0.5 * (l + h); out.push_back({mm, mm}); return; }
            out.push_back({l, h});
        };
        push(a, mid); push(mid, mid); push(mid, b);
        return out;
    }

    struct Block { double ml, mh, nl, nh, tl, th; int depth; };
    std::vector<Block> stack;

    void process(const Block &b) {
        if (expired()) return;
        Args args;
        if (has_t) { args.has_t = true; args.t = make_interval(b.tl, b.th); }
        if (has_m) { args.has_m = true; args.m = make_interval(b.ml, b.mh); }
        if (has_n) { args.has_n = true; args.n = make_interval(b.nl, b.nh); }
        Tri pred = TRI_TRUE;
        if (rel.predicate) { ++eval_count; pred = eval_bool(*rel.predicate, args); if (pred == TRI_FALSE) return; }
        ++eval_count;
        IVal xv, yv;
        if (rel.fx->op == Op::Re && rel.fy->op == Op::Im &&
            rel.fx->args.size() == 1 && rel.fy->args.size() == 1 &&
            expr_structurally_equal(*rel.fx->args[0], *rel.fy->args[0])) {
            CVal z = eval_complex(*rel.fx->args[0], args);
            xv = z.re; yv = z.im;
        } else {
            xv = eval_real(*rel.fx, args);
            yv = eval_real(*rel.fy, args);
        }
        if (xv.def == DEF_NONE || yv.def == DEF_NONE) return;
        if (!arb_valid(xv.a.raw()) || !arb_valid(yv.a.raw())) return;
        double xlo, xhi, ylo, yhi; bounds_d(xv.a.raw(), xlo, xhi); bounds_d(yv.a.raw(), ylo, yhi);
        if (std::isnan(xlo) || std::isnan(xhi) || std::isnan(ylo) || std::isnan(yhi)) return;
        if (xhi < xmin || xlo > xmax || yhi < ymin || ylo > ymax) return;
        double cx0 = std::max(xlo, xmin), cx1 = std::min(xhi, xmax);
        double cy0 = std::max(ylo, ymin), cy1 = std::min(yhi, ymax);
        if (cx0 > cx1 || cy0 > cy1) return;
        double dx = (xmax - xmin) / w, dy = (ymax - ymin) / h;
        int j0 = (int)std::floor((cx0 - xmin) / dx), j1 = (int)std::floor((cx1 - xmin) / dx);
        int i0 = (int)std::floor((ymax - cy1) / dy), i1 = (int)std::floor((ymax - cy0) / dy);
        j0 = std::max(0, std::min(w - 1, j0)); j1 = std::max(0, std::min(w - 1, j1));
        i0 = std::max(0, std::min(h - 1, i0)); i1 = std::max(0, std::min(h - 1, i1));
        bool single_pixel = (j0 == j1 && i0 == i1);
        long long area = (long long)(j1 - j0 + 1) * (i1 - i0 + 1);
        double width = b.th - b.tl;
        bool tiny = !(width > 1e-13 * (1.0 + std::fabs(b.tl) + std::fabs(b.th)));
        bool fixed_params = (!has_m || b.ml == b.mh) && (!has_n || b.nl == b.nh);
        if (single_pixel) { mark_pixels(cx0, cx1, cy0, cy1, pred == TRI_TRUE ? 1 : 0); return; }
        if (fixed_params) {
            if ((area <= 4 && pred == TRI_TRUE) || (area <= 4 && (b.depth >= 20 || tiny))) {
                mark_pixels(cx0, cx1, cy0, cy1, pred == TRI_TRUE ? 1 : 0); return;
            }
            if (b.depth >= 60 || tiny) { if (area <= 4096) mark_pixels(cx0, cx1, cy0, cy1, 0); return; }
        }
        // Subdivide the integer parameters first, then the real parameter t.
        if (has_m && b.ml != b.mh) {
            for (auto &s : subdivide1_int(b.ml, b.mh)) stack.push_back({s.first, s.second, b.nl, b.nh, b.tl, b.th, b.depth + 1});
            return;
        }
        if (has_n && b.nl != b.nh) {
            for (auto &s : subdivide1_int(b.nl, b.nh)) stack.push_back({b.ml, b.mh, s.first, s.second, b.tl, b.th, b.depth + 1});
            return;
        }
        if (!has_t) {
            if (area <= 4096) mark_pixels(cx0, cx1, cy0, cy1, 0);
            return;
        }
        if (b.depth >= 60 || tiny) { if (area <= 4096) mark_pixels(cx0, cx1, cy0, cy1, 0); return; }
        double mid = 0.5 * (b.tl + b.th);
        if (!(mid > b.tl && mid < b.th)) { mark_pixels(cx0, cx1, cy0, cy1, 0); return; }
        stack.push_back({b.ml, b.mh, b.nl, b.nh, mid, b.th, b.depth + 1});
        stack.push_back({b.ml, b.mh, b.nl, b.nh, b.tl, mid, b.depth + 1});
    }

    void run(RenderResult &res, double t_min, double t_max, int chunks) {
        if (!(std::isfinite(t_min) && std::isfinite(t_max) && t_max > t_min)) { t_min = 0.0; t_max = 6.283185307179586; }
        if (chunks < 1) chunks = 1;
        if (has_m) {
            if (!std::isfinite(m_lo)) m_lo = std::isfinite(m_hi) ? m_hi - 24.0 : -12.0;
            if (!std::isfinite(m_hi)) m_hi = std::isfinite(m_lo) ? m_lo + 24.0 : 12.0;
        }
        if (has_n) {
            if (!std::isfinite(n_lo)) n_lo = std::isfinite(n_hi) ? n_hi - 24.0 : -12.0;
            if (!std::isfinite(n_hi)) n_hi = std::isfinite(n_lo) ? n_lo + 24.0 : 12.0;
        }
        std::vector<std::pair<double, double>> ms, ns;
        if (has_m) ms = subdivide0_int(m_lo, m_hi); else ms.push_back({0.0, 0.0});
        if (has_n) ns = subdivide0_int(n_lo, n_hi); else ns.push_back({0.0, 0.0});
        for (int k = 0; k < chunks; ++k) {
            if (expired()) break;
            double a = has_t ? t_min + (t_max - t_min) * k / chunks : 0.0;
            double b = has_t ? t_min + (t_max - t_min) * (k + 1) / chunks : 0.0;
            for (auto &mm : ms) for (auto &nn : ns) {
                stack.clear();
                stack.push_back({mm.first, mm.second, nn.first, nn.second, a, b, 0});
                while (!stack.empty()) {
                    if (expired()) { stack.clear(); break; }
                    Block cur = stack.back(); stack.pop_back();
                    process(cur);
                }
            }
        }
        int nt = 0, nf = 0, nu = 0;
        for (unsigned char s : state) { if (s == 1) ++nt; else if (s == 2) ++nf; else ++nu; }
        res.width = w; res.height = h; res.pixels = w * h; res.pixels_true = nt; res.pixels_uncertain = nu;
        res.pixels_complete = nt + nf; res.complete = !timed_out; res.eval_count = eval_count;
        res.timed_out = timed_out; res.type = relation_type_name(rel.type);
        res.t_min = t_min; res.t_max = t_max;
        res.rgba.assign((size_t)w * h * 4, 0);
        for (int i = 0; i < h; ++i) for (int j = 0; j < w; ++j) {
            unsigned char s = state[(size_t)i * w + j];
            size_t p = ((size_t)i * w + j) * 4;
            if (s == 1) { res.rgba[p+3] = 255; }
            else if (s == 0) { res.rgba[p+3] = 105; }
        }
    }
};

} // namespace

bool encode_png_rgba(const std::vector<unsigned char> &rgba, int w, int h, std::vector<unsigned char> &out) {
    if (w <= 0 || h <= 0 || rgba.size() != (size_t)w * h * 4) return false;
    std::vector<unsigned char> raw; raw.reserve((size_t)h * (1 + (size_t)w * 4));
    for (int i = 0; i < h; ++i) {
        raw.push_back(0);
        const unsigned char *row = rgba.data() + (size_t)i * w * 4;
        raw.insert(raw.end(), row, row + (size_t)w * 4);
    }
    uLongf destLen = compressBound((uLong)raw.size());
    std::vector<unsigned char> comp(destLen);
    if (compress2(comp.data(), &destLen, raw.data(), (uLong)raw.size(), Z_BEST_SPEED) != Z_OK) return false;
    comp.resize(destLen);
    out.clear();
    static const unsigned char sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    out.insert(out.end(), sig, sig + 8);
    std::vector<unsigned char> ihdr; put_be32(ihdr, (uint32_t)w); put_be32(ihdr, (uint32_t)h);
    ihdr.push_back(8); ihdr.push_back(6); ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    add_chunk(out, "IHDR", ihdr.data(), ihdr.size());
    add_chunk(out, "IDAT", comp.data(), comp.size());
    add_chunk(out, "IEND", nullptr, 0);
    return true;
}

bool render_relation(Relation &rel, const RenderOptions &opts, RenderResult &out) {
    if (!(opts.xmin < opts.xmax) || !(opts.ymin < opts.ymax) || !std::isfinite(opts.xmin) || !std::isfinite(opts.xmax) || !std::isfinite(opts.ymin) || !std::isfinite(opts.ymax)) return false;
    if (opts.width <= 0 || opts.height <= 0) return false;
    auto start = Clock::now();
    int ssaa = std::max(1, std::min(4, opts.ssaa));
    RenderOptions o = opts;
    o.width = opts.width * ssaa; o.height = opts.height * ssaa;
    if ((long long)o.width * o.height > 16LL * 1024 * 1024) { ssaa = 1; o.width = opts.width; o.height = opts.height; }
    int threads = std::max(1, std::min(32, opts.threads));
    RenderResult hi;
    if (rel.type == RelationType::Parametric) {
        infer_parametric_t_range(rel, o.xmin, o.xmax, o.ymin, o.ymax);
        if (!(std::isfinite(rel.t_min) && std::isfinite(rel.t_max) && rel.t_max > rel.t_min)) {
            rel.t_min = 0.0; rel.t_max = 6.283185307179586;
        }
        long long px = (long long)o.width * o.height;
        if (threads > 1 && px >= 4096) {
            const int total_chunks = 128;
            if (threads > total_chunks) threads = total_chunks;
            std::vector<RenderResult> parts(threads);
            std::vector<std::thread> workers;
            workers.reserve(threads);
            for (int t = 0; t < threads; ++t) {
                int c0 = total_chunks * t / threads, c1 = total_chunks * (t + 1) / threads;
                double ta = rel.t_min + (rel.t_max - rel.t_min) * c0 / total_chunks;
                double tb = rel.t_min + (rel.t_max - rel.t_min) * c1 / total_chunks;
                workers.emplace_back([&, t, ta, tb, c1, c0]() {
                    ParametricRenderer r(rel, o);
                    r.run(parts[t], ta, tb, c1 - c0);
                });
            }
            for (auto &th : workers) th.join();
            size_t np = (size_t)o.width * o.height;
            hi.width = o.width; hi.height = o.height; hi.pixels = (int)np;
            hi.rgba.assign(np * 4, 0);
            hi.eval_count = 0; hi.timed_out = false;
            for (int t = 0; t < threads; ++t) {
                hi.eval_count += parts[t].eval_count;
                hi.timed_out = hi.timed_out || parts[t].timed_out;
                for (size_t p = 0; p < np; ++p) {
                    unsigned char a = parts[t].rgba[p * 4 + 3];
                    if (a > hi.rgba[p * 4 + 3]) hi.rgba[p * 4 + 3] = a;
                }
            }
            int nt = 0, nu = 0;
            for (size_t p = 0; p < np; ++p) {
                unsigned char a = hi.rgba[p * 4 + 3];
                if (a == 255) ++nt; else if (a == 105) ++nu;
            }
            hi.pixels_true = nt; hi.pixels_uncertain = nu;
            hi.pixels_complete = (int)np - nu;
            hi.complete = !hi.timed_out;
            hi.type = relation_type_name(rel.type);
            hi.t_min = rel.t_min; hi.t_max = rel.t_max;
            hi.threads_used = threads;
        } else {
            ParametricRenderer r(rel, o);
            r.run(hi, rel.t_min, rel.t_max, 128);
            hi.threads_used = 1;
        }
    } else if (rel.ast && (expr_contains_var(*rel.ast, VarId::T) || expr_contains_var(*rel.ast, VarId::M) || expr_contains_var(*rel.ast, VarId::N))) {
        // Implicit relation with free parameters (existential projection).
        // Integer parameters m/n enumerate the inferred finite integer domain
        // and each fixed assignment is rendered as an ordinary implicit
        // relation; the masks are unioned. Real t is sampled (or converted to
        // a parametric relation earlier by the parser when possible).
        bool has_t = expr_contains_var(*rel.ast, VarId::T);
        bool has_m = expr_contains_var(*rel.ast, VarId::M);
        bool has_n = expr_contains_var(*rel.ast, VarId::N);
        double t_min = -10.0, t_max = 10.0;
        int m_min = 0, m_max = 0, n_min = 0, n_max = 0;
        infer_implicit_param_info(rel, o.xmin, o.xmax, o.ymin, o.ymax, t_min, t_max, m_min, m_max, n_min, n_max);
        if (!has_m) { m_min = m_max = 0; }
        if (!has_n) { n_min = n_max = 0; }
        if (!(std::isfinite(t_min) && std::isfinite(t_max) && t_max > t_min)) { t_min = -10.0; t_max = 10.0; }
        // Keep the enumeration bounded even for unconstrained integer params.
        if (m_max - m_min > 64) { m_min = std::max(m_min, -32); m_max = std::min(m_max, 32); }
        if (n_max - n_min > 64) { n_min = std::max(n_min, -32); n_max = std::min(n_max, 32); }
        long long combos = (long long)(m_max - m_min + 1) * (long long)(n_max - n_min + 1);
        int t_samples = has_t ? (combos > 64 ? 8 : 64) : 1;
        if (combos * t_samples > 8192) t_samples = std::max(1, (int)(8192 / std::max(1LL, combos)));
        double total_ms = o.timeout_ms > 0 ? o.timeout_ms : 2000;
        auto deadline = Clock::now() + std::chrono::milliseconds((long long)total_ms);
        RenderResult acc; bool timed_out = false; uint64_t evals = 0;
        size_t np = (size_t)o.width * (size_t)o.height;
        for (int mi = m_min; mi <= m_max && !timed_out; ++mi) {
            for (int ni = n_min; ni <= n_max && !timed_out; ++ni) {
                for (int ti = 0; ti < t_samples && !timed_out; ++ti) {
                    auto now = Clock::now();
                    if (now >= deadline) { timed_out = true; break; }
                    int rem = (int)std::max(1.0, std::chrono::duration<double, std::milli>(deadline - now).count());
                    RenderOptions sub = o; sub.threads = 1; sub.timeout_ms = rem;
                    double tv = has_t ? t_min + (t_max - t_min) * ((double)ti + 0.5) / (double)t_samples : 0.0;
                    ImplicitRenderer r(rel, sub, has_t, tv, has_m, (double)mi, has_n, (double)ni);
                    RenderResult part; r.run(part);
                    evals += part.eval_count;
                    if (part.timed_out) timed_out = true;
                    if (acc.rgba.empty()) {
                        acc.rgba = std::move(part.rgba);
                    } else if (part.rgba.size() == acc.rgba.size()) {
                        for (size_t p = 0; p < np; ++p) {
                            unsigned char &a = acc.rgba[p * 4 + 3];
                            unsigned char b = part.rgba[p * 4 + 3];
                            if (b > a) a = b;
                        }
                    }
                }
            }
        }
        if (acc.rgba.empty()) acc.rgba.assign(np * 4, 0);
        int nt = 0, nu = 0;
        for (size_t p = 0; p < np; ++p) {
            unsigned char a = acc.rgba[p * 4 + 3];
            if (a == 255) ++nt; else if (a == 105) ++nu;
        }
        acc.width = o.width; acc.height = o.height; acc.pixels = (int)np;
        acc.pixels_true = nt; acc.pixels_uncertain = nu;
        acc.pixels_complete = (int)np - nu;
        acc.complete = (nu == 0) && !timed_out;
        acc.eval_count = evals; acc.timed_out = timed_out;
        acc.type = relation_type_name(rel.type);
        acc.t_min = t_min; acc.t_max = t_max; acc.threads_used = 1;
        hi = std::move(acc);
    } else {
        long long px = (long long)o.width * o.height;
        if (threads > 1 && o.height >= threads * 4 && px >= 4096) {
            int strips = std::min(threads, o.height / 4);
            if (strips < 1) strips = 1;
            std::vector<RenderResult> parts(strips);
            std::vector<std::pair<int, int>> ranges(strips);
            std::vector<std::thread> workers;
            workers.reserve(strips);
            double rowH = (o.ymax - o.ymin) / o.height;
            int row = 0;
            for (int s = 0; s < strips; ++s) {
                int rows = o.height / strips + (s < o.height % strips ? 1 : 0);
                ranges[s] = {row, row + rows};
                int i0 = row, i1 = row + rows;
                row = i1;
                workers.emplace_back([&, s, i0, i1]() {
                    RenderOptions sub = o;
                    sub.height = i1 - i0;
                    sub.threads = 1;
                    sub.ymax = o.ymax - rowH * i0;
                    sub.ymin = o.ymax - rowH * i1;
                    ImplicitRenderer r(rel, sub);
                    r.run(parts[s]);
                });
            }
            for (auto &th : workers) th.join();
            hi.width = o.width; hi.height = o.height; hi.pixels = o.width * o.height;
            hi.rgba.assign((size_t)o.width * o.height * 4, 0);
            hi.eval_count = 0; hi.pixels_true = 0; hi.pixels_complete = 0;
            hi.pixels_uncertain = 0; hi.timed_out = false;
            for (int s = 0; s < strips; ++s) {
                int i0 = ranges[s].first, rows = ranges[s].second - i0;
                const auto &pr = parts[s];
                if ((int)pr.rgba.size() == o.width * rows * 4) {
                    std::copy(pr.rgba.begin(), pr.rgba.end(), hi.rgba.begin() + (size_t)i0 * o.width * 4);
                }
                hi.eval_count += pr.eval_count;
                hi.pixels_true += pr.pixels_true;
                hi.pixels_complete += pr.pixels_complete;
                hi.pixels_uncertain += pr.pixels_uncertain;
                hi.timed_out = hi.timed_out || pr.timed_out;
            }
            hi.complete = (hi.pixels_uncertain == 0) && !hi.timed_out;
            hi.type = relation_type_name(rel.type);
            hi.threads_used = strips;
        } else {
            ImplicitRenderer r(rel, o);
            r.run(hi);
            hi.threads_used = 1;
        }
    }
    out = std::move(hi);
    if (ssaa > 1) {
        int w = opts.width, h = opts.height;
        std::vector<unsigned char> lo((size_t)w * h * 4, 0);
        for (int i = 0; i < h; ++i) for (int j = 0; j < w; ++j) {
            int sum = 0;
            for (int di = 0; di < ssaa; ++di) for (int dj = 0; dj < ssaa; ++dj) {
                int si = i * ssaa + di, sj = j * ssaa + dj;
                sum += out.rgba[((size_t)si * out.width + sj) * 4 + 3];
            }
            int a = sum / (ssaa * ssaa);
            size_t p = ((size_t)i * w + j) * 4;
            lo[p+3] = (unsigned char)std::min(255, a);
        }
        out.rgba.swap(lo); out.width = w; out.height = h; out.pixels = w * h;
    }
    auto end = Clock::now();
    out.time_ms = std::chrono::duration<double, std::milli>(end - start).count();
    return true;
}

/* Upstream `graph` pipeline (rust/src/bin/graph.rs). The ternary image is
   rendered at the supersampled graph size with a padding margin that is later
   consumed by the dilation and by the resampling filter, then dilated, mapped
   to RGB (or LumaA16) and resampled with the Triangle filter. */
static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Parses "#rrggbb", "rrggbb" or "#rgb" into three bytes. */
static bool parse_hex_color(const std::string &s, unsigned char out[3]) {
    std::string v = s;
    if (!v.empty() && v[0] == '#') v.erase(0, 1);
    if (v.size() == 3) {
        std::string e;
        for (char c : v) { e.push_back(c); e.push_back(c); }
        v = e;
    }
    if (v.size() != 6) return false;
    for (int i = 0; i < 3; ++i) {
        const int hi = hex_digit(v[i * 2]), lo = hex_digit(v[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (unsigned char)(hi * 16 + lo);
    }
    return true;
}

bool render_upstream_png(Relation &rel, const RenderOptions &opts, RenderResult &out,
                         std::vector<unsigned char> &png) {
    if (!(opts.xmin < opts.xmax) || !(opts.ymin < opts.ymax) ||
        !std::isfinite(opts.xmin) || !std::isfinite(opts.xmax) ||
        !std::isfinite(opts.ymin) || !std::isfinite(opts.ymax)) return false;
    if (opts.width <= 0 || opts.height <= 0) return false;
    /* Colour selection: the default output is the upstream ternary palette;
       `custom_colors` maps the states onto background/foreground and
       `transparent_bg` produces the RGBA alpha mask used by the web canvas. */
    unsigned char bg_rgb[3] = {255, 255, 255};
    unsigned char fg_rgb[3] = {0, 0, 0};
    const bool transparent = opts.transparent_bg;
    const bool custom = !transparent && opts.custom_colors;
    if (custom && !parse_hex_color(opts.background, bg_rgb)) return false;
    if ((custom || transparent) && !parse_hex_color(opts.foreground, fg_rgb)) return false;
    auto start = Clock::now();

    const int ssaa = opts.ssaa > 0 ? opts.ssaa : 1;
    const double pen = opts.pen_size > 0.0 ? opts.pen_size : 1.0;
    BoolImage user;
    std::string err;
    if (!parse_binary_matrix(opts.dilate, user, err)) return false;
    if (user.w != user.h || user.w % 2 == 0) return false;
    /* Upstream computes `ssaa / 2` with integer division (u32), so with
       ssaa = 1 and pen_size = 1 the radius is 0 and the kernel is 1x1. */
    const double radius = (double)(ssaa / 2) + ssaa * (pen - 1.0) / 2.0;
    const BoolImage kernel = minkowski_sum(disk_matrix(radius), user);
    const int r = ssaa > 1 ? 1 : 0;
    const long long kw = (long long)kernel.w, kh = (long long)kernel.h;

    const long long out_w = (long long)opts.width + opts.pad_left + opts.pad_right;
    const long long out_h = (long long)opts.height + opts.pad_bottom + opts.pad_top;
    const long long raw_w = (long long)ssaa * (out_w + 2 * r) + (kw - 1);
    const long long raw_h = (long long)ssaa * (out_h + 2 * r) + (kh - 1);
    const long long px0 = (long long)ssaa * (opts.pad_left + r) + kw / 2;
    const long long px1 = (long long)ssaa * (opts.pad_right + r) + kw / 2;
    /* The raw image row 0 is ymax (PNG orientation), so `pad_top` extends
       the top of the output and `pad_bottom` the bottom. */
    const long long py0 = (long long)ssaa * (opts.pad_top + r) + kh / 2;
    const long long py1 = (long long)ssaa * (opts.pad_bottom + r) + kh / 2;
    if (out_w < 1 || out_h < 1 || raw_w < 1 || raw_h < 1) return false;
    if (raw_w > 65536 || raw_h > 65536) return false;
    if (raw_w * raw_h > 64LL * 1024 * 1024) return false;
    if (opts.mem_limit_mb > 0 && raw_w * raw_h > (long long)opts.mem_limit_mb * 1024LL * 1024LL) return false;

    /* The bounds cover exactly ssaa * size raw pixels; the margins around them
       are the parts that dilation and resampling need and that get cropped. */
    const double dx = (opts.xmax - opts.xmin) / (double)(ssaa * opts.width);
    const double dy = (opts.ymax - opts.ymin) / (double)(ssaa * opts.height);
    RenderOptions sub = opts;
    sub.width = (int)raw_w; sub.height = (int)raw_h; sub.ssaa = 1;
    sub.xmin = opts.xmin - (double)px0 * dx;
    sub.xmax = opts.xmax + (double)px1 * dx;
    sub.ymin = opts.ymin - (double)py1 * dy;
    sub.ymax = opts.ymax + (double)py0 * dy;
    RenderResult raw;
    if (!render_relation(rel, sub, raw)) return false;
    const size_t np = (size_t)raw_w * (size_t)raw_h;
    if (raw.rgba.size() != np * 4) return false;

    TernaryImage im((std::uint32_t)raw_w, (std::uint32_t)raw_h);
    int n_true = 0, n_uncert = 0;
    for (size_t p = 0; p < np; ++p) {
        const unsigned char a = raw.rgba[p * 4 + 3];
        im.px[p] = a == 255 ? Ternary::True : (a == 0 ? Ternary::False : Ternary::Uncertain);
    }

    const bool identity = kw == 1 && kh == 1;
    /* A pure disk (the default `--dilate`) with a large radius is computed with
       an exact Euclidean distance transform; small kernels use the naive loop. */
    const bool pure_disk = user.w == 1 && user.h == 1 && user.at(0, 0) != 0 && kw > 10;
    PixelIndex tl{0, 0};
    if (pure_disk) {
        dilate_and_crop_disk(im, radius);
    } else if (!identity) {
        tl = dilate_and_crop(im, kernel);
    }
    const int crop_w = (int)(raw_w - (kw - 1));
    const int crop_h = (int)(raw_h - (kh - 1));
    if (crop_w < 1 || crop_h < 1) return false;

    std::vector<unsigned char> rgb;
    std::vector<unsigned short> luma;
    std::vector<unsigned char> alpha8;
    const size_t cn = (size_t)crop_w * (size_t)crop_h;
    if (opts.gray_alpha) luma.assign(cn * 2, 0); else rgb.assign(cn * 3, 0);
    if (transparent) alpha8.assign(cn, 0);
    for (int i = 0; i < crop_h; ++i) {
        for (int j = 0; j < crop_w; ++j) {
            const Ternary t = im.at((std::uint32_t)(tl.x + j), (std::uint32_t)(tl.y + i));
            if (t == Ternary::True) ++n_true; else if (t == Ternary::Uncertain) ++n_uncert;
            const size_t p = (size_t)i * (size_t)crop_w + (size_t)j;
            if (opts.gray_alpha) {
                luma[p * 2 + 0] = 0;
                luma[p * 2 + 1] = (unsigned short)(t == Ternary::True ? 65535
                                                  : t == Ternary::Uncertain ? 32768 : 0);
            } else if (transparent) {
                alpha8[p] = (unsigned char)(t == Ternary::True ? 255 : t == Ternary::Uncertain ? 128 : 0);
                rgb[p * 3 + 0] = fg_rgb[0];
                rgb[p * 3 + 1] = fg_rgb[1];
                rgb[p * 3 + 2] = fg_rgb[2];
            } else if (custom) {
                const bool mid = t == Ternary::Uncertain;
                const unsigned char *c = t == Ternary::True ? fg_rgb : t == Ternary::False ? bg_rgb : nullptr;
                for (int k = 0; k < 3; ++k)
                    rgb[p * 3 + k] = mid ? (unsigned char)(((int)fg_rgb[k] + (int)bg_rgb[k]) / 2) : c[k];
            } else {
                rgb[p * 3 + 0] = (unsigned char)(t == Ternary::True ? 0 : t == Ternary::Uncertain ? 64 : 255);
                rgb[p * 3 + 1] = (unsigned char)(t == Ternary::True ? 0 : t == Ternary::Uncertain ? 128 : 255);
                rgb[p * 3 + 2] = (unsigned char)(t == Ternary::True ? 0 : t == Ternary::Uncertain ? 192 : 255);
            }
        }
    }

    if (crop_w != (int)out_w || crop_h != (int)out_h) {
        const int tw = (int)out_w + 2 * r, th = (int)out_h + 2 * r;
        if (opts.gray_alpha) {
            auto big = resize_triangle_luma_a16(luma, (std::uint32_t)crop_w, (std::uint32_t)crop_h,
                                                (std::uint32_t)tw, (std::uint32_t)th);
            luma = crop_luma_a16(big, (std::uint32_t)tw, (std::uint32_t)th, (std::uint32_t)r,
                                 (std::uint32_t)r, (std::uint32_t)out_w, (std::uint32_t)out_h);
        } else if (transparent) {
            /* The RGB plane is the constant foreground colour, so only the alpha
               plane needs resampling; it is packed into an RGB buffer to reuse
               the Triangle resampler. */
            std::vector<unsigned char> packed(cn * 3, 0);
            for (size_t q = 0; q < cn; ++q) packed[q * 3 + 0] = packed[q * 3 + 1] = packed[q * 3 + 2] = alpha8[q];
            auto big = resize_triangle_rgb8(packed, (std::uint32_t)crop_w, (std::uint32_t)crop_h,
                                            (std::uint32_t)tw, (std::uint32_t)th);
            auto small = crop_rgb8(big, (std::uint32_t)tw, (std::uint32_t)th, (std::uint32_t)r,
                                   (std::uint32_t)r, (std::uint32_t)out_w, (std::uint32_t)out_h);
            alpha8.resize((size_t)out_w * (size_t)out_h);
            for (size_t q = 0; q < alpha8.size(); ++q) alpha8[q] = small[q * 3];
        } else {
            auto big = resize_triangle_rgb8(rgb, (std::uint32_t)crop_w, (std::uint32_t)crop_h,
                                            (std::uint32_t)tw, (std::uint32_t)th);
            rgb = crop_rgb8(big, (std::uint32_t)tw, (std::uint32_t)th, (std::uint32_t)r,
                            (std::uint32_t)r, (std::uint32_t)out_w, (std::uint32_t)out_h);
        }
    }

    if (opts.gray_alpha) {
        if (!encode_png_luma_a16(luma, (std::uint32_t)out_w, (std::uint32_t)out_h, png)) return false;
    } else if (transparent) {
        std::vector<unsigned char> rgba((size_t)out_w * (size_t)out_h * 4, 255);
        for (size_t q = 0; q < alpha8.size(); ++q) {
            rgba[q * 4 + 0] = rgb[q * 3 + 0];
            rgba[q * 4 + 1] = rgb[q * 3 + 1];
            rgba[q * 4 + 2] = rgb[q * 3 + 2];
            rgba[q * 4 + 3] = alpha8[q];
        }
        if (!encode_png_rgba(rgba, (int)out_w, (int)out_h, png)) return false;
    } else {
        if (!encode_png_rgb8(rgb, (std::uint32_t)out_w, (std::uint32_t)out_h, png)) return false;
    }

    out.rgba.assign((size_t)out_w * (size_t)out_h * 4, 255);
    for (size_t p = 0; p < (size_t)out_w * (size_t)out_h; ++p) {
        if (opts.gray_alpha) {
            const unsigned short v = luma[p * 2 + 1];
            out.rgba[p * 4 + 0] = out.rgba[p * 4 + 1] = out.rgba[p * 4 + 2] = (unsigned char)(v / 257);
            out.rgba[p * 4 + 3] = (unsigned char)(luma[p * 2] / 257);
        } else {
            out.rgba[p * 4 + 0] = rgb[p * 3 + 0];
            out.rgba[p * 4 + 1] = rgb[p * 3 + 1];
            out.rgba[p * 4 + 2] = rgb[p * 3 + 2];
        }
    }
    out.width = (int)out_w; out.height = (int)out_h;
    out.pixels = (int)(out_w * out_h);
    out.eval_count = raw.eval_count;
    out.pixels = crop_w * crop_h;
    out.pixels_true = n_true;
    out.pixels_uncertain = n_uncert;
    out.pixels_complete = crop_w * crop_h - n_uncert;
    out.complete = !raw.timed_out;
    out.timed_out = raw.timed_out;
    out.type = raw.type;
    out.t_min = raw.t_min; out.t_max = raw.t_max;
    out.threads_used = raw.threads_used;
    auto end = Clock::now();
    out.time_ms = std::chrono::duration<double, std::milli>(end - start).count();
    return true;
}

} // namespace gp
