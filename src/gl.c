/* Ordered batches of GL calls from the translated viewer. */
#define _GNU_SOURCE
#include <GL/glx.h>
#include <dlfcn.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guest.h"
#include "gl-query.h"
#include "opcodes.inc"
#include "gl-bulk.h"
#include "pixel-layout.h"

static _Thread_local struct gv_gl_call pending[GV_DIRECT_GL_BATCH_LIMIT];
static _Thread_local unsigned count;
static _Thread_local struct gv_client_arrays *active_arrays;

void gv_direct_gl_bind_arrays(struct gv_client_arrays *arrays)
{
    active_arrays=arrays;
}

bool gv_direct_gl_pending(void) { return count!=0; }

void gv_direct_gl_flush(void)
{
    if (!count)
        return;
    struct gv_direct_request request = {.operation = GV_DIRECT_GL_BATCH,
                                        .context = gv_direct_current_context(), .calls = count};
    struct gv_direct_reply reply;
    count = 0; /* A partially processed batch must never be replayed. */
    if (!request.context || !gv_direct_exchange_gl(request, pending, &reply))
        gv_direct_gl_error(GL_INVALID_OPERATION);
}

static void emit(struct gv_gl_call call)
{
    if(!active_arrays)return;
    if (count == GV_DIRECT_GL_BATCH_LIMIT)
        gv_direct_gl_flush();
    switch(call.op) {
    case OP_glBegin:case OP_glCallList:
        active_arrays->outside_known=false;break;
    case OP_glEnd:
        active_arrays->outside_known=active_arrays->compile_known&&!active_arrays->compiling;break;
    case OP_glNewList:case OP_glEndList:
        active_arrays->outside_known=active_arrays->compile_known=false;break;
    default:break;
    }
    pending[count++] = call;
}

static struct gv_direct_reply query(struct gv_gl_call call)
{
    gv_direct_gl_flush();
    struct gv_direct_request request = {.operation = GV_DIRECT_GL_QUERY,
                                        .context = gv_direct_current_context(), .calls = 1};
    struct gv_direct_reply reply={0};
    if (!request.context || !gv_direct_exchange_gl(request, &call, &reply)) {
        reply=(struct gv_direct_reply){0};
        gv_direct_gl_error(GL_INVALID_OPERATION);
    }
    return reply;
}

bool gv_direct_gl_outside(void)
{
    if(!active_arrays)return false;
    if(active_arrays->outside_known)return true;
    struct gv_direct_reply reply=query((struct gv_gl_call){.op=OP_glGetIntegerv,.count=1,
        .args={{.d=GL_LIST_INDEX}}});
    if(!reply.value)return false;
    active_arrays->outside_known=active_arrays->compile_known=true;
    active_arrays->compiling=reply.numbers[0]!=0;
    return true;
}

#include "gl-vector.h"
#include "gl-parameter-query.h"
static unsigned vector_length(unsigned operation,GLenum parameter)
{
    unsigned length=gv_gl_vector_size(operation,parameter);
    if(!length)gv_direct_gl_error(GL_INVALID_ENUM);
    return length;
}

