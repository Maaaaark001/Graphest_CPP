#pragma once
#include "expr.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace gp {

struct RenderOptions {
    double xmin = -10.0, xmax = 10.0, ymin = -10.0, ymax = 10.0;
    int width = 512;
    int height = 512;
    int ssaa = 1;
    int threads = 1;
    int timeout_ms = 2000;
    std::string background = "#ffffff";
    std::string foreground = "#000000";
    /* Upstream (`graph` binary) pipeline options. `width`/`height` are the
       inner plot size; the output size is that plus the four paddings. */
    double pen_size = 1.0;
    std::string dilate = "1";
    int pad_bottom = 0, pad_left = 0, pad_right = 0, pad_top = 0;
    bool gray_alpha = false;
    int mem_limit_mb = 1024;
    /* Colour output selection for the upstream pipeline.  By default the
       upstream ternary palette (black / blue / white) is used; with
       `custom_colors` the ternary states map onto `background`/`foreground`,
       and with `transparent_bg` the output is an RGBA alpha mask whose alpha
       is True/Uncertain/False = 255/128/0 (used by the web canvas). */
    bool custom_colors = false;
    bool transparent_bg = false;
};

struct RenderResult {
    std::vector<unsigned char> rgba;
    int width = 0;
    int height = 0;
    uint64_t eval_count = 0;
    int pixels = 0;
    int pixels_complete = 0;
    int pixels_true = 0;
    int pixels_uncertain = 0;
    bool complete = false;
    bool timed_out = false;
    double time_ms = 0.0;
    std::string type;
    double t_min = 0.0, t_max = 0.0;
    int threads_used = 1;
};

/* Renders a parsed relation. The relation's parametric range may be updated for the viewport. */
bool render_relation(Relation &rel, const RenderOptions &opts, RenderResult &out);
bool encode_png_rgba(const std::vector<unsigned char> &rgba, int w, int h, std::vector<unsigned char> &out);

/* Renders a relation with the upstream `graph` pipeline: ternary image at the
   supersampled graph size, morphological dilation with the pen-size / --dilate
   kernel, Triangle resampling and cropping. Fills `out.rgba` with the final
   RGB (or LumaA16, see `opts.gray_alpha`) pixels and encodes them into `png`.
   `out.width`/`out.height` are the output size including padding. */
bool render_upstream_png(Relation &rel, const RenderOptions &opts, RenderResult &out,
                         std::vector<unsigned char> &png);

} // namespace gp
