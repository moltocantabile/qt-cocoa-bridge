#ifndef GV_DIRECT_PROTOCOL_H
#define GV_DIRECT_PROTOCOL_H

#include <stdint.h>
#include <stddef.h>

enum { GV_DIRECT_MAGIC = 0x31445647, GV_DIRECT_VERSION = 47 };
/* v47 GL_STATE has no payload. context identifies the previous guest binding;
 * value=1, numbers[0]=0/1 reports outside/inside Begin without a GL error. */
/* v46 GL_BIND may carry a complete RGBA pixmap (data_bytes=4*width*height,
 * matching pixel_width/height, OFFSCREEN, no native window). Binding and
 * initial upload commit together; refusal preserves the prior binding. */
/* v45 GL_RESIDENCY consumes width GLuint names (data_bytes=4*width) and
 * returns width GLboolean bytes after a successful header. reply.value=1
 * marks a valid native query; numbers[0] is the all-resident boolean. The
 * client preserves its output on an error or an all-resident result. */
/* v44 extends GL_TEXTURE with copied evaluator/pixel-map/list data and adds
 * GL_DATA_QUERY: drawable=opcode, shared=target, background=query, data_bytes=0
 * probes element count in numbers[0]. Nonzero data_bytes reads an exact typed
 * result; reply.value marks success. Parameter queries retain v43 typed text. */
enum { GV_DIRECT_PROBE = 1, GV_DIRECT_MAP, GV_DIRECT_UNMAP, GV_DIRECT_DESTROY,
       GV_DIRECT_CONFIGURE, GV_DIRECT_GL_CREATE, GV_DIRECT_GL_DESTROY, GV_DIRECT_GL_BIND,
       GV_DIRECT_GL_BATCH, GV_DIRECT_GL_QUERY, GV_DIRECT_GL_PRESENT, GV_DIRECT_RASTER,
       GV_DIRECT_EVENTS, GV_DIRECT_REQUEST_FOCUS, GV_DIRECT_GL_UNPACK, GV_DIRECT_GL_TEXTURE,
       GV_DIRECT_TITLE, GV_DIRECT_DROP_DRAWABLE, GV_DIRECT_MENU_UPDATE,
       GV_DIRECT_GL_SELECT_BUFFER, GV_DIRECT_GL_RENDER_MODE, GV_DIRECT_GL_SELECT_READ,
       GV_DIRECT_BELL, GV_DIRECT_LOWER, GV_DIRECT_GL_READ_PIXELS,
       GV_DIRECT_DRAWABLE_UPDATE, GV_DIRECT_GL_FEEDBACK_BUFFER,
       GV_DIRECT_GL_GET_TEXTURE, GV_DIRECT_GL_PIXMAP_UPLOAD, GV_DIRECT_GL_PIXMAP_READ,
       GV_DIRECT_GET_IMAGE, GV_DIRECT_WM, GV_DIRECT_STACK, GV_DIRECT_RETIRE_WINDOW,
       GV_DIRECT_BORDER, GV_DIRECT_SHAPE, GV_DIRECT_GL_CLIENT_STACK, GV_DIRECT_INPUT_STATE,
       GV_DIRECT_CLIPBOARD_INFO, GV_DIRECT_CLIPBOARD_CLAIM, GV_DIRECT_CLIPBOARD_TYPES,
       GV_DIRECT_CLIPBOARD_READ, GV_DIRECT_CLIPBOARD_WRITE,
       GV_DIRECT_CURSOR_IMAGE, GV_DIRECT_CURSOR_FREE, GV_DIRECT_CURSOR_SCENE, GV_DIRECT_POINTER_QUERY,
       GV_DIRECT_KEY_RESOLVE, GV_DIRECT_KEY_RELEASE, GV_DIRECT_POINTER_WARP,GV_DIRECT_POINTER_CAPS,
       GV_DIRECT_KEYBOARD_MAP, GV_DIRECT_EVENT_FENCE, GV_DIRECT_RASTER_SCENE, GV_DIRECT_LAYOUT,
       GV_DIRECT_CURSOR_RELEASE, GV_DIRECT_ROOT, GV_DIRECT_GL_DATA_QUERY, GV_DIRECT_GL_RESIDENCY,
       GV_DIRECT_GL_STATE };
