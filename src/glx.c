/* GLX compatibility entry points backed by Cocoa contexts. */
#include <GL/glx.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guest.h"

struct __GLXcontextRec {
    uint32_t id;
    XID resource;
    bool delete_pending;
    bool double_buffered;
    struct gv_client_arrays client_arrays;
    struct gv_selection_buffer selection;
    struct gv_feedback_buffer feedback;
    unsigned errors,render_mode;
    bool owned;
    pthread_t owner;
    struct __GLXcontextRec *next;
};

static _Atomic uint32_t next_context = 1;
static pthread_mutex_t context_lock = PTHREAD_MUTEX_INITIALIZER;
static GLXContext all_contexts;
static pthread_once_t context_key_once = PTHREAD_ONCE_INIT;
static pthread_key_t context_key;

static bool known_context(GLXContext wanted)
{
    for (GLXContext context = all_contexts; context; context = context->next)
        if (context == wanted)
            return true;
    return false;
}

static _Thread_local bool binding_cleanup;
static void release_thread_context(void *unused)
{
    (void)unused;binding_cleanup=true;
    glXMakeCurrent(NULL, None, NULL);binding_cleanup=false;
}

static void create_context_key(void)
{
    if (pthread_key_create(&context_key, release_thread_context))
        gv_direct_unimplemented("GLX thread cleanup key");
}
static _Thread_local GLXContext current_context;
static _Thread_local GLXDrawable current_drawable;
static _Thread_local Display *current_display;
static _Thread_local Display *operation_display;
Display *gv_direct_current_gl_display(void) { return operation_display ? operation_display:current_display; }
struct glx_scope { Display *display,*previous; };
static struct glx_scope begin_glx(Display *display)
{
    if(!display)display=current_display;
    XLockDisplay(display);gv_direct_hold_display(display);gv_direct_wait_server(display);
    struct glx_scope scope={display,operation_display};operation_display=display;return scope;
}
static void end_glx(struct glx_scope *scope)
{
    operation_display=scope->previous;XUnlockDisplay(scope->display);gv_direct_release_display(scope->display);
}
static _Thread_local struct gv_direct_request current_binding;
struct local_glx_pixmap {
    GLXPixmap id;
    Pixmap pixmap;
    unsigned width, height, references,format;
    bool deleted;
    struct local_glx_pixmap *next;
};
static struct local_glx_pixmap *glx_pixmaps;
static _Thread_local struct local_glx_pixmap *current_pixmap;

static struct local_glx_pixmap *find_glx_pixmap(GLXPixmap id)
{
    for (struct local_glx_pixmap *p = glx_pixmaps; p; p = p->next)
        if (p->id == id)
            return p;
    return NULL;
}

static void delete_glx_pixmap(struct local_glx_pixmap *pixmap)
{
    struct local_glx_pixmap **link = &glx_pixmaps;
    while (*link && *link != pixmap)
        link = &(*link)->next;
    if (*link)
        *link = pixmap->next;
    struct gv_direct_reply reply;
    gv_direct_exchange((struct gv_direct_request){.operation = GV_DIRECT_DROP_DRAWABLE,
        .drawable = pixmap->id}, &reply);
    gv_direct_release_pixmap(pixmap->pixmap);
    free(pixmap);
}

static unsigned sync_pixmap(bool upload)
{
    if (!current_pixmap)
        return GL_NO_ERROR;
    gv_direct_gl_flush();
    unsigned width=current_pixmap->width,height=current_pixmap->height;
    /* Readback overwrites the staging buffer completely. Copying the old
     * pixmap first adds a full-image read that has no observable purpose. */
    unsigned char *pixels=upload ? gv_direct_copy_pixmap(current_pixmap->pixmap,&width,&height):malloc((size_t)width*height*4);
    if(!pixels)return GL_OUT_OF_MEMORY;
    struct gv_direct_request request = {
        .operation = upload ? GV_DIRECT_GL_PIXMAP_UPLOAD : GV_DIRECT_GL_PIXMAP_READ,
        .context = current_context->id, .drawable = current_pixmap->id,
        .width = width, .height = height, .pixel_width = width, .pixel_height = height,
        .data_bytes = width * height * 4,
    };
    struct gv_direct_reply reply;
    bool ok = upload ? gv_direct_exchange_pixels(request, pixels, &reply)
                     : gv_direct_read_pixels(request, pixels, &reply);
    if (ok && !upload)
        ok = gv_direct_pixmap_pixels(current_pixmap->pixmap, &request, pixels);
    free(pixels);
    return ok ? GL_NO_ERROR:GL_INVALID_OPERATION;
}
void gv_direct_sync_pixmap(bool upload)
{unsigned error=sync_pixmap(upload);if(error)gv_direct_gl_error(error);}

void gv_direct_gl_error(unsigned error)
{
    if (current_context && error >= GL_INVALID_ENUM && error <= 0x0507)
        current_context->errors |= 1u << (error - GL_INVALID_ENUM);
    else if(current_context&&error==0x8031)current_context->errors|=1u<<8;
}

