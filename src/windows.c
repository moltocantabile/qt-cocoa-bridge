/* Window identities and geometry for the in-process Xlib provider. */
#define XLIB_ILLEGAL_ACCESS
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/syncconst.h>
#include <X11/extensions/shape.h>
#include <X11/Xmd.h>
#include <X11/extensions/shapeproto.h>
#include <X11/Xregion.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "guest.h"
#include <errno.h>
#include "window-hints.h"

struct window_property {
    Atom name;
    Atom type;
    int format;
    size_t size;
    unsigned char *data;
    struct window_property *next;
};

struct local_window {
    Window id;
    Window parent;
    Display *owner;
    struct window_events *events;
    XWindowAttributes attributes;
    Cursor cursor;
    unsigned long background;
    Pixmap background_pixmap;
    bool background_is_pixmap;
    unsigned long border_pixel;
    Pixmap border_pixmap;
    bool border_dirty, border_native_tile;
    bool native_drawable;
    bool client_mapped;
    bool destroy_committed;
    uint32_t stack_rank, stack_end;
    bool drawable_state_valid;
    struct gv_direct_request drawable_state;
    unsigned char *rgba;
    unsigned pixel_width, pixel_height;
    struct window_property *properties;
    struct gv_region *shapes[3];
    bool shape_native;
    void *shape_published;
    size_t shape_published_size;
    struct local_window *next;
};

static pthread_mutex_t window_lock = PTHREAD_MUTEX_INITIALIZER;
static struct local_window *windows;
/* The shared root owns attributes/resources/pixels but is not a native
 * toplevel's ancestor in the independent Cocoa window registry. */
static struct local_window root_window;
static struct gv_region *root_shapes[3];
static struct window_property *root_properties;
static struct {
    Window top, grab, explicit_grab,confine;
    Display *client;
    long grab_mask;
    Bool owner_events;
    Cursor cursor;
    uint32_t grab_time;
    bool has_grab_time;
    int x_root, y_root;
    unsigned state;
} pointer;
static Cursor root_cursor;
static struct gv_cursor_window *cursor_scene;
static size_t cursor_scene_count;
static Window cursor_scene_grab;
static Cursor cursor_scene_override,cursor_scene_fallback;
static struct gv_box *cursor_confine_boxes;
static unsigned cursor_confine_count;
static Window cursor_scene_confine;
static uint32_t cursor_scene_generation;
static struct gv_region *pointer_confine_region(Display *,Window);
static bool pointer_confine_viewable(Display *,Window);
static bool native_pointer_confinement(void);
static Window input_focus = PointerRoot;
static int focus_revert = RevertToNone;
static Window keyboard_grab;
static Display *keyboard_client;
struct sync_counter {
    XSyncCounter id;
    XSyncValue value;
    struct sync_counter *next;
};
static struct sync_counter *sync_counters;
struct local_pixmap {
    Pixmap id;
    unsigned width, height, depth;
    unsigned references;
    bool deleted;
    unsigned char *bitmap;
    unsigned char *rgba;
    struct local_pixmap *next;
};
static struct local_pixmap *pixmaps;
struct color_client {
    XID owner;
    uint32_t references[3][256];
    struct color_client *next;
};
static unsigned color_client_count;
struct local_colormap {
    Colormap id;
    VisualID visual;
    uint32_t references[3][256];
    struct color_client *clients;
    struct local_colormap *next;
};
static struct local_colormap *colormaps;
static struct local_colormap default_colormap;
struct local_selection {
    Atom atom;
    Window owner;
    Display *client;
    uint32_t changed;
    struct local_selection *next;
};
static struct local_selection *selections;

__attribute__((visibility("hidden")))
int gv_select_root_input(Display *display, Window window, long event_mask);
__attribute__((visibility("hidden")))
Status gv_get_root_attributes(Display *display, XWindowAttributes *attributes);

static struct local_window *find_window(Window id)
{
    for (struct local_window *window = windows; window; window = window->next) {
        if (window->id == id)
            return window;
    }
    return NULL;
}

static struct local_window *root_window_locked(void)
{
    Screen *screen=DefaultScreenOfDisplay(gv_direct_server_display());
    if(!root_window.id)root_window=(struct local_window){.id=screen->root,.stack_end=UINT32_MAX,
        .attributes={.width=screen->width,.height=screen->height,.depth=screen->root_depth,
            .visual=screen->root_visual,.root=screen->root,.class=InputOutput,
            .win_gravity=NorthWestGravity,.backing_planes=UINT32_MAX,
            .colormap=screen->cmap,.map_installed=True,.map_state=IsViewable,.screen=screen}};
    return &root_window;
}
static struct local_window *surface_window(Window id)
{
    struct local_window *root=root_window_locked();return id==root->id ? root:find_window(id);
}
Status gv_get_root_attributes(Display *display,XWindowAttributes *attributes)
{
    *attributes=root_window_locked()->attributes;
    attributes->screen=DefaultScreenOfDisplay(display);attributes->visual=attributes->screen->root_visual;
    attributes->all_event_masks=gv_direct_root_event_mask(display,true);
    attributes->your_event_mask=gv_direct_root_event_mask(display,false);
    return 1;
}

#include "window-events.h"

bool gv_direct_window_exists(Display *display,Window id)
{
    pthread_mutex_lock(&window_lock);bool valid=id==DefaultRootWindow(display)||find_window(id)!=NULL;
    pthread_mutex_unlock(&window_lock);return valid;
}

static unsigned hierarchy_depth(struct local_window *window)
{
    unsigned depth=0;
    while (window && depth<=256) { ++depth;window=find_window(window->parent); }
    return depth;
}

static bool native_window(struct local_window *window, unsigned operation);
static void update_drawables(struct local_window *ancestor);
static bool publish_cursors(void);
static bool release_cursor_grab(void);
static bool publish_appearance(struct local_window *ancestor,bool clear_pixels);
static bool lifecycle_layout(Display *,struct local_window *,bool,Window,int,int,bool);
static bool destroy_layout(Display *,struct local_window *);
static int native_state_layout(Display *,struct local_window *,uint32_t);
static void update_wm(struct local_window *window);
static void post_configure(Display *display, const struct local_window *window);
static void update_stack(void);
static void post_mapping_events(Display *display, const struct local_window *window, bool mapped);
static bool restack_window(struct local_window *window, struct local_window *sibling, int mode);
static void drawable_geometry(struct local_window *window, struct gv_direct_request *request);
static bool publish_border(struct local_window *window);
static struct local_colormap **colormap_link(Colormap id);
static bool has_shape(const struct local_window *window);
static struct gv_region *effective_shape(const struct local_window *,int);
static bool publish_shape(struct local_window *window);
static bool configure_layout(Display *,struct local_window *,XWindowAttributes,
                             struct local_window *,bool,int,bool);
static void reject_native_layout(struct local_window *,const XWindowAttributes *);
static bool shape_contains(const struct local_window *,int,int,int);


static uint32_t server_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)((uint64_t) now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

static struct local_selection *find_selection(Atom atom)
{
    for (struct local_selection *selection = selections; selection; selection = selection->next) {
        if (selection->atom == atom)
            return selection;
    }
    return NULL;
}

Window gv_direct_local_selection_owner(Atom atom)
{
    pthread_mutex_lock(&window_lock);
    struct local_selection *selection = find_selection(atom);
    Window owner = selection ? selection->owner : None;
    pthread_mutex_unlock(&window_lock);
    return owner;
}

Window XGetSelectionOwner(Display *display, Atom atom)
{
    GV_XREQUEST(display,X_GetSelectionOwner,true);
    if(!gv_direct_valid_atom(atom))return gv_direct_xerror(display,BadAtom,atom);
    gv_direct_clipboard_sync(display,atom);
    return gv_direct_local_selection_owner(atom);
}

int XSetSelectionOwner(Display *display, Atom atom, Window owner, Time time)
{
    GV_XREQUEST(display,X_SetSelectionOwner,false);
    if(!gv_direct_valid_atom(atom))return gv_direct_xerror(display,BadAtom,atom);
    pthread_mutex_lock(&window_lock);
    uint32_t now = server_time(), stamp = time == CurrentTime ? now : (uint32_t) time;
    struct local_selection *selection = find_selection(atom);
    if (owner&&owner!=DefaultRootWindow(display)&&!find_window(owner)) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadWindow,owner);
    }
    if ((int32_t)(stamp - now) > 0 ||
        (selection && (int32_t)(stamp - selection->changed) < 0)) {
        pthread_mutex_unlock(&window_lock);
        return 1; /* A stale/future timestamp is ignored without an X error. */
    }
    if (!selection) {
        selection = calloc(1, sizeof(*selection));
        if (!selection) {
            pthread_mutex_unlock(&window_lock);
            return 0;
        }
        selection->atom = atom;
        selection->next = selections;
        selections = selection;
    }
    if (selection->owner && selection->client!=(owner ? display:NULL)) {
        XEvent clear = {.xselectionclear = {.type = SelectionClear, .display = display,
            .window = selection->owner, .selection = atom, .time = stamp}};
        gv_direct_post_event(selection->client, &clear);
    }
    selection->owner = owner;selection->client=owner ? display:NULL;
    selection->changed = stamp;
    pthread_mutex_unlock(&window_lock);
    gv_direct_clipboard_owner(display,atom,owner,stamp);
    return 1;
}

uint32_t gv_direct_selection_native(Display *display,Atom atom,Window owner,uint32_t observed)
{
    pthread_mutex_lock(&window_lock);
    struct local_selection *selection=find_selection(atom);
    bool existed=selection!=NULL;
    if(!selection){selection=calloc(1,sizeof(*selection));if(!selection){pthread_mutex_unlock(&window_lock);return 0;}
        selection->atom=atom;selection->next=selections;selections=selection;}
    Window previous=selection->owner;uint32_t now=observed ? observed:server_time();
    if(existed&&(int32_t)(now-selection->changed)<0)now=selection->changed;
    /* Qt ignores a clear with the same timestamp as its preceding acquisition. */
    if(now==selection->changed){struct timespec tick={.tv_nsec=1000000};nanosleep(&tick,NULL);now=server_time();}
    Display *previous_client=selection->client;
    selection->owner=owner;selection->client=owner ? display:NULL;selection->changed=now;
    if(previous&&(previous!=owner||previous_client!=display)){XEvent clear={.xselectionclear={.type=SelectionClear,.display=display,
        .window=previous,.selection=atom,.time=now}};gv_direct_post_event(previous_client,&clear);}
    pthread_mutex_unlock(&window_lock);
    Window owners[2]={owner,previous};
    XChangeProperty(display,DefaultRootWindow(display),XInternAtom(display,"_QT_CLIPBOARD_SENTINEL",False),
                    XA_WINDOW,32,PropModeReplace,(unsigned char *)owners,2);
    return now;
}

int XConvertSelection(Display *display, Atom atom, Atom target, Atom property, Window requestor, Time time)
{
    GV_XREQUEST(display,X_ConvertSelection,false);
    if(!gv_direct_valid_atom(atom)||!gv_direct_valid_atom(target)||(property&&!gv_direct_valid_atom(property)))
        return gv_direct_xerror(display,BadAtom,!gv_direct_valid_atom(atom) ? atom:!gv_direct_valid_atom(target) ? target:property);
    if(!gv_direct_window_exists(display,requestor))return gv_direct_xerror(display,BadWindow,requestor);
    if(gv_direct_clipboard_convert(display,atom,target,property,requestor,time))return 1;
    pthread_mutex_lock(&window_lock);
    struct local_selection *selection = find_selection(atom);
    XEvent event = {0};Display *recipient=display;
    if (selection && selection->owner) {
        recipient=selection->client;
        event.xselectionrequest = (XSelectionRequestEvent){.type = SelectionRequest,
            .display = display, .owner = selection->owner, .requestor = requestor,
            .selection = atom, .target = target, .property = property, .time = time};
    } else {
        event.xselection = (XSelectionEvent){.type = SelectionNotify, .display = display,
            .requestor = requestor, .selection = atom, .target = target, .property = None, .time = time};
    }
    bool valid = (find_window(requestor)||requestor==DefaultRootWindow(display)) &&
        (gv_direct_clipboard_event(&event)||gv_direct_post_event(recipient, &event));
    pthread_mutex_unlock(&window_lock);
    return valid;
}

static void post_property(Display *display, Window id, Atom atom, int state)
{
    struct local_window *window = find_window(id);
    XEvent event = {.xproperty = {.type = PropertyNotify, .display = display, .window = id,
        .atom = atom, .time = server_time(), .state = state}};
    /* The broker observes its transfer property without consuming notifications
     * selected by a client on that same window. */
    gv_direct_clipboard_event(&event);
    post_selected(window,PropertyChangeMask,&event);
}

static void update_title(Display *display, Window id, Atom property)
{
    struct local_window *window = find_window(id);
    if (window && window->parent == DefaultRootWindow(display) &&
        window->attributes.map_state != IsUnmapped &&
        (property == XA_WM_NAME || property == XInternAtom(display, "_NET_WM_NAME", True)))
        native_window(window, GV_DIRECT_TITLE);
}

static struct local_pixmap **pixmap_link(Pixmap id)
{
    struct local_pixmap **link = &pixmaps;
    while (*link && (*link)->id != id)
        link = &(*link)->next;
    return link;
}

static Pixmap create_pixmap(Display *display,unsigned width, unsigned height, unsigned depth,
                            const char *bitmap)
{
    if (!width || !height || width > 16384 || height > 16384 || !depth || depth > 32)
        return None;
    struct local_pixmap *pixmap = calloc(1, sizeof(*pixmap));
    if (!pixmap)
        return None;
    if (bitmap) {
        size_t size = ((width + 7U) / 8U) * (size_t) height;
        pixmap->bitmap = malloc(size);
        if (!pixmap->bitmap) {
            free(pixmap);
            return None;
        }
        memcpy(pixmap->bitmap, bitmap, size);
    }
    Pixmap id=gv_direct_alloc_id(display);
    if(!id){free(pixmap->bitmap);free(pixmap);return None;}
    pthread_mutex_lock(&window_lock);
    pixmap->id = id;
    pixmap->width = width;
    pixmap->height = height;
    pixmap->depth = depth;
    pixmap->references = 1;
    pixmap->next = pixmaps;
    pixmaps = pixmap;
    pthread_mutex_unlock(&window_lock);
    return id;
}

Pixmap XCreatePixmap(Display *display, Drawable drawable, unsigned width, unsigned height,
                     unsigned depth)
{
    GV_XREQUEST(display,X_CreatePixmap,false);
    Window root;int x,y;unsigned w,h,b,d;
    if(!XGetGeometry(display,drawable,&root,&x,&y,&w,&h,&b,&d))return None;
    if(!width||!height||(depth!=1&&depth!=4&&depth!=8&&depth!=24&&depth!=32))return gv_direct_xerror(display,BadValue,depth);
    Pixmap pixmap=create_pixmap(display,width,height,depth,NULL);
    if(!pixmap)gv_direct_xerror(display,BadAlloc,drawable);
    return pixmap;
}

Pixmap XCreateBitmapFromData(Display *display, Drawable drawable, const char *data,
                             unsigned width, unsigned height)
{
    GV_XREQUEST(display,X_CreatePixmap,false);
    Window root;int x,y;unsigned w,h,b,d;
    if(!XGetGeometry(display,drawable,&root,&x,&y,&w,&h,&b,&d))return None;
    if(!data||!width||!height)return gv_direct_xerror(display,BadValue,0);
    Pixmap pixmap=create_pixmap(display,width,height,1,data);
    if(!pixmap)gv_direct_xerror(display,BadAlloc,drawable);
    return pixmap;
}

static void release_pixmap_locked(struct local_pixmap **link)
{
    struct local_pixmap *pixmap = *link;
    if (pixmap && --pixmap->references == 0) {
        *link = pixmap->next;
        free(pixmap->bitmap);
        free(pixmap->rgba);
        free(pixmap);
    }
}

int XFreePixmap(Display *display, Pixmap id)
{
    GV_XREQUEST(display,X_FreePixmap,false);
    (void)display;
    pthread_mutex_lock(&window_lock);
    struct local_pixmap **link = pixmap_link(id);
    struct local_pixmap *pixmap = *link;
    int found = pixmap && !pixmap->deleted;
    if (found) {
        pixmap->deleted = true;
        release_pixmap_locked(link);
    }
    pthread_mutex_unlock(&window_lock);
    return found ? 1:gv_direct_xerror(display,BadPixmap,id);
}

void gv_direct_release_pixmap(Pixmap id)
{
    pthread_mutex_lock(&window_lock);
    release_pixmap_locked(pixmap_link(id));
    pthread_mutex_unlock(&window_lock);
}

bool gv_direct_retain_pixmap(Pixmap id)
{
    pthread_mutex_lock(&window_lock);
    struct local_pixmap *pixmap = *pixmap_link(id);
    bool result = pixmap && !pixmap->deleted && pixmap->references < UINT_MAX;
    if (result)
        ++pixmap->references;
    pthread_mutex_unlock(&window_lock);
    return result;
}

static unsigned char *drawable_pixels_locked(Drawable id, unsigned *width, unsigned *height, unsigned *depth);