struct gv_state_values {double fixed[16],*values;unsigned count;};
static bool get_state(unsigned operation,GLenum parameter,struct gv_state_values *state)
{
    *state=(struct gv_state_values){.values=state->fixed};
    if(!gv_direct_current_context())return false;
    unsigned size=gv_gl_query_size(parameter);
    if(size!=GV_GL_VARIABLE_QUERY) {
        struct gv_direct_reply reply=query((struct gv_gl_call){.op=operation,.count=1,.args={{.d=parameter}}});
        if(!reply.value||!size)return false;
        state->count=size;memcpy(state->fixed,reply.numbers,size*sizeof(double));
        double value;
        if(gv_direct_array_query(parameter,&value))state->fixed[0]=value;
        return true;
    }
    struct gv_direct_reply count_reply=query((struct gv_gl_call){.op=OP_glGetIntegerv,.count=1,
        .args={{.d=GL_NUM_COMPRESSED_TEXTURE_FORMATS}}});
    if(!count_reply.value)return false;
    double count_value=count_reply.numbers[0];
    if(count_value<0||count_value>GV_DIRECT_QUERY_LIMIT){gv_direct_gl_error(GL_OUT_OF_MEMORY);return false;}
    state->count=(unsigned)count_value;
    if(state->count>16) {
        state->values=malloc(state->count*sizeof(double));
        if(!state->values){gv_direct_gl_error(GL_OUT_OF_MEMORY);return false;}
    }
    for(unsigned offset=0;offset<state->count;offset+=16) {
        unsigned n=state->count-offset;if(n>16)n=16;
        struct gv_direct_reply reply=query((struct gv_gl_call){.op=operation,.count=3,
            .args={{.d=parameter},{.d=offset},{.d=n}}});
        if(!reply.value){if(state->values!=state->fixed)free(state->values);return false;}
        memcpy(state->values+offset,reply.numbers,n*sizeof(double));
    }
    return true;
}

bool gv_direct_gl_integer(unsigned parameter,int *value)
{
    if(gv_gl_query_size(parameter)!=1){gv_direct_gl_error(GL_INVALID_ENUM);return false;}
    struct gv_state_values state;
    if(!get_state(OP_glGetIntegerv,parameter,&state))return false;
    *value=(int)state.fixed[0];return true;
}

#include "guest-gl.inc"