void gv_direct_clear_gl_error(unsigned error)
{
    if(current_context&&error>=GL_INVALID_ENUM&&error<=0x0507)
        current_context->errors&=~(1u<<(error-GL_INVALID_ENUM));
    else if(current_context&&error==0x8031)current_context->errors&=~(1u<<8);
}

unsigned gv_direct_take_gl_error(void)
{
    if (current_context) {
        for (unsigned bit = 0; bit <= 8; ++bit) {
            if (current_context->errors & (1u << bit)) {
                current_context->errors &= ~(1u << bit);
                return bit==8 ? 0x8031:GL_INVALID_ENUM+bit;
            }
        }
    }
    return GL_NO_ERROR;
}

struct gv_selection_buffer *gv_direct_selection_buffer(void)
{
    return current_context ? &current_context->selection : NULL;
}

struct gv_feedback_buffer *gv_direct_feedback_buffer(void)
{
    return current_context ? &current_context->feedback : NULL;
}

Bool glXQueryExtension(Display *display, int *error, int *event)
{
    (void) display;
    if (error)
        *error = GV_GLX_ERROR;
    if (event)
        *event = 0;
    return gv_direct_graphics_formats() != 0;
}

Bool glXQueryVersion(Display *display, int *major, int *minor)
{
    if (!glXQueryExtension(display, NULL, NULL))
        return False;
    *major = 1;
    *minor = 2;
    return True;
}

const char *glXGetClientString(Display *display, int name)
{
    (void) display;
    switch (name) {
    case GLX_VENDOR: return "Qt Cocoa Bridge";
    case GLX_VERSION: return "1.2";
    case GLX_EXTENSIONS: return "";
    default: return NULL;
    }
}

const char *glXQueryServerString(Display *display, int screen, int name)
{
    return screen == DefaultScreen(display) ? glXGetClientString(display, name) : NULL;
}

const char *glXQueryExtensionsString(Display *display, int screen)
{
    return glXQueryServerString(display, screen, GLX_EXTENSIONS);
}

static int visual_config(unsigned format, int attribute, int *value)
{
    switch (attribute) {
    case GLX_USE_GL:
    case GLX_RGBA: *value = True; break;
    case GLX_DOUBLEBUFFER: *value = format == GV_DIRECT_GL_DOUBLE; break;
    case GLX_STEREO:
    case GLX_AUX_BUFFERS:
    case GLX_LEVEL:
    case GLX_ACCUM_RED_SIZE:
    case GLX_ACCUM_GREEN_SIZE:
    case GLX_ACCUM_BLUE_SIZE:
    case GLX_ACCUM_ALPHA_SIZE:
    case GLX_SAMPLE_BUFFERS:
    case GLX_SAMPLES: *value = 0; break;
    case GLX_RED_SIZE:
    case GLX_GREEN_SIZE:
    case GLX_BLUE_SIZE:
    case GLX_ALPHA_SIZE:
    case GLX_STENCIL_SIZE: *value = 8; break;
    case GLX_BUFFER_SIZE: *value = 32; break;
    case GLX_DEPTH_SIZE: *value = 24; break;
    default: return GLX_BAD_ATTRIBUTE;
    }
    return 0;
}

static unsigned visual_format(const XVisualInfo *visual)
{
    if (!visual || visual->screen != 0)
        return 0;
    if (visual->visualid == 2)
        return GV_DIRECT_GL_SINGLE;
    if (visual->visualid == 4)
        return GV_DIRECT_GL_DOUBLE;
    return 0;
}

int glXGetConfig(Display *display, XVisualInfo *visual, int attribute, int *value)
{
    (void) display;
    unsigned format = visual_format(visual);
    if (!(format & gv_direct_graphics_formats()))
        return GLX_BAD_VISUAL;
    return visual_config(format, attribute, value);
}

XVisualInfo *glXChooseVisual(Display *display, int screen, int *attributes)
{
    if (screen != DefaultScreen(display))
        return NULL;
    unsigned format = GV_DIRECT_GL_SINGLE;
    for (const int *attribute = attributes; attribute && *attribute; ) {
        int name = *attribute++;
        if (name == GLX_DOUBLEBUFFER) {
            format = GV_DIRECT_GL_DOUBLE;
        } else if (name == GLX_STEREO) {
            return NULL;
        } else if (name != GLX_USE_GL && name != GLX_RGBA) {
            int requested = *attribute++;
            int available;
            if (visual_config(format, name, &available) != 0 || requested > available ||
                (name == GLX_LEVEL && requested != 0))
                return NULL;
        }
    }
    if (!(format & gv_direct_graphics_formats()))
        return NULL;
    XVisualInfo query = {.screen = screen, .visualid = format == GV_DIRECT_GL_DOUBLE ? 4 : 2};
    int count;
    return XGetVisualInfo(display, VisualScreenMask | VisualIDMask, &query, &count);
}

