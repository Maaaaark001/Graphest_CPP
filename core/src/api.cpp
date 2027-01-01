#include "graphest_core.h"
#include "expr.hpp"
#include "render.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

using namespace gp;

namespace {
constexpr const char *kVersion = "0.6.0";
constexpr const char *kUpstreamCommit = "4e55c288f2b5146403f4eede221bc3711b5c7077";
constexpr const char *kUpstreamVersion = "2.7.0";

char *dup_cstr(const std::string &s) {
    char *p = (char *)std::malloc(s.size() + 1);
    if (!p) return nullptr;
    std::memcpy(p, s.data(), s.size()); p[s.size()] = 0;
    return p;
}

std::string json_escape(const std::string &s) {
    std::string o; o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\b': o += "\\b"; break;
        case '\f': o += "\\f"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", (unsigned)c); o += b; }
            else o.push_back((char)c);
        }
    }
    return o;
}

std::string fmt_double(double v) {
    if (!std::isfinite(v)) return "null";
    std::ostringstream os; os << std::setprecision(15) << v;
    return os.str();
}

gp_result make_error(int st, int en, const std::string &msg) {
    gp_result r{}; r.ok = 0; r.err_start = st; r.err_end = en; r.err_message = dup_cstr(msg); return r;
}

} // namespace

