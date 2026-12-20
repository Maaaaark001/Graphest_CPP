#include "graphest_core.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>

static void print_error(const gp_result &r) {
    std::cout << "{\"ok\":false,\"error\":{\"message\":\"" << (r.err_message ? r.err_message : "error")
              << "\",\"start\":" << r.err_start << ",\"end\":" << r.err_end << "}}\n";
}

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: graphest-core parse <relation>\n       graphest-core render <relation> <out.png> [xmin xmax ymin ymax width height timeout_ms threads ssaa]\n       graphest-core version\n");
        return 2;
    }
    std::string cmd = argv[1];
    if (cmd == "version") {
        std::cout << "{\"version\":\"" << gp_version() << "\",\"upstream_commit\":\"" << gp_upstream_commit() << "\"}\n";
        return 0;
    }
    if (cmd == "parse") {
        if (argc < 3) return 2;
        gp_result r = gp_parse(argv[2]);
        if (r.ok) { if (r.payload) std::cout << r.payload << "\n"; }
        else print_error(r);
        gp_free(r.payload); gp_free(r.err_message);
        return r.ok ? 0 : 1;
    }
    if (cmd == "render") {
        if (argc < 4) return 2;
        double xmin = -10, xmax = 10, ymin = -10, ymax = 10;
        int w = 512, h = 512, timeout = 2000, threads = 1, ssaa = 1;
        if (argc >= 9) { xmin = std::atof(argv[4]); xmax = std::atof(argv[5]); ymin = std::atof(argv[6]); ymax = std::atof(argv[7]); }
        if (argc >= 10) w = std::atoi(argv[8]);
        if (argc >= 11) h = std::atoi(argv[9]);
        if (argc >= 12) timeout = std::atoi(argv[10]);
        if (argc >= 13) threads = std::atoi(argv[11]);
        if (argc >= 14) ssaa = std::atoi(argv[12]);
        unsigned char *png = nullptr; size_t len = 0;
        gp_result r = gp_render_png_ex(argv[2], xmin, xmax, ymin, ymax, w, h, ssaa, threads, timeout, nullptr, nullptr, &png, &len);
        if (!r.ok) { print_error(r); gp_free(r.payload); gp_free(r.err_message); return 1; }
        std::ofstream f(argv[3], std::ios::binary); f.write((const char *)png, (std::streamsize)len); f.close();
        if (r.payload) std::cout << r.payload << "\n";
        gp_free_png(png); gp_free(r.payload); gp_free(r.err_message);
        return 0;
    }
    std::fprintf(stderr, "unknown command\n");
    return 2;
}