GLXContext glXCreateContext(Display *display, XVisualInfo *visual, GLXContext shared, Bool direct)
{
    struct glx_scope scope __attribute__((cleanup(end_glx)))=begin_glx(display);
    GV_XREQUEST(display,GV_GLX_OPCODE,false);gv_direct_request_minor(&gv_request_scope,GV_GLX_CREATE_CONTEXT);
    (void) direct;
    unsigned format = visual_format(visual);
    if (!(format & gv_direct_graphics_formats())) {
        gv_direct_xerror(display,BadValue,visual ? visual->visualid:0);return NULL;
    }
    pthread_mutex_lock(&context_lock);
    if (shared && (!known_context(shared) || shared->delete_pending)) {
        pthread_mutex_unlock(&context_lock);
        gv_direct_xerror(display,GV_GLX_ERROR+GV_GLX_BAD_CONTEXT,0);return NULL;
    }
    GLXContext context = calloc(1, sizeof(*context));
    if (!context) {pthread_mutex_unlock(&context_lock);gv_direct_xerror(display,BadAlloc,0);return NULL;}
    context->resource=gv_direct_alloc_id(display);
    if(!context->resource){free(context);pthread_mutex_unlock(&context_lock);gv_direct_xerror(display,BadAlloc,0);return NULL;}
    context->render_mode=GL_RENDER;
    context->id = atomic_fetch_add_explicit(&next_context, 1, memory_order_relaxed);
    context->double_buffered = format == GV_DIRECT_GL_DOUBLE;
    context->client_arrays.outside_known=context->client_arrays.compile_known=true;
    for(unsigned i=0;i<GV_ARRAYS;++i)
        context->client_arrays.array[i]=(struct gv_vertex_array){.type=GL_FLOAT,.components=i==GV_NORMAL ? 3:4};
    context->client_arrays.array[GV_INDEX].components=1;
    context->client_arrays.array[GV_EDGE]=(struct gv_vertex_array){.type=GL_UNSIGNED_BYTE,.components=1};
    context->client_arrays.array[GV_SECONDARY].components=3;
    context->client_arrays.array[GV_FOG].components=1;
    struct gv_direct_request request = {.operation = GV_DIRECT_GL_CREATE, .context = context->id,
                                        .shared = shared ? shared->id : 0, .drawable = format};
    struct gv_direct_reply reply;
    if (!gv_direct_exchange(request, &reply)) {
        pthread_mutex_unlock(&context_lock);
        free(context);
        gv_direct_xerror(display,BadAlloc,0);return NULL;
    }
    context->next = all_contexts;
    all_contexts = context;
    pthread_mutex_unlock(&context_lock);
    fprintf(stderr, "gv-direct: GLX context=%u native format=%#x\n", context->id, format);
    return context;
}

static void delete_context(GLXContext context)
{
    struct gv_direct_reply reply;
    (void) gv_direct_exchange((struct gv_direct_request){.operation = GV_DIRECT_GL_DESTROY,
                                                        .context = context->id}, &reply);
    GLXContext *link = &all_contexts;
    while (*link && *link != context)
        link = &(*link)->next;
    if (*link)
        *link = context->next;
    gv_direct_arrays_free(&context->client_arrays);
    free(context);
}

void glXDestroyContext(Display *display, GLXContext context)
{
    struct glx_scope scope __attribute__((cleanup(end_glx)))=begin_glx(display);
    GV_XREQUEST(display,GV_GLX_OPCODE,false);gv_direct_request_minor(&gv_request_scope,GV_GLX_DESTROY_CONTEXT);
    pthread_mutex_lock(&context_lock);
    bool valid=known_context(context)&&!context->delete_pending;
    if(valid) {
        if(context->owned)context->delete_pending=true;
        else delete_context(context);
    }
    pthread_mutex_unlock(&context_lock);
    if(!valid)gv_direct_xerror(display,GV_GLX_ERROR+GV_GLX_BAD_CONTEXT,0);
}

