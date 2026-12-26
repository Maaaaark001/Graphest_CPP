#include "graphest_core.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

/* On Windows, `main` receives arguments in the ANSI code page, which mangles
   non-ASCII relation text (π, ∧, ≤, ...).  Read the wide command line and
   convert every argument to UTF-8 instead. */
static std::vector<std::string> utf8_argv(int argc, char **argv) {
    std::vector<std::string> out;
#ifdef _WIN32
    (void)argc; (void)argv;
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv) {
        for (int i = 0; i < wargc; ++i) {
            const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
            std::string u(n > 0 ? (std::size_t)n - 1 : 0, '\0');
            if (n > 1) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, &u[0], n, nullptr, nullptr);
            out.push_back(std::move(u));
        }
        LocalFree(wargv);
        return out;
    }
#endif
    for (int i = 0; i < argc; ++i) out.push_back(argv[i]);
    return out;
}

static void print_error(const gp_result &r) {
    std::cout << "{\"ok\":false,\"error\":{\"message\":\"" << (r.err_message ? r.err_message : "error")
              << "\",\"start\":" << r.err_start << ",\"end\":" << r.err_end << "}}\n";
}

static void usage() {
    std::fprintf(stderr,
        "usage: graphest-core parse <relation>\n"
        "       graphest-core render <relation> <out.png> [xmin xmax ymin ymax width height timeout_ms threads ssaa]\n"
        "       graphest-core graph <relation> [--bounds a b c d] [--size w h] [--ssaa n]\n"
        "            [--pen-size p] [--dilate matrix] [--pad-bottom n] [--pad-left n] [--pad-right n]\n"
        "            [--pad-top n] [--gray-alpha] [--mem-limit mb] [--timeout ms] [--threads n]\n"
        "            [-o out.png]\n"
        "       graphest-core version\n");
}

int main(int argc, char **argv) {
    std::vector<std::string> args = utf8_argv(argc, argv);
    argc = (int)args.size();
    std::vector<char *> argp;
    argp.reserve(args.size() + 1);
    for (auto &a : args) argp.push_back(&a[0]);
    argp.push_back(nullptr);
    argv = argp.data();
    if (argc < 2) { usage(); return 2; }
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
    if (cmd == "graph") {
        if (argc < 3) { usage(); return 2; }
        std::string expr = argv[2];
        double xmin = -10, xmax = 10, ymin = -10, ymax = 10;
        int w = 1024, h = 1024, ssaa = 1, timeout = 0, threads = 1;
        double pen = 1.0;
        std::string dilate = "1";
        int pb = 0, pl = 0, pr = 0, pt = 0, gray = 0, mem = 1024;
        std::string out = "graph.png";
        std::string bg, fg;  /* empty = upstream ternary palette */
        auto need = [&](int i, int k) { return i + k < argc; };
        for (int i = 3; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--bounds") {
                if (!need(i, 4)) { usage(); return 2; }
                xmin = std::atof(argv[i + 1]); xmax = std::atof(argv[i + 2]);
                ymin = std::atof(argv[i + 3]); ymax = std::atof(argv[i + 4]); i += 4;
            } else if (a == "--size") {
                if (!need(i, 2)) { usage(); return 2; }
                w = std::atoi(argv[i + 1]); h = std::atoi(argv[i + 2]); i += 2;
            } else if (a == "--ssaa") {
                if (!need(i, 1)) { usage(); return 2; }
                ssaa = std::atoi(argv[i + 1]); i += 1;
            } else if (a == "--pen-size") {
                if (!need(i, 1)) { usage(); return 2; }
                pen = std::atof(argv[i + 1]); i += 1;
            } else if (a == "--dilate") {
                if (!need(i, 1)) { usage(); return 2; }
                dilate = argv[i + 1]; i += 1;
            } else if (a == "--pad-bottom") {
                if (!need(i, 1)) { usage(); return 2; }
                pb = std::atoi(argv[i + 1]); i += 1;
            } else if (a == "--pad-left") {
                if (!need(i, 1)) { usage(); return 2; }
                pl = std::atoi(argv[i + 1]); i += 1;
            } else if (a == "--pad-right") {
                if (!need(i, 1)) { usage(); return 2; }
                pr = std::atoi(argv[i + 1]); i += 1;
            } else if (a == "--pad-top") {
                if (!need(i, 1)) { usage(); return 2; }
                pt = std::atoi(argv[i + 1]); i += 1;
            } else if (a == "--gray-alpha") {
                gray = 1;
            } else if (a == "--background") {
                if (!need(i, 1)) { usage(); return 2; }
                bg = argv[i + 1]; i += 1;
            } else if (a == "--foreground") {
                if (!need(i, 1)) { usage(); return 2; }
                fg = argv[i + 1]; i += 1;
            } else if (a == "--transparent") {
                bg = "transparent";
            } else if (a == "--mem-limit") {
                if (!need(i, 1)) { usage(); return 2; }
                mem = std::atoi(argv[i + 1]); i += 1;
            } else if (a == "--timeout") {
                if (!need(i, 1)) { usage(); return 2; }
                timeout = std::atoi(argv[i + 1]); i += 1;
            } else if (a == "--threads") {
                if (!need(i, 1)) { usage(); return 2; }
                threads = std::atoi(argv[i + 1]); i += 1;
            } else if (a == "-o" || a == "--output") {
                if (!need(i, 1)) { usage(); return 2; }
                out = argv[i + 1]; i += 1;
            } else if (a == "--parse") {
                gp_result r = gp_parse(expr.c_str());
                if (r.ok) { if (r.payload) std::cout << r.payload << "\n"; }
                else print_error(r);
                gp_free(r.payload); gp_free(r.err_message);
                return r.ok ? 0 : 1;
            } else {
                std::fprintf(stderr, "unknown option: %s\n", a.c_str());
                usage();
                return 2;
            }
        }
        unsigned char *png = nullptr; size_t len = 0;
        gp_result r = gp_render_png_v2(expr.c_str(), xmin, xmax, ymin, ymax, w, h, ssaa, threads, timeout,
                                       bg.empty() ? nullptr : bg.c_str(),
                                       fg.empty() ? nullptr : fg.c_str(),
                                       pen, dilate.c_str(), pb, pl, pr, pt, gray, mem,
                                       &png, &len);
        if (!r.ok) { print_error(r); gp_free(r.payload); gp_free(r.err_message); return 1; }
        std::ofstream f(out, std::ios::binary); f.write((const char *)png, (std::streamsize)len); f.close();
        if (r.payload) std::cout << r.payload << "\n";
        gp_free_png(png); gp_free(r.payload); gp_free(r.err_message);
        return 0;
    }
    usage();
    return 2;
}