static struct local_window *window_background_owner(struct local_window *window,int64_t *x,int64_t *y)
{
    struct local_window *owner=window;
    while (owner && owner->background_is_pixmap && owner->background_pixmap == ParentRelative) {
        *x+=owner->attributes.x+owner->attributes.border_width;
        *y+=owner->attributes.y+owner->attributes.border_width;
        owner=surface_window(owner->parent);
    }
    return owner;
}
static bool window_background_defined(struct local_window *window)
{
    int64_t x=0,y=0;struct local_window *owner=window_background_owner(window,&x,&y);
    return owner&&(!owner->background_is_pixmap||owner->background_pixmap!=None);
}
static bool fill_window_background_at(struct local_window *window,unsigned char *pixels,unsigned width,unsigned height,int x,int y)
{
    int64_t offset_x=x,offset_y=y;struct local_window *owner=window_background_owner(window,&offset_x,&offset_y);
    unsigned long color=owner ? owner->background : 0;
    unsigned tw=0,th=0,td;
    unsigned char *tile=owner && owner->background_is_pixmap && owner->background_pixmap > ParentRelative ?
        drawable_pixels_locked(owner->background_pixmap,&tw,&th,&td) : NULL;
    if(owner&&owner->background_is_pixmap&&owner->background_pixmap>ParentRelative&&!tile)return false;
    for (unsigned y=0;y<height;++y) for (unsigned x=0;x<width;++x) {
        unsigned char *out=pixels+((size_t)y*width+x)*4;
        if (tile) {
            int64_t tx=(x+offset_x)%tw,ty=(y+offset_y)%th;
            if (tx<0) tx+=tw; if (ty<0) ty+=th;
            memcpy(out,tile+((size_t)ty*tw+tx)*4,4);
        } else { out[0]=color>>16;out[1]=color>>8;out[2]=color;out[3]=255; }
    }
    return true;
}
static bool fill_window_background(struct local_window *window,unsigned char *pixels,unsigned width,unsigned height)
{ return fill_window_background_at(window,pixels,width,height,0,0); }

static unsigned char *drawable_pixels_locked(Drawable id, unsigned *width, unsigned *height, unsigned *depth)
{
    struct local_window *window = surface_window(id);
    struct local_pixmap *pixmap = window ? NULL : *pixmap_link(id);
    if (!window && !pixmap)
        return NULL;
    *width = window ? (unsigned)window->attributes.width : pixmap->width;
    *height = window ? (unsigned)window->attributes.height : pixmap->height;
    *depth = window ? (unsigned)window->attributes.depth : pixmap->depth;
    if (!*width || !*height || (size_t)*width * *height > GV_DIRECT_TRANSFER_LIMIT / 4)
        return NULL;
    unsigned char **slot = window ? &window->rgba : &pixmap->rgba;
    if (!*slot || (window && (window->pixel_width != *width || window->pixel_height != *height))) {
        size_t size = (size_t)*width * *height * 4;
        unsigned char *pixels = malloc(size);
        if (!pixels)
            return NULL;
        if (window) {if(!fill_window_background(window,pixels,*width,*height)){free(pixels);return NULL;}}
        else for (size_t i=0;i<size;i+=4) { pixels[i]=pixels[i+1]=pixels[i+2]=0;pixels[i+3]=255; }
        if (pixmap && pixmap->bitmap) {
            size_t stride = (*width + 7) / 8;
            for (unsigned y = 0; y < *height; ++y)
                for (unsigned x = 0; x < *width; ++x)
                    pixels[((size_t)y * *width + x) * 4 + 2] =
                        (pixmap->bitmap[y * stride + x / 8] >> (x % 8)) & 1;
        }
        if (window && *slot) {
            unsigned rows = window->pixel_height < *height ? window->pixel_height : *height;
            unsigned cols = window->pixel_width < *width ? window->pixel_width : *width;
            for (unsigned y = 0; y < rows; ++y)
                memcpy(pixels + (size_t)y * *width * 4,
                       *slot + (size_t)y * window->pixel_width * 4, (size_t)cols * 4);
        }
        free(*slot); *slot = pixels;
        if (window) { window->pixel_width = *width; window->pixel_height = *height; }
    }
    return *slot;
}

unsigned char *gv_direct_copy_drawable(Drawable id, unsigned *width, unsigned *height, unsigned *depth)
{
    pthread_mutex_lock(&window_lock);
    unsigned char *source = drawable_pixels_locked(id, width, height, depth);
    size_t size = source ? (size_t)*width * *height * 4 : 0;
    unsigned char *copy = size ? malloc(size) : NULL;
    if (copy) memcpy(copy, source, size);
    pthread_mutex_unlock(&window_lock);
    return copy;
}

unsigned char *gv_direct_copy_pixmap(Pixmap id, unsigned *width, unsigned *height)
{
    unsigned depth;
    return gv_direct_copy_drawable(id, width, height, &depth);
}

int gv_direct_drawable_depth(Display *display, Drawable id, unsigned *depth)
{
    if (id == DefaultRootWindow(display)) { *depth=DefaultDepth(display,DefaultScreen(display));return Success; }
    pthread_mutex_lock(&window_lock);
    struct local_window *window=find_window(id);
    struct local_pixmap *pixmap=window ? NULL:*pixmap_link(id);
    int error=Success;
    if (window && window->attributes.class == InputOnly) error=BadMatch;
    else if (window) *depth=window->attributes.depth;
    else if (pixmap && !pixmap->deleted) *depth=pixmap->depth;
    else error=BadDrawable;
    pthread_mutex_unlock(&window_lock);return error;
}

int gv_direct_pixmap_depth(Pixmap id, unsigned *depth)
{
    pthread_mutex_lock(&window_lock);
    struct local_pixmap *pixmap=*pixmap_link(id);
    int error=(!pixmap || pixmap->deleted) ? BadPixmap:Success;
    if (!error) *depth=pixmap->depth;
    pthread_mutex_unlock(&window_lock);return error;
}

bool gv_direct_border(Drawable id, unsigned long *pixel, unsigned char **tile, unsigned *width, unsigned *height)
{
    *tile=NULL;*width=*height=0;
    pthread_mutex_lock(&window_lock);
    struct local_window *window=surface_window(id);
    bool success=window != NULL;
    if (window) {
        *pixel=window->border_pixel;
        if (window->border_pixmap) {
            unsigned depth;
            unsigned char *source=drawable_pixels_locked(window->border_pixmap,width,height,&depth);
            size_t bytes=source ? (size_t)*width * *height * 4 : 0;
            *tile=bytes ? malloc(bytes) : NULL;
            success=*tile != NULL;
            if (*tile) memcpy(*tile,source,bytes);
        }
    }
    pthread_mutex_unlock(&window_lock);return success;
}

static bool publish_border(struct local_window *window)
{
    if (!window->border_dirty || (!window->attributes.border_width&&!has_shape(window))) return true;
    struct gv_direct_request request={.operation=GV_DIRECT_BORDER,.drawable=window->id};
    struct gv_direct_reply reply;
    if (window->border_pixmap) {
        unsigned width=0,height=0,depth;
        unsigned char *pixels=drawable_pixels_locked(window->border_pixmap,&width,&height,&depth);
        if (!pixels || width>16384 || height>16384) return false;
        request.width=width;request.height=height;
        request.pixel_width=width;request.pixel_height=height;
        if (!gv_direct_exchange_pixels(request,pixels,&reply)) return false;
        window->border_native_tile=true;
    } else if (window->border_native_tile) {
        if (!gv_direct_exchange(request,&reply)) return false;
        window->border_native_tile=false;
    }
    window->border_dirty=false;return true;
}

static bool update_drawable_pixels(Drawable id, const struct gv_direct_request *request,
                                    const unsigned char *pixels, bool publish)
{
    pthread_mutex_lock(&window_lock);
    unsigned width = 0, height = 0, depth = 0;
    unsigned char *destination = drawable_pixels_locked(id, &width, &height, &depth);
    bool result = pixels && destination && request->pixel_x >= 0 && request->pixel_y >= 0 &&
        (uint64_t)request->pixel_x + request->pixel_width <= width &&
        (uint64_t)request->pixel_y + request->pixel_height <= height;
    /* Allocate and validate while the drawable is pinned. A native refusal
     * leaves the existing pixels intact; no fallible work follows success. */
    if (result && publish && request->window) {
        struct gv_direct_reply reply;
        result=gv_direct_exchange_pixels(*request,pixels,&reply);
    }
    if (result) {
        for (unsigned row = 0; row < request->pixel_height; ++row) {
            unsigned char *dest = destination + (((size_t)request->pixel_y + row) * width + request->pixel_x) * 4;
            const unsigned char *source = pixels + (size_t)row * request->pixel_width * 4;
            if (request->window_flags & GV_DIRECT_RASTER_BGRX) {
                for (unsigned x = 0; x < request->pixel_width; ++x) {
                    dest[x * 4] = source[x * 4 + 2]; dest[x * 4 + 1] = source[x * 4 + 1];
                    dest[x * 4 + 2] = source[x * 4]; dest[x * 4 + 3] = 255;
                }
            } else {
                memcpy(dest, source, (size_t)request->pixel_width * 4);
            }
        }
        if(publish&&request->window) {
            struct local_window *window=find_window(id);
            if(window){window->drawable_state=(struct gv_direct_request){.operation=GV_DIRECT_DRAWABLE_UPDATE};
                drawable_geometry(window,&window->drawable_state);window->drawable_state_valid=true;}
        }
    }
    pthread_mutex_unlock(&window_lock);
    return result;
}

bool gv_direct_pixmap_pixels(Pixmap id, const struct gv_direct_request *request,
                            const unsigned char *pixels)
{
    return update_drawable_pixels(id,request,pixels,false);
}

bool gv_direct_publish_pixels(Drawable id, const struct gv_direct_request *request,
                              const unsigned char *pixels)
{
    return update_drawable_pixels(id,request,pixels,true);
}

bool gv_direct_publish_scene(const struct gv_raster_update *updates,size_t count)
{
    if (!count) return true;
    if (!updates || count>GV_DIRECT_SCENE_LIMIT) return false;
    unsigned char **destinations=calloc(count,sizeof(*destinations));
    if (!destinations) return false;
    pthread_mutex_lock(&window_lock);
    bool success=false;unsigned native_count=0;size_t bytes=sizeof(struct gv_direct_raster_scene);
    unsigned char *message=NULL;
    for (size_t i=0;i<count;++i) {
        const struct gv_direct_request *r=&updates[i].request;
        unsigned width=0,height=0,depth=0;
        destinations[i]=drawable_pixels_locked(updates[i].id,&width,&height,&depth);
        if (!destinations[i] || !updates[i].pixels || r->drawable!=updates[i].id ||
            r->width!=width || r->height!=height || r->pixel_width!=width || r->pixel_height!=height ||
            r->pixel_x || r->pixel_y || (r->window_flags&GV_DIRECT_RASTER_BGRX)) goto done;
        if (r->window) {
            size_t entry=sizeof(*r)+(size_t)width*height*4;
            if (entry>GV_DIRECT_TRANSFER_LIMIT-bytes) goto done;
            bytes+=entry;++native_count;
        }
    }
    /* Pin and preallocate every local destination before any native write. A
     * single surface retains the normal fast path; a scene has one native ack. */
    struct gv_direct_reply reply;
    if (native_count>1) {
        message=malloc(bytes);if (!message) goto done;
        struct gv_direct_raster_scene header={.count=native_count};memcpy(message,&header,sizeof(header));
        size_t offset=sizeof(header);
        for (size_t i=0;i<count;++i) if (updates[i].request.window) {
            const struct gv_direct_request *r=&updates[i].request;
            size_t size=(size_t)r->width*r->height*4;
            memcpy(message+offset,r,sizeof(*r));offset+=sizeof(*r);
            memcpy(message+offset,updates[i].pixels,size);offset+=size;
        }
        if (!gv_direct_exchange_scene(message,bytes,&reply)) goto done;
    } else if (native_count) {
        for (size_t i=0;i<count;++i) if (updates[i].request.window &&
            !gv_direct_exchange_pixels(updates[i].request,updates[i].pixels,&reply)) goto done;
    }
    for (size_t i=0;i<count;++i) {
        memcpy(destinations[i],updates[i].pixels,(size_t)updates[i].request.width*updates[i].request.height*4);
        struct local_window *window=updates[i].request.window ? find_window(updates[i].id):NULL;
        if(window){window->drawable_state=(struct gv_direct_request){.operation=GV_DIRECT_DRAWABLE_UPDATE};
            drawable_geometry(window,&window->drawable_state);window->drawable_state_valid=true;}
    }
    success=true;
done:
    pthread_mutex_unlock(&window_lock);free(destinations);free(message);return success;
}

Cursor XCreatePixmapCursor(Display *display, Pixmap source, Pixmap mask, XColor *foreground,
                           XColor *background, unsigned x, unsigned y)
{
    GV_XREQUEST(display,X_CreateCursor,false);
    pthread_mutex_lock(&window_lock);
    struct local_pixmap *shape = *pixmap_link(source);
    struct local_pixmap *clip = mask ? *pixmap_link(mask) : NULL;
    int error=!shape||shape->deleted ? BadPixmap:mask&&(!clip||clip->deleted) ? BadPixmap:
        shape->depth!=1||x>=shape->width||y>=shape->height||
        (mask&&(clip->depth!=1||clip->width!=shape->width||clip->height!=shape->height)) ? BadMatch:
        !foreground||!background ? BadValue:Success;
    XID bad=!shape||shape->deleted ? source:mask;
    unsigned width=shape ? shape->width:0,height=shape ? shape->height:0,w,h,d;
    if(!error&&(width>GV_CURSOR_DIM||height>GV_CURSOR_DIM))error=BadAlloc;
    unsigned char *pixels=!error ? drawable_pixels_locked(source,&w,&h,&d):NULL;
    unsigned char *clip_pixels=!error&&mask ? drawable_pixels_locked(mask,&w,&h,&d):NULL;
    unsigned char *classes=!error ? malloc((size_t)width*height):NULL;
    if(!error&&(!pixels||!classes||(mask&&!clip_pixels)))error=BadAlloc;
    if(!error)for(size_t i=0;i<(size_t)width*height;++i)
        classes[i]=!mask||(clip_pixels[i*4+2]&1) ? (pixels[i*4+2]&1 ? 2:1):0;
    pthread_mutex_unlock(&window_lock);
    Cursor result=error ? gv_direct_xerror(display,error,bad):gv_direct_create_cursor(display,width,height,x,y,classes,foreground,background);
    free(classes);return result;
}

static struct window_property **property_link(Display *display, Window id, Atom atom)
{
    struct window_property **link = &root_properties;
    if (id != DefaultRootWindow(display)) {
        struct local_window *window = find_window(id);
        if (!window)
            return NULL;
        link = &window->properties;
    }
    while (*link && (*link)->name != atom)
        link = &(*link)->next;
    return link;
}

static size_t property_words(struct local_window *window, Atom property, Atom type, uint32_t *words, size_t capacity)
{
    Display *display = window->attributes.screen->display;
    struct window_property **link = property_link(display,window->id,property);
    struct window_property *entry = link ? *link : NULL;
    if (!entry || entry->format != 32 || (type != AnyPropertyType && entry->type != type)) return 0;
    size_t count = entry->size / 4;
    if (count > capacity) count = capacity;
    memcpy(words,entry->data,count*4);
    return count;
}

static const struct { const char *name; uint32_t flag; } wm_state_atoms[] = {
    {"_NET_WM_STATE_MODAL",GV_DIRECT_WM_MODAL}, {"_NET_WM_STATE_ABOVE",GV_DIRECT_WM_ABOVE},
    {"_NET_WM_STATE_BELOW",GV_DIRECT_WM_BELOW}, {"_NET_WM_STATE_FULLSCREEN",GV_DIRECT_WM_FULLSCREEN},
    {"_NET_WM_STATE_MAXIMIZED_HORZ",GV_DIRECT_WM_MAX_HORZ},
    {"_NET_WM_STATE_MAXIMIZED_VERT",GV_DIRECT_WM_MAX_VERT}, {"_NET_WM_STATE_HIDDEN",GV_DIRECT_WM_HIDDEN},
};

static struct gv_direct_wm window_wm_state(struct local_window *window)
{
    Display *display = window->attributes.screen->display;
    struct gv_direct_wm result = {.input=True,.initial_state=NormalState,.gravity=NorthWestGravity};
    uint32_t f[64] = {0};
    size_t count = property_words(window,XA_WM_NORMAL_HINTS,XA_WM_SIZE_HINTS,f,18);
    if (count >= 15) {
        result.normal_flags = f[0] & (USPosition|USSize|PAllHints);
        result.min_width=f[5]; result.min_height=f[6]; result.max_width=f[7]; result.max_height=f[8];
        result.width_inc=f[9]; result.height_inc=f[10]; result.min_aspect_x=f[11]; result.min_aspect_y=f[12];
        result.max_aspect_x=f[13]; result.max_aspect_y=f[14];
        if (count >= 18) {
            result.normal_flags |= f[0] & (PBaseSize|PWinGravity);
            result.base_width=f[15]; result.base_height=f[16]; result.gravity=f[17];
        }
    }
    count = property_words(window,XA_WM_HINTS,XA_WM_HINTS,f,9);
    if (count >= 8) {
        result.wm_flags=f[0];
        if (f[0] & InputHint) result.input=f[1] != 0;
        if (f[0] & StateHint) result.initial_state=f[2];
        if (count >= 9 && (f[0] & WindowGroupHint)) result.group=f[8];
    }
    if (property_words(window,XA_WM_TRANSIENT_FOR,XA_WINDOW,f,1)) result.transient=f[0];
    Atom state = XInternAtom(display,"_NET_WM_STATE",False);
    struct window_property *states=*property_link(display,window->id,state);
    if (states && states->type == XA_ATOM && states->format == 32) {
        const uint32_t *values=(const uint32_t *)states->data;
        for (size_t j=0;j<sizeof(wm_state_atoms)/sizeof(*wm_state_atoms);++j) {
            Atom atom=XInternAtom(display,wm_state_atoms[j].name,False);
            for (size_t i=0;i<states->size/4;++i) if (values[i] == atom) { result.state |= wm_state_atoms[j].flag; break; }
        }
    }
    Atom motif = XInternAtom(display,"_MOTIF_WM_HINTS",False);
    count = property_words(window,motif,AnyPropertyType,f,5);
    if (count >= 3) {
        result.motif_flags=f[0]; result.functions=f[1]; result.decorations=f[2];
        if (count >= 4 && (f[0]&4) && f[3]) result.state |= GV_DIRECT_WM_MODAL;
    }
    return result;
}