Bool glXMakeCurrent(Display *display, GLXDrawable drawable, GLXContext context)
{
    if(!display)display=current_display;
    struct gv_xrequest gv_request_scope __attribute__((cleanup(gv_direct_request_end)))={0};
    /* A thread can retain its context after XCloseDisplay. Releasing that
     * ownership is internal cleanup, not a request on the closed connection. */
    if(!binding_cleanup){
        gv_direct_request_begin(&gv_request_scope,display,GV_GLX_OPCODE,false);
        gv_direct_request_minor(&gv_request_scope,GV_GLX_MAKE_CURRENT);
    }
    struct glx_scope scope __attribute__((cleanup(end_glx)))=begin_glx(display);
    /* Flushes below also belong to the previous binding. Wait before taking
     * context_lock so another client can release its server grab. */
    gv_direct_wait_server(current_display);
    if(context&&!gv_direct_display_live(display))return False;
    pthread_once(&context_key_once, create_context_key);
    pthread_mutex_lock(&context_lock);
    int error=0;XID failed=drawable;
    if(context&&(!known_context(context)||context->delete_pending)) {
        error=GV_GLX_ERROR+GV_GLX_BAD_CONTEXT;failed=0;goto failed;
    }
    if(context&&context->owned&&!pthread_equal(context->owner,pthread_self())) {
        error=BadAccess;failed=context->resource;goto failed;
    }
    if((context!=NULL)!=(drawable!=None)){error=BadMatch;goto failed;}
    /* RenderMode is not listable. Its acknowledged result remains authoritative
     * through draw batches and output-copy failures; an ambiguous reply freezes
     * binding until a successful RenderMode call establishes state again. */
    if(!binding_cleanup&&current_context&&current_context->render_mode!=GL_RENDER) {
        error=current_context->render_mode ? GV_GLX_ERROR+GV_GLX_BAD_CONTEXT_STATE:BadImplementation;
        failed=current_context->resource;goto failed;
    }
    /* Check before a state query can flush the previous thread-local batch.
     * A deleted window must not turn pending commands into a successful bind;
     * keep both ownership and the batch intact for explicit caller recovery. */
    if(!binding_cleanup&&current_context&&!current_pixmap&&gv_direct_gl_pending()&&
       !gv_direct_gl_window_format(current_drawable)) {
        error=GV_GLX_ERROR+GV_GLX_BAD_CURRENT_WINDOW;failed=current_drawable;goto failed;
    }
    if(!binding_cleanup&&current_context&&!current_context->client_arrays.outside_known) {
        gv_direct_gl_flush();
        struct gv_direct_reply state;
        if(!gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_GL_STATE,.context=current_context->id},&state)||
           state.value!=1||state.numbers[0]>1){error=BadImplementation;failed=current_context->resource;goto failed;}
        if(state.numbers[0]){error=GV_GLX_ERROR+GV_GLX_BAD_CONTEXT_STATE;failed=current_context->resource;goto failed;}
        current_context->client_arrays.outside_known=true;
    }
    struct local_glx_pixmap *pixmap = find_glx_pixmap(drawable);
    struct gv_direct_request request = {.operation = GV_DIRECT_GL_BIND};
    if (context) {
        if (pixmap) {
            if (pixmap->deleted && pixmap != current_pixmap) {
                error=GV_GLX_ERROR+GV_GLX_BAD_DRAWABLE;goto failed;
            }
            if(pixmap->format!=(context->double_buffered ? GV_DIRECT_GL_DOUBLE:GV_DIRECT_GL_SINGLE)){error=BadMatch;goto failed;}
            request.drawable = pixmap->id;
            request.width = pixmap->width;
            request.height = pixmap->height;
            request.window_flags = GV_DIRECT_DRAWABLE_OFFSCREEN;
        } else {
            unsigned format=gv_direct_gl_window_format(drawable);
            if(!format){error=GV_GLX_ERROR+GV_GLX_BAD_DRAWABLE;goto failed;}
            if(format!=(context->double_buffered ? GV_DIRECT_GL_DOUBLE:GV_DIRECT_GL_SINGLE)){error=BadMatch;goto failed;}
            if(!gv_direct_gl_drawable(display,drawable,&request)||!request.window){error=BadAlloc;goto failed;}
        }
        request.context = context->id;
    }
    /* Delivering a batch alone does not submit the native driver's work.
     * Public MakeCurrent flushes it even on the unchanged-binding fast path.
     * Internal thread teardown may still be inside Begin and cannot glFlush. */
    if(current_context&&!binding_cleanup)glFlush();
    gv_direct_gl_flush();
    if (display == current_display && context == current_context && drawable == current_drawable &&
        !memcmp(&request, &current_binding, sizeof(request))) {
        pthread_mutex_unlock(&context_lock);
        return True;
    }
    if(sync_pixmap(false)){error=BadAlloc;goto failed;}
    struct gv_direct_reply reply;
    /* Publish guest ownership only after the native bind AND pixmap upload
     * acknowledge one transaction. current_binding retains its payload-free
     * geometry for unchanged-binding checks and internal cleanup. */
    bool bound;
    if(context&&pixmap) {
        unsigned width=0,height=0;
        unsigned char *pixels=gv_direct_copy_pixmap(pixmap->pixmap,&width,&height);
        if(!pixels){error=BadAlloc;goto failed;}
        struct gv_direct_request wire=request;
        wire.pixel_width=width;wire.pixel_height=height;wire.data_bytes=(size_t)width*height*4;
        bound=width==request.width&&height==request.height&&gv_direct_exchange_pixels(wire,pixels,&reply);
        free(pixels);
    } else bound=gv_direct_exchange(request,&reply);
    if (!bound) {
        error=BadAlloc;goto failed;
    }
    GLXContext previous = current_context;
    struct local_glx_pixmap *previous_pixmap = current_pixmap;
    if (previous_pixmap)
        --previous_pixmap->references;
    current_pixmap = context ? pixmap : NULL;
    if (current_pixmap)
        ++current_pixmap->references;
    if (previous)
        previous->owned = false;
    current_context = context;
    gv_direct_gl_bind_arrays(context ? &context->client_arrays:NULL);
    current_drawable = drawable;
    Display *previous_display=current_display;
    current_display = context ? display : NULL;gv_direct_hold_display(current_display);
    current_binding = request;
    if (context) {
        context->owner = pthread_self();
        context->owned = true;
    }
    pthread_setspecific(context_key, context);
    if (previous_pixmap && previous_pixmap != current_pixmap && previous_pixmap->deleted &&
        !previous_pixmap->references)
        delete_glx_pixmap(previous_pixmap);
    if (previous && previous != context && previous->delete_pending)
        delete_context(previous);
    pthread_mutex_unlock(&context_lock);gv_direct_release_display(previous_display);
    return True;
