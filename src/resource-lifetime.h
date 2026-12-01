#ifndef GV_DIRECT_RESOURCE_LIFETIME_H
#define GV_DIRECT_RESOURCE_LIFETIME_H
/* Allocations are monotonic. A connection's resource interval remains stable
 * after close, including when its public resources are retained. */
struct gv_resource_range { XID first,last; };
static inline bool gv_id_owned(XID id,struct gv_resource_range range)
{ return id>=range.first&&id<range.last; }
#define GV_RESOURCE_MODULE(name) \
    __attribute__((visibility("hidden"))) bool gv_direct_##name##_resource(XID); \
    __attribute__((visibility("hidden"))) void gv_direct_drop_##name(Display *,struct gv_resource_range)
GV_RESOURCE_MODULE(windows);
GV_RESOURCE_MODULE(raster);
GV_RESOURCE_MODULE(fonts);
GV_RESOURCE_MODULE(cursors);
GV_RESOURCE_MODULE(glx);
#undef GV_RESOURCE_MODULE
__attribute__((visibility("hidden"))) void gv_direct_window_client_close(Display *);
__attribute__((visibility("hidden"))) void gv_direct_save_window(Display *,Window,struct gv_resource_range);
__attribute__((visibility("hidden"))) void gv_direct_xim_close(Display *);
__attribute__((visibility("hidden"))) void gv_direct_clipboard_close(void);
__attribute__((visibility("hidden"))) XID gv_direct_client_id(Display *);
__attribute__((visibility("hidden"))) void gv_direct_forget_saved_window(Window);
__attribute__((visibility("hidden"))) void gv_direct_drop_colors(struct gv_resource_range);
__attribute__((visibility("hidden"))) void gv_direct_unbind_glx(Display *,struct gv_resource_range);
#endif