static void update_wm(struct local_window *window)
{
    if (!window || window->parent != window->attributes.root) return;
    struct gv_direct_wm state = window_wm_state(window);
    struct gv_direct_reply reply;
    gv_direct_exchange_wm((struct gv_direct_request){.window=window->id},&state,&reply);
}

static void update_wm_property(Display *display, Window id, Atom property)
{
    if (property == XA_WM_NORMAL_HINTS || property == XA_WM_HINTS || property == XA_WM_TRANSIENT_FOR ||
        property == XInternAtom(display,"_NET_WM_STATE",True) ||
        property == XInternAtom(display,"_MOTIF_WM_HINTS",True))
        update_wm(find_window(id));
}

static void delete_property(struct window_property **link)
{
    struct window_property *old = *link;
    *link = old->next;
    free(old->data);
    free(old);
}

static void pack_property(unsigned char *dest, const unsigned char *source, int format,
                          size_t count)
{
    if (format != 32) {
        if (count)
            memcpy(dest, source, count * (size_t) (format / 8));
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        unsigned long host_value;
        memcpy(&host_value, source + i * sizeof(host_value), sizeof(host_value));
        uint32_t value = (uint32_t) host_value;
        memcpy(dest + i * sizeof(value), &value, sizeof(value));
    }
}

int XChangeProperty(Display *display, Window id, Atom property, Atom type, int format,
                    int mode, const unsigned char *data, int count)
{
    GV_XREQUEST(display,X_ChangeProperty,false);
    if ((format != 8 && format != 16 && format != 32) || count < 0 ||
        (count && !data) || (mode != PropModeReplace && mode != PropModePrepend &&
                             mode != PropModeAppend))
        return gv_direct_xerror(display,BadValue,format);
    if (!gv_direct_valid_atom(property) || !gv_direct_valid_atom(type))
        return gv_direct_xerror(display,BadAtom,gv_direct_valid_atom(property) ? type:property);
    size_t size = (size_t) count * (size_t) (format / 8);
    if (size > GV_DIRECT_TRANSFER_LIMIT) return gv_direct_xerror(display,BadAlloc,property);
    int result = 0, error=BadAlloc;
    pthread_mutex_lock(&window_lock);
    struct window_property **link = property_link(display, id, property);
    if (!link) {
        error=BadWindow;
        goto done;
    }
    struct window_property *entry = *link;
    size_t preserved = 0;
    if (entry && mode != PropModeReplace) {
        if (entry->type != type || entry->format != format) { error=BadMatch;goto done; }
        if (entry->size > GV_DIRECT_TRANSFER_LIMIT - size)
            goto done;
        preserved = entry->size;
    }
    unsigned char *packed = malloc(size + preserved ? size + preserved : 1);
    if (!packed)
        goto done;
    size_t incoming_offset = mode == PropModeAppend ? preserved : 0;
    pack_property(packed + incoming_offset, data, format, (size_t) count);
    if (preserved)
        memcpy(packed + (mode == PropModePrepend ? size : 0), entry->data, preserved);
    if (!entry) {
        entry = calloc(1, sizeof(*entry));
        if (!entry) {
            free(packed);
            goto done;
        }
        entry->name = property;
        *link = entry;
    }
    free(entry->data);
    entry->data = packed;
    entry->size = size + preserved;
    entry->format = format;
    entry->type = type;
    update_title(display, id, property);
    update_wm_property(display,id,property);
    post_property(display, id, property, PropertyNewValue);
    result = 1;
done:
    pthread_mutex_unlock(&window_lock);
    return result ? result:gv_direct_xerror(display,error,id);
}

int XDeleteProperty(Display *display, Window id, Atom property)
{
    GV_XREQUEST(display,X_DeleteProperty,false);
    if (!gv_direct_valid_atom(property)) return gv_direct_xerror(display,BadAtom,property);
    pthread_mutex_lock(&window_lock);
    struct window_property **link = property_link(display, id, property);
    if (link && *link) {
        delete_property(link);
        update_title(display, id, property);
        update_wm_property(display,id,property);
        post_property(display, id, property, PropertyDelete);
    }
    int found = link != NULL;
    pthread_mutex_unlock(&window_lock);
    return found ? 1:gv_direct_xerror(display,BadWindow,id);
}

int XGetWindowProperty(Display *display, Window id, Atom property, long offset,
                       long length, Bool remove, Atom type, Atom *actual_type,
                       int *actual_format, unsigned long *count, unsigned long *after,
                       unsigned char **data)
{
    GV_XREQUEST(display,X_GetProperty,true);
    *actual_type = None;
    *actual_format = 0;
    *count = 0;
    *after = 0;
    *data = NULL;
    if (offset < 0 || length < 0 || (unsigned long) offset > SIZE_MAX / 4)
        { gv_direct_xerror(display,BadValue,offset);return BadValue; }
    if (!gv_direct_valid_atom(property) || (type != AnyPropertyType && !gv_direct_valid_atom(type))) {
        gv_direct_xerror(display,BadAtom,gv_direct_valid_atom(property) ? type:property);return BadAtom;
    }
    int result = Success;
    pthread_mutex_lock(&window_lock);
    struct window_property **link = property_link(display, id, property);
    if (!link) {
        result = BadWindow;
        goto done;
    }
    struct window_property *entry = *link;
    if (!entry)
        goto done;
    *actual_type = entry->type;
    *actual_format = entry->format;
    if (type != AnyPropertyType && type != entry->type) {
        *after = entry->size;
        goto done;
    }
    size_t start = (size_t) offset * 4;
    if (start > entry->size) {
        result = BadValue;
        goto done;
    }
    size_t available = entry->size - start;
    size_t bytes = (unsigned long) length <= SIZE_MAX / 4 && (size_t) length * 4 < available
                       ? (size_t) length * 4 : available;
    size_t words = bytes / (size_t) (entry->format / 8);
    size_t storage = entry->format == 32 ? words * sizeof(unsigned long) : bytes;
    unsigned char *copy = malloc(storage + 1);
    if (!copy) {
        result = BadAlloc;
        goto done;
    }
    if (entry->format == 32) {
        for (size_t i = 0; i < words; ++i) {
            uint32_t value;
            memcpy(&value, entry->data + start + i * sizeof(value), sizeof(value));
            ((unsigned long *) copy)[i] = value;
        }
    } else {
        memcpy(copy, entry->data + start, bytes);
    }
    copy[storage] = 0;
    *data = copy;
    *count = words;
    *after = available - bytes;
    if (remove && !*after) {
        delete_property(link);
        post_property(display, id, property, PropertyDelete);
    }
done:
    pthread_mutex_unlock(&window_lock);
    if (result != Success) gv_direct_xerror(display,result,id);
    return result;
}

static bool visible_ancestor(const struct local_window *window)
{
    for (const struct local_window *ancestor = find_window(window->parent); ancestor;
         ancestor = find_window(ancestor->parent)) {
        if (ancestor->attributes.map_state == IsUnmapped)
            return false;
    }
    return true;
}

static bool viewable(const struct local_window *window)
{
    return window && window->attributes.map_state != IsUnmapped && visible_ancestor(window);
}

static struct local_window *top_window(struct local_window *window)
{
    struct local_window *parent;
    while (window && (parent = find_window(window->parent)))
        window = parent;
    return window;
}

static void window_origin(const struct local_window *window, int *x, int *y)
{
    *x = *y = 0;
    for (; window; window = find_window(window->parent)) {
        *x += window->attributes.x + window->attributes.border_width;
        *y += window->attributes.y + window->attributes.border_width;
    }
}

bool gv_direct_input_geometry(Display *display,Window id,struct gv_direct_request *request)
{
    pthread_mutex_lock(&window_lock);
    struct local_window *window=find_window(id),*top=top_window(window);
    bool valid=window&&top&&top->parent==DefaultRootWindow(display);
    if(valid) {
        int x,y,tx,ty;window_origin(window,&x,&y);window_origin(top,&tx,&ty);
        request->window=top->id;request->x=x-tx;request->y=y-ty;
    }
    pthread_mutex_unlock(&window_lock);return valid;
}

static struct local_window *child_at(Window parent, int x, int y)
{
    struct local_window *container=find_window(parent);
    if(!container&&((root_shapes[ShapeClip]&&!gv_region_contains(root_shapes[ShapeClip],x,y))||
        (root_shapes[ShapeInput]&&!gv_region_contains(root_shapes[ShapeInput],x,y))))return NULL;
    if (container && (!shape_contains(container,ShapeClip,x,y)||!shape_contains(container,ShapeInput,x,y)))
        return NULL;
    for (struct local_window *child = windows; child; child = child->next) {
        const XWindowAttributes *a = &child->attributes;
        if (child->parent == parent && a->map_state != IsUnmapped &&
            x >= a->x && x < a->x + a->width + 2 * a->border_width &&
            y >= a->y && y < a->y + a->height + 2 * a->border_width &&
            shape_contains(child,ShapeInput,x-a->x-a->border_width,y-a->y-a->border_width))
            return child;
    }
    return NULL;
}

#include "window-input.h"
#include "window-grab.h"
#include "window-passive.h"
#include "window-button.h"

void gv_direct_initialize_input(const struct gv_direct_input_snapshot *initial)
{
    pthread_mutex_lock(&window_lock);
    memcpy(logical_keys,initial->keys,sizeof(logical_keys));logical_keys[0]=0;
    keyboard_modifiers=initial->modifiers&255;pointer.state=keyboard_modifiers;
    pointer.x_root=initial->root_x;pointer.y_root=initial->root_y;
    pointer_hit=pointer.top=DefaultRootWindow(gv_direct_server_display());
    for(unsigned button=1;button<256;++button) {
        bool down=(initial->buttons[button>>3]&(1u<<(button&7)))!=0;
        set_logical_button(button,down);
        if(down&&button<=5)pointer.state|=Button1Mask<<(button-1);
    }
    pthread_mutex_unlock(&window_lock);
}

int XQueryKeymap(Display *display,char keys[32])
{
    GV_XREQUEST(display,X_QueryKeymap,true);
    pthread_mutex_lock(&window_lock);memcpy(keys,logical_keys,sizeof(logical_keys));
    pthread_mutex_unlock(&window_lock);return 1;
}

static void change_focus(Display *display, Window focus, int revert)
{
    focus_revert=revert;
    focus_transition(display,input_focus,focus,keyboard_grab ? NotifyWhileGrabbed:NotifyNormal);
    input_focus=focus;
}

int XGetInputFocus(Display *display, Window *focus, int *revert)
{
    GV_XREQUEST(display,X_GetInputFocus,true);
    (void) display;
    pthread_mutex_lock(&window_lock);
    *focus = input_focus;
    *revert = focus_revert;
    pthread_mutex_unlock(&window_lock);
    return 1;
}

int XSetInputFocus(Display *display, Window focus, int revert, Time time)
{
    GV_XREQUEST(display,X_SetInputFocus,false);
    if(revert!=RevertToNone&&revert!=RevertToPointerRoot&&revert!=RevertToParent)
        return gv_direct_xerror(display,BadValue,revert);
    pthread_mutex_lock(&window_lock);
    struct local_window *window=find_window(focus);int error=0;
    if(focus>PointerRoot&&focus!=DefaultRootWindow(display)&&!window)error=BadWindow;
    else if(focus>PointerRoot&&!input_viewable(display,focus))error=BadMatch;
    uint32_t now=server_time(),stamp=time ? (uint32_t)time:now;
    if(!error&&time_valid(stamp,now,focus_time,has_focus_time)) {
        bool valid=true;
        if(window) {
            struct gv_direct_reply reply;
            valid=gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_REQUEST_FOCUS,
                .window=(uint32_t)top_window(window)->id},&reply);
        }
        if(valid){change_focus(display,focus,revert);focus_time=stamp;has_focus_time=true;}
        else error=BadMatch;
    }
    pthread_mutex_unlock(&window_lock);
    return error ? gv_direct_xerror(display,error,focus):1;
}

int XGrabKeyboard(Display *display, Window id, Bool owner_events, int pointer_mode,
                  int keyboard_mode, Time time)
{
    GV_XREQUEST(display,X_GrabKeyboard,true);
    if((owner_events!=False&&owner_events!=True)||(pointer_mode!=GrabModeAsync&&pointer_mode!=GrabModeSync)||
       (keyboard_mode!=GrabModeAsync&&keyboard_mode!=GrabModeSync)) {
        gv_direct_xerror(display,BadValue,0);return GrabNotViewable;
    }
    pthread_mutex_lock(&window_lock);input_display=display;int result=GrabSuccess;
    uint32_t now=server_time(),stamp=time ? (uint32_t)time:now;
    if(id!=DefaultRootWindow(display)&&!find_window(id)){gv_direct_xerror(display,BadWindow,id);result=GrabNotViewable;}
    else if(keyboard_grab&&keyboard_client!=display)result=AlreadyGrabbed;
    else if(keyboard_frozen&~owned_freezes(display))result=GrabFrozen;
    else if(!input_viewable(display,id))result=GrabNotViewable;
    else if(!time_valid(stamp,now,keyboard_grab_time,has_keyboard_grab_time))result=GrabInvalidTime;
    else {
        Window previous=keyboard_grab ? keyboard_grab:input_focus;
        keyboard_grab=id;keyboard_client=display;keyboard_trigger=0;keyboard_owner_events=owner_events;keyboard_grab_time=stamp;has_keyboard_grab_time=true;
        set_freeze_origin(FREEZE_KEYBOARD,display,X_GrabKeyboard,gv_request_scope.serial);
        freeze_modes(FREEZE_KEYBOARD,pointer_mode,keyboard_mode);
        focus_transition(display,previous,id,NotifyGrab);drain_input_locked(display);
    }
    pthread_mutex_unlock(&window_lock);return result;
}

int XUngrabKeyboard(Display *display, Time time)
{
    GV_XREQUEST(display,X_UngrabKeyboard,false);
    pthread_mutex_lock(&window_lock);uint32_t now=server_time(),stamp=time ? (uint32_t)time:now;
    if(keyboard_client==display&&time_valid(stamp,now,keyboard_grab_time,has_keyboard_grab_time)&&keyboard_grab) {
        release_keyboard_grab(display);drain_input_locked(display);
    }
    pthread_mutex_unlock(&window_lock);return 1;
}

int XGrabPointer(Display *display, Window id, Bool owner_events, unsigned mask, int pointer_mode,
                 int keyboard_mode, Window confine_to, Cursor cursor, Time time)
{
    GV_XREQUEST(display,X_GrabPointer,true);
    if(!gv_direct_valid_cursor(cursor)){gv_direct_xerror(display,BadCursor,cursor);return GrabNotViewable;}
    if((owner_events!=False&&owner_events!=True)||(mask&~GV_POINTER_MASK)||
       (pointer_mode!=GrabModeAsync&&pointer_mode!=GrabModeSync)||
       (keyboard_mode!=GrabModeAsync&&keyboard_mode!=GrabModeSync)) {
        gv_direct_xerror(display,BadValue,mask);return GrabNotViewable;
    }
    pthread_mutex_lock(&window_lock);
    input_display=display;
    bool invalid=id!=DefaultRootWindow(display)&&!find_window(id);
    Window bad=invalid ? id:confine_to;
    if(invalid||(confine_to&&confine_to!=DefaultRootWindow(display)&&!find_window(confine_to))) {
        pthread_mutex_unlock(&window_lock);gv_direct_xerror(display,BadWindow,bad);return GrabNotViewable;
    }
    uint32_t now=server_time(),stamp=time ? (uint32_t)time:now;
    if((int32_t)(stamp-now)>0||(pointer.has_grab_time&&(int32_t)(stamp-pointer.grab_time)<0)){pthread_mutex_unlock(&window_lock);return GrabInvalidTime;}
    if(active_pointer_grab()&&pointer.client!=display){pthread_mutex_unlock(&window_lock);return AlreadyGrabbed;}
    if(pointer_frozen&~owned_freezes(display)){pthread_mutex_unlock(&window_lock);return GrabFrozen;}
    bool valid = input_viewable(display,id)&&pointer_confine_viewable(display,confine_to);
    if(valid&&confine_to&&!native_pointer_confinement())valid=false;
    if (valid) {
        __typeof__(pointer) previous=pointer;
        if(!gv_direct_retain_cursor(cursor)){pthread_mutex_unlock(&window_lock);gv_direct_xerror(display,BadAlloc,cursor);return GrabNotViewable;}
        pointer.explicit_grab = id;pointer.client=display;
        pointer.grab=None;
        pointer.confine=confine_to;
        pointer.owner_events = owner_events;
        pointer.grab_mask = mask;
        pointer.cursor=cursor;
        pointer.grab_time=stamp;
        pointer.has_grab_time=true;
        if(!publish_cursors()){pointer=previous;gv_direct_release_cursor(cursor);valid=false;}
        else {
            Window from=previous.explicit_grab ? previous.explicit_grab:previous.grab ? previous.grab:
                pointer_hit ? pointer_hit:DefaultRootWindow(display);
            set_freeze_origin(FREEZE_POINTER,display,X_GrabPointer,gv_request_scope.serial);
            freeze_modes(FREEZE_POINTER,pointer_mode,keyboard_mode);
            pointer_crossing(display,from,id,NotifyGrab,stamp);
            gv_direct_release_cursor(previous.cursor);drain_input_locked(display);
        }
    }
    pthread_mutex_unlock(&window_lock);
    return valid ? GrabSuccess : GrabNotViewable;
}