failed:
    pthread_mutex_unlock(&context_lock);
    if(binding_cleanup)gv_direct_lifecycle_failure(current_display,"GLX thread cleanup failed");
    gv_direct_xerror(display,error,failed);return False;
}

GLXContext glXGetCurrentContext(void)
{
    return current_context;
}

GLXDrawable glXGetCurrentDrawable(void)
{
    return current_drawable;
}

Display *glXGetCurrentDisplay(void)
{
    return current_display;
}

Bool glXIsDirect(Display *display, GLXContext context)
{
    GV_XREQUEST(display,GV_GLX_OPCODE,false);gv_direct_request_minor(&gv_request_scope,GV_GLX_IS_DIRECT);
    pthread_mutex_lock(&context_lock);
    bool valid=known_context(context)&&!context->delete_pending;
    pthread_mutex_unlock(&context_lock);
    if(!valid)gv_direct_xerror(display,GV_GLX_ERROR+GV_GLX_BAD_CONTEXT,0);
    return valid;
}

void gv_direct_gl_render_mode(unsigned mode)
{ if(current_context)current_context->render_mode=mode; }

uint32_t gv_direct_current_context(void)
{
    return current_context ? current_context->id : 0;
}

bool gv_direct_double_buffered(void)
{
    return current_context && current_context->double_buffered;
}

struct gv_client_arrays *gv_direct_client_arrays(void)
{
    return current_context ? &current_context->client_arrays : NULL;
}

void glXSwapBuffers(Display *display, GLXDrawable drawable)
{
    struct glx_scope scope __attribute__((cleanup(end_glx)))=begin_glx(display);
    GV_XREQUEST(display,GV_GLX_OPCODE,false);gv_direct_request_minor(&gv_request_scope,GV_GLX_SWAP_BUFFERS);
    gv_direct_wait_server(current_display);
    pthread_mutex_lock(&context_lock);
    struct local_glx_pixmap *pixmap=find_glx_pixmap(drawable);
    bool offscreen=pixmap&&(!pixmap->deleted||pixmap==current_pixmap);
    pthread_mutex_unlock(&context_lock);
    unsigned format=offscreen ? GV_DIRECT_GL_SINGLE:gv_direct_gl_window_format(drawable);
    if(!format) {
        int code=current_context&&display==current_display&&drawable==current_drawable ? GV_GLX_BAD_CURRENT_WINDOW:GV_GLX_BAD_DRAWABLE;
        gv_direct_xerror(display,GV_GLX_ERROR+code,drawable);return;
    }
    glFlush();gv_direct_gl_flush();gv_direct_sync_pixmap(false);
    if(format==GV_DIRECT_GL_SINGLE)return;
    struct gv_direct_request request={.operation=GV_DIRECT_GL_PRESENT};
    if(!gv_direct_gl_drawable(display,drawable,&request)||!request.window) {
        gv_direct_xerror(display,BadAlloc,drawable);return;
    }
    if(current_context&&drawable==current_drawable)request.context=current_context->id;
    struct gv_direct_reply reply;
    if(!gv_direct_exchange(request,&reply))gv_direct_xerror(display,BadImplementation,drawable);
}

struct __GLXFBConfigRec { unsigned format; };
static struct __GLXFBConfigRec framebuffer_configs[] = {{GV_DIRECT_GL_SINGLE}, {GV_DIRECT_GL_DOUBLE}};

static unsigned framebuffer_format(GLXFBConfig config)
{
    for (unsigned i = 0; i < sizeof(framebuffer_configs) / sizeof(*framebuffer_configs); ++i)
        if (config == &framebuffer_configs[i])
            return config->format & gv_direct_graphics_formats();
    return 0;
}