extern "C" {

GP_API gp_result gp_parse(const char *utf8_relation) {
    if (!utf8_relation) return make_error(0, 0, "missing relation");
    Relation rel; ParseError err;
    if (!parse_relation(utf8_relation, rel, err)) return make_error(err.start, err.end, err.message);
    std::string ast = dump_expr(rel.source_ast ? *rel.source_ast : *rel.ast);
    std::string norm = dump_expr(*rel.ast);
    bool vars[7] = {false,false,false,false,false,false,false};
    const Expr &vroot = rel.source_ast ? *rel.source_ast : *rel.ast;
    if (expr_contains_var(vroot, VarId::X)) vars[0] = true;
    if (expr_contains_var(vroot, VarId::Y)) vars[1] = true;
    if (expr_contains_var(vroot, VarId::R)) vars[2] = true;
    if (expr_contains_var(vroot, VarId::Theta)) vars[3] = true;
    if (expr_contains_var(vroot, VarId::T)) vars[4] = true;
    if (expr_contains_var(vroot, VarId::M)) vars[5] = true;
    if (expr_contains_var(vroot, VarId::N)) vars[6] = true;
    std::string js = "{\"ok\":true,\"type\":\"" + std::string(relation_type_name(rel.type)) + "\",\"ast\":\"" + json_escape(ast) + "\",\"normalized\":\"" + json_escape(norm) + "\",\"vars\":[";
    const char *names[7] = {"x","y","r","theta","t","m","n"};
    bool first = true;
    for (int i = 0; i < 7; ++i) if (vars[i]) { if (!first) js += ","; first = false; js += "\""; js += names[i]; js += "\""; }
    js += "]}";
    gp_result r{}; r.ok = 1; r.payload = dup_cstr(js); return r;
}

GP_API gp_result gp_render_png_ex(const char *utf8_relation,
                               double xmin, double xmax, double ymin, double ymax,
                               int width, int height, int ssaa, int threads, int timeout_ms,
                               const char *background, const char *foreground,
                               unsigned char **png_data, size_t *png_len) {
    if (png_data) *png_data = nullptr;
    if (png_len) *png_len = 0;
    if (!utf8_relation) return make_error(0, 0, "missing relation");
    if (!(xmin < xmax) || !(ymin < ymax) || !std::isfinite(xmin) || !std::isfinite(xmax) || !std::isfinite(ymin) || !std::isfinite(ymax))
        return make_error(0, 0, "invalid bounds: require xmin < xmax and ymin < ymax (finite)");
    if (width < 1 || height < 1 || width > 4096 || height > 4096) return make_error(0, 0, "size must be between 1 and 4096");
    if (timeout_ms <= 0) timeout_ms = 2000;
    if (timeout_ms > 60000) timeout_ms = 60000;
    Relation rel; ParseError err;
    if (!parse_relation(utf8_relation, rel, err)) return make_error(err.start, err.end, err.message);
    RenderOptions o; o.xmin = xmin; o.xmax = xmax; o.ymin = ymin; o.ymax = ymax;
    o.width = width; o.height = height; o.ssaa = ssaa; o.threads = threads; o.timeout_ms = timeout_ms;
    /* "transparent" selects the RGBA alpha mask used by the web canvas; any
       other colour string selects a custom ternary palette. */
    if (background) {
        if (std::strcmp(background, "transparent") == 0) o.transparent_bg = true;
        else { o.background = background; o.custom_colors = true; }
    }
    if (foreground) o.foreground = foreground;
    RenderResult res;
    if (!render_relation(rel, o, res)) return make_error(0, 0, "rendering failed");
    std::vector<unsigned char> png;
    if (!encode_png_rgba(res.rgba, res.width, res.height, png)) return make_error(0, 0, "PNG encoding failed");
    unsigned char *buf = (unsigned char *)std::malloc(png.size());
    if (!buf) return make_error(0, 0, "out of memory");
    std::memcpy(buf, png.data(), png.size());
    if (png_data) *png_data = buf;
    if (png_len) *png_len = png.size();
    std::ostringstream js;
    js << "{\"ok\":true,\"type\":\"" << relation_type_name(rel.type) << "\",\"encoder\":\"rgba-alpha\","
       << "\"eval_count\":" << res.eval_count << ",\"pixels\":" << res.pixels
       << ",\"pixels_complete\":" << res.pixels_complete << ",\"pixels_true\":" << res.pixels_true
       << ",\"pixels_uncertain\":" << res.pixels_uncertain << ",\"complete\":" << (res.complete ? "true" : "false")
       << ",\"timed_out\":" << (res.timed_out ? "true" : "false")
       << ",\"time_ms\":" << fmt_double(res.time_ms) << ",\"width\":" << res.width << ",\"height\":" << res.height
       << ",\"threads\":" << res.threads_used
       << ",\"t_min\":" << fmt_double(res.t_min) << ",\"t_max\":" << fmt_double(res.t_max) << "}";
    gp_result r{}; r.ok = 1; r.payload = dup_cstr(js.str()); return r;
}


GP_API gp_result gp_render_png_v2(const char *utf8_relation,
                               double xmin, double xmax, double ymin, double ymax,
                               int width, int height, int ssaa, int threads, int timeout_ms,
                               const char *background, const char *foreground,
                               double pen_size, const char *dilate,
                               int pad_bottom, int pad_left, int pad_right, int pad_top,
                               int gray_alpha, int mem_limit_mb,
                               unsigned char **png_data, size_t *png_len) {
    if (png_data) *png_data = nullptr;
    if (png_len) *png_len = 0;
    if (!utf8_relation) return make_error(0, 0, "missing relation");
    if (!(xmin < xmax) || !(ymin < ymax) || !std::isfinite(xmin) || !std::isfinite(xmax) || !std::isfinite(ymin) || !std::isfinite(ymax))
        return make_error(0, 0, "invalid bounds: require xmin < xmax and ymin < ymax (finite)");
    if (width < 1 || height < 1 || width > 4096 || height > 4096) return make_error(0, 0, "size must be between 1 and 4096");
    if (ssaa < 1 || ssaa > 64) return make_error(0, 0, "ssaa must be between 1 and 64");
    if (pen_size <= 0.0 || pen_size > 1024.0) return make_error(0, 0, "pen size must be in (0, 1024]");
    if (pad_bottom < 0 || pad_left < 0 || pad_right < 0 || pad_top < 0)
        return make_error(0, 0, "paddings must be non-negative");
    if (timeout_ms <= 0) timeout_ms = 2000;
    if (timeout_ms > 60000) timeout_ms = 60000;
    Relation rel; ParseError err;
    if (!parse_relation(utf8_relation, rel, err)) return make_error(err.start, err.end, err.message);
    RenderOptions o;
    o.xmin = xmin; o.xmax = xmax; o.ymin = ymin; o.ymax = ymax;
    o.width = width; o.height = height; o.ssaa = ssaa; o.threads = threads; o.timeout_ms = timeout_ms;
    if (background) {
        if (std::strcmp(background, "transparent") == 0) o.transparent_bg = true;
        else { o.background = background; o.custom_colors = true; }
    }
    if (foreground) { o.foreground = foreground; o.custom_colors = true; }
    o.pen_size = pen_size;
    if (dilate && *dilate) o.dilate = dilate;
    o.pad_bottom = pad_bottom; o.pad_left = pad_left; o.pad_right = pad_right; o.pad_top = pad_top;
    o.gray_alpha = gray_alpha != 0;
    if (mem_limit_mb > 0) o.mem_limit_mb = mem_limit_mb;
    RenderResult res;
    std::vector<unsigned char> png;
    if (!render_upstream_png(rel, o, res, png)) return make_error(0, 0, "rendering failed");
    unsigned char *buf = (unsigned char *)std::malloc(png.size());
    if (!buf) return make_error(0, 0, "out of memory");
    std::memcpy(buf, png.data(), png.size());
    if (png_data) *png_data = buf;
    if (png_len) *png_len = png.size();
    std::ostringstream js;
    js << "{\"ok\":true,\"type\":\"" << relation_type_name(rel.type) << "\",\"encoder\":\""
       << (o.gray_alpha ? "luma-a16" : (o.transparent_bg ? "rgba-alpha" : "rgb8")) << "\","
       << "\"eval_count\":" << res.eval_count << ",\"pixels\":" << res.pixels
       << ",\"pixels_complete\":" << res.pixels_complete << ",\"pixels_true\":" << res.pixels_true
       << ",\"pixels_uncertain\":" << res.pixels_uncertain << ",\"complete\":" << (res.complete ? "true" : "false")
       << ",\"timed_out\":" << (res.timed_out ? "true" : "false")
       << ",\"time_ms\":" << fmt_double(res.time_ms) << ",\"width\":" << res.width << ",\"height\":" << res.height
       << ",\"threads\":" << res.threads_used
       << ",\"t_min\":" << fmt_double(res.t_min) << ",\"t_max\":" << fmt_double(res.t_max) << "}";
    gp_result r{}; r.ok = 1; r.payload = dup_cstr(js.str()); return r;
}

GP_API void gp_free(void *p) { std::free(p); }
GP_API gp_result gp_render_png(const char *utf8_relation,
                               double xmin, double xmax, double ymin, double ymax,
                               int width, int height, int ssaa, int timeout_ms,
                               const char *background, const char *foreground,
                               unsigned char **png_data, size_t *png_len) {
    return gp_render_png_ex(utf8_relation, xmin, xmax, ymin, ymax, width, height, ssaa, 1, timeout_ms,
                            background, foreground, png_data, png_len);
}
GP_API void gp_free_png(unsigned char *p) { std::free(p); }
GP_API const char *gp_version(void) { return kVersion; }
GP_API const char *gp_upstream_commit(void) { return kUpstreamCommit; }
GP_API const char *gp_upstream_version(void) { return kUpstreamVersion; }

// Debug helper used by the parity tooling: evaluates an expression with its
// variables bound to intervals and reports the decoration and the enclosure.
// `mask` bit 0 binds x to [xlo, xhi], bit 1 binds y to [ylo, yhi].
GP_API void gp_eval_probe(const char *utf8_expr, int mask,
                          double xlo, double xhi, double ylo, double yhi,
                          int *def, double *lo, double *hi) {
    if (def) *def = DEF_NONE;
    if (lo) *lo = 0.0;
    if (hi) *hi = 0.0;
    ExprPtr e; ParseError err;
    if (!parse_expression_only(utf8_expr, e, err)) return;
    Args args;
    if (mask & 1) { args.has_x = true; args.x = make_interval(xlo, xhi); }
    if (mask & 2) { args.has_y = true; args.y = make_interval(ylo, yhi); }
    IVal v = eval_real(*e, args);
    if (def) *def = (int)v.def;
    if (lo && hi) bounds_d(v.a.raw(), *lo, *hi);
}

}
