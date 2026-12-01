#ifndef GV_DIRECT_GUEST_H
#define GV_DIRECT_GUEST_H

#include <X11/Xlib.h>
#include <X11/Xproto.h>
#include <stdbool.h>
#include "protocol.h"
#include "region.h"
#include "resource-lifetime.h"

/* One client request may call several local helpers. Only the outer scope owns
 * a protocol serial, reports its first error and runs the Xlib after function. */
struct gv_xrequest {
    Display *display;
    unsigned long serial;
    unsigned long generation;
    struct gv_xrequest *previous;
    unsigned char major;
    unsigned short minor;
    bool active, reply, error;
};
__attribute__((visibility("hidden")))
void gv_direct_request_begin(struct gv_xrequest *, Display *, unsigned major, bool reply);
__attribute__((visibility("hidden")))
void gv_direct_request_end(struct gv_xrequest *);
__attribute__((visibility("hidden")))
void gv_direct_request_minor(struct gv_xrequest *,unsigned);
__attribute__((visibility("hidden")))
int gv_direct_xerror(Display *, unsigned code, XID resource);
__attribute__((visibility("hidden")))
void gv_direct_async_error(Display *,unsigned,unsigned,unsigned long,XID);
__attribute__((visibility("hidden")))
void gv_direct_input_failed(Display *,int);
__attribute__((visibility("hidden")))
void gv_direct_server_enter(void);
__attribute__((visibility("hidden")))
void gv_direct_server_leave(unsigned *);
__attribute__((visibility("hidden")))
bool gv_direct_valid_atom(Atom);
__attribute__((visibility("hidden")))
XID gv_direct_alloc_id(Display *);
__attribute__((visibility("hidden")))
Font gv_direct_gc_font(Display *,XID,bool *);
__attribute__((visibility("hidden")))
int gv_direct_drawable_depth(Display *, Drawable, unsigned *);
__attribute__((visibility("hidden")))
int gv_direct_pixmap_depth(Pixmap, unsigned *);
#define GV_XREQUEST(display, major, reply) \
    struct gv_xrequest gv_request_scope __attribute__((cleanup(gv_direct_request_end)))={0}; \
    gv_direct_request_begin(&gv_request_scope,display,major,reply)
#define GV_SERVER_SCOPE() \
    unsigned gv_server_scope __attribute__((cleanup(gv_direct_server_leave)))=0; \
    gv_direct_server_enter()

__attribute__((visibility("hidden")))
bool gv_direct_exchange(struct gv_direct_request request, struct gv_direct_reply *reply);
__attribute__((visibility("hidden")))
bool gv_direct_key_exchange(struct gv_direct_request,struct gv_direct_reply *,void **);
__attribute__((visibility("hidden")))
int gv_direct_input_key(Display *,Window,uint32_t,unsigned,Display **);
__attribute__((visibility("hidden")))
bool gv_direct_cursor_exchange(struct gv_direct_request,const void *,struct gv_direct_reply *);
__attribute__((visibility("hidden")))
bool gv_direct_retain_cursor(Cursor);
__attribute__((visibility("hidden")))
bool gv_direct_ref_cursor(Cursor);
__attribute__((visibility("hidden")))
bool gv_direct_valid_cursor(Cursor);
__attribute__((visibility("hidden")))
void gv_direct_release_cursor(Cursor);
__attribute__((visibility("hidden")))
void gv_direct_refresh_cursors(void);
__attribute__((visibility("hidden")))
Cursor gv_direct_create_cursor(Display *,unsigned,unsigned,unsigned,unsigned,const unsigned char *,const XColor *,const XColor *);
__attribute__((visibility("hidden")))
Cursor gv_direct_create_argb_cursor(Display *,unsigned,unsigned,unsigned,unsigned,const uint32_t *);
__attribute__((visibility("hidden")))
bool gv_direct_render_available(void);

__attribute__((visibility("hidden")))
bool gv_direct_exchange_wm(struct gv_direct_request request, const struct gv_direct_wm *state,
                          struct gv_direct_reply *reply);