/* v39 ROOT prepares the one shared root's native surface hidden. Raster/GL
 * publication reveals it below ordinary windows without taking key focus. */
/* v38 CURSOR_RELEASE retains the existing geometry, clears capture/override/
 * confinement without rebuilding a scene. context is the expected generation,
 * shared is its nonzero successor; calls and data_bytes must both be zero. */
/* v30 RASTER_SCENE is one bounded body: this header, then count pairs of a
 * gv_direct_request and its complete RGBA image. All entries are validated and
 * staged before publication. Drawable IDs are unique; total bytes <=256 MiB. */
enum { GV_DIRECT_SCENE_LIMIT=8192 };
struct gv_direct_raster_scene { uint32_t count,reserved; };
/* v29 EVENT_FENCE returns the uint64 count of complete event records published
 * before this command in reply.text. Motion replacement does not add a record.
 * The guest dispatches through that watermark before completing XSync. */
enum { GV_CURSOR_DIM=1024,GV_CURSOR_COUNT=4096,GV_CURSOR_BYTES=64*1024*1024,GV_CURSOR_WINDOWS=8192 };
/* Content-view coordinates; left/upper/right/lower include ancestor clipping.
 * x/y locate the drawable origin used by the effective input-shape region. */
struct gv_cursor_window {
    uint32_t id,root,parent,cursor,rank;
    int32_t x,y,left,upper,right,lower;
};
/* Followed by windows cursor records, then boxes in absolute root coordinates.
 * A confinement region is nonempty. Generations identify capture-loss events. */
struct gv_cursor_scene { uint32_t windows,boxes,generation,confine; };
enum { GV_POINTER_LOCAL=1,GV_POINTER_EXCLUSIVE=2,GV_POINTER_CONFINEMENT=4 };
enum { GV_SHAPE_OPCODE=128,GV_SHAPE_EVENT=64,GV_SHAPE_RECTANGLE_LIMIT=65536 };
enum { GV_RENDER_OPCODE=129,GV_RENDER_ERROR=128 };
/* Local GLX entry-point request/error identities. This does not advertise a
 * remote GLX byte-stream server through XQueryExtension. */
enum { GV_GLX_OPCODE=130,GV_GLX_ERROR=160,GV_GLX_BAD_CONTEXT_STATE=1,
       GV_GLX_BAD_CURRENT_WINDOW=5,GV_GLX_BAD_CONTEXT=0,GV_GLX_BAD_DRAWABLE=2,
       GV_GLX_BAD_PIXMAP=3,GV_GLX_BAD_FB_CONFIG=9,
       GV_GLX_CREATE_CONTEXT=3,GV_GLX_DESTROY_CONTEXT=4,GV_GLX_MAKE_CURRENT=5,
       GV_GLX_IS_DIRECT=6,GV_GLX_SWAP_BUFFERS=11,GV_GLX_USE_X_FONT=12,
       GV_GLX_CREATE_PIXMAP=13,GV_GLX_DESTROY_PIXMAP=15,
       GV_GLX_CREATE_CONFIG_PIXMAP=22,GV_GLX_DESTROY_CONFIG_PIXMAP=23 };
/* Y-banded region rectangles in drawable coordinates; counts can be zero.
 * A zero-size payload removes the shape and restores rectangular behavior. */