int XUngrabPointer(Display *display, Time time)
{
    GV_XREQUEST(display,X_UngrabPointer,false);
    (void) display;
    pthread_mutex_lock(&window_lock);
    uint32_t now=server_time(),stamp=time ? (uint32_t)time:now;
    if((int32_t)(stamp-now)>0||(pointer.has_grab_time&&(int32_t)(stamp-pointer.grab_time)<0)){pthread_mutex_unlock(&window_lock);return 1;}
    if(pointer.client==display){release_pointer_grab(display,stamp);drain_input_locked(display);}
    pthread_mutex_unlock(&window_lock);
    return 1;
}

int XChangeActivePointerGrab(Display *display,unsigned mask,Cursor cursor,Time time)
{
    GV_XREQUEST(display,X_ChangeActivePointerGrab,false);
    unsigned valid_mask=ButtonPressMask|ButtonReleaseMask|EnterWindowMask|LeaveWindowMask|PointerMotionMask|
        PointerMotionHintMask|Button1MotionMask|Button2MotionMask|Button3MotionMask|Button4MotionMask|Button5MotionMask|
        ButtonMotionMask|KeymapStateMask;
    if(mask&~valid_mask)return gv_direct_xerror(display,BadValue,mask);
    if(!gv_direct_valid_cursor(cursor))return gv_direct_xerror(display,BadCursor,cursor);
    pthread_mutex_lock(&window_lock);bool ok=true;
    uint32_t now=server_time(),stamp=time ? (uint32_t)time:now;
    if(pointer.client==display&&(pointer.explicit_grab||pointer.grab)&&(int32_t)(stamp-now)<=0&&
       (!pointer.has_grab_time||(int32_t)(stamp-pointer.grab_time)>=0)) {
        ok=gv_direct_retain_cursor(cursor);
        if(ok){Cursor previous=pointer.cursor;long previous_mask=pointer.grab_mask;
            pointer.cursor=cursor;pointer.grab_mask=mask;ok=publish_cursors();
            if(ok)gv_direct_release_cursor(previous);
            else {pointer.cursor=previous;pointer.grab_mask=previous_mask;gv_direct_release_cursor(cursor);}}
    }
    pthread_mutex_unlock(&window_lock);return ok ? 1:gv_direct_xerror(display,BadAlloc,cursor);
}

static bool replace_words(struct local_window *window, Atom property, Atom type,
                           const uint32_t *words, size_t count)
{
    Display *display=window->attributes.screen->display;
    struct window_property **link=property_link(display,window->id,property);
    if (!link) return false;
    struct window_property *entry=*link;
    if (entry && entry->type == type && entry->format == 32 && entry->size == count*4 &&
        (!count || !memcmp(entry->data,words,count*4))) return true;
    unsigned char *bytes=malloc(count ? count*4 : 1);
    if (!bytes) return false;
    if (count) memcpy(bytes,words,count*4);
    if (!entry) {
        entry=calloc(1,sizeof(*entry));
        if (!entry) { free(bytes); return false; }
        entry->name=property; *link=entry;
    }
    free(entry->data); entry->data=bytes; entry->size=count*4; entry->type=type; entry->format=32;
    post_property(display,window->id,property,PropertyNewValue);
    return true;
}

static bool set_wm_state(struct local_window *window, uint32_t flags, int icccm_state, bool publish)
{
    Display *display=window->attributes.screen->display;
    Atom property=XInternAtom(display,"_NET_WM_STATE",False);
    struct window_property *entry=*property_link(display,window->id,property);
    size_t count=entry && entry->type == XA_ATOM && entry->format == 32 ? entry->size/4 : 0, used=0;
    const uint32_t *old=count ? (const uint32_t *)entry->data : NULL;
    uint32_t known[sizeof(wm_state_atoms)/sizeof(*wm_state_atoms)];
    if (count > GV_DIRECT_TRANSFER_LIMIT/4 - sizeof(known)/sizeof(*known)) return false;
    uint32_t *result=malloc(count*4+sizeof(known));
    if (!result) return false;
    for (size_t j=0;j<sizeof(known)/sizeof(*known);++j) known[j]=XInternAtom(display,wm_state_atoms[j].name,False);
    for (size_t i=0;i<count;++i) {
        bool recognized=false;
        for (size_t j=0;j<sizeof(known)/sizeof(*known);++j) if (old[i] == known[j]) recognized=true;
        if (!recognized) result[used++]=old[i];
    }
    for (size_t j=0;j<sizeof(known)/sizeof(*known);++j) if (flags & wm_state_atoms[j].flag) result[used++]=known[j];
    bool changed=replace_words(window,property,XA_ATOM,result,used);free(result);
    if (!changed) return false;
    Atom state=XInternAtom(display,"WM_STATE",False);
    uint32_t values[2]={(uint32_t)icccm_state,None};
    if (!replace_words(window,state,state,values,2)) return false;
    if (publish) update_wm(window);
    return true;
}

static bool wm_client_message(Display *display, XClientMessageEvent *message)
{
    if (message->format != 32) return false;
    struct local_window *window=find_window(message->window);
    if (!window || window->parent != DefaultRootWindow(display)) return false;
    struct gv_direct_wm state=window_wm_state(window);
    if (message->message_type == XInternAtom(display,"_NET_WM_STATE",False)) {
        long action=message->data.l[0];
        if (action < 0 || action > 2) return false;
        for (size_t j=0;j<sizeof(wm_state_atoms)/sizeof(*wm_state_atoms);++j) {
            Atom atom=XInternAtom(display,wm_state_atoms[j].name,False);
            if (atom != (Atom)message->data.l[1] && atom != (Atom)message->data.l[2]) continue;
            if (!action) state.state &= ~wm_state_atoms[j].flag;
            else if (action == 1) state.state |= wm_state_atoms[j].flag;
            else state.state ^= wm_state_atoms[j].flag;
        }
        return set_wm_state(window,state.state,state.state & GV_DIRECT_WM_HIDDEN ? IconicState : NormalState,true);
    }
    if (message->message_type == XInternAtom(display,"WM_CHANGE_STATE",False)) {
        if (message->data.l[0] == IconicState) state.state |= GV_DIRECT_WM_HIDDEN;
        else if (message->data.l[0] == NormalState) state.state &= ~GV_DIRECT_WM_HIDDEN;
        else return false;
        return set_wm_state(window,state.state,(int)message->data.l[0],true);
    }
    if (message->message_type == XInternAtom(display,"_NET_ACTIVE_WINDOW",False)) {
        state.state &= ~GV_DIRECT_WM_HIDDEN;
        if (!set_wm_state(window,state.state,NormalState,true)) return false;
        struct gv_direct_reply reply;
        return gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_REQUEST_FOCUS,.window=window->id},&reply);
    }
    return false;
}

Status XSendEvent(Display *display, Window id, Bool propagate, long mask, XEvent *event)
{
    GV_XREQUEST(display,X_SendEvent,false);
    bool known_type=event&&((event->type>=KeyPress&&event->type<LASTEvent)||
        (event->type==GV_SHAPE_EVENT+ShapeNotify&&gv_region_available()));
    if(!event || (propagate!=True&&propagate!=False) || (mask & ~((1L<<25)-1)) ||
       !known_type ||
       (event->type==ClientMessage && event->xclient.format!=8 && event->xclient.format!=16 && event->xclient.format!=32))
        return gv_direct_xerror(display,BadValue,0);
    pthread_mutex_lock(&window_lock);
    Window root=DefaultRootWindow(display),stop=None;
    if(id==PointerWindow)id=pointer_hit ? pointer_hit:root;
    else if(id==InputFocus){
        if(input_focus==None){pthread_mutex_unlock(&window_lock);return 1;}
        Window hit=pointer_hit ? pointer_hit:root;
        id=input_focus==PointerRoot||input_descendant(display,hit,input_focus) ? hit:input_focus;
        if(input_focus!=PointerRoot)stop=input_focus;
    }
    if(id==root&&event->type==ClientMessage&&wm_client_message(display,&event->xclient)){
        pthread_mutex_unlock(&window_lock);return 1;
    }
    struct local_window *window=find_window(id);
    if(!window&&id!=root){pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadWindow,id);}
    XEvent copy=*event;copy.xany.display=display;copy.xany.send_event=True;
    if(!mask){
        /* NoEventMask addresses the destination's creator, not the sender.
         * A retained window whose creator disconnected has no recipient. */
        if(!gv_direct_clipboard_event(&copy))post_window_owner(window,&copy);
    }else{
        for(unsigned depth=0;depth<=256;++depth){
            if(combined_mask(window)&mask){
                if(!gv_direct_clipboard_event(&copy))post_selected(window,mask,&copy);
                break;
            }
            if(!propagate||!window||id==stop)break;
            mask&=~window->attributes.do_not_propagate_mask;
            if(!mask)break;
            id=window->parent;window=find_window(id);
        }
    }
    pthread_mutex_unlock(&window_lock);
    return 1; /* Success does not require a recipient. */
}

static Window key_target(Display *display,long mask)
{
    Window hit=pointer_hit ? pointer_hit:DefaultRootWindow(display),focus=input_focus;
    Window target=None;
    if(focus!=None) {
        Window normal=focus==PointerRoot||input_descendant(display,hit,focus) ? hit:focus;
        if(input_viewable(display,normal))target=input_recipient(display,normal,mask,focus==PointerRoot ? None:focus);
    }
    if(keyboard_grab&&(!keyboard_owner_events||!target||!(selected_mask(find_window(target),keyboard_client)&mask)))target=keyboard_grab;
    return target;
}
static bool post_key(Display *display, Window forced, const struct gv_direct_event *input,Display *consumed)
{
    Window hit=pointer_hit ? pointer_hit:DefaultRootWindow(display);
    int type=input->type==GV_DIRECT_KEY_DOWN ? KeyPress:KeyRelease;
    Window target=forced ? forced:key_target(display,type==KeyPress ? KeyPressMask:KeyReleaseMask);
    if(!target)return false;
    int x,y;window_origin(find_window(target),&x,&y);
    XEvent event={.xkey={.type=type,.display=display,.window=target,.root=DefaultRootWindow(display),
        .subwindow=input_child(display,target,hit),.time=input->time,.x=pointer.x_root-x,.y=pointer.y_root-y,
        .x_root=pointer.x_root,.y_root=pointer.y_root,.keycode=input->detail,
        .state=(pointer.state&GV_BUTTON_STATE)|input->modifiers,.same_screen=True}};
    if(keyboard_grab)return gv_direct_post_key_event(keyboard_client,&event,input);
    bool posted=false;long mask=type==KeyPress ? KeyPressMask:KeyReleaseMask;
    for(struct window_events *e=*event_selections(find_window(target));e;e=e->next)
        if(e->client!=consumed&&(e->mask&mask))posted=gv_direct_post_key_event(e->client,&event,input)||posted;
    return posted;
}

static void post_structure(Display *display, const struct local_window *window, XEvent *event)
{
    (void)display;
    event->xany.window=window->id;
    post_selected((struct local_window *)window,StructureNotifyMask,event);
    event->xany.window=window->parent;
    post_selected(find_window(window->parent),SubstructureNotifyMask,event);
}

static void post_configure(Display *display, const struct local_window *window)
{
    const XWindowAttributes *a=&window->attributes;
    Window below=None;
    for (struct local_window *w=window->next;w;w=w->next)
        if (w->parent == window->parent) { below=w->id; break; }
    XEvent event={.xconfigure={.type=ConfigureNotify,.display=display,.window=window->id,
        .x=a->x,.y=a->y,.width=a->width,.height=a->height,.border_width=a->border_width,
        .above=below,.override_redirect=a->override_redirect}};
    post_structure(display,window,&event);
}

static void post_close(Display *display, struct local_window *window)
{
    Atom protocols = XInternAtom(display, "WM_PROTOCOLS", True);
    Atom close = XInternAtom(display, "WM_DELETE_WINDOW", True);
    struct window_property *property = *property_link(display, window->id, protocols);
    if (property && close && property->format == 32) {
        for (size_t offset = 0; offset < property->size; offset += sizeof(uint32_t)) {
            uint32_t atom;
            memcpy(&atom, property->data + offset, sizeof(atom));
            if (atom == close) {
                XEvent event = {.xclient = {.type = ClientMessage, .display = display,
                                            .window = window->id, .send_event = True,
                                            .message_type = protocols, .format = 32,
                                            .data.l = {(long) close, CurrentTime}}};
                post_window_owner(window,&event);
                break;
            }
        }
    }
}

Bool XTranslateCoordinates(Display *display, Window source, Window destination,
                           int source_x, int source_y, int *destination_x, int *destination_y,
                           Window *child_id)
{
    GV_XREQUEST(display,X_TranslateCoords,true);
    Window root = DefaultRootWindow(display);
    pthread_mutex_lock(&window_lock);
    struct local_window *from = find_window(source);
    struct local_window *to = find_window(destination);
    bool valid = (from || source == root) && (to || destination == root);
    if (valid) {
        int from_x, from_y, to_x, to_y;
        window_origin(from, &from_x, &from_y);
        window_origin(to, &to_x, &to_y);
        *destination_x = from_x + source_x - to_x;
        *destination_y = from_y + source_y - to_y;
        struct local_window *child = child_at(destination, *destination_x, *destination_y);
        *child_id = child ? child->id : None;
    }
    pthread_mutex_unlock(&window_lock);
    return valid;
}

Bool XQueryPointer(Display *display, Window id, Window *root, Window *child_id,
                   int *root_x, int *root_y, int *x, int *y, unsigned int *mask)
{
    GV_XREQUEST(display,X_QueryPointer,true);
    pthread_mutex_lock(&window_lock);
    bool valid=id==DefaultRootWindow(display)||find_window(id)!=NULL;
    if(!valid){pthread_mutex_unlock(&window_lock);gv_direct_xerror(display,BadWindow,id);return False;}
    int px,py;unsigned state;Window top;
    if(pointer_frozen){px=pointer.x_root;py=pointer.y_root;state=(pointer.state&GV_BUTTON_STATE)|keyboard_modifiers;top=pointer.top;}
    else if(!native_pointer_snapshot(&px,&py,&state,&top)){pthread_mutex_unlock(&window_lock);gv_direct_xerror(display,BadImplementation,id);return False;}
    *gv_direct_motion_hint(display)=None;
    if(keyboard_frozen)state=(state&GV_BUTTON_STATE)|keyboard_modifiers;
    int wx,wy;window_origin(find_window(id),&wx,&wy);
    *root=DefaultRootWindow(display);*root_x=px;*root_y=py;
    *x=px-wx;*y=py-wy;*mask=state;
    *child_id=input_child(display,id,hit_pointer_at(display,find_window(top),px,py));
    pthread_mutex_unlock(&window_lock);return True;
}

int XWarpPointer(Display *display,Window source,Window destination,int src_x,int src_y,
                 unsigned width,unsigned height,int dst_x,int dst_y)
{
    GV_XREQUEST(display,X_WarpPointer,false);pthread_mutex_lock(&window_lock);
    Window root=DefaultRootWindow(display),bad=None;
    if(destination&&destination!=root&&!find_window(destination))bad=destination;
    else if(source&&source!=root&&!find_window(source))bad=source;
    if(bad){pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadWindow,bad);}
    int px,py;unsigned state;Window top;
    if(!native_pointer_snapshot(&px,&py,&state,&top))goto failed;
    /* Core request fields are INT16/CARD16. Source testing uses physical
     * coordinates even when logical device processing is frozen. */
    src_x=(int16_t)src_x;src_y=(int16_t)src_y;dst_x=(int16_t)dst_x;dst_y=(int16_t)dst_y;
    width=(uint16_t)width;height=(uint16_t)height;
    if(source) {
        int sx,sy;window_origin(find_window(source),&sx,&sy);
        Window hit=hit_pointer_at(display,find_window(top),px,py);
        /* Match the core server's inclusive explicit source limit. A zero
         * extent imposes no extra upper limit beyond the visible source. */
        if(!input_descendant(display,hit,source)||px<(int64_t)sx+src_x||py<(int64_t)sy+src_y||
           (width&&px>(int64_t)sx+src_x+width)||(height&&py>(int64_t)sy+src_y+height)) {
            pthread_mutex_unlock(&window_lock);return 1;
        }
    }
    int x=px,y=py;if(destination)window_origin(find_window(destination),&x,&y);
    int64_t wx=(int64_t)x+dst_x,wy=(int64_t)y+dst_y;
    int limit_x=DisplayWidth(display,DefaultScreen(display)),limit_y=DisplayHeight(display,DefaultScreen(display));
    if(limit_x<=0||limit_y<=0)goto failed;
    wx=wx<0 ? 0:wx>=limit_x ? limit_x-1:wx;wy=wy<0 ? 0:wy>=limit_y ? limit_y-1:wy;
    struct gv_direct_reply reply;
    if(!gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_POINTER_WARP,.window=root,.x=wx,.y=wy},&reply))goto failed;
    pthread_mutex_unlock(&window_lock);return 1;
failed:
    pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadImplementation,root);
}

static unsigned button_mask(unsigned button)
{
    return button >= 1 && button <= 5 ? Button1Mask << (button - 1) : 0;
}