__attribute__((visibility("hidden")))
bool gv_direct_exchange_gl(struct gv_direct_request request, const struct gv_gl_call *calls,
                          struct gv_direct_reply *reply);

__attribute__((visibility("hidden")))
bool gv_direct_exchange_pixels(struct gv_direct_request request, const unsigned char *pixels,
                              struct gv_direct_reply *reply);
__attribute__((visibility("hidden")))
bool gv_direct_exchange_scene(const void *payload,size_t bytes,struct gv_direct_reply *reply);
__attribute__((visibility("hidden")))
bool gv_direct_exchange_layout(const void *payload,size_t bytes,struct gv_direct_reply *reply);

__attribute__((visibility("hidden")))
bool gv_direct_exchange_texture(struct gv_direct_request request, const void *message,
                               struct gv_direct_reply *reply);

__attribute__((visibility("hidden")))
bool gv_direct_read_pixels(struct gv_direct_request request, void *pixels, struct gv_direct_reply *reply);
__attribute__((visibility("hidden")))
bool gv_direct_texture_residency(struct gv_direct_request request,const void *names,void *residences,
                                struct gv_direct_reply *reply);

__attribute__((visibility("hidden"), noreturn))
void gv_direct_unimplemented(const char *api);
__attribute__((visibility("hidden"), noreturn))
void gv_direct_lifecycle_failure(Display *,const char *);

__attribute__((visibility("hidden")))
bool gv_direct_post_event(Display *display, const XEvent *event);

/* Prepare selected notifications under the display gate before changing native
 * state. Seal stops capture; commit publishes without allocating. Discard is
 * required on every failure, including a failed seal. No nested capture. */
struct gv_event_recipient;
struct gv_event_batch {
    struct gv_event_recipient *recipients;
    size_t count;
    bool failed;
};
__attribute__((visibility("hidden")))
bool gv_direct_event_batch_begin(struct gv_event_batch *);
__attribute__((visibility("hidden")))
bool gv_direct_event_batch_seal(struct gv_event_batch *);
__attribute__((visibility("hidden")))
void gv_direct_event_batch_commit(struct gv_event_batch *);
__attribute__((visibility("hidden")))
void gv_direct_event_batch_discard(struct gv_event_batch *);

__attribute__((visibility("hidden")))
bool gv_direct_post_key_event(Display *display, const XEvent *event, const struct gv_direct_event *key);
__attribute__((visibility("hidden")))
bool gv_direct_post_text_event(Display *,const XEvent *,const struct gv_direct_event *,const char *,size_t);
__attribute__((visibility("hidden")))
bool gv_direct_key_text(const XKeyEvent *,struct gv_direct_event *,char **,size_t *,uint64_t *);
__attribute__((visibility("hidden")))
bool gv_direct_input_text(Display *,const struct gv_direct_event *,const char *,size_t);
__attribute__((visibility("hidden")))
Window gv_direct_input_target(Display *,Window);
__attribute__((visibility("hidden")))
void gv_direct_input_settle(Display *);
__attribute__((visibility("hidden")))
bool gv_direct_input_geometry(Display *,Window,struct gv_direct_request *);
__attribute__((visibility("hidden")))
bool gv_direct_input_free(void *);
__attribute__((visibility("hidden")))
bool gv_direct_clipboard_exchange(struct gv_direct_request,const void *,struct gv_direct_reply *,void *);
__attribute__((visibility("hidden")))
void gv_direct_clipboard_open(void);
__attribute__((visibility("hidden")))
void gv_direct_clipboard_sync(Display *,Atom);
__attribute__((visibility("hidden")))
bool gv_direct_clipboard_prepare_read(Display *);
__attribute__((visibility("hidden")))
void gv_direct_clipboard_owner(Display *,Atom,Window,Time);
__attribute__((visibility("hidden")))
bool gv_direct_clipboard_convert(Display *,Atom,Atom,Atom,Window,Time);
__attribute__((visibility("hidden")))
bool gv_direct_clipboard_event(const XEvent *);
__attribute__((visibility("hidden")))
void gv_direct_clipboard_changed(Display *);
__attribute__((visibility("hidden")))
void gv_direct_clipboard_destroy(Window);
__attribute__((visibility("hidden")))
uint32_t gv_direct_selection_native(Display *,Atom,Window,uint32_t);
__attribute__((visibility("hidden")))
Window gv_direct_local_selection_owner(Atom);
__attribute__((visibility("hidden")))
bool gv_direct_window_exists(Display *,Window);
/* Window destruction invalidates picture IDs under the window lock; release
 * retained pixmaps only after that lock has been dropped. */