struct gv_direct_shape { uint32_t bounding,clip,input; };
struct gv_direct_box { int32_t x1,y1,x2,y2; };
enum { GV_DIRECT_MOTION = 1, GV_DIRECT_BUTTON_DOWN, GV_DIRECT_BUTTON_UP, GV_DIRECT_WHEEL,
       GV_DIRECT_FOCUS_IN, GV_DIRECT_FOCUS_OUT, GV_DIRECT_GEOMETRY, GV_DIRECT_CLOSE,
       GV_DIRECT_KEY_DOWN, GV_DIRECT_KEY_UP, GV_DIRECT_MENU_PREPARE, GV_DIRECT_MENU_TRIGGER,
       GV_DIRECT_WM_STATE, GV_DIRECT_PREEDIT, GV_DIRECT_TEXT_COMMIT, GV_DIRECT_CLIPBOARD_CHANGED,
       GV_DIRECT_KEY_CAPACITY,GV_DIRECT_CAPTURE_LOST,GV_DIRECT_KEY_STATE,GV_DIRECT_KEYBOARD_CHANGED,
       GV_DIRECT_MENU_HOVER,GV_DIRECT_MENU_CLOSED };
/* KEYBOARD_MAP: x=first Mac keycode, width=1..32; reply.text is width*2
 * uint32 keysyms. context pins a nonzero generation across chunks; numbers[0]
 * is zero for a stale generation and otherwise the returned key count. */
enum { GV_KEYBOARD_CODES=128,GV_KEYBOARD_COLUMNS=2,GV_KEYBOARD_CHUNK=32 };
enum { GV_DIRECT_KEY_MODIFIER=1,GV_DIRECT_KEY_PHYSICAL=2,GV_DIRECT_KEY_OFFER=4 };
/* Pointer x/y are absolute guest-root coordinates; window identifies the native
 * top content hit, or the guest root when no guest content contains the point. */
enum { GV_DIRECT_POINTER_ROOT=1 };
/* v27 POINTER_QUERY also places gv_direct_input_snapshot in reply.text so a
 * reopened client refreshes held keys/buttons without replacing the event socket. */
/* Offered native KeyDown stores a nonzero token in x. Resolve returns a bounded
 * sequence of complete gv_direct_event headers and width bytes of UTF-8 text.
 * The reply value is the byte count; numbers[0] says whether IME consumed it. */
enum { GV_KEY_OFFERS=8192,GV_KEY_BYTES=16*1024*1024,GV_KEY_TEXT_BYTES=256*1024 };
enum { GV_DIRECT_INPUT_ENABLED=1, GV_DIRECT_INPUT_RESET=2, GV_DIRECT_TEXT_LIMIT=65532 };
enum { GV_DIRECT_WINDOW_UNMANAGED = 1u << 0, GV_DIRECT_WINDOW_TOOLTIP = 1u << 1,
       GV_DIRECT_WINDOW_INPUT_ONLY = 1u << 2, GV_DIRECT_WINDOW_ROOT = 1u << 3 };
enum { GV_DIRECT_WM_MODAL = 1u << 0, GV_DIRECT_WM_ABOVE = 1u << 1,
       GV_DIRECT_WM_BELOW = 1u << 2, GV_DIRECT_WM_FULLSCREEN = 1u << 3,
       GV_DIRECT_WM_MAX_HORZ = 1u << 4, GV_DIRECT_WM_HIDDEN = 1u << 5,
       GV_DIRECT_WM_MAX_VERT = 1u << 6,
       GV_DIRECT_WM_MAXIMIZED = GV_DIRECT_WM_MAX_HORZ | GV_DIRECT_WM_MAX_VERT };
enum { GV_DIRECT_RASTER_BGRX = 1u << 0 };
enum { GV_DIRECT_DRAWABLE_HIDDEN = 1u << 1 };
enum { GV_DIRECT_DRAWABLE_OFFSCREEN = 1u << 2 };
enum { GV_DIRECT_SHIFT = 1u << 0, GV_DIRECT_CAPS_LOCK = 1u << 1, GV_DIRECT_CONTROL = 1u << 2,
       GV_DIRECT_OPTION = 1u << 3, GV_DIRECT_COMMAND = 1u << 6 };