static bool post_pointer(Display *client,Window target,long selected,XEvent *event)
{
    bool hint=event->type==MotionNotify&&(selected&PointerMotionHintMask);
    if(hint&&*gv_direct_motion_hint(client)==target)return false;
    if(event->type==MotionNotify)event->xmotion.is_hint=hint ? NotifyHint:NotifyNormal;
    if(!gv_direct_post_event(client,event))return false;
    if(hint)*gv_direct_motion_hint(client)=target;
    return true;
}
static Window deliver_pointer(Display *display,Window hit,const struct gv_direct_event *input,int type,unsigned state,Window forced)
{
    long mask=pointer_event_mask(type,state);Window grab=active_pointer_grab();
    Window target=(!grab||pointer.owner_events) ? input_recipient(display,hit,mask,None):None;
    long selected=0;
    if(grab&&target){
        selected=selected_mask(find_window(target),pointer.client);
        if(!(selected&mask))target=None;
    }
    if(!target&&grab&&(pointer.grab_mask&mask)){target=grab;selected=pointer.grab_mask;}
    if(forced){target=forced;selected=0;}
    if(!target)return None;
    int x,y;window_origin(find_window(target),&x,&y);x=pointer.x_root-x;y=pointer.y_root-y;
    Window child=input_child(display,target,hit);XEvent event={0};
    if(type==MotionNotify)event.xmotion=(XMotionEvent){.type=type,.display=display,.window=target,
        .root=DefaultRootWindow(display),.subwindow=child,.time=input->time,.x=x,.y=y,
        .x_root=pointer.x_root,.y_root=pointer.y_root,.state=state,.same_screen=True};
    else event.xbutton=(XButtonEvent){.type=type,.display=display,.window=target,
        .root=DefaultRootWindow(display),.subwindow=child,.time=input->time,.x=x,.y=y,
        .x_root=pointer.x_root,.y_root=pointer.y_root,.state=state,.button=input->detail,.same_screen=True};
    bool posted=false;
    if(grab)posted=post_pointer(pointer.client,target,selected,&event);
    else for(struct window_events *e=*event_selections(find_window(target));e;e=e->next)
        if(e->mask&mask)posted=post_pointer(e->client,target,e->mask,&event)||posted;
    return posted ? target:None;
}

static bool dispatch_input_locked(Display *display,const struct pending_input *event)
{
    if(event->event.type==GV_DIRECT_KEY_STATE) {
        memcpy(logical_keys,(const char *)&event->event+offsetof(struct gv_direct_event,x),sizeof(logical_keys));logical_keys[0]=0;
        keyboard_modifiers=event->event.modifiers&255;
        pointer.state=(pointer.state&GV_BUTTON_STATE)|keyboard_modifiers;
        if(keyboard_trigger&&!(logical_keys[keyboard_trigger>>3]&(1u<<(keyboard_trigger&7))))
            release_keyboard_grab(display);
        return false;
    }
    struct gv_direct_event input=event->event;
    bool keyboard=input_device(&input)!=0;
    bool key=input.type==GV_DIRECT_KEY_DOWN||input.type==GV_DIRECT_KEY_UP;
    if(key&&(input.detail<(unsigned)display->min_keycode||input.detail>(unsigned)display->max_keycode||
               (input.width&~(GV_DIRECT_KEY_MODIFIER|GV_DIRECT_KEY_PHYSICAL|GV_DIRECT_KEY_OFFER))))return false;
    bool modifier=key&&(input.width&GV_DIRECT_KEY_MODIFIER);
    unsigned physical=key&&(input.width&GV_DIRECT_KEY_PHYSICAL) ? input.height&255:input.modifiers&255;
    if(!event->queued&&!keyboard_frozen&&!modifier)keyboard_modifiers=physical;
    if(keyboard) {
        gv_direct_reset_motion_hints();
        /* Shortcut translation may remove a physical modifier as well as add
         * one (Command becomes Control, not Control+Meta). Keep the physical
         * state for queries/freeze/replay and apply the delta only to this key. */
        unsigned removed=key&&(input.width&GV_DIRECT_KEY_PHYSICAL) ? event->event.height&~event->event.modifiers:0;
        unsigned added=key&&(input.width&GV_DIRECT_KEY_PHYSICAL) ? event->event.modifiers&~event->event.height:0;
        input.modifiers=(keyboard_modifiers&~removed)|added;
        if(event->text) {
            pthread_mutex_unlock(&window_lock);
            bool posted=gv_direct_input_text(display,&input,event->text->text,event->text->bytes);
            pthread_mutex_lock(&window_lock);
            return posted&&input.type==GV_DIRECT_TEXT_COMMIT;
        }
        bool activated=activate_passive_key(display,event);
        int interpreted=0;Display *consumed=NULL;
        if(event->key&&!keyboard_grab) {
            Window target=key_target(display,KeyPressMask);
            pthread_mutex_unlock(&window_lock);
            interpreted=gv_direct_input_key(display,target,event->key->token,input.modifiers|(pointer.state&GV_BUTTON_STATE),&consumed);
            pthread_mutex_lock(&window_lock);
            if(interpreted<0)input_error(consumed ? consumed:display);
        }
        bool posted=post_key(display,activated ? keyboard_grab:None,&input,interpreted ? consumed:NULL);
        if(input.detail<256) {
            if(input.type==GV_DIRECT_KEY_DOWN)logical_keys[input.detail>>3]|=1u<<(input.detail&7);
            else logical_keys[input.detail>>3]&=~(1u<<(input.detail&7));
        }
        keyboard_modifiers=physical;pointer.state=(pointer.state&GV_BUTTON_STATE)|keyboard_modifiers;
        if(getenv("GVN_DIRECT_TRACE_INPUT"))fprintf(stderr,"gv-direct: logical key type=%u code=%u state=%#x held=%u\n",input.type,input.detail,keyboard_modifiers,input.detail<256&&!!(logical_keys[input.detail>>3]&(1u<<(input.detail&7))));
        if(input.type==GV_DIRECT_KEY_UP&&keyboard_trigger==input.detail)release_keyboard_grab(display);
        return posted;
    }
    pointer.x_root=event->root_x;pointer.y_root=event->root_y;pointer.top=input.window;
    struct local_window *top=find_window(input.window);
    if((!viewable(top)||input.window==DefaultRootWindow(display))&&!(input.width&GV_DIRECT_POINTER_ROOT))
        top=child_at(DefaultRootWindow(display),pointer.x_root,pointer.y_root);
    Window hit=hit_pointer_at(display,top,pointer.x_root,pointer.y_root);
    bool moved_window=hit!=(pointer_hit ? pointer_hit:DefaultRootWindow(display));
    if(trace_pointer_input())fprintf(stderr,"gv-direct: pointer dispatch order=%llu type=%u root=%d,%d old_hit=%#lx hit=%#lx grab=%#lx queued=%d crossing=%d\n",
        (unsigned long long)event->order,input.type,pointer.x_root,pointer.y_root,pointer_hit,hit,active_pointer_grab(),event->queued,moved_window);
    unsigned previous_state=pointer.state;
    pointer.state=(pointer.state&GV_BUTTON_STATE)|keyboard_modifiers;
    if(pointer.state!=previous_state)gv_direct_reset_motion_hints();
    update_pointer_hit(display,hit,input.time);
    if(input.type!=GV_DIRECT_MOTION)gv_direct_reset_motion_hints();
    switch(input.type) {
    case GV_DIRECT_MOTION:
        return !moved_window&&deliver_pointer(display,hit,&input,MotionNotify,pointer.state,None)!=None;
    case GV_DIRECT_BUTTON_DOWN: {
        bool activated=activate_passive_button(display,hit,event);
        Window receiver=!active_pointer_grab() ? input_recipient(display,hit,ButtonPressMask,None):None;
        if(receiver) {
            struct window_events *selected=*event_selections(find_window(receiver));
            while(selected&&!(selected->mask&ButtonPressMask))selected=selected->next;
            __typeof__(pointer) previous=pointer;
            pointer.grab=receiver;pointer.client=selected->client;pointer.grab_mask=selected->mask&GV_POINTER_MASK;
            pointer.owner_events=(selected->mask&OwnerGrabButtonMask)!=0;
            pointer.grab_time=input.time;pointer.has_grab_time=true;
            if(!publish_cursors()) {
                pointer=previous;gv_direct_input_failed(selected->client,EIO);
                pointer.state|=button_mask(input.detail);set_logical_button(input.detail,true);return false;
            }
            set_freeze_origin(FREEZE_POINTER,pointer.client,X_GrabPointer,LastKnownRequestProcessed(pointer.client));
            freeze_modes(FREEZE_POINTER,GrabModeAsync,GrabModeAsync);
            pointer_crossing(display,hit,receiver,NotifyGrab,input.time);
        }
        bool posted=deliver_pointer(display,hit,&input,ButtonPress,pointer.state,activated ? active_pointer_grab():None)!=None;
        pointer.state|=button_mask(input.detail);set_logical_button(input.detail,true);return posted;
    }
    case GV_DIRECT_BUTTON_UP: {
        bool posted=deliver_pointer(display,hit,&input,ButtonRelease,pointer.state,None)!=None;
        pointer.state&=~button_mask(input.detail);set_logical_button(input.detail,false);
        if(!logical_buttons_down&&pointer.grab&&!pointer.explicit_grab)
            release_pointer_grab(display,input.time);
        return posted;
    }
    }
    return false;
}

void gv_direct_receive_event(Display *display,const struct gv_direct_event *input)
{
    Display *input_gate __attribute__((cleanup(unlock_input_display)))=display;XLockDisplay(display);
    GV_SERVER_SCOPE();pthread_mutex_lock(&window_lock);input_display=display;
    if(input->type==GV_DIRECT_PREEDIT||input->type==GV_DIRECT_TEXT_COMMIT) {
        receive_text_locked(display,input);settle_input_locked(display);pthread_mutex_unlock(&window_lock);return;
    }
    if(input->type==GV_DIRECT_KEY_CAPACITY) {
        recover_input_queue(display);pthread_mutex_unlock(&window_lock);return;
    }
    if(input->type==GV_DIRECT_CAPTURE_LOST) {
        if(input->detail==cursor_scene_generation&&active_pointer_grab()) {
            fprintf(stderr,"gv-direct: native pointer capture lost; releasing grab\n");
            release_pointer_grab(display,input->time);drain_input_locked(display);
        }
        pthread_mutex_unlock(&window_lock);return;
    }
    if(input->type==GV_DIRECT_KEY_STATE) {
        accept_input_locked(display,(struct pending_input){.event=*input});
        settle_input_locked(display);pthread_mutex_unlock(&window_lock);return;
    }
    if(input->type==GV_DIRECT_KEY_DOWN||input->type==GV_DIRECT_KEY_UP) {
        struct pending_input event={.event=*input};
        if(input->width&GV_DIRECT_KEY_OFFER) {
            if(input->type!=GV_DIRECT_KEY_DOWN||!(event.key=retain_native_key((uint32_t)input->x))) {
                input_error(display);pthread_mutex_unlock(&window_lock);return;
            }
        }
        accept_input_locked(display,event);settle_input_locked(display);pthread_mutex_unlock(&window_lock);return;
    }
    struct local_window *top=find_window(input->window);
    bool root=input->window==DefaultRootWindow(display);
    bool absolute_pointer=input->type>=GV_DIRECT_MOTION&&input->type<=GV_DIRECT_WHEEL&&
        input->width==GV_DIRECT_POINTER_ROOT;
    if(!absolute_pointer&&((!root&&(!top||top->parent!=DefaultRootWindow(display)))||
       (top&&!viewable(top)&&input->type!=GV_DIRECT_WM_STATE))) {
        pthread_mutex_unlock(&window_lock);return;
    }
    if(input->type>=GV_DIRECT_MOTION&&input->type<=GV_DIRECT_WHEEL) {
        if(input->width&~GV_DIRECT_POINTER_ROOT){pthread_mutex_unlock(&window_lock);return;}
        int x=0,y=0;if(!(input->width&GV_DIRECT_POINTER_ROOT))window_origin(top,&x,&y);
        int64_t root_x=(int64_t)x+input->x,root_y=(int64_t)y+input->y;
        if(root_x<INT_MIN||root_x>INT_MAX||root_y<INT_MIN||root_y>INT_MAX) {
            pthread_mutex_unlock(&window_lock);return;
        }
        if(input->type>=GV_DIRECT_BUTTON_DOWN&&input->type<=GV_DIRECT_WHEEL&&(!input->detail||input->detail>255)) {
            pthread_mutex_unlock(&window_lock);return;
        }
        struct pending_input event={.event=*input,.root_x=root_x,.root_y=root_y};
        if(input->type==GV_DIRECT_WHEEL) {
            event.event.type=GV_DIRECT_BUTTON_DOWN;accept_input_locked(display,event);
            event.event.type=GV_DIRECT_BUTTON_UP;accept_input_locked(display,event);
        } else accept_input_locked(display,event);
        settle_input_locked(display);pthread_mutex_unlock(&window_lock);return;
    }
    if(root){pthread_mutex_unlock(&window_lock);return;}
    if (input->type >= GV_DIRECT_FOCUS_IN) {
        struct local_window *focused_top = top_window(find_window(input_focus));
        XWindowAttributes *a = &top->attributes;
        switch (input->type) {
        case GV_DIRECT_WM_STATE: {
            int result=native_state_layout(display,top,input->detail);
            if(result<0){pthread_mutex_unlock(&window_lock);gv_direct_lifecycle_failure(display,"native window state rollback refused");}
            if(!result)gv_direct_async_error(display,BadAlloc,X_ChangeProperty,NextRequest(display),top->id);
            break;
        }
        case GV_DIRECT_FOCUS_IN:
            if (focused_top != top)
                change_focus(display, top->id, RevertToParent);
            break;
        case GV_DIRECT_FOCUS_OUT:
            if (focused_top == top)
                change_focus(display, None, RevertToNone);
            break;
        case GV_DIRECT_GEOMETRY:
            if (input->width && input->height &&
                input->width <= UINT16_MAX && input->height <= UINT16_MAX &&
                (a->x != input->x || a->y != input->y ||
                 a->width != (int) input->width || a->height != (int) input->height)) {
                XWindowAttributes next=*a;
                next.x=input->x;next.y=input->y;next.width=input->width;next.height=input->height;
                if(!configure_layout(display,top,next,NULL,false,Above,true)) {
                    reject_native_layout(top,&next);
                    gv_direct_async_error(display,BadAlloc,X_ConfigureWindow,NextRequest(display),top->id);
                }
            }
            break;
        case GV_DIRECT_CLOSE:
            post_close(display, top);
            break;
        }
        settle_input_locked(display);pthread_mutex_unlock(&window_lock);
        return;
    }
    pthread_mutex_unlock(&window_lock);
}

static void change_attributes(XWindowAttributes *window, unsigned long mask,
                              const XSetWindowAttributes *attributes)
{
    if (mask & CWBitGravity)
        window->bit_gravity = attributes->bit_gravity;
    if (mask & CWWinGravity)
        window->win_gravity = attributes->win_gravity;
    if (mask & CWBackingStore)
        window->backing_store = attributes->backing_store;
    if (mask & CWBackingPlanes)
        window->backing_planes = attributes->backing_planes;
    if (mask & CWBackingPixel)
        window->backing_pixel = attributes->backing_pixel;
    if (mask & CWSaveUnder)
        window->save_under = attributes->save_under;
    if (mask & CWDontPropagate)
        window->do_not_propagate_mask = attributes->do_not_propagate_mask;
    if (mask & CWOverrideRedirect)
        window->override_redirect = attributes->override_redirect;
    if ((mask & CWColormap) && attributes->colormap != CopyFromParent)
        window->colormap = attributes->colormap;
}

static bool set_background_locked(struct local_window *window, unsigned long mask,
                                  const XSetWindowAttributes *attributes)
{
    if (!(mask & (CWBackPixel|CWBackPixmap))) return true;
    XSetWindowAttributes reset;
    if(window==&root_window&&(mask&CWBackPixmap)&&!(mask&CWBackPixel)&&attributes->background_pixmap<=ParentRelative) {
        reset=*attributes;reset.background_pixel=0;attributes=&reset;mask=(mask&~CWBackPixmap)|CWBackPixel;
    }
    bool pixmap=(mask & CWBackPixmap) != 0 && !(mask & CWBackPixel);
    Pixmap next=pixmap ? attributes->background_pixmap : None;
    if (next == ParentRelative) {
        struct local_window *parent=surface_window(window->parent);
        XWindowAttributes root;
        if (!parent) gv_get_root_attributes(window->attributes.screen->display,&root);
        if (window->attributes.depth != (parent ? parent->attributes.depth : root.depth)) return false;
    } else if (next) {
        struct local_pixmap *resource=*pixmap_link(next);
        if (!resource || resource->deleted || resource->depth != (unsigned)window->attributes.depth ||
            resource->references == UINT_MAX) return false;
        ++resource->references;
    }
    if (window->background_pixmap > ParentRelative) release_pixmap_locked(pixmap_link(window->background_pixmap));
    window->background_pixmap=next;window->background_is_pixmap=pixmap;
    if (!pixmap) window->background=attributes->background_pixel;
    return true;
}

static bool set_border_locked(struct local_window *window, unsigned long mask,
                              const XSetWindowAttributes *attributes)
{
    if (!(mask & (CWBorderPixel|CWBorderPixmap))) return true;
    Pixmap next=None;
    unsigned long pixel=0;
    if (mask & CWBorderPixel) pixel=attributes->border_pixel;
    else if (attributes->border_pixmap == CopyFromParent) {
        struct local_window *parent=surface_window(window->parent);
        XWindowAttributes root;
        if (!parent) gv_get_root_attributes(window->attributes.screen->display,&root);
        if (window->attributes.depth != (parent ? parent->attributes.depth : root.depth)) return false;
        if (parent) { next=parent->border_pixmap;pixel=parent->border_pixel; }
    } else next=attributes->border_pixmap;
    if (next) {
        struct local_pixmap *resource=*pixmap_link(next);
        bool inherited=!(mask & CWBorderPixel) && attributes->border_pixmap == CopyFromParent;
        if (!resource || (!inherited && resource->deleted) || resource->depth != (unsigned)window->attributes.depth ||
            resource->references == UINT_MAX) return false;
        ++resource->references;
    }
    Pixmap previous=window->border_pixmap;unsigned long previous_pixel=window->border_pixel;
    bool dirty=window->border_dirty,native=window->border_native_tile;
    window->border_pixmap=next;window->border_pixel=pixel;window->border_dirty=true;
    if((window->native_drawable||window->shape_native||(window!=&root_window&&viewable(window)))&&!publish_appearance(window,false)) {
        window->border_pixmap=previous;window->border_pixel=previous_pixel;
        window->border_dirty=dirty;window->border_native_tile=native;
        release_pixmap_locked(pixmap_link(next));return false;
    }
    release_pixmap_locked(pixmap_link(previous));
    return true;
}

