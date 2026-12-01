#ifndef GV_DIRECT_WINDOW_HINTS_H
#define GV_DIRECT_WINDOW_HINTS_H
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include "protocol.h"

/* ICCCM hint bits have identical values in the 32-bit property and XSizeHints.
 * Independent dimensions use a constant-time nearest grid point. Aspect
 * constraints enumerate at most 16384 widths, including base subtraction. */
static inline int gv_hint_clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}
static inline int gv_hint_ceil_grid(int value, int base, int increment)
{
    int delta = value - base;
    if (delta <= 0) return base;
    int n = delta / increment;
    if (delta > 0 && delta % increment) ++n;
    return base + n * increment;
}
static inline void gv_constrain_size(const struct gv_direct_wm *hints, int *width, int *height)
{
    enum { min_flag=1<<4, max_flag=1<<5, inc_flag=1<<6, aspect_flag=1<<7, base_flag=1<<8 };
    if (!(hints->normal_flags & (min_flag|max_flag|inc_flag|aspect_flag|base_flag))) {
        *width=gv_hint_clamp(*width,1,16384); *height=gv_hint_clamp(*height,1,16384); return;
    }
    int min_w = gv_hint_clamp(hints->normal_flags & min_flag ? hints->min_width :
                             hints->normal_flags & base_flag ? hints->base_width : 1,1,16384);
    int min_h = gv_hint_clamp(hints->normal_flags & min_flag ? hints->min_height :
                             hints->normal_flags & base_flag ? hints->base_height : 1,1,16384);
    int max_w = hints->normal_flags & max_flag ? gv_hint_clamp(hints->max_width,min_w,16384) : 16384;
    int max_h = hints->normal_flags & max_flag ? gv_hint_clamp(hints->max_height,min_h,16384) : 16384;
    int base_w = hints->normal_flags & base_flag ? gv_hint_clamp(hints->base_width,0,16384) :
                 hints->normal_flags & min_flag ? min_w : 0;
    int base_h = hints->normal_flags & base_flag ? gv_hint_clamp(hints->base_height,0,16384) :
                 hints->normal_flags & min_flag ? min_h : 0;
    int inc_w = hints->normal_flags & inc_flag ? gv_hint_clamp(hints->width_inc,1,16384) : 1;
    int inc_h = hints->normal_flags & inc_flag ? gv_hint_clamp(hints->height_inc,1,16384) : 1;
    bool aspect = (hints->normal_flags & aspect_flag) && hints->min_aspect_x > 0 &&
        hints->min_aspect_y > 0 && hints->max_aspect_x > 0 && hints->max_aspect_y > 0 &&
        (int64_t)hints->min_aspect_x * hints->max_aspect_y <= (int64_t)hints->max_aspect_x * hints->min_aspect_y;
    int aspect_w = hints->normal_flags & base_flag ? base_w : 0;
    int aspect_h = hints->normal_flags & base_flag ? base_h : 0;
    int desired_w = gv_hint_clamp(*width, min_w, max_w), desired_h = gv_hint_clamp(*height, min_h, max_h);
    int best_w = desired_w, best_h = desired_h;
    if (!aspect) {
        int first_w=gv_hint_ceil_grid(min_w,base_w,inc_w),first_h=gv_hint_ceil_grid(min_h,base_h,inc_h);
        if(first_w<=max_w && first_h<=max_h) {
            int last_w=first_w+(max_w-first_w)/inc_w*inc_w;
            int last_h=first_h+(max_h-first_h)/inc_h*inc_h;
            int w=gv_hint_clamp(desired_w,first_w,last_w),h=gv_hint_clamp(desired_h,first_h,last_h);
            // Preserve the exhaustive search's width-down/height-up tie rule.
            best_w=first_w+(w-first_w+(inc_w-1)/2)/inc_w*inc_w;
            best_h=first_h+(h-first_h+inc_h/2)/inc_h*inc_h;
        }
        *width=best_w;*height=best_h;return;
    }
    int64_t best = INT64_MAX;
    for (int w = gv_hint_ceil_grid(min_w,base_w,inc_w); w <= max_w; w += inc_w) {
        int64_t low = min_h, high = max_h;
        if (aspect) {
            if (w <= aspect_w) continue;
            int64_t numerator = (int64_t)(w - aspect_w) * hints->max_aspect_y;
            int64_t minimum = aspect_h + (numerator + hints->max_aspect_x - 1) / hints->max_aspect_x;
            int64_t maximum = aspect_h + (int64_t)(w - aspect_w) * hints->min_aspect_y / hints->min_aspect_x;
            if (minimum > low) low = minimum;
            if (maximum < high) high = maximum;
        }
        if (low > high || low > max_h || high < min_h) continue;
        int first = gv_hint_ceil_grid((int)low,base_h,inc_h);
        if (first > high) continue;
        int last = first + ((int)high-first)/inc_h*inc_h;
        int bounded = gv_hint_clamp(desired_h,first,last);
        int h = gv_hint_clamp(first + ((bounded-first+inc_h/2)/inc_h)*inc_h,first,last);
        int64_t dx = w - desired_w, dy = h - desired_h, score = dx*dx + dy*dy;
        if (score < best) { best = score; best_w = w; best_h = h; }
        if (!score) break;
    }
    *width = best_w; *height = best_h;
}
#endif