__attribute__((visibility("hidden")))
void gv_direct_render_destroy(Window);
__attribute__((visibility("hidden")))
void gv_direct_render_prune(void);

__attribute__((visibility("hidden")))
void gv_direct_receive_event(Display *display, const struct gv_direct_event *event);

__attribute__((visibility("hidden")))
void gv_direct_initialize_input(const struct gv_direct_input_snapshot *);

__attribute__((visibility("hidden")))
unsigned gv_direct_graphics_formats(void);

__attribute__((visibility("hidden")))
bool gv_direct_gl_drawable(Display *display, Drawable id, struct gv_direct_request *request);
__attribute__((visibility("hidden")))
unsigned gv_direct_gl_window_format(Drawable id);

__attribute__((visibility("hidden")))
bool gv_direct_colormap(Display *display, Colormap id);

__attribute__((visibility("hidden")))
bool gv_direct_pixmap_pixels(Pixmap id, const struct gv_direct_request *request,
                            const unsigned char *pixels);
__attribute__((visibility("hidden")))
bool gv_direct_publish_pixels(Drawable id, const struct gv_direct_request *request,
                              const unsigned char *pixels);
struct gv_raster_update {
    Drawable id;
    struct gv_direct_request request;
    unsigned char *pixels;
};
__attribute__((visibility("hidden")))
bool gv_direct_publish_scene(const struct gv_raster_update *updates,size_t count);

__attribute__((visibility("hidden")))
bool gv_direct_retain_pixmap(Pixmap id);
__attribute__((visibility("hidden")))
void gv_direct_release_pixmap(Pixmap id);
__attribute__((visibility("hidden")))
unsigned char *gv_direct_copy_pixmap(Pixmap id, unsigned *width, unsigned *height);
__attribute__((visibility("hidden")))
unsigned char *gv_direct_copy_drawable(Drawable id, unsigned *width, unsigned *height, unsigned *depth);
/* Bottom-to-top descendant snapshot. Coordinates and clips are relative to the
 * requested drawable; the caller owns the array and each layer has its own depth. */
struct gv_drawable_layer {
    Drawable id;
    unsigned width, height, depth, rank;
    unsigned border_width;
    int x, y, left, top, right, bottom;
    struct gv_region *bounding,*interior;
};
__attribute__((visibility("hidden")))
struct gv_drawable_layer *gv_direct_drawable_layers(Drawable id, size_t *count);
__attribute__((visibility("hidden")))
bool gv_direct_shaped(Drawable id);
__attribute__((visibility("hidden")))
bool gv_direct_exchange_shape(struct gv_direct_request,const void *,struct gv_direct_reply *);
__attribute__((visibility("hidden")))
bool gv_direct_has_children(Drawable id);
__attribute__((visibility("hidden")))
bool gv_direct_border(Drawable id, unsigned long *pixel, unsigned char **tile, unsigned *width, unsigned *height);
__attribute__((visibility("hidden")))
void gv_direct_sync_pixmap(bool upload);

__attribute__((visibility("hidden")))
uint32_t gv_direct_current_context(void);

__attribute__((visibility("hidden")))
bool gv_direct_double_buffered(void);

__attribute__((visibility("hidden")))
void gv_direct_gl_flush(void);

__attribute__((visibility("hidden")))
bool gv_direct_gl_pending(void);