static int validate_window_attributes(struct local_window *window, unsigned long mask,
                                       const XSetWindowAttributes *a, bool creating, XID *bad)
{
    *bad=mask;
    if (mask & ~((CWCursor<<1)-1)) return BadValue;
    if (!mask && !creating) return Success;
    XSetWindowAttributes defaults={0};
    if (!mask) a=&defaults;
    if (!a) return BadValue;
    *bad=window->id;
    unsigned long input_mask=CWWinGravity|CWEventMask|CWDontPropagate|CWOverrideRedirect|CWCursor;
    if (window->attributes.class == InputOnly && (mask & ~input_mask)) return BadMatch;
#define CHECK_VALUE(flag,field,condition) if ((mask & (flag)) && !(condition)) { *bad=a->field;return BadValue; }
    CHECK_VALUE(CWBitGravity,bit_gravity,a->bit_gravity>=ForgetGravity && a->bit_gravity<=StaticGravity);
    CHECK_VALUE(CWWinGravity,win_gravity,a->win_gravity>=UnmapGravity && a->win_gravity<=StaticGravity);
    CHECK_VALUE(CWBackingStore,backing_store,a->backing_store>=NotUseful && a->backing_store<=Always);
    CHECK_VALUE(CWSaveUnder,save_under,a->save_under==False || a->save_under==True);
    CHECK_VALUE(CWOverrideRedirect,override_redirect,a->override_redirect==False || a->override_redirect==True);
    CHECK_VALUE(CWEventMask,event_mask,!(a->event_mask & ~((1L<<25)-1)));
    long propagatable=KeyPressMask|KeyReleaseMask|ButtonPressMask|ButtonReleaseMask|PointerMotionMask|
        ButtonMotionMask|Button1MotionMask|Button2MotionMask|Button3MotionMask|Button4MotionMask|Button5MotionMask;
    CHECK_VALUE(CWDontPropagate,do_not_propagate_mask,!(a->do_not_propagate_mask & ~propagatable));
#undef CHECK_VALUE
    if((mask&CWCursor)&&!gv_direct_valid_cursor(a->cursor)){*bad=a->cursor;return BadCursor;}
    Display *display=window->attributes.screen->display;
    struct local_window *parent=find_window(window->parent);
    XWindowAttributes root;
    if (!parent) gv_get_root_attributes(display,&root);
    const XWindowAttributes *inherited=parent ? &parent->attributes:&root;
    if ((mask & CWColormap) || (creating && window->attributes.class == InputOutput)) {
        Colormap id=(mask & CWColormap) ? a->colormap : CopyFromParent;
        if (id == CopyFromParent) {
            if(window==&root_window)return BadMatch;
            if (!inherited->colormap || inherited->visual->visualid != window->attributes.visual->visualid) return BadMatch;
            id=inherited->colormap;
        }
        VisualID visual=DefaultVisual(display,DefaultScreen(display))->visualid;
        if (id != DefaultColormap(display,DefaultScreen(display))) {
            struct local_colormap *map=*colormap_link(id);
            if (!map) { *bad=id;return BadColor; }
            visual=map->visual;
        }
        if (visual != window->attributes.visual->visualid) return BadMatch;
    }
    Pixmap resources[2]={a->background_pixmap,a->border_pixmap};
    unsigned long flags[2]={CWBackPixmap,CWBorderPixmap};
    for (unsigned i=0;i<2;++i) {
        if (!(mask & flags[i]) || (mask & (i ? CWBorderPixel:CWBackPixel))) continue;
        Pixmap id=resources[i];
        if ((!i && id==ParentRelative) || (i && id==CopyFromParent)) {
            if (window->attributes.depth != inherited->depth) return BadMatch;
        } else if (id) {
            struct local_pixmap *resource=*pixmap_link(id);
            if (!resource || resource->deleted) { *bad=id;return BadPixmap; }
            if (resource->depth != (unsigned)window->attributes.depth) return BadMatch;
        }
    }
    return Success;
}

Window XCreateWindow(Display *display, Window parent, int x, int y, unsigned int width,
                     unsigned int height, unsigned int border, int depth, unsigned int class,
                     Visual *visual, unsigned long mask, XSetWindowAttributes *attributes)
{
    GV_XREQUEST(display,X_CreateWindow,false);
    if (!width || !height || width > UINT16_MAX || height > UINT16_MAX || border > UINT16_MAX || (mask && !attributes))
        return gv_direct_xerror(display,BadValue,!width || width>UINT16_MAX ? width : !height || height>UINT16_MAX ? height:border);
    struct local_window *window = calloc(1, sizeof(*window));
    if (!window)
        return gv_direct_xerror(display,BadAlloc,0);

    pthread_mutex_lock(&window_lock);
    struct local_window *ancestor = find_window(parent);
    if (hierarchy_depth(ancestor)>=256) { free(window);pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,parent); }
    XWindowAttributes base;
    if (ancestor) {
        base = ancestor->attributes;
    } else if (parent == DefaultRootWindow(display)) {
        gv_get_root_attributes(display, &base);
    } else {
        free(window);
        pthread_mutex_unlock(&window_lock);
        return gv_direct_xerror(display,BadWindow,parent);
    }
    unsigned resolved_class=class == CopyFromParent ? base.class:class;
    Visual *resolved_visual=visual ? visual:base.visual;
    bool visual_found=false;
    for (int i=0;i<base.screen->ndepths;++i) for(int j=0;j<base.screen->depths[i].nvisuals;++j)
        if (base.screen->depths[i].visuals[j].visualid == resolved_visual->visualid &&
            (resolved_class == InputOnly || base.screen->depths[i].depth == (depth ? depth:base.depth))) visual_found=true;
    int class_error=resolved_class != InputOnly && resolved_class != InputOutput ? BadValue :
        !visual_found || (resolved_class == InputOnly && (border || depth)) ||
        (resolved_class == InputOutput && base.class == InputOnly) ? BadMatch : Success;
    if (class_error) { free(window);pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,class_error,parent); }
    window->background_is_pixmap = true;
    window->id = gv_direct_alloc_id(display);
    if(!window->id){free(window);pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,0);}
    window->parent = parent;window->owner=display;
    Screen *server_screen=DefaultScreenOfDisplay(gv_direct_server_display());
    for(int i=0;i<server_screen->ndepths;++i)for(int j=0;j<server_screen->depths[i].nvisuals;++j)
        if(server_screen->depths[i].visuals[j].visualid==resolved_visual->visualid)
            resolved_visual=&server_screen->depths[i].visuals[j];
    window->attributes = (XWindowAttributes){
        .x = (short)x, .y = (short)y, .width = (int) width, .height = (int) height,
        .border_width = (int) border,
        .depth = resolved_class == InputOnly ? 0 : depth != CopyFromParent ? depth : base.depth,
        .visual = resolved_visual,
        .root = base.root,
        .class = resolved_class,
        .win_gravity = NorthWestGravity,
        .colormap = resolved_class == InputOnly ? None:base.colormap,
        .backing_planes=AllPlanes,
        .screen = server_screen,
        .map_state = IsUnmapped,
    };
    XID bad=window->id;
    int attribute_error=validate_window_attributes(window,mask,attributes,true,&bad);
    if (attribute_error) { free(window);pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,attribute_error,bad); }
    if (attributes)
        change_attributes(&window->attributes, mask, attributes);
    if (!set_background_locked(window,mask,attributes)) {
        free(window);pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,parent);
    }
    XSetWindowAttributes inherited_border={.border_pixmap=CopyFromParent};
    if (resolved_class == InputOutput && !set_border_locked(window,mask & (CWBorderPixmap|CWBorderPixel) ? mask : CWBorderPixmap,
            mask & (CWBorderPixmap|CWBorderPixel) ? attributes : &inherited_border)) {
        if (window->background_pixmap > ParentRelative) release_pixmap_locked(pixmap_link(window->background_pixmap));
        free(window);pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,parent);
    }
    if (attributes && (mask & CWCursor)) {
        if(!gv_direct_retain_cursor(attributes->cursor)) {
            if(window->background_pixmap>ParentRelative)release_pixmap_locked(pixmap_link(window->background_pixmap));
            release_pixmap_locked(pixmap_link(window->border_pixmap));free(window);pthread_mutex_unlock(&window_lock);
            return gv_direct_xerror(display,BadAlloc,attributes->cursor);
        }
        window->cursor=attributes->cursor;
    }
    int event_error=(mask&CWEventMask) ? select_events(window,display,attributes->event_mask,-1):Success;
    if(event_error){
        if(window->background_pixmap>ParentRelative)release_pixmap_locked(pixmap_link(window->background_pixmap));
        release_pixmap_locked(pixmap_link(window->border_pixmap));gv_direct_release_cursor(window->cursor);
        free(window);pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,event_error,parent);
    }
    window->next = windows;
    windows = window;
    update_stack();
    if (combined_mask(ancestor) & SubstructureNotifyMask) {
        XEvent event={.xcreatewindow={.type=CreateNotify,.display=display,.parent=parent,.window=window->id,
            .x=window->attributes.x,.y=window->attributes.y,.width=width,.height=height,.border_width=border,
            .override_redirect=window->attributes.override_redirect}};
        post_selected(ancestor,SubstructureNotifyMask,&event);
    }
    Window id = window->id;
    pthread_mutex_unlock(&window_lock);
    fprintf(stderr, "gv-direct: window created id=%lu parent=%lu size=%ux%u\n",
            id, parent, width, height);
    return id;
}

Window XCreateSimpleWindow(Display *display, Window parent, int x, int y, unsigned int width,
                           unsigned int height, unsigned int border, unsigned long border_pixel,
                           unsigned long background_pixel)
{
    XSetWindowAttributes attributes = {.border_pixel = border_pixel,
                                       .background_pixel = background_pixel};
    return XCreateWindow(display, parent, x, y, width, height, border, CopyFromParent,
                         InputOutput, NULL, CWBackPixel | CWBorderPixel, &attributes);
}

int XSelectInput(Display *display, Window id, long mask)
{
    XSetWindowAttributes attributes = {.event_mask = mask};
    return XChangeWindowAttributes(display, id, CWEventMask, &attributes);
}

int XDefineCursor(Display *display, Window id, Cursor cursor)
{
    XSetWindowAttributes attributes={.cursor=cursor};return XChangeWindowAttributes(display,id,CWCursor,&attributes);
}

int XUndefineCursor(Display *display, Window id)
{
    return XDefineCursor(display, id, None);
}

int XChangeWindowAttributes(Display *display, Window id, unsigned long mask,
                            XSetWindowAttributes *attributes)
{
    GV_XREQUEST(display,X_ChangeWindowAttributes,false);
    if (mask && !attributes) return gv_direct_xerror(display,BadValue,mask);
    pthread_mutex_lock(&window_lock);
    struct local_window *window = surface_window(id);
    bool root=window==&root_window;
    XID bad=id;
    int attribute_error=window ? validate_window_attributes(window,mask,attributes,false,&bad) : BadWindow;
    if (attribute_error) { pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,attribute_error,bad); }
    if(mask&CWEventMask){
        int error=select_events(root ? NULL:window,display,attributes->event_mask,-1);
        if(error){pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,error,id);}
        if(root)DefaultScreenOfDisplay(display)->root_input_mask=attributes->event_mask;
    }
    if (window && !set_background_locked(window,mask,attributes)) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,id);
    }
    if (window && !set_border_locked(window,mask,attributes)) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,id);
    }
    if (window && mask)
        change_attributes(&window->attributes, mask&~CWColormap, attributes);
    if (window && (mask & CWCursor)) {
        Cursor previous=window->cursor;
        if(!gv_direct_retain_cursor(attributes->cursor)){pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,attributes->cursor);}
        window->cursor=attributes->cursor;
        if(root)root_cursor=window->cursor;
        if(!publish_cursors()){window->cursor=previous;if(root)root_cursor=previous;publish_cursors();gv_direct_release_cursor(attributes->cursor);
            pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,attributes->cursor);}
        gv_direct_release_cursor(previous);
    }
    if(mask&CWColormap) {
        Colormap colormap=attributes->colormap;
        if(colormap==CopyFromParent)colormap=surface_window(window->parent)->attributes.colormap;
        if(colormap!=window->attributes.colormap) {
            bool installed=colormap==DefaultColormap(display,DefaultScreen(display));
            struct gv_event_batch batch={0};
            if(!gv_direct_event_batch_begin(&batch)){pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,id);}
            XEvent event={.xcolormap={.type=ColormapNotify,.display=display,.window=id,
                .colormap=colormap,.new=True,.state=installed ? ColormapInstalled:ColormapUninstalled}};
            post_selected(root ? NULL:window,ColormapChangeMask,&event);
            if(!gv_direct_event_batch_seal(&batch)) {
                gv_direct_event_batch_discard(&batch);pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,id);
            }
            window->attributes.colormap=colormap;window->attributes.map_installed=installed;
            gv_direct_event_batch_commit(&batch);
        }
    }
    int found = window != NULL;
    pthread_mutex_unlock(&window_lock);
    return found;
}

int XSetWindowBackground(Display *display, Window id, unsigned long pixel)
{
    XSetWindowAttributes attributes = {.background_pixel = pixel};
    return XChangeWindowAttributes(display, id, CWBackPixel, &attributes);
}

int XSetWindowBackgroundPixmap(Display *display, Window id, Pixmap pixmap)
{
    XSetWindowAttributes attributes = {.background_pixmap = pixmap};
    return XChangeWindowAttributes(display, id, CWBackPixmap, &attributes);
}

int XSetWindowBorder(Display *display, Window window, unsigned long pixel)
{
    XSetWindowAttributes attributes={.border_pixel=pixel};
    return XChangeWindowAttributes(display,window,CWBorderPixel,&attributes);
}

int XSetWindowBorderPixmap(Display *display, Window window, Pixmap pixmap)
{
    XSetWindowAttributes attributes={.border_pixmap=pixmap};
    return XChangeWindowAttributes(display,window,CWBorderPixmap,&attributes);
}

int XSetWindowBorderWidth(Display *display, Window window, unsigned width)
{
    XWindowChanges changes={.border_width=(int)width};
    return XConfigureWindow(display,window,CWBorderWidth,&changes);
}

Status XGetWindowAttributes(Display *display, Window id, XWindowAttributes *attributes)
{
    GV_XREQUEST(display,X_GetWindowAttributes,true);
    if (id == DefaultRootWindow(display)){
        pthread_mutex_lock(&window_lock);int result=gv_get_root_attributes(display,attributes);
        pthread_mutex_unlock(&window_lock);return result;
    }
    pthread_mutex_lock(&window_lock);
    struct local_window *window = find_window(id);
    if (window) {
        *attributes = window->attributes;
        attributes->your_event_mask=selected_mask(window,display);
        attributes->screen=DefaultScreenOfDisplay(display);
        for(int i=0;i<attributes->screen->ndepths;++i)
            for(int j=0;j<attributes->screen->depths[i].nvisuals;++j){
                Visual *visual=&attributes->screen->depths[i].visuals[j];
                if(visual->visualid==window->attributes.visual->visualid)attributes->visual=visual;
            }
        if (attributes->map_state == IsViewable && !visible_ancestor(window))
            attributes->map_state = IsUnviewable;
    }
    int found = window != NULL;
    pthread_mutex_unlock(&window_lock);
    return found ? 1:gv_direct_xerror(display,BadWindow,id);
}

Status XGetGeometry(Display *display, Drawable id, Window *root, int *x, int *y,
                    unsigned int *width, unsigned int *height, unsigned int *border,
                    unsigned int *depth)
{
    GV_XREQUEST(display,X_GetGeometry,true);
    XWindowAttributes attributes;
    pthread_mutex_lock(&window_lock);
    struct local_window *window=find_window(id);
    bool is_window=window != NULL || id == DefaultRootWindow(display);
    if (window) attributes=window->attributes;
    else if (is_window) gv_get_root_attributes(display,&attributes);
    if (!is_window) {
        struct local_pixmap *pixmap = *pixmap_link(id);
        bool found = pixmap && !pixmap->deleted;
        if (found) {
            *root = DefaultRootWindow(display);
            *x = *y = 0;
            *width = pixmap->width;
            *height = pixmap->height;
            *border = 0;
            *depth = pixmap->depth;
        }
        pthread_mutex_unlock(&window_lock);
        return found ? 1:gv_direct_xerror(display,BadDrawable,id);
    }
    pthread_mutex_unlock(&window_lock);
    *root = attributes.root;
    *x = attributes.x;
    *y = attributes.y;
    *width = (unsigned) attributes.width;
    *height = (unsigned) attributes.height;
    *border = (unsigned) attributes.border_width;
    *depth = (unsigned) attributes.depth;
    return 1;
}

