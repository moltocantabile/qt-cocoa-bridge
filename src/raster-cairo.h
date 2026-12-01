#ifndef GV_DIRECT_RASTER_CAIRO_H
#define GV_DIRECT_RASTER_CAIRO_H
#include <cairo/cairo.h>
#include <dlfcn.h>
#include <pthread.h>
#define GV_CAIRO_FUNCTIONS(X) \
 X(image_surface_create_for_data) X(surface_destroy) X(create) X(destroy) \
 X(status) X(surface_status) X(set_antialias) X(set_source_rgba) X(set_line_width) \
 X(set_line_cap) X(set_line_join) X(set_dash) X(set_fill_rule) X(move_to) X(line_to) \
 X(close_path) X(rectangle) X(arc) X(arc_negative) X(save) X(restore) X(translate) \
 X(scale) X(stroke) X(fill) X(surface_flush) X(surface_mark_dirty)
struct gv_cairo_api {
#define GV_CAIRO_FIELD(name) __typeof__(cairo_##name) *name;
    GV_CAIRO_FUNCTIONS(GV_CAIRO_FIELD)
#undef GV_CAIRO_FIELD
};
static struct gv_cairo_api raster_cairo;
static pthread_once_t cairo_once = PTHREAD_ONCE_INIT;
static bool cairo_ready;
static void load_cairo(void)
{
    void *module = dlopen("libcairo.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!module) return;
#define GV_CAIRO_LOAD(name) raster_cairo.name = dlsym(module, "cairo_" #name); if (!raster_cairo.name) return;
    GV_CAIRO_FUNCTIONS(GV_CAIRO_LOAD)
#undef GV_CAIRO_LOAD
    cairo_ready = true;
}
#endif