__attribute__((visibility("hidden")))
void gv_direct_gl_error(unsigned error);
__attribute__((visibility("hidden")))
void gv_direct_gl_render_mode(unsigned mode);
__attribute__((visibility("hidden")))
void gv_direct_clear_gl_error(unsigned error);
__attribute__((visibility("hidden")))
unsigned gv_direct_take_gl_error(void);

struct gv_selection_buffer {
    uint32_t *pointer;
    uint32_t size;
};

__attribute__((visibility("hidden")))
struct gv_selection_buffer *gv_direct_selection_buffer(void);

struct gv_feedback_buffer {
    float *pointer;
    uint32_t size;
};

__attribute__((visibility("hidden")))
struct gv_feedback_buffer *gv_direct_feedback_buffer(void);

__attribute__((visibility("hidden")))
bool gv_direct_retain_font(Font id);
__attribute__((visibility("hidden")))
void gv_direct_release_font(Font id);

__attribute__((visibility("hidden")))
/* A returned pixmap is retained; release it after use, even if its public XID was freed. */
bool gv_direct_window_background(Window id, unsigned long *pixel, Pixmap *pixmap, int *x, int *y);

struct gv_font_glyph {
    unsigned width, height, pitch;
    int left, top, advance;
    unsigned char *bitmap;
};
/* Missing characters may use a fallback/empty list; a failed render must not. */
enum gv_font_glyph_status { GV_GLYPH_MISSING, GV_GLYPH_READY, GV_GLYPH_FAILED };
__attribute__((visibility("hidden")))
enum gv_font_glyph_status gv_direct_font_glyph(Font id, unsigned codepoint, struct gv_font_glyph *result);

enum gv_array_kind { GV_VERTEX, GV_NORMAL, GV_COLOR, GV_TEXCOORD, GV_INDEX, GV_EDGE,
                     GV_SECONDARY, GV_FOG, GV_ARRAYS };
struct gv_vertex_array {
    const void *pointer;
    unsigned type;
    int components, stride;
    bool enabled;
};
struct gv_client_arrays {
    struct gv_vertex_array array[GV_ARRAYS];
    bool outside_known,compile_known,compiling;
    struct gv_array_stack *stack;
};
/* Validate only for operations which are themselves forbidden inside Begin.
 * Lists are executed by the native driver; their effects are not guessed. */
__attribute__((visibility("hidden")))
bool gv_direct_gl_outside(void);
/* Internal scalar capture reports refused queries without consuming GL errors. */
__attribute__((visibility("hidden")))
bool gv_direct_gl_integer(unsigned parameter,int *value);

__attribute__((visibility("hidden")))
struct gv_client_arrays *gv_direct_client_arrays(void);
__attribute__((visibility("hidden")))
void gv_direct_gl_bind_arrays(struct gv_client_arrays *arrays);
__attribute__((visibility("hidden")))
bool gv_direct_array_query(unsigned parameter,double *value);
__attribute__((visibility("hidden")))
void gv_direct_arrays_free(struct gv_client_arrays *arrays);

/* Window-selection helpers; root mask queries require the window registry lock. */
__attribute__((visibility("hidden")))
long gv_direct_root_event_mask(Display *,bool);
__attribute__((visibility("hidden")))
int gv_select_root_input(Display *,Window,long);
__attribute__((visibility("hidden")))
bool gv_direct_post_window_event(Window,long,const XEvent *);

__attribute__((visibility("hidden")))
Window *gv_direct_motion_hint(Display *);
__attribute__((visibility("hidden")))
void gv_direct_reset_motion_hints(void);
__attribute__((visibility("hidden")))
Display *gv_direct_other_client(Display *);

__attribute__((visibility("hidden")))
Display *gv_direct_server_display(void);
__attribute__((visibility("hidden")))
void gv_direct_hold_display(Display *);
__attribute__((visibility("hidden")))
void gv_direct_release_display(Display *);
__attribute__((visibility("hidden")))
bool gv_direct_display_live(Display *);

/* Called while holding the process display gate. */
__attribute__((visibility("hidden")))
void gv_direct_wait_server(Display *);
__attribute__((visibility("hidden")))
Display *gv_direct_current_gl_display(void);

#endif