enum { GV_DIRECT_GL_SINGLE = 1, GV_DIRECT_GL_DOUBLE = 2 };
enum { GV_DIRECT_GL_SLOTS = 24, GV_DIRECT_GL_BATCH_LIMIT = 128 };
enum { GV_DIRECT_PIXEL_LIMIT = 16 * 1024 * 1024 };
enum { GV_DIRECT_TRANSFER_LIMIT = 256 * 1024 * 1024 };
/* v28 raster/border uploads are complete, bounded updates. The host receives
 * the entire payload before publication; partial bodies never change a view. */
enum { GV_DIRECT_SELECT_LIMIT = 1024 * 1024 };
enum { GV_DIRECT_QUERY_LIMIT = 4096 };
enum { GV_CLIPBOARD_TYPES=128, GV_CLIPBOARD_CHUNK=1024*1024, GV_CLIPBOARD_NAME=256 };
/* A snapshot is a uint32 count followed by entry headers and packed property
 * bytes (format 32 uses uint32, never guest unsigned long). */
struct gv_clipboard_entry {
    uint32_t format,size;
    char target[GV_CLIPBOARD_NAME],type[GV_CLIPBOARD_NAME];
};
struct gv_clipboard_name { char name[GV_CLIPBOARD_NAME]; };
enum { GV_DIRECT_MENU_LIMIT = 2048, GV_DIRECT_MENU_DEPTH = 12 };
enum { GV_DIRECT_MENU_SUBMENU = 1u << 0, GV_DIRECT_MENU_SEPARATOR = 1u << 1,
       GV_DIRECT_MENU_ENABLED = 1u << 2, GV_DIRECT_MENU_CHECKED = 1u << 3 };

union gv_gl_slot {
    double d;
    uint64_t u;
};

struct gv_gl_call {
    uint32_t op, count;
    union gv_gl_slot args[GV_DIRECT_GL_SLOTS];
};

struct gv_direct_request {
    uint32_t magic;
    uint32_t version;
    uint32_t operation;
    uint32_t window;
    int32_t x, y;
    uint32_t width, height;
    uint32_t background;
    uint32_t context, shared, drawable;
    uint32_t calls;
    int32_t pixel_x, pixel_y;
    uint32_t pixel_width, pixel_height;
    uint32_t data_bytes, window_flags;
    int32_t clip_x, clip_y;
    uint32_t clip_width, clip_height, stack_rank, parent;
    uint32_t border_width, border_pixel;
    char title[192];
};

/* v33 one layout command carries the optional top-level frame/stack/lifecycle change and
 * all affected drawable geometry, shapes, border tiles and resized images.
 * v40 entries are followed by shape, image, border and repaint bytes, in that order.
 * Repaint is a uint32 rectangle count, disjoint Y-banded gv_direct_box records,
 * then tightly packed top-down RGBA bytes for each rectangle. It restores only
 * discarded background pixels and preserves independent GL front/back contents.
 * The optional cursor scene body follows all entries. */
enum { GV_LAYOUT_NATIVE=1, GV_LAYOUT_ABORT=2, GV_LAYOUT_NATIVE_STATE=4, GV_LAYOUT_BORDER=1 };
struct gv_direct_layout_entry {
    struct gv_direct_request geometry;
    uint32_t flags,shape_bytes,image_bytes,tile_width,tile_height,repaint_bytes;
};

struct gv_direct_wm {
    uint32_t normal_flags, wm_flags, transient, group, state;
    int32_t input, initial_state, gravity;
    int32_t min_width, min_height, max_width, max_height;
    int32_t base_width, base_height, width_inc, height_inc;
    int32_t min_aspect_x, min_aspect_y, max_aspect_x, max_aspect_y;
    uint32_t motif_flags, functions, decorations;
};

