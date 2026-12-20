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

} // namespace gp