int glXGetFBConfigAttrib(Display *display, GLXFBConfig config, int attribute, int *value)
{
    (void)display;
    unsigned format = framebuffer_format(config);
    if (!format || !value)
        return GLX_BAD_VISUAL;
    switch (attribute) {
    case GLX_FBCONFIG_ID: *value = format; return Success;
    case GLX_VISUAL_ID: *value = format == GV_DIRECT_GL_DOUBLE ? 4 : 2; return Success;
    case GLX_RENDER_TYPE: *value = GLX_RGBA_BIT; return Success;
    case GLX_DRAWABLE_TYPE: *value = GLX_WINDOW_BIT | GLX_PIXMAP_BIT; return Success;
    case GLX_X_RENDERABLE: *value = True; return Success;
    case GLX_X_VISUAL_TYPE: *value = GLX_TRUE_COLOR; return Success;
    case GLX_CONFIG_CAVEAT: case GLX_TRANSPARENT_TYPE: *value = GLX_NONE; return Success;
    case GLX_TRANSPARENT_INDEX_VALUE: case GLX_TRANSPARENT_RED_VALUE:
    case GLX_TRANSPARENT_GREEN_VALUE: case GLX_TRANSPARENT_BLUE_VALUE:
    case GLX_TRANSPARENT_ALPHA_VALUE: case GLX_MAX_PBUFFER_WIDTH:
    case GLX_MAX_PBUFFER_HEIGHT: case GLX_MAX_PBUFFER_PIXELS:
        *value = 0; return Success;
    case GLX_USE_GL: case GLX_RGBA: return GLX_BAD_ATTRIBUTE;
    default: return visual_config(format, attribute, value);
    }
}

XVisualInfo *glXGetVisualFromFBConfig(Display *display, GLXFBConfig config)
{
    unsigned format = framebuffer_format(config);
    if (!format)
        return NULL;
    XVisualInfo query = {.screen = DefaultScreen(display),
                         .visualid = format == GV_DIRECT_GL_DOUBLE ? 4 : 2};
    int count;
    return XGetVisualInfo(display, VisualScreenMask | VisualIDMask, &query, &count);
}

static bool framebuffer_matches(GLXFBConfig config, int attribute, int wanted)
{
    if ((unsigned)wanted == GLX_DONT_CARE && attribute != GLX_LEVEL)
        return true;
    int available;
    if (glXGetFBConfigAttrib(NULL, config, attribute, &available))
        return false;
    switch (attribute) {
    case GLX_MAX_PBUFFER_WIDTH: case GLX_MAX_PBUFFER_HEIGHT: case GLX_MAX_PBUFFER_PIXELS:
    case GLX_VISUAL_ID: return true; /* Explicitly ignored by the GLX selection contract. */
    case GLX_DRAWABLE_TYPE: case GLX_RENDER_TYPE: return (available & wanted) == wanted;
    case GLX_BUFFER_SIZE: case GLX_AUX_BUFFERS: case GLX_RED_SIZE: case GLX_GREEN_SIZE:
    case GLX_BLUE_SIZE: case GLX_ALPHA_SIZE: case GLX_DEPTH_SIZE: case GLX_STENCIL_SIZE:
    case GLX_ACCUM_RED_SIZE: case GLX_ACCUM_GREEN_SIZE: case GLX_ACCUM_BLUE_SIZE:
    case GLX_ACCUM_ALPHA_SIZE: case GLX_SAMPLE_BUFFERS: case GLX_SAMPLES:
        return wanted >= 0 && available >= wanted;
    default: return available == wanted;
    }
}

GLXFBConfig *glXChooseFBConfig(Display *display, int screen, const int *attributes, int *count)
{
    if (count)
        *count = 0;
    if (!display || screen != DefaultScreen(display) || !count)
        return NULL;
    int names[64] = {GLX_LEVEL, GLX_STEREO, GLX_DRAWABLE_TYPE, GLX_RENDER_TYPE, GLX_TRANSPARENT_TYPE};
    int values[64] = {0, False, GLX_WINDOW_BIT, GLX_RGBA_BIT, GLX_NONE};
    unsigned used = 5;
    int id = GLX_DONT_CARE;
    int drawable = GLX_WINDOW_BIT, transparency = GLX_NONE;
    for (unsigned i = 0; attributes && attributes[i]; i += 2) {
        if (i >= 256)
            return NULL;
        int name = attributes[i], value = attributes[i + 1], ignored;
        if (glXGetFBConfigAttrib(display, &framebuffer_configs[(gv_direct_graphics_formats() & GV_DIRECT_GL_SINGLE) ? 0 : 1], name, &ignored))
            return NULL;
        unsigned j = 0;
        while (j < used && names[j] != name)
            ++j;
        if (j == used) {
            if (used == sizeof(names) / sizeof(*names))
                return NULL;
            ++used;
        }
        names[j] = name; values[j] = value;
        if (name == GLX_FBCONFIG_ID) id = value;
        if (name == GLX_DRAWABLE_TYPE) drawable = value;
        if (name == GLX_TRANSPARENT_TYPE) transparency = value;
    }
    GLXFBConfig matches[2];
    for (unsigned i = 0; i < sizeof(framebuffer_configs) / sizeof(*framebuffer_configs); ++i) {
        GLXFBConfig config = &framebuffer_configs[i];
        if (!framebuffer_format(config))
            continue;
        bool match = true;
        if ((unsigned)id != GLX_DONT_CARE) {
            match = id == (int)config->format;
        } else {
            for (unsigned j = 0; j < used && match; ++j) {
                if (names[j] == GLX_X_VISUAL_TYPE && !(drawable & GLX_WINDOW_BIT))
                    continue;
                if (transparency == GLX_NONE && names[j] >= GLX_TRANSPARENT_INDEX_VALUE &&
                    names[j] <= GLX_TRANSPARENT_ALPHA_VALUE)
                    continue;
                match = framebuffer_matches(config, names[j], values[j]);
            }
        }
        if (match)
            matches[(*count)++] = config;
    }
    if (!*count)
        return NULL;
    GLXFBConfig *result = malloc((size_t)*count * sizeof(*result));
    if (result)
        memcpy(result, matches, (size_t)*count * sizeof(*result));
    else
        *count = 0;
    return result;
}