struct gv_direct_layout {
    uint32_t count,flags;
    struct gv_direct_request frame,previous_frame,stack,cursor;
    /* MAP creates/reveals, UNMAP hides, RETIRE removes a migrated Cocoa shell,
     * DESTROY removes a shell after its explicit DROP_DRAWABLE entries commit. */
    struct gv_direct_request lifecycle;
    /* Native WM transactions use lifecycle.shared=observed state,
     * lifecycle.context=previous committed state; wm holds final/abort hints. */
    struct gv_direct_wm wm;
};

struct gv_direct_reply {
    uint32_t magic;
    uint32_t version;
    uint32_t success;
    uint32_t value;
    char text[256];
    double numbers[16];
};

struct gv_direct_event {
    uint32_t type, window, time, modifiers;
    int32_t x, y;
    uint32_t detail, width, height;
    uint32_t unicode;
    char text[16];
};

/* EVENTS handshake reply.text contains this initial physical snapshot.
 * KEY_STATE carries keys[32] starting at event.x, with event.modifiers separate.
 * State notifications use the ordered keyboard stream, including its freeze. */
struct gv_direct_input_snapshot { uint8_t keys[32],buttons[32];uint32_t modifiers;int32_t root_x,root_y; };

struct gv_direct_menu_item {
    uint32_t action, parent, flags, key, modifiers;
    char title[236];
};

/* Return zero if the bounded application-thread command queue cannot accept
 * the event; the connection reports failure rather than losing an action. */
typedef int (*gv_direct_menu_input)(uint32_t type, uint32_t action);
typedef int (*gv_direct_menu_publish)(const struct gv_direct_menu_item *items, uint32_t count);

#ifdef __cplusplus
#define GV_DIRECT_STATIC_ASSERT static_assert
#else
#define GV_DIRECT_STATIC_ASSERT _Static_assert
#endif
GV_DIRECT_STATIC_ASSERT(sizeof(int) == 4 && sizeof(float) == 4 && sizeof(double) == 8,
                        "typed GL query wire values");
GV_DIRECT_STATIC_ASSERT(sizeof(struct gv_direct_request) == 300, "request wire layout");
GV_DIRECT_STATIC_ASSERT(sizeof(struct gv_direct_layout) == 1600, "layout header wire layout");
GV_DIRECT_STATIC_ASSERT(offsetof(struct gv_direct_layout,lifecycle) == 1208, "layout lifecycle wire offset");
GV_DIRECT_STATIC_ASSERT(offsetof(struct gv_direct_layout,cursor) == 908, "layout cursor wire offset");
GV_DIRECT_STATIC_ASSERT(offsetof(struct gv_direct_request,data_bytes) == 68, "request payload size wire offset");
GV_DIRECT_STATIC_ASSERT(sizeof(struct gv_direct_layout_entry) == 324, "layout entry wire layout");
GV_DIRECT_STATIC_ASSERT(sizeof(struct gv_direct_wm) == 92, "WM wire layout");
GV_DIRECT_STATIC_ASSERT(sizeof(struct gv_direct_reply) == 400, "response wire layout");
GV_DIRECT_STATIC_ASSERT(sizeof(struct gv_direct_event) == 56, "event wire layout");
GV_DIRECT_STATIC_ASSERT(sizeof(struct gv_direct_input_snapshot) == 76, "input snapshot wire layout");
GV_DIRECT_STATIC_ASSERT(offsetof(struct gv_direct_input_snapshot,root_x) == 68, "initial pointer x offset");
GV_DIRECT_STATIC_ASSERT(offsetof(struct gv_direct_input_snapshot,root_y) == 72, "initial pointer y offset");
GV_DIRECT_STATIC_ASSERT(offsetof(struct gv_direct_event,x)+32<=sizeof(struct gv_direct_event), "keyboard state event capacity");
GV_DIRECT_STATIC_ASSERT(sizeof(struct gv_gl_call) == 200, "GL call wire layout");
GV_DIRECT_STATIC_ASSERT(sizeof(struct gv_direct_menu_item) == 256, "menu item wire layout");
#undef GV_DIRECT_STATIC_ASSERT

#endif