static struct gv_direct_request native_window_request(struct local_window *window, unsigned operation)
{
    XWindowAttributes *attributes = &window->attributes;
    struct gv_direct_request request = {
        .operation = operation, .window = (uint32_t) window->id,
        .x = attributes->x, .y = attributes->y,
        .width = (uint32_t) attributes->width, .height = (uint32_t) attributes->height,
        .background = (uint32_t) window->background,
        .border_width = attributes->border_width,
    };
    if (operation == GV_DIRECT_MAP || operation == GV_DIRECT_TITLE) {
        Display *display = attributes->screen->display;
        Atom utf8 = XInternAtom(display, "_NET_WM_NAME", True);
        struct window_property *title = utf8 ? *property_link(display, window->id, utf8) : NULL;
        if (!title)
            title = *property_link(display, window->id, XA_WM_NAME);
        if (title && title->format == 8) {
            size_t length = title->size < sizeof(request.title) - 1
                                ? title->size : sizeof(request.title) - 1;
            memcpy(request.title, title->data, length);
        }
    }
    if (operation == GV_DIRECT_MAP) {
        Display *display = attributes->screen->display;
        if (attributes->override_redirect)
            request.window_flags |= GV_DIRECT_WINDOW_UNMANAGED;
        if (attributes->class == InputOnly) request.window_flags |= GV_DIRECT_WINDOW_INPUT_ONLY;
        Atom window_types = XInternAtom(display, "_NET_WM_WINDOW_TYPE", True);
        Atom tooltip = XInternAtom(display, "_NET_WM_WINDOW_TYPE_TOOLTIP", True);
        struct window_property *type = window_types ? *property_link(display, window->id, window_types) : NULL;
        if (type && tooltip && type->format == 32 && type->size >= sizeof(uint32_t)) {
            uint32_t first;
            memcpy(&first, type->data, sizeof(first));
            if (first == tooltip)
                request.window_flags |= GV_DIRECT_WINDOW_UNMANAGED | GV_DIRECT_WINDOW_TOOLTIP;
        }
    }
    return request;
}

static bool native_window(struct local_window *window, unsigned operation)
{
    if(window->parent!=window->attributes.root)return true;
    struct gv_direct_reply reply;
    return gv_direct_exchange(native_window_request(window,operation),&reply);
}

static void drawable_geometry(struct local_window *window, struct gv_direct_request *request)
{
    request->drawable = (uint32_t)window->id;
    request->parent = (uint32_t)window->parent;
    request->stack_rank = window->stack_rank;
    request->border_width = window->attributes.border_width;
    request->border_pixel = window->border_pixel;
    request->width = (uint32_t)window->attributes.width;
    request->height = (uint32_t)window->attributes.height;
    request->window_flags = viewable(window) ? 0 : GV_DIRECT_DRAWABLE_HIDDEN;
    int64_t x = 0, y = 0, left = -(int64_t)request->border_width, top = left;
    int64_t right = (int64_t)request->width+request->border_width, bottom = (int64_t)request->height+request->border_width;
    struct local_window *parent;
    while ((parent = find_window(window->parent))) {
        x += window->attributes.x + window->attributes.border_width;
        y += window->attributes.y + window->attributes.border_width;
        if (-x > left) left = -x;
        if (-y > top) top = -y;
        if (parent->attributes.width - x < right) right = parent->attributes.width - x;
        if (parent->attributes.height - y < bottom) bottom = parent->attributes.height - y;
        window = parent;
    }
    request->window = (uint32_t)window->id;
    x+=window->attributes.border_width;y+=window->attributes.border_width;
    request->x = x < INT_MIN ? INT_MIN : x > INT_MAX ? INT_MAX : (int32_t)x;
    request->y = y < INT_MIN ? INT_MIN : y > INT_MAX ? INT_MAX : (int32_t)y;
    if (right <= left || bottom <= top) {
        request->window_flags |= GV_DIRECT_DRAWABLE_HIDDEN;
        request->clip_x = request->clip_y = 0;
        request->clip_width = request->clip_height = 0;
    } else {
        request->clip_x = (int32_t)left; request->clip_y = (int32_t)top;
        request->clip_width = (uint32_t)(right - left);
        request->clip_height = (uint32_t)(bottom - top);
    }
}

static void assign_stack(struct local_window *parent, struct local_window **ordered,
                          size_t count, uint32_t *rank)
{
    parent->stack_rank = ++*rank;
    for (size_t i = count; i; --i)
        if (ordered[i - 1]->parent == parent->id)
            assign_stack(ordered[i - 1], ordered, count, rank);
    parent->stack_end = *rank;
}

static void update_stack(void)
{
    size_t count = 0;
    for (struct local_window *w = windows; w; w = w->next) ++count;
    struct local_window **ordered = count ? malloc(count * sizeof(*ordered)) : NULL;
    if (count && !ordered) return;
    size_t i = 0;
    for (struct local_window *w = windows; w; w = w->next) ordered[i++] = w;
    uint32_t rank = 0;
    for (i = count; i; --i)
        if (ordered[i - 1]->parent == ordered[i - 1]->attributes.root)
            assign_stack(ordered[i - 1], ordered, count, &rank);
    free(ordered);
}

static Cursor inherited_cursor(struct local_window *window)
{
    while(window){if(window->cursor)return window->cursor;window=find_window(window->parent);}return root_cursor;
}
#include "window-cursor-scene.h"

void gv_direct_refresh_cursors(void)
{
    pthread_mutex_lock(&window_lock);publish_cursors();pthread_mutex_unlock(&window_lock);
}

/* Native views are attached to the top-level content view. Keep them in sync
 * even when Qt changes or hides an intermediate ancestor without rebinding GL. */
static void update_drawables(struct local_window *ancestor)
{
    for (struct local_window *window = windows; window; window = window->next) {
        if (!window->native_drawable)
            continue;
        struct local_window *parent = window;
        while (parent && parent != ancestor)
            parent = find_window(parent->parent);
        if (!ancestor || parent) {
            struct gv_direct_request request = {.operation = GV_DIRECT_DRAWABLE_UPDATE};
            struct gv_direct_reply reply;
            drawable_geometry(window, &request);
            if (!window->drawable_state_valid || memcmp(&request,&window->drawable_state,sizeof(request))) {
                if (gv_direct_exchange(request, &reply)) {
                    window->drawable_state=request;window->drawable_state_valid=true;
                }
              publish_shape(window);
            }
        }
    }
    publish_cursors();
}

unsigned gv_direct_gl_window_format(Drawable id)
{
    pthread_mutex_lock(&window_lock);
    struct local_window *window=surface_window(id);
    VisualID visual=window&&window->attributes.class==InputOutput&&window->attributes.visual ? window->attributes.visual->visualid:0;
    pthread_mutex_unlock(&window_lock);
    return visual==2 ? GV_DIRECT_GL_SINGLE:visual==4 ? GV_DIRECT_GL_DOUBLE:0;
}

bool gv_direct_gl_drawable(Display *display, Drawable id, struct gv_direct_request *request)
{
    (void) display;
    pthread_mutex_lock(&window_lock);
    struct local_window *window = surface_window(id);
    bool valid = window && window->attributes.class == InputOutput;
    if (valid) {
        if(window==&root_window&&!window->native_drawable) {
            struct gv_direct_reply reply;
            valid=gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_ROOT,.window=window->id,
                .width=window->attributes.width,.height=window->attributes.height},&reply);
            if(!valid){pthread_mutex_unlock(&window_lock);return false;}
        }
        window->native_drawable = true;
        drawable_geometry(window, request);
        valid=publish_border(window)&&publish_shape(window);
    } else {
        struct local_pixmap *pixmap = *pixmap_link(id);
        if (pixmap) {
            request->drawable = (uint32_t) id;
            request->width = pixmap->width;
            request->height = pixmap->height;
            valid = true;
        }
    }
    pthread_mutex_unlock(&window_lock);
    return valid;
}

static int compare_layers(const void *a, const void *b)
{
    const struct gv_drawable_layer *left=a, *right=b;
    return (left->rank > right->rank) - (left->rank < right->rank);
}

bool gv_direct_has_children(Drawable id)
{
    pthread_mutex_lock(&window_lock);
    bool found=false;
    for (struct local_window *w=windows;w;w=w->next)
        if (w->parent == id && w->attributes.class == InputOutput && w->attributes.map_state != IsUnmapped) {
            found=true; break;
        }
    pthread_mutex_unlock(&window_lock);
    return found;
}

struct gv_drawable_layer *gv_direct_drawable_layers(Drawable id, size_t *count)
{
    *count=0;
    pthread_mutex_lock(&window_lock);
    struct local_window *base=surface_window(id);
    struct local_pixmap *pixmap=base ? NULL : *pixmap_link(id);
    if ((!base && !pixmap) || (base && base->attributes.class != InputOutput)) {
        pthread_mutex_unlock(&window_lock); return NULL;
    }
    size_t capacity=1;
    if (base) for (struct local_window *w=windows;w;w=w->next)
        if (w->stack_rank > base->stack_rank && w->stack_rank <= base->stack_end &&
            w->attributes.class == InputOutput && viewable(w)) ++capacity;
    struct gv_drawable_layer *layers=capacity <= GV_DIRECT_TRANSFER_LIMIT/sizeof(*layers) ? calloc(capacity,sizeof(*layers)) : NULL;
    if (layers) {
        unsigned width=base ? base->attributes.width : pixmap->width;
        unsigned height=base ? base->attributes.height : pixmap->height;
        layers[0]=(struct gv_drawable_layer){.id=id,.width=width,.height=height,
            .depth=base ? base->attributes.depth : pixmap->depth,.right=width,.bottom=height,
            .border_width=base ? base->attributes.border_width : 0};
        *count=1;
        if (base) {
            struct gv_direct_request origin={0}; drawable_geometry(base,&origin);
            for (struct local_window *w=windows;w;w=w->next) {
                if (w->stack_rank <= base->stack_rank || w->stack_rank > base->stack_end ||
                    w->attributes.class != InputOutput || !viewable(w)) continue;
                struct gv_direct_request child={0}; drawable_geometry(w,&child);
                int64_t x=(int64_t)child.x-origin.x, y=(int64_t)child.y-origin.y;
                  if(base==&root_window) {
                      struct local_window *top=w,*parent;
                      while((parent=find_window(top->parent)))top=parent;
                      x+=top->attributes.x;y+=top->attributes.y;
                  }
                int64_t left=x+child.clip_x, top=y+child.clip_y;
                int64_t right=left+child.clip_width, bottom=top+child.clip_height;
                if (left<0) left=0; if (top<0) top=0;
                if (right>width) right=width; if (bottom>height) bottom=height;
                if (left>=right || top>=bottom) continue;
                layers[(*count)++]=(struct gv_drawable_layer){.id=w->id,.width=child.width,.height=child.height,
                    .depth=w->attributes.depth,.rank=w->stack_rank,.x=x,.y=y,
                    .border_width=child.border_width,
                    .left=left,.top=top,.right=right,.bottom=bottom};
            }
        }
        for(size_t i=0;i<*count;++i) {
              struct local_window *w=surface_window(layers[i].id);
            if(w&&has_shape(w)) {
                layers[i].bounding=effective_shape(w,ShapeBounding);layers[i].interior=effective_shape(w,ShapeClip);
                if(!layers[i].bounding||!layers[i].interior) {
                    for(size_t j=0;j<=i;++j){gv_region_free(layers[j].bounding);gv_region_free(layers[j].interior);}
                    free(layers);layers=NULL;*count=0;break;
                }
            }
        }
        if(layers)qsort(layers,*count,sizeof(*layers),compare_layers);
    }
    pthread_mutex_unlock(&window_lock);
    return layers;
}

static void gravity_shift(int gravity, int dw, int dh, int mx, int my, int *dx, int *dy)
{
    *dx=*dy=0;
    if (gravity == StaticGravity) { *dx=-mx;*dy=-my;return; }
    if (gravity < NorthWestGravity || gravity > SouthEastGravity) return;
    int column=(gravity-NorthWestGravity)%3,row=(gravity-NorthWestGravity)/3;
    *dx=column == 1 ? dw/2 : column == 2 ? dw : 0;
    *dy=row == 1 ? dh/2 : row == 2 ? dh : 0;
}

int XConfigureWindow(Display *display, Window id, unsigned int mask, XWindowChanges *changes)
{
    GV_XREQUEST(display,X_ConfigureWindow,false);
    if (!changes || (mask & ~(CWX|CWY|CWWidth|CWHeight|CWBorderWidth|CWSibling|CWStackMode)) ||
        ((mask & CWWidth) && (changes->width <= 0 || changes->width > UINT16_MAX)) ||
        ((mask & CWHeight) && (changes->height <= 0 || changes->height > UINT16_MAX)) ||
        ((mask & CWBorderWidth) && (changes->border_width < 0 || changes->border_width > UINT16_MAX)) ||
        ((mask & CWStackMode) && (changes->stack_mode < Above || changes->stack_mode > Opposite)))
        return gv_direct_xerror(display,BadValue,mask);
    pthread_mutex_lock(&window_lock);
    struct local_window *window=find_window(id), *sibling=(mask&CWSibling) ? find_window(changes->sibling) : NULL;
    bool success=window && (!(mask&CWSibling) || (sibling && sibling != window && sibling->parent == window->parent));
    if (!window || ((mask&CWSibling) && !sibling)) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadWindow,window ? changes->sibling:id);
    }
    if (!success || ((mask&CWSibling) && !(mask & CWStackMode)) ||
        (window->attributes.class == InputOnly && (mask&CWBorderWidth) && changes->border_width)) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadMatch,id);
    }
    if (success) {
        XWindowAttributes next=window->attributes, *a=&next;
        if (mask&CWX) a->x=(short)changes->x;
        if (mask&CWY) a->y=(short)changes->y;
        if (mask&CWWidth) a->width=changes->width;
        if (mask&CWHeight) a->height=changes->height;
        if (mask&CWBorderWidth) a->border_width=changes->border_width;
        success=configure_layout(display,window,next,sibling,(mask&CWStackMode)!=0,changes->stack_mode,false);
    }
    pthread_mutex_unlock(&window_lock);
    return success ? 1:gv_direct_xerror(display,BadAlloc,id);
}

int XResizeWindow(Display *display, Window id, unsigned int width, unsigned int height)
{
    XWindowChanges changes = {.width = (int) width, .height = (int) height};
    return XConfigureWindow(display, id, CWWidth | CWHeight, &changes);
}

int XMoveWindow(Display *display, Window id, int x, int y)
{
    XWindowChanges changes = {.x = x, .y = y};
    return XConfigureWindow(display, id, CWX | CWY, &changes);
}

int XMoveResizeWindow(Display *display, Window id, int x, int y, unsigned int width,
                      unsigned int height)
{
    XWindowChanges changes = {.x = x, .y = y, .width = (int) width, .height = (int) height};
    return XConfigureWindow(display, id, CWX | CWY | CWWidth | CWHeight, &changes);
}

static void post_mapping_events(Display *display, const struct local_window *window, bool mapped)
{
    XEvent event={0};
    if (mapped) event.xmap=(XMapEvent){.type=MapNotify,.display=display,.window=window->id,
        .override_redirect=window->attributes.override_redirect};
    else event.xunmap=(XUnmapEvent){.type=UnmapNotify,.display=display,.window=window->id};
    post_structure(display,window,&event);
    if (mapped && window->parent == DefaultRootWindow(display))
        post_configure(display, window);
}

static int set_mapped(Display *display, Window id, bool mapped)
{
    pthread_mutex_lock(&window_lock);
    struct local_window *window = find_window(id);
    bool success=window!=NULL;
    if(window&&(window->client_mapped!=mapped||(mapped&&window->attributes.map_state==IsUnmapped)))
        success=lifecycle_layout(display,window,mapped,window->parent,window->attributes.x,window->attributes.y,false);
    pthread_mutex_unlock(&window_lock);
    return success ? 1:gv_direct_xerror(display,window ? BadAlloc:BadWindow,id);
}

int XMapWindow(Display *display, Window id)
{
    GV_XREQUEST(display,X_MapWindow,false);
    return set_mapped(display, id, true);
}

int XMapRaised(Display *display, Window id)
{
    return XMapWindow(display,id) && XRaiseWindow(display,id);
}

static void move_stack(struct local_window *window, struct local_window *sibling, bool below)
{
    struct local_window **link = &windows;
    while (*link && *link != window) link = &(*link)->next;
    if (*link) *link = window->next;
    link = &windows;
    if (sibling) {
        while (*link && *link != sibling) link = &(*link)->next;
        if (*link && below) link = &(*link)->next;
    } else if (below) {
        while (*link) link = &(*link)->next;
    }
    window->next = *link; *link = window;
}

static bool windows_overlap(struct local_window *a, struct local_window *b)
{
    if (!viewable(a) || !viewable(b) || a->attributes.class == InputOnly || b->attributes.class == InputOnly) return false;
    const XWindowAttributes *x=&a->attributes, *y=&b->attributes;
    return (int64_t)x->x < (int64_t)y->x+y->width+2*y->border_width &&
        (int64_t)y->x < (int64_t)x->x+x->width+2*x->border_width &&
        (int64_t)x->y < (int64_t)y->y+y->height+2*y->border_width &&
        (int64_t)y->y < (int64_t)x->y+x->height+2*x->border_width;
}

static bool restack_window(struct local_window *window, struct local_window *sibling, int mode)
{
    if (!window || mode < Above || mode > Opposite ||
        (sibling && (sibling == window || sibling->parent != window->parent))) return false;
    bool above = true, obscured = false, obscures = false;
    for (struct local_window *w=windows;w;w=w->next) {
        if (w == window) { above=false; continue; }
        if (w->parent != window->parent || (sibling && w != sibling) || !windows_overlap(window,w)) continue;
        if (above) obscured=true; else obscures=true;
    }
    bool below = mode == Below;
    if (mode == TopIf) { if (!obscured) return true; sibling=NULL; }
    else if (mode == BottomIf) { if (!obscures) return true; below=true; sibling=NULL; }
    else if (mode == Opposite) {
        if (!obscured && !obscures) return true;
        below=!obscured; sibling=NULL;
    }
    if (window->parent == window->attributes.root && viewable(window)) {
        struct gv_direct_reply reply;
        if (!gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_STACK,
            .window=window->id,.shared=sibling ? sibling->id : 0,.x=below},&reply)) return false;
    }
    move_stack(window,sibling,below);
    return true;
}