static GLXPixmap create_glx_pixmap(Display *display,XVisualInfo *visual,Pixmap pixmap)
{
    unsigned format=visual_format(visual),depth;
    if(!(format&gv_direct_graphics_formats())){gv_direct_xerror(display,BadValue,visual ? visual->visualid:0);return None;}
    struct gv_direct_request geometry={0};
    if(gv_direct_pixmap_depth(pixmap,&depth)!=Success||!gv_direct_gl_drawable(display,pixmap,&geometry)) {
        gv_direct_xerror(display,BadPixmap,pixmap);return None;
    }
    if(depth!=(unsigned)visual->depth){gv_direct_xerror(display,BadMatch,pixmap);return None;}
    if((size_t)geometry.width*geometry.height>GV_DIRECT_TRANSFER_LIMIT/4){gv_direct_xerror(display,BadAlloc,pixmap);return None;}
    if(!gv_direct_retain_pixmap(pixmap)){gv_direct_xerror(display,BadPixmap,pixmap);return None;}
    struct local_glx_pixmap *result=calloc(1,sizeof(*result));
    if(!result){gv_direct_release_pixmap(pixmap);gv_direct_xerror(display,BadAlloc,pixmap);return None;}
    result->id=gv_direct_alloc_id(display);
    if(!result->id){gv_direct_release_pixmap(pixmap);free(result);gv_direct_xerror(display,BadAlloc,pixmap);return None;}
    result->pixmap=pixmap;result->width=geometry.width;result->height=geometry.height;result->format=format;
    pthread_mutex_lock(&context_lock);result->next=glx_pixmaps;glx_pixmaps=result;pthread_mutex_unlock(&context_lock);
    return result->id;
}
GLXPixmap glXCreateGLXPixmap(Display *display,XVisualInfo *visual,Pixmap pixmap)
{
    struct glx_scope scope __attribute__((cleanup(end_glx)))=begin_glx(display);
    GV_XREQUEST(display,GV_GLX_OPCODE,false);gv_direct_request_minor(&gv_request_scope,GV_GLX_CREATE_PIXMAP);
    return create_glx_pixmap(display,visual,pixmap);
}
GLXPixmap glXCreatePixmap(Display *display,GLXFBConfig config,Pixmap pixmap,const int *attributes)
{
    struct glx_scope scope __attribute__((cleanup(end_glx)))=begin_glx(display);
    GV_XREQUEST(display,GV_GLX_OPCODE,false);gv_direct_request_minor(&gv_request_scope,GV_GLX_CREATE_CONFIG_PIXMAP);
    if(attributes&&attributes[0]!=None){gv_direct_xerror(display,BadValue,attributes[0]);return None;}
    XVisualInfo *visual=glXGetVisualFromFBConfig(display,config);
    if(!visual){gv_direct_xerror(display,GV_GLX_ERROR+GV_GLX_BAD_FB_CONFIG,0);return None;}
    GLXPixmap result=create_glx_pixmap(display,visual,pixmap);XFree(visual);return result;
}
static void destroy_glx_pixmap(Display *display,GLXPixmap id)
{
    pthread_mutex_lock(&context_lock);
    struct local_glx_pixmap *pixmap=find_glx_pixmap(id);
    bool valid=pixmap&&!pixmap->deleted;
    if(valid) {
        if(pixmap->references)pixmap->deleted=true;
        else delete_glx_pixmap(pixmap);
    }
    pthread_mutex_unlock(&context_lock);
    if(!valid)gv_direct_xerror(display,GV_GLX_ERROR+GV_GLX_BAD_PIXMAP,id);
}
void glXDestroyGLXPixmap(Display *display,GLXPixmap id)
{
    struct glx_scope scope __attribute__((cleanup(end_glx)))=begin_glx(display);
    GV_XREQUEST(display,GV_GLX_OPCODE,false);gv_direct_request_minor(&gv_request_scope,GV_GLX_DESTROY_PIXMAP);
    destroy_glx_pixmap(display,id);
}
void glXDestroyPixmap(Display *display,GLXPixmap id)
{
    struct glx_scope scope __attribute__((cleanup(end_glx)))=begin_glx(display);
    GV_XREQUEST(display,GV_GLX_OPCODE,false);gv_direct_request_minor(&gv_request_scope,GV_GLX_DESTROY_CONFIG_PIXMAP);
    destroy_glx_pixmap(display,id);
}

