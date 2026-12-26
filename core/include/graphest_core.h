#ifndef GRAPHEST_CORE_H
#define GRAPHEST_CORE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
#  ifdef GRAPHEST_CORE_BUILD
#    define GP_API __declspec(dllexport)
#  else
#    define GP_API __declspec(dllimport)
#  endif
#else
#  define GP_API __attribute__((visibility("default")))
#endif

typedef struct gp_result {
    int ok;
    int err_start;
    int err_end;
    char *err_message;
    char *payload;
} gp_result;

GP_API gp_result gp_parse(const char *utf8_relation);

GP_API gp_result gp_render_png(const char *utf8_relation,
                               double xmin, double xmax, double ymin, double ymax,
                               int width, int height, int ssaa, int timeout_ms,
                               const char *background, const char *foreground,
                               unsigned char **png_data, size_t *png_len);

/* Extended variant with an explicit worker-thread count (1..32). */
GP_API gp_result gp_render_png_ex(const char *utf8_relation,
                                  double xmin, double xmax, double ymin, double ymax,
                                  int width, int height, int ssaa, int threads, int timeout_ms,
                                  const char *background, const char *foreground,
                                  unsigned char **png_data, size_t *png_len);

GP_API void gp_free(void *p);
GP_API void gp_free_png(unsigned char *p);
GP_API const char *gp_version(void);
GP_API const char *gp_upstream_commit(void);
GP_API const char *gp_upstream_version(void);

#ifdef __cplusplus
}
#endif

#endif