void glSelectBuffer(GLsizei size, GLuint *buffer)
{
    struct gv_selection_buffer *selection = gv_direct_selection_buffer();
    if (!selection)
        return;
    if(size>GV_DIRECT_SELECT_LIMIT){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    if(size>0&&(!buffer||(uintptr_t)buffer>UINTPTR_MAX-(size_t)size*sizeof(*buffer))) {
        gv_direct_gl_error(GL_INVALID_VALUE);return;
    }
    gv_direct_gl_flush();
    struct gv_direct_reply reply;
    if (!gv_direct_exchange((struct gv_direct_request){
            .operation = GV_DIRECT_GL_SELECT_BUFFER, .context = gv_direct_current_context(),
            .x = size,
        }, &reply)) {gv_direct_gl_error(GL_INVALID_OPERATION);return;}
    if (reply.value) {
        selection->pointer = buffer;
        selection->size = (uint32_t) size;
    }
}

void glFeedbackBuffer(GLsizei size, GLenum type, GLfloat *buffer)
{
    struct gv_feedback_buffer *feedback = gv_direct_feedback_buffer();
    if (!feedback)
        return;
    if(size>GV_DIRECT_SELECT_LIMIT){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    if(size>0&&(!buffer||(uintptr_t)buffer>UINTPTR_MAX-(size_t)size*sizeof(*buffer))) {
        gv_direct_gl_error(GL_INVALID_VALUE);return;
    }
    gv_direct_gl_flush();
    struct gv_direct_reply reply;
    if (!gv_direct_exchange((struct gv_direct_request){
            .operation = GV_DIRECT_GL_FEEDBACK_BUFFER, .context = gv_direct_current_context(),
            .x = size, .drawable = type,
        }, &reply)) {gv_direct_gl_error(GL_INVALID_OPERATION);return;}
    if (reply.value) {
        feedback->pointer = buffer;
        feedback->size = (uint32_t)size;
    }
}

GLint glRenderMode(GLenum mode)
{
    struct gv_selection_buffer *selection = gv_direct_selection_buffer();
    if (!selection)
        return 0;
    gv_direct_gl_flush();
    struct gv_direct_reply reply;
    if (!gv_direct_exchange((struct gv_direct_request){
            .operation = GV_DIRECT_GL_RENDER_MODE, .context = gv_direct_current_context(),
            .drawable = mode,
        }, &reply)) {gv_direct_gl_render_mode(0);gv_direct_gl_error(GL_INVALID_OPERATION);return 0;}
    if(!reply.numbers[2])return 0;
    if(reply.numbers[2]!=1||!(reply.numbers[0]>=0&&reply.numbers[0]<=GV_DIRECT_SELECT_LIMIT)||
       reply.numbers[0]!=(uint32_t)reply.numbers[0]||
       (reply.numbers[1]!=GL_RENDER&&reply.numbers[1]!=GL_SELECT&&reply.numbers[1]!=GL_FEEDBACK)||
       (reply.numbers[1]==GL_RENDER&&reply.numbers[0])) {
        gv_direct_gl_render_mode(0);gv_direct_gl_error(GL_INVALID_OPERATION);return 0;
    }
    gv_direct_gl_render_mode(mode);
    GLint hits = (int32_t) reply.value;
    uint32_t words = (uint32_t) reply.numbers[0];
    bool is_feedback = reply.numbers[1] == GL_FEEDBACK;
    struct gv_feedback_buffer *feedback = gv_direct_feedback_buffer();
    void *destination = is_feedback ? (void *)feedback->pointer : (void *)selection->pointer;
    uint32_t capacity = is_feedback ? feedback->size : selection->size;
    if(words>capacity||words>GV_DIRECT_SELECT_LIMIT||(words&&!destination)) {
        gv_direct_gl_error(GL_INVALID_OPERATION);return 0;
    }
    unsigned char *staged=words ? malloc((size_t)words*sizeof(GLuint)):NULL;
    if(words&&!staged){gv_direct_gl_error(GL_OUT_OF_MEMORY);return hits;}
    for (uint32_t offset = 0; offset < words;) {
        uint32_t count = words - offset;
        if (count > sizeof(reply.text) / sizeof(GLuint))
            count = sizeof(reply.text) / sizeof(GLuint);
        if (!gv_direct_exchange((struct gv_direct_request){
                .operation = GV_DIRECT_GL_SELECT_READ, .context = gv_direct_current_context(),
                .width = offset, .height = count, .shared = is_feedback ? GL_FEEDBACK : GL_SELECT,
            }, &reply)) {free(staged);gv_direct_gl_error(GL_INVALID_OPERATION);return 0;}
        memcpy(staged+offset*sizeof(GLuint),reply.text,count*sizeof(GLuint));
        offset += count;
    }
    if(words)memcpy(destination,staged,(size_t)words*sizeof(GLuint));
    free(staged);return hits;
}

GLenum glGetError(void)
{
    if (!gv_direct_current_context())
        return GL_NO_ERROR;
    struct gv_direct_reply reply=query((struct gv_gl_call){.op=OP_glGetError});
    if(reply.success&&!reply.numbers[0])return GL_NO_ERROR; /* Invalid inside Begin/End. */
    GLenum error=reply.value;
    if(error)gv_direct_clear_gl_error(error);
    return error ? error : gv_direct_take_gl_error();
}

const GLubyte *glGetString(GLenum parameter)
{
    static _Thread_local struct gv_direct_reply strings[5];
    if(!gv_direct_current_context())return NULL;
    if ((parameter < GL_VENDOR || parameter > GL_EXTENSIONS)&&parameter!=GL_SHADING_LANGUAGE_VERSION) {
        gv_direct_gl_error(GL_INVALID_ENUM);
        return NULL;
    }
    unsigned index=parameter==GL_SHADING_LANGUAGE_VERSION ? 4:parameter-GL_VENDOR;
    struct gv_direct_reply reply=query((struct gv_gl_call){.op=OP_glGetString,.count=1,
        .args={{.d=parameter}}});
    if(!reply.value)return NULL;
    strings[index]=reply;
    return (const GLubyte *)strings[index].text;
}

GLuint glGenLists(GLsizei range)
{
    return query((struct gv_gl_call){.op = OP_glGenLists, .count = 1,
                                     .args = {{.d = range}}}).value;
}

GLboolean glIsEnabled(GLenum capability)
{
    struct gv_direct_reply reply=query((struct gv_gl_call){.op=OP_glIsEnabled,.count=1,.args={{.d=capability}}});
    double local;
    if(reply.success&&reply.numbers[0]&&gv_direct_array_query(capability,&local))return local!=0;
    return (GLboolean)reply.value;
}

GLboolean glIsList(GLuint list)
{
    return (GLboolean) query((struct gv_gl_call){.op = OP_glIsList, .count = 1,
                                               .args = {{.d = list}}}).value;
}

void glGenTextures(GLsizei count,GLuint *names)
{
    enum {batch_limit=sizeof(((struct gv_direct_reply *)0)->text)/sizeof(GLuint)};
    if(!gv_direct_current_context())return;
    if(count<0||(count&&!names)){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(*names)){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    if(count&&(uintptr_t)names>UINTPTR_MAX-(size_t)count*sizeof(*names)) {
        gv_direct_gl_error(GL_INVALID_VALUE);return;
    }
    GLuint local[batch_limit],*staged=count<=batch_limit ? local:malloc((size_t)count*sizeof(*staged));
    if(!staged){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    GLsizei offset=0;bool success=true;
    do {
        GLsizei batch=count-offset;if(batch>batch_limit)batch=batch_limit;
        struct gv_direct_reply reply=query((struct gv_gl_call){.op=OP_glGenTextures,.count=1,.args={{.d=batch}}});
        if(!reply.value){success=false;break;}
        memcpy(staged+offset,reply.text,(size_t)batch*sizeof(*staged));offset+=batch;
    }while(offset<count);
    if(success&&count)memcpy(names,staged,(size_t)count*sizeof(*names));
    else if(offset)glDeleteTextures(offset,staged);
    if(staged!=local)free(staged);
}

struct texture_message {
    struct gv_gl_call call;
    unsigned char data[];
};

static struct texture_message *texture_message(struct gv_gl_call call, size_t size)
{
    struct texture_message *message = malloc(sizeof(*message) + size);
    if (!message) {
        gv_direct_gl_error(GL_OUT_OF_MEMORY);
        return NULL;
    }
    message->call = call;
    return message;
}

static void send_texture(struct texture_message *message, size_t size)
{
    gv_direct_gl_flush();
    struct gv_direct_reply reply;
    bool ok = gv_direct_exchange_texture((struct gv_direct_request){
        .operation = GV_DIRECT_GL_TEXTURE, .context = gv_direct_current_context(),
        .calls = 1, .data_bytes = (uint32_t) size,
    }, message, &reply);
    free(message);
    if (!ok)gv_direct_gl_error(GL_INVALID_OPERATION);
}

void glDeleteTextures(GLsizei count, const GLuint *names)
{
    if(!gv_direct_current_context())return;
    if(count<0||(count&&!names)){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(*names)){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    if(count&&(uintptr_t)names>UINTPTR_MAX-(size_t)count*sizeof(*names)) {
        gv_direct_gl_error(GL_INVALID_VALUE);return;
    }
    size_t size = (size_t) count * sizeof(*names);
    struct texture_message *message =
        texture_message((struct gv_gl_call){.op = OP_glDeleteTextures, .count = 1,
                                             .args = {{.d = count}}}, size);
    if (!message)
        return;
    if(size)memcpy(message->data,names,size);
    send_texture(message,size);
}

static bool client_pixel_layout(GLsizei width, GLsizei height, GLsizei depth, GLenum format,
                                 GLenum type, bool unpack, bool image_3d, struct gv_pixel_layout *layout,
                                 bool *lsb)
{
    if (width < 0 || height < 0 || depth < 0) {
        gv_direct_gl_error(GL_INVALID_VALUE);
        return false;
    }
    unsigned bits=gv_pixel_bits(format,type),error=gv_pixel_error(format,type);
    if (error) {
        gv_direct_gl_error(error);
        return false;
    }
    gv_direct_gl_flush();
    struct gv_direct_reply reply;
    if (!gv_direct_exchange((struct gv_direct_request){.operation = GV_DIRECT_GL_UNPACK,
            .context = gv_direct_current_context(), .window_flags = unpack ? 0 : 1}, &reply)) {
        gv_direct_gl_error(GL_INVALID_OPERATION);return false;
    }
    GLint state[7];
    for (unsigned i = 0; i < 7; ++i)
        state[i] = (GLint)reply.numbers[i];
    /* glGet is invalid within Begin/End; never interpret untouched zeros as a
     * pixel layout or read a client pointer in that case. */
    if (!reply.value)
        return false;
    if (!gv_pixel_layout(width, height, depth, bits, state[0], state[1], state[2], state[3],
                          image_3d ? state[4] : 0, image_3d ? state[5] : 0, layout)) {
        gv_direct_gl_error(GL_OUT_OF_MEMORY);
        return false;
    }
    *lsb = state[6] != 0;
    return true;
}

static void copy_pixel_rows(unsigned char *client, unsigned char *packed,
                            const struct gv_pixel_layout *layout, unsigned width,
                            unsigned height, unsigned depth, bool lsb, bool unpack)
{
    for (unsigned z = 0; z < depth; ++z) {
        for (unsigned y = 0; y < height; ++y) {
            unsigned char *a = client + layout->start + z * layout->image_stride + y * layout->stride;
            unsigned char *b = packed + (z * (size_t)height + y) * layout->row;
            if (layout->bits == 1) {
                if (unpack)
                    memset(b, 0, layout->row);
                for (unsigned x = 0; x < width; ++x) {
                    unsigned offset = layout->bit + x;
                    unsigned char mask = 1u << (lsb ? offset % 8 : 7 - offset % 8);
                    unsigned char packed_mask = 1u << (7 - x % 8);
                    if (unpack) {
                        if (a[offset / 8] & mask)
                            b[x / 8] |= packed_mask;
                    } else {
                        a[offset / 8] = (a[offset / 8] & ~mask) | ((b[x / 8] & packed_mask) ? mask : 0);
                    }
                }
            } else if (unpack) {
                memcpy(b, a, layout->row);
            } else {
                memcpy(a, b, layout->row);
            }
        }
    }
}

static void upload_pixels(struct gv_gl_call call, GLsizei width, GLsizei height,
                           GLenum format, GLenum type, const void *pixels)
{
    if (!gv_direct_current_context())
        return;
    if (!pixels && width > 0 && height > 0 &&
        (call.op == OP_glDrawPixels || call.op == OP_glTexSubImage2D || call.op == OP_glTexSubImage1D)) {
        gv_direct_gl_error(GL_INVALID_VALUE);
        return;
    }
    struct gv_pixel_layout layout = {0};
    bool lsb = false;
    /* A null bitmap moves the raster position; a null texture allocates storage.
     * Proxy definitions likewise never access the supplied address. */
    bool proxy = (call.op == OP_glTexImage1D && call.args[0].d == GL_PROXY_TEXTURE_1D) ||
        (call.op == OP_glTexImage2D && (call.args[0].d == GL_PROXY_TEXTURE_2D ||
                                       call.args[0].d == GL_PROXY_TEXTURE_CUBE_MAP));
    if (pixels && !proxy) {
        if (!client_pixel_layout(width, height, 1, format, type, true, false, &layout, &lsb))
            return;
        if ((uintptr_t)pixels > UINTPTR_MAX - layout.span) {
            gv_direct_gl_error(GL_INVALID_VALUE);
            return;
        }
    }
    struct texture_message *message = texture_message(call, layout.size);
    if (!message)
        return;
    if (layout.size)
        copy_pixel_rows((unsigned char *)pixels, message->data, &layout, width, height, 1, lsb, true);
    send_texture(message, layout.size);
}

void glTexImage1D(GLenum target, GLint level, GLint internal, GLsizei width, GLint border,
                  GLenum format, GLenum type, const void *pixels)
{
    upload_pixels((struct gv_gl_call){.op = OP_glTexImage1D, .count = 7,
        .args = {{.d = target}, {.d = level}, {.d = internal}, {.d = width}, {.d = border},
                 {.d = format}, {.d = type}}}, width, 1, format, type, pixels);
}

void glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei width, GLsizei height,
                  GLint border, GLenum format, GLenum type, const void *pixels)
{
    upload_pixels((struct gv_gl_call){.op = OP_glTexImage2D, .count = 8,
        .args = {{.d = target}, {.d = level}, {.d = internal}, {.d = width}, {.d = height},
                 {.d = border}, {.d = format}, {.d = type}}}, width, height, format, type, pixels);
}

void glTexSubImage1D(GLenum target,GLint level,GLint x,GLsizei width,GLenum format,GLenum type,const void *pixels)
{
    upload_pixels((struct gv_gl_call){.op=OP_glTexSubImage1D,.count=6,
        .args={{.d=target},{.d=level},{.d=x},{.d=width},{.d=format},{.d=type}}},width,1,format,type,pixels);
}

void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height,
                     GLenum format, GLenum type, const void *pixels)
{
    upload_pixels((struct gv_gl_call){.op = OP_glTexSubImage2D, .count = 8,
        .args = {{.d = target}, {.d = level}, {.d = x}, {.d = y}, {.d = width},
                 {.d = height}, {.d = format}, {.d = type}}}, width, height, format, type, pixels);
}

void glBitmap(GLsizei width, GLsizei height, GLfloat xorigin, GLfloat yorigin,
               GLfloat xmove, GLfloat ymove, const GLubyte *bitmap)
{
    upload_pixels((struct gv_gl_call){.op = OP_glBitmap, .count = 6,
        .args = {{.d = width}, {.d = height}, {.d = xorigin}, {.d = yorigin},
                 {.d = xmove}, {.d = ymove}}}, width, height, GL_COLOR_INDEX, GL_BITMAP, bitmap);
}

void glPolygonStipple(const GLubyte *mask)
{
    if (!mask) {
        gv_direct_gl_error(GL_INVALID_VALUE);
        return;
    }
    upload_pixels((struct gv_gl_call){.op = OP_glPolygonStipple}, 32, 32, GL_COLOR_INDEX, GL_BITMAP, mask);
}

void glDrawPixels(GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels)
{
    upload_pixels((struct gv_gl_call){.op = OP_glDrawPixels, .count = 4,
        .args = {{.d = width}, {.d = height}, {.d = format}, {.d = type}}},
        width, height, format, type, pixels);
}

void glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, void *pixels)
{
    if (!gv_direct_current_context())
        return;
    GLint width = 0, height = 1, depth = 1;
    glGetTexLevelParameteriv(target, level, GL_TEXTURE_WIDTH, &width);
    if (target != GL_TEXTURE_1D)
        glGetTexLevelParameteriv(target, level, GL_TEXTURE_HEIGHT, &height);
    if (target == GL_TEXTURE_3D)
        glGetTexLevelParameteriv(target, level, GL_TEXTURE_DEPTH, &depth);
    struct gv_pixel_layout layout;
    bool lsb;
    if (!client_pixel_layout(width, height, depth, format, type, false, target == GL_TEXTURE_3D, &layout, &lsb))
        return;
    if (layout.size && (!pixels || (uintptr_t)pixels > UINTPTR_MAX - layout.span)) {
        gv_direct_gl_error(GL_INVALID_VALUE);
        return;
    }
    unsigned char *packed = layout.size ? malloc(layout.size) : NULL;
    if (layout.size && !packed) {
        gv_direct_gl_error(GL_OUT_OF_MEMORY);
        return;
    }
    struct gv_direct_reply reply;
    bool success = gv_direct_read_pixels((struct gv_direct_request){
        .operation = GV_DIRECT_GL_GET_TEXTURE, .context = gv_direct_current_context(),
        .drawable = target, .x = level, .shared = format, .background = type,
        .width = width, .height = height, .pixel_height = depth, .data_bytes = layout.size,
    }, packed, &reply);
    if (success && reply.value && layout.size)
        copy_pixel_rows(pixels, packed, &layout, width, height, depth, lsb, false);
    free(packed);
    if (!success)gv_direct_gl_error(GL_INVALID_OPERATION);
}

void glReadPixels(GLint x,GLint y,GLsizei width,GLsizei height,GLenum format,GLenum type,void *pixels)
{
    if(!gv_direct_current_context())return;
    struct gv_pixel_layout layout;bool lsb;
    if(!client_pixel_layout(width,height,1,format,type,false,false,&layout,&lsb))return;
    if(layout.size&&(!pixels||(uintptr_t)pixels>UINTPTR_MAX-layout.span)) {
        gv_direct_gl_error(GL_INVALID_VALUE);return;
    }
    if(layout.row>GV_DIRECT_PIXEL_LIMIT) {gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    if(height&&(int64_t)y+height-1>INT32_MAX) {gv_direct_gl_error(GL_INVALID_VALUE);return;}
    unsigned char *packed=layout.size ? malloc(layout.size):NULL;
    if(layout.size&&!packed){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    size_t rows_per_chunk=layout.row ? GV_DIRECT_PIXEL_LIMIT/layout.row:(size_t)height;
    if(!rows_per_chunk)rows_per_chunk=1;
    bool success=true;
    size_t offset=0;
    /* Even an empty operation validates its enum and Begin/End state. */
    do {
        size_t rows=(size_t)height-offset;if(rows>rows_per_chunk)rows=rows_per_chunk;
        struct gv_direct_reply reply;
        bool received=gv_direct_read_pixels((struct gv_direct_request){
            .operation=GV_DIRECT_GL_READ_PIXELS,.context=gv_direct_current_context(),
            .x=x,.y=(int32_t)((int64_t)y+offset),.width=(uint32_t)width,.height=rows,
            .drawable=format,.shared=type,.data_bytes=rows*layout.row,
        },packed ? packed+offset*layout.row:NULL,&reply);
        if(!received){gv_direct_gl_error(GL_INVALID_OPERATION);success=false;break;}
        if(!reply.value){success=false;break;}
        offset+=rows;
    } while(offset<(size_t)height);
    if(success&&layout.size)copy_pixel_rows(pixels,packed,&layout,width,height,1,lsb,false);
    free(packed);
}

#include "gl-bulk-guest.h"
#include "gl-texture-guest.h"

static void present(void)
{
    struct gv_direct_reply reply;
    if (!gv_direct_exchange((struct gv_direct_request){.operation = GV_DIRECT_GL_PRESENT,
                                                       .context = gv_direct_current_context()}, &reply))
        gv_direct_gl_error(GL_INVALID_OPERATION);
}

void glFlush(void)
{
    if (!gv_direct_current_context())
        return;
    emit((struct gv_gl_call){.op = OP_glFlush});
    gv_direct_gl_flush();
    if (!gv_direct_double_buffered())
        present();
}

void glFinish(void)
{
    if (!gv_direct_current_context())
        return;
    emit((struct gv_gl_call){.op = OP_glFinish});
    gv_direct_gl_flush();
}

void glXWaitGL(void)
{
    glFinish();
    gv_direct_sync_pixmap(false);
}

void glXWaitX(void)
{
    gv_direct_gl_flush();
    gv_direct_sync_pixmap(true);
}

__GLXextFuncPtr glXGetProcAddressARB(const GLubyte *name)
{
    if (!name)
        return NULL;
    static const char *const available[] = {
#include "guest-gl-symbols.inc"
    };
    const char *symbol = (const char *) name;
    for (size_t i = 0; i < sizeof(available) / sizeof(*available); ++i) {
        if (!strcmp(symbol, available[i]))
            return (__GLXextFuncPtr) dlsym(RTLD_DEFAULT, symbol);
    }
    return NULL;
}

__GLXextFuncPtr glXGetProcAddress(const GLubyte *name)
{
    return glXGetProcAddressARB(name);
}