int XRaiseWindow(Display *display, Window id)
{
    XWindowChanges changes = {.stack_mode=Above};
    return XConfigureWindow(display,id,CWStackMode,&changes);
}

int XLowerWindow(Display *display, Window id)
{
    XWindowChanges changes = {.stack_mode=Below};
    return XConfigureWindow(display,id,CWStackMode,&changes);
}

int XRestackWindows(Display *display, Window *ids, int count)
{
    GV_XREQUEST(display,X_ConfigureWindow,false);
    if (count < 0 || (count && !ids)) return 0;
    if (count < 2) return 1;
    pthread_mutex_lock(&window_lock);
    struct local_window *first = find_window(ids[0]);
    bool valid = first != NULL;
    for (int i=1;valid && i<count;++i) {
        struct local_window *window=find_window(ids[i]);
        valid=window && window->parent == first->parent;
        for (int j=0;valid && j<i;++j) if (ids[j] == ids[i]) valid=false;
    }
    if (valid) {
        for (int i=1;valid && i<count;++i)
            valid=restack_window(find_window(ids[i]),find_window(ids[i-1]),Below);
        update_stack(); update_drawables(NULL);
        for (int i=1;i<count;++i) post_configure(display,find_window(ids[i]));
    }
    pthread_mutex_unlock(&window_lock);
    return valid;
}

int XReparentWindow(Display *display, Window id, Window parent_id, int x, int y)
{
    GV_XREQUEST(display,X_ReparentWindow,false);
    pthread_mutex_lock(&window_lock);
    struct local_window *window=find_window(id), *parent=find_window(parent_id);
    Window root=DefaultRootWindow(display);
    if (!window || (!parent && parent_id != root)) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadWindow,window ? parent_id:id);
    }
    bool valid=window && (parent || parent_id == root) &&
        (!parent || parent->attributes.class != InputOnly || window->attributes.class == InputOnly);
    unsigned depth=0;
    for (struct local_window *p=parent;valid && p;p=find_window(p->parent)) {
        if (p == window || ++depth > 256) valid=false;
    }
    if (valid) {
        unsigned base_depth=hierarchy_depth(window), parent_depth=hierarchy_depth(parent);
        for (struct local_window *w=windows;w;w=w->next)
            if (w->stack_rank >= window->stack_rank && w->stack_rank <= window->stack_end &&
                parent_depth+hierarchy_depth(w)-base_depth+1>256) { valid=false;break; }
    }
    if (valid && window->background_is_pixmap && window->background_pixmap == ParentRelative) {
        XWindowAttributes root_attributes;
        if (!parent) gv_get_root_attributes(display,&root_attributes);
        valid=window->attributes.depth == (parent ? parent->attributes.depth : root_attributes.depth);
    }
    if (!valid) { pthread_mutex_unlock(&window_lock); return gv_direct_xerror(display,BadMatch,id); }
    valid=lifecycle_layout(display,window,window->attributes.map_state!=IsUnmapped,parent_id,(short)x,(short)y,true);
    pthread_mutex_unlock(&window_lock);
    return valid ? 1:gv_direct_xerror(display,BadAlloc,id);
}

Status XQueryTree(Display *display, Window id, Window *root, Window *parent, Window **children,
                  unsigned int *count)
{
    GV_XREQUEST(display,X_QueryTree,true);
    *root = DefaultRootWindow(display);
    *parent = None;
    *children = NULL;
    *count = 0;
    pthread_mutex_lock(&window_lock);
    struct local_window *window = find_window(id);
    bool valid = window || id == *root;
    int error=valid ? Success:BadWindow;
    if (valid) {
        *parent = window ? window->parent : None;
        for (struct local_window *child = windows; child; child = child->next)
            if (child->parent == id)
                ++*count;
        *children = *count ? malloc(*count * sizeof(**children)) : NULL;
        if (*count && !*children) {
            *count = 0;
            valid = false;
            error=BadAlloc;
        }
        unsigned index = *count;
        for (struct local_window *child = windows; index && child; child = child->next)
            if (child->parent == id)
                (*children)[--index] = child->id;
    }
    pthread_mutex_unlock(&window_lock);
    if (error) gv_direct_xerror(display,error,id);
    return valid;
}

int XUnmapWindow(Display *display, Window id)
{
    GV_XREQUEST(display,X_UnmapWindow,false);
    return set_mapped(display, id, false);
}

Status XWithdrawWindow(Display *display, Window id, int screen)
{
    return screen == DefaultScreen(display) && XUnmapWindow(display, id);
}

static void free_window(struct local_window *window)
{
    gv_direct_forget_saved_window(window->id);
    gv_direct_render_destroy(window->id);
    destroy_passive_keys(window->id);
    destroy_passive_buttons(window->id);
    gv_direct_clipboard_destroy(window->id);
    for (struct local_selection *selection = selections; selection; selection = selection->next) {
        if (selection->owner == window->id){
            selection->owner = None;selection->client=NULL;
        }
    }
    while (window->properties)
        delete_property(&window->properties);
    if (window->background_pixmap > ParentRelative) release_pixmap_locked(pixmap_link(window->background_pixmap));
    release_pixmap_locked(pixmap_link(window->border_pixmap));
    gv_direct_release_cursor(window->cursor);
    for(unsigned i=0;i<3;++i)gv_region_free(window->shapes[i]);
    drop_event_selections(window,NULL);
    free(window->shape_published);
    free(window->rgba);
    free(window);
}

int XDestroyWindow(Display *display, Window id)
{
    GV_XREQUEST(display,X_DestroyWindow,false);
    if (id == DefaultRootWindow(display)) return 1;
    pthread_mutex_lock(&window_lock);
    struct local_window *window = find_window(id);
    int error=!window ? BadWindow:destroy_layout(display,window) ? Success:BadAlloc;
    pthread_mutex_unlock(&window_lock);
    gv_direct_render_prune();
    return error ? gv_direct_xerror(display,error,id):1;
}

static struct sync_counter **counter_link(XSyncCounter id)
{
    struct sync_counter **link = &sync_counters;
    while (*link && (*link)->id != id)
        link = &(*link)->next;
    return link;
}

XSyncCounter XSyncCreateCounter(Display *display, XSyncValue initial)
{
    (void) display;
    struct sync_counter *counter = malloc(sizeof(*counter));
    if (!counter)
        return None;
    XSyncCounter id=gv_direct_alloc_id(display);
    if(!id){free(counter);return None;}
    pthread_mutex_lock(&window_lock);
    *counter = (struct sync_counter){.id = id, .value = initial, .next = sync_counters};
    sync_counters = counter;
    pthread_mutex_unlock(&window_lock);
    return id;
}

Status XSyncSetCounter(Display *display, XSyncCounter id, XSyncValue value)
{
    (void) display;
    pthread_mutex_lock(&window_lock);
    struct sync_counter *counter = *counter_link(id);
    int found = counter != NULL;
    if (counter)
        counter->value = value;
    pthread_mutex_unlock(&window_lock);
    return found;
}

Status XSyncDestroyCounter(Display *display, XSyncCounter id)
{
    (void) display;
    pthread_mutex_lock(&window_lock);
    struct sync_counter **link = counter_link(id);
    struct sync_counter *counter = *link;
    int found = counter != NULL;
    if (counter) {
        *link = counter->next;
        free(counter);
    }
    pthread_mutex_unlock(&window_lock);
    return found;
}

static struct local_colormap **colormap_link(Colormap id)
{
    struct local_colormap **link = &colormaps;
    while (*link && (*link)->id != id)
        link = &(*link)->next;
    return link;
}

bool gv_direct_colormap(Display *display, Colormap id)
{
    if (id == DefaultColormap(display, DefaultScreen(display)))
        return true;
    pthread_mutex_lock(&window_lock);
    bool found = *colormap_link(id) != NULL;
    pthread_mutex_unlock(&window_lock);
    return found;
}

Colormap XCreateColormap(Display *display, Window window, Visual *visual, int allocation)
{
    GV_XREQUEST(display,X_CreateColormap,false);
    XWindowAttributes attributes;
    if (!XGetWindowAttributes(display,window,&attributes))return None;
    if(allocation!=AllocNone && allocation!=AllocAll)return gv_direct_xerror(display,BadValue,allocation);
    bool supported=false;
    if(visual)for(int i=0;i<attributes.screen->ndepths;++i)for(int j=0;j<attributes.screen->depths[i].nvisuals;++j)
        if(attributes.screen->depths[i].visuals[j].visualid==visual->visualid)supported=true;
    if(!supported || visual->class!=TrueColor || allocation==AllocAll)return gv_direct_xerror(display,BadMatch,window);
    struct local_colormap *map = malloc(sizeof(*map));
    if (!map)return gv_direct_xerror(display,BadAlloc,window);
    Colormap id=gv_direct_alloc_id(display);
    if(!id){free(map);return gv_direct_xerror(display,BadAlloc,window);}
    pthread_mutex_lock(&window_lock);
    *map = (struct local_colormap){.id = id, .visual=visual->visualid,.next = colormaps};
    colormaps = map;
    pthread_mutex_unlock(&window_lock);
    return id;
}

int XFreeColormap(Display *display, Colormap id)
{
    GV_XREQUEST(display,X_FreeColormap,false);
    /* The screen's default colormap cannot be freed. */
    if(id==DefaultColormap(display,DefaultScreen(display)))return 1;
    pthread_mutex_lock(&window_lock);
    struct local_colormap **link = colormap_link(id);
    struct local_colormap *map = *link;
    int found = map != NULL;
    if (map) {
        *link = map->next;
        if(root_window_locked()->attributes.colormap==id) {
            root_window.attributes.colormap=None;root_window.attributes.map_installed=False;
            XEvent event={.xcolormap={.type=ColormapNotify,.display=display,.window=root_window.id,
                .colormap=None,.new=True,.state=ColormapUninstalled}};
            post_selected(NULL,ColormapChangeMask,&event);
        }
        for(struct local_window *window=windows;window;window=window->next)if(window->attributes.colormap==id) {
            window->attributes.colormap=None;window->attributes.map_installed=False;
            if(window->attributes.your_event_mask & ColormapChangeMask) {
                XEvent event={.xcolormap={.type=ColormapNotify,.display=display,.window=window->id,
                    .colormap=None,.new=True,.state=ColormapUninstalled}};
                post_selected(window,ColormapChangeMask,&event);
            }
        }
        while(map->clients){struct color_client *client=map->clients;map->clients=client->next;free(client);--color_client_count;}
        free(map);
    }
    pthread_mutex_unlock(&window_lock);
    return found ? 1:gv_direct_xerror(display,BadColor,id);
}

bool gv_direct_window_background(Window id, unsigned long *pixel, Pixmap *pixmap, int *x, int *y)
{
    *x = *y = 0;
    pthread_mutex_lock(&window_lock);
    struct local_window *window = surface_window(id);
    while (window && window->background_is_pixmap && window->background_pixmap == ParentRelative) {
        *x -= window->attributes.x + window->attributes.border_width;
        *y -= window->attributes.y + window->attributes.border_width;
        window = surface_window(window->parent);
    }
    bool present = window && (!window->background_is_pixmap || window->background_pixmap != None);
    if (present) {
        *pixel = window->background;
        *pixmap = window->background_is_pixmap ? window->background_pixmap : None;
        if (*pixmap) {
            struct local_pixmap *resource=*pixmap_link(*pixmap);
            if (!resource || resource->references == UINT_MAX) present=false;
            else ++resource->references;
        }
    }
    pthread_mutex_unlock(&window_lock);
    return present;
}

Status XIconifyWindow(Display *display, Window window, int screen)
{
    if (screen != DefaultScreen(display)) return 0;
    XEvent event={.xclient={.type=ClientMessage,.display=display,.window=window,
        .message_type=XInternAtom(display,"WM_CHANGE_STATE",False),.format=32,.data.l={IconicState}}};
    return XSendEvent(display,DefaultRootWindow(display),False,SubstructureRedirectMask|SubstructureNotifyMask,&event);
}

int XSetWindowColormap(Display *display, Window window, Colormap colormap)
{
    XSetWindowAttributes attributes={.colormap=colormap};
    return XChangeWindowAttributes(display,window,CWColormap,&attributes);
}

#include "window-shape.h"
#include "window-layout.h"
#include "window-lifecycle.h"
#include "window-confine.h"
#include "window-color.h"

bool gv_direct_windows_resource(XID id)
{
    pthread_mutex_lock(&window_lock);
    struct local_pixmap *pixmap=*pixmap_link(id);
    bool found=find_window(id)||(pixmap&&!pixmap->deleted)||*colormap_link(id)||*counter_link(id);
    pthread_mutex_unlock(&window_lock);return found;
}
void gv_direct_drop_windows(Display *display,struct gv_resource_range range)
{
    for(;;){pthread_mutex_lock(&window_lock);struct local_window *window=windows;
        while(window&&!gv_id_owned(window->id,range))window=window->next;
        Window id=window ? window->id:None;pthread_mutex_unlock(&window_lock);
        if(!id)break;if(!XDestroyWindow(display,id))gv_direct_lifecycle_failure(display,"client window destruction refused");}
    for(;;){pthread_mutex_lock(&window_lock);struct local_pixmap *p=pixmaps;
        while(p&&(p->deleted||!gv_id_owned(p->id,range)))p=p->next;
        Pixmap id=p ? p->id:None;pthread_mutex_unlock(&window_lock);
        if(!id)break;XFreePixmap(display,id);}
    for(;;){pthread_mutex_lock(&window_lock);struct local_colormap *map=colormaps;
        while(map&&!gv_id_owned(map->id,range))map=map->next;
        Colormap id=map ? map->id:None;pthread_mutex_unlock(&window_lock);
        if(!id)break;XFreeColormap(display,id);}
    for(;;){pthread_mutex_lock(&window_lock);struct sync_counter *counter=sync_counters;
        while(counter&&!gv_id_owned(counter->id,range))counter=counter->next;
        XSyncCounter id=counter ? counter->id:None;pthread_mutex_unlock(&window_lock);
        if(!id)break;XSyncDestroyCounter(display,id);}
}
void gv_direct_save_window(Display *display,Window id,struct gv_resource_range range)
{
    pthread_mutex_lock(&window_lock);struct local_window *window=find_window(id);
    if(!window){pthread_mutex_unlock(&window_lock);return;}
    struct local_window *parent=find_window(window->parent);
    /* A foreign immediate parent can itself be below a departing ancestor.
     * Rescue beyond the outermost departing ancestor, not just the first. */
    for(struct local_window *p=parent;p;p=find_window(p->parent))
        if(gv_id_owned(p->id,range))parent=find_window(p->parent);
    Window target=parent ? parent->id:DefaultRootWindow(display);
    int x,y,px,py;window_origin(window,&x,&y);window_origin(parent,&px,&py);
    x-=px+window->attributes.border_width;y-=py+window->attributes.border_width;
    bool reparent=target!=window->parent;
    bool success=(!reparent&&window->attributes.map_state!=IsUnmapped)||
        lifecycle_layout(display,window,true,target,x,y,reparent);
    pthread_mutex_unlock(&window_lock);
    if(!success)gv_direct_lifecycle_failure(display,"save-set rescue refused");
}
void gv_direct_window_client_close(Display *display)
{
    pthread_mutex_lock(&window_lock);
    Display *other=gv_direct_other_client(display);input_display=other;
    /* Retained windows remain server resources, while the departed client's
     * subscriptions and registrations must not survive reuse of its address. */
    for(struct local_window *w=windows;w;w=w->next){
        drop_event_selections(w,display);if(w->owner==display)w->owner=NULL;
    }
    drop_event_selections(NULL,display);DefaultScreenOfDisplay(display)->root_input_mask=0;
    *gv_direct_motion_hint(display)=None;
    for(struct local_selection *s=selections;s;s=s->next)
        if(s->client==display){s->owner=None;s->client=NULL;}
    for(unsigned i=0;i<4096;++i){
        struct passive_key **key=&passive_keys[i];
        while(*key){struct passive_key *entry=*key;
            if(entry->client==display){*key=entry->next;free(entry);--passive_key_count;}
            else key=&entry->next;}
        struct passive_button **button=&passive_buttons[i];
        while(*button){struct passive_button *entry=*button;
            if(entry->client==display){*button=entry->next;gv_direct_release_cursor(entry->cursor);free(entry);--passive_button_count;}
            else button=&entry->next;}
    }
    if(!other){
        /* With no surviving client, stale physical input cannot be replayed
         * into a later connection. A new connection refreshes physical state. */
        for(unsigned d=0;d<2;++d){struct input_queue *q=&input_queues[d];
            while(q->count){release_pending(&q->events[q->head]);q->head=(q->head+1)%(INPUT_QUEUE_LIMIT+1);--q->count;}
            q->head=0;}
        clear_replay(0);clear_replay(1);release_input_text(assembling_text);assembling_text=NULL;assembling_received=0;
    }
    if(pointer.client==display)release_pointer_grab(display,server_time());
    if(keyboard_client==display)release_keyboard_grab(display);
    if(!other){
        pointer_frozen=keyboard_frozen=both_step=0;pointer_step=keyboard_step=input_settle_needed=recovering_input=false;
        has_focus_time=has_keyboard_grab_time=false;pointer.has_grab_time=false;
        input_focus=PointerRoot;focus_revert=RevertToNone;pointer_hit=None;
    }else drain_input_locked(other);
    publish_cursors();pthread_mutex_unlock(&window_lock);
}