void glXUseXFont(Font font, int first, int count, int list_base)
{
    if (!current_context)
        return;
    GV_XREQUEST(current_display,GV_GLX_OPCODE,false);
    gv_direct_request_minor(&gv_request_scope,GV_GLX_USE_X_FONT);
    if(!current_pixmap&&!gv_direct_window_exists(current_display,current_drawable)) {
        gv_direct_xerror(current_display,GV_GLX_ERROR+GV_GLX_BAD_CURRENT_WINDOW,current_drawable);
        return;
    }
    /* A rejected call must never close or append to the caller's display list.
     * Refresh the existing GL-side construction cache without consuming errors. */
    if(!gv_direct_gl_outside())return;
    if(current_context->client_arrays.compiling) {
        gv_direct_xerror(current_display,GV_GLX_ERROR+GV_GLX_BAD_CONTEXT_STATE,0);
        return;
    }
    if (first < 0 || count < 0 || list_base < 0 || (count && !list_base) ||
        (uint64_t)(unsigned)first + (unsigned)count > UINT32_MAX ||
        (uint64_t)(unsigned)list_base + (unsigned)count > UINT32_MAX) {
        gv_direct_gl_error(GL_INVALID_VALUE);
        return;
    }
    font=(uint32_t)font;
    if(!gv_direct_retain_font(font)) {
        gv_direct_xerror(current_display,BadFont,font);
        return;
    }
    if(!count){gv_direct_release_font(font);glFlush();return;}
    /* Do not consume the caller's client attribute stack: it may be full. */
    static const GLenum unpack_parameters[]={GL_UNPACK_ALIGNMENT,GL_UNPACK_ROW_LENGTH,
        GL_UNPACK_SKIP_ROWS,GL_UNPACK_SKIP_PIXELS,GL_UNPACK_LSB_FIRST,GL_UNPACK_SWAP_BYTES};
    static const GLint unpack_canonical[]={1,0,0,0,GL_FALSE,GL_FALSE};
    GLint unpack_saved[6];
    for(unsigned i=0;i<6;++i)
        if(!gv_direct_gl_integer(unpack_parameters[i],&unpack_saved[i])) {
            gv_direct_release_font(font);
            return;
        }
    for(unsigned i=0;i<6;++i)glPixelStorei(unpack_parameters[i],unpack_canonical[i]);
    for (int i = 0; i < count; ++i) {
        struct gv_font_glyph glyph;
        enum gv_font_glyph_status status=gv_direct_font_glyph(font,(unsigned)first+i,&glyph);
        if(status==GV_GLYPH_FAILED){gv_direct_gl_error(GL_OUT_OF_MEMORY);break;}
        glNewList((GLuint)list_base + i, GL_COMPILE);
        if (status==GV_GLYPH_READY) {
            for (unsigned y = 0; y < glyph.height / 2; ++y) {
                unsigned char *top = glyph.bitmap + y * glyph.pitch;
                unsigned char *bottom = glyph.bitmap + (glyph.height - y - 1) * glyph.pitch;
                for (unsigned x = 0; x < glyph.pitch; ++x) {
                    unsigned char byte = top[x]; top[x] = bottom[x]; bottom[x] = byte;
                }
            }
            glBitmap(glyph.width, glyph.height, -glyph.left, (int)glyph.height - glyph.top,
                     glyph.advance, 0, glyph.bitmap);
        }
        glEndList();
        free(glyph.bitmap);
    }
    for(unsigned i=0;i<6;++i)glPixelStorei(unpack_parameters[i],unpack_saved[i]);
    gv_direct_release_font(font);
    glFlush();
}

bool gv_direct_glx_resource(XID id)
{
    pthread_mutex_lock(&context_lock);bool found=false;
    for(GLXContext c=all_contexts;c;c=c->next)if(c->resource==id&&!c->delete_pending){found=true;break;}
    struct local_glx_pixmap *pixmap=find_glx_pixmap(id);
    found=found||(pixmap&&!pixmap->deleted);pthread_mutex_unlock(&context_lock);return found;
}
void gv_direct_unbind_glx(Display *display,struct gv_resource_range range)
{
    if(current_context&&(current_display==display||gv_id_owned(current_context->resource,range))) {
        bool previous=binding_cleanup;binding_cleanup=true;
        glXMakeCurrent(display,None,NULL);binding_cleanup=previous;
    }
}
void gv_direct_drop_glx(Display *display,struct gv_resource_range range)
{
    gv_direct_unbind_glx(display,range);
    pthread_mutex_lock(&context_lock);
    for(GLXContext c=all_contexts,next;c;c=next){next=c->next;
        if(gv_id_owned(c->resource,range)){if(c->owned)c->delete_pending=true;else delete_context(c);}}
    for(struct local_glx_pixmap *p=glx_pixmaps,*next;p;p=next){next=p->next;
        if(gv_id_owned(p->id,range)){if(p->references)p->deleted=true;else delete_glx_pixmap(p);}}
    pthread_mutex_unlock(&context_lock);
}
