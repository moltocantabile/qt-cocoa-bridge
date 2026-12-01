/* Read OpenGL client arrays in the guest before submitting native draw commands. */
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "guest.h"

bool gv_direct_array_query(unsigned parameter,double *value)
{
    struct gv_client_arrays *arrays=gv_direct_client_arrays();if(!arrays)return false;
    unsigned kind,field;
    switch(parameter) {
    case GL_VERTEX_ARRAY:kind=GV_VERTEX;field=0;break;
    case GL_NORMAL_ARRAY:kind=GV_NORMAL;field=0;break;
    case GL_COLOR_ARRAY:kind=GV_COLOR;field=0;break;
    case GL_TEXTURE_COORD_ARRAY:kind=GV_TEXCOORD;field=0;break;
    case GL_VERTEX_ARRAY_SIZE:kind=GV_VERTEX;field=1;break;
    case GL_COLOR_ARRAY_SIZE:kind=GV_COLOR;field=1;break;
    case GL_TEXTURE_COORD_ARRAY_SIZE:kind=GV_TEXCOORD;field=1;break;
    case GL_VERTEX_ARRAY_TYPE:kind=GV_VERTEX;field=2;break;
    case GL_NORMAL_ARRAY_TYPE:kind=GV_NORMAL;field=2;break;
    case GL_COLOR_ARRAY_TYPE:kind=GV_COLOR;field=2;break;
    case GL_TEXTURE_COORD_ARRAY_TYPE:kind=GV_TEXCOORD;field=2;break;
    case GL_VERTEX_ARRAY_STRIDE:kind=GV_VERTEX;field=3;break;
    case GL_NORMAL_ARRAY_STRIDE:kind=GV_NORMAL;field=3;break;
    case GL_COLOR_ARRAY_STRIDE:kind=GV_COLOR;field=3;break;
    case GL_TEXTURE_COORD_ARRAY_STRIDE:kind=GV_TEXCOORD;field=3;break;
    case GL_INDEX_ARRAY:kind=GV_INDEX;field=0;break;
    case GL_EDGE_FLAG_ARRAY:kind=GV_EDGE;field=0;break;
    case GL_SECONDARY_COLOR_ARRAY:kind=GV_SECONDARY;field=0;break;
    case GL_FOG_COORDINATE_ARRAY:kind=GV_FOG;field=0;break;
    case GL_INDEX_ARRAY_TYPE:kind=GV_INDEX;field=2;break;
    case GL_SECONDARY_COLOR_ARRAY_TYPE:kind=GV_SECONDARY;field=2;break;
    case GL_FOG_COORDINATE_ARRAY_TYPE:kind=GV_FOG;field=2;break;
    case GL_SECONDARY_COLOR_ARRAY_SIZE:kind=GV_SECONDARY;field=1;break;
    case GL_INDEX_ARRAY_STRIDE:kind=GV_INDEX;field=3;break;
    case GL_EDGE_FLAG_ARRAY_STRIDE:kind=GV_EDGE;field=3;break;
    case GL_SECONDARY_COLOR_ARRAY_STRIDE:kind=GV_SECONDARY;field=3;break;
    case GL_FOG_COORDINATE_ARRAY_STRIDE:kind=GV_FOG;field=3;break;
    default:return false;
    }
    struct gv_vertex_array *a=&arrays->array[kind];
    *value=field==0 ? a->enabled:field==1 ? a->components:field==2 ? a->type:a->stride;
    return true;
}

struct gv_array_stack {
    struct gv_array_stack *next;
    GLbitfield mask;
    struct gv_vertex_array array[GV_ARRAYS];
};

void gv_direct_arrays_free(struct gv_client_arrays *arrays)
{
    while(arrays->stack) {
        struct gv_array_stack *next=arrays->stack->next;
        free(arrays->stack);arrays->stack=next;
    }
}

static struct gv_client_arrays *client_state(void)
{
    struct gv_client_arrays *arrays=gv_direct_client_arrays();
    if(arrays&&!gv_direct_gl_outside())return NULL;
    return arrays;
}

static unsigned array_kind(GLenum capability)
{
    switch(capability) {
    case GL_VERTEX_ARRAY:return GV_VERTEX;
    case GL_NORMAL_ARRAY:return GV_NORMAL;
    case GL_COLOR_ARRAY:return GV_COLOR;
    case GL_TEXTURE_COORD_ARRAY:return GV_TEXCOORD;
    case GL_INDEX_ARRAY:return GV_INDEX;
    case GL_EDGE_FLAG_ARRAY:return GV_EDGE;
    case GL_SECONDARY_COLOR_ARRAY:return GV_SECONDARY;
    case GL_FOG_COORDINATE_ARRAY:return GV_FOG;
    default:return GV_ARRAYS;
    }
}
static void enable_array(GLenum capability,bool enabled)
{
    struct gv_client_arrays *arrays=client_state();if(!arrays)return;
    unsigned kind=array_kind(capability);
    if(kind==GV_ARRAYS){gv_direct_gl_error(GL_INVALID_ENUM);return;}
    arrays->array[kind].enabled=enabled;
}
void glEnableClientState(GLenum capability){enable_array(capability,true);}
void glDisableClientState(GLenum capability){enable_array(capability,false);}

static size_t element_size(GLenum type)
{
    switch(type) {
    case GL_BYTE:case GL_UNSIGNED_BYTE:return 1;
    case GL_SHORT:case GL_UNSIGNED_SHORT:return 2;
    case GL_INT:case GL_UNSIGNED_INT:case GL_FLOAT:return 4;
    case GL_DOUBLE:return 8;
    default:return 0;
    }
}
static void array_pointer(unsigned kind,GLint size,GLenum type,GLsizei stride,const void *data)
{
    struct gv_client_arrays *arrays=client_state();if(!arrays)return;
    bool scalar=type==GL_FLOAT||type==GL_DOUBLE,integer=type==GL_SHORT||type==GL_INT;
    bool valid=element_size(type)!=0;
    if(kind==GV_VERTEX||kind==GV_TEXCOORD)valid=scalar||integer;
    else if(kind==GV_NORMAL)valid=scalar||integer||type==GL_BYTE;
    else if(kind==GV_INDEX)valid=scalar||integer||type==GL_UNSIGNED_BYTE;
    else if(kind==GV_FOG)valid=scalar;
    if(!valid){gv_direct_gl_error(GL_INVALID_ENUM);return;}
    unsigned minimum=kind==GV_VERTEX ? 2:kind==GV_COLOR||kind==GV_SECONDARY ? 3:1;
    unsigned maximum=kind==GV_SECONDARY ? 3:4;
    if(stride<0||size<(GLint)minimum||size>(GLint)maximum){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    struct gv_vertex_array *array=&arrays->array[kind];
    *array=(struct gv_vertex_array){.pointer=data,.type=type,.components=size,.stride=stride,.enabled=array->enabled};
}
void glVertexPointer(GLint size,GLenum type,GLsizei stride,const void *data){array_pointer(GV_VERTEX,size,type,stride,data);}
void glNormalPointer(GLenum type,GLsizei stride,const void *data){array_pointer(GV_NORMAL,3,type,stride,data);}
void glColorPointer(GLint size,GLenum type,GLsizei stride,const void *data){array_pointer(GV_COLOR,size,type,stride,data);}
void glTexCoordPointer(GLint size,GLenum type,GLsizei stride,const void *data){array_pointer(GV_TEXCOORD,size,type,stride,data);}
void glIndexPointer(GLenum type,GLsizei stride,const void *data){array_pointer(GV_INDEX,1,type,stride,data);}
void glEdgeFlagPointer(GLsizei stride,const void *data){array_pointer(GV_EDGE,1,GL_UNSIGNED_BYTE,stride,data);}
void glSecondaryColorPointer(GLint size,GLenum type,GLsizei stride,const void *data){array_pointer(GV_SECONDARY,size,type,stride,data);}
void glFogCoordPointer(GLenum type,GLsizei stride,const void *data){array_pointer(GV_FOG,1,type,stride,data);}

void glInterleavedArrays(GLenum format,GLsizei stride,const void *pointer)
{
    struct gv_client_arrays *arrays=client_state();if(!arrays)return;
    if(stride<0){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    /* Offsets are bytes, including the four byte color/alignment slot. */
    struct layout {GLenum format;unsigned bytes,vsize,voffset,tsize,coffset,csize,noffset;GLenum ctype;};
    static const struct layout layouts[]={
        {GL_V2F,8,2,0,0,0,0,0,0}, {GL_V3F,12,3,0,0,0,0,0,0},
        {GL_C4UB_V2F,12,2,4,0,0,4,0,GL_UNSIGNED_BYTE},
        {GL_C4UB_V3F,16,3,4,0,0,4,0,GL_UNSIGNED_BYTE},
        {GL_C3F_V3F,24,3,12,0,0,3,0,GL_FLOAT},
        {GL_N3F_V3F,24,3,12,0,0,0,0,0},
        {GL_C4F_N3F_V3F,40,3,28,0,0,4,16,GL_FLOAT},
        {GL_T2F_V3F,20,3,8,2,0,0,0,0}, {GL_T4F_V4F,32,4,16,4,0,0,0,0},
        {GL_T2F_C4UB_V3F,24,3,12,2,8,4,0,GL_UNSIGNED_BYTE},
        {GL_T2F_C3F_V3F,32,3,20,2,8,3,0,GL_FLOAT},
        {GL_T2F_N3F_V3F,32,3,20,2,0,0,8,0},
        {GL_T2F_C4F_N3F_V3F,48,3,36,2,8,4,24,GL_FLOAT},
        {GL_T4F_C4F_N3F_V4F,60,4,44,4,16,4,32,GL_FLOAT},
    };
    const struct layout *layout=NULL;
    for(unsigned i=0;i<sizeof(layouts)/sizeof(*layouts);++i)
        if(layouts[i].format==format){layout=&layouts[i];break;}
    if(!layout){gv_direct_gl_error(GL_INVALID_ENUM);return;}
    uintptr_t base=(uintptr_t)pointer;
    if(base>UINTPTR_MAX-layout->bytes){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    bool normal=layout->noffset||format==GL_N3F_V3F;
    struct gv_vertex_array next[GV_ARRAYS];memcpy(next,arrays->array,sizeof(next));
    next[GV_EDGE].enabled=next[GV_INDEX].enabled=false;
    next[GV_COLOR].enabled=layout->csize!=0;next[GV_NORMAL].enabled=normal;
    next[GV_TEXCOORD].enabled=layout->tsize!=0;
    GLsizei actual=stride ? stride:(GLsizei)layout->bytes;
#define INTERLEAVED(kind,n,element_type,offset) next[kind]=(struct gv_vertex_array){ \
    .pointer=(const void *)(base+(offset)),.type=element_type,.components=n,.stride=actual,.enabled=true}
    INTERLEAVED(GV_VERTEX,layout->vsize,GL_FLOAT,layout->voffset);
    if(layout->tsize)INTERLEAVED(GV_TEXCOORD,layout->tsize,GL_FLOAT,0);
    if(layout->csize)INTERLEAVED(GV_COLOR,layout->csize,layout->ctype,layout->coffset);
    if(normal)INTERLEAVED(GV_NORMAL,3,GL_FLOAT,layout->noffset);
#undef INTERLEAVED
    memcpy(arrays->array,next,sizeof(next));
}

void glGetPointerv(GLenum parameter,void **value)
{
    struct gv_client_arrays *arrays=client_state();if(!arrays)return;
    if(!value){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    unsigned kind;
    switch(parameter) {
    case GL_VERTEX_ARRAY_POINTER:kind=GV_VERTEX;break;
    case GL_NORMAL_ARRAY_POINTER:kind=GV_NORMAL;break;
    case GL_COLOR_ARRAY_POINTER:kind=GV_COLOR;break;
    case GL_TEXTURE_COORD_ARRAY_POINTER:kind=GV_TEXCOORD;break;
    case GL_INDEX_ARRAY_POINTER:kind=GV_INDEX;break;
    case GL_EDGE_FLAG_ARRAY_POINTER:kind=GV_EDGE;break;
    case GL_SECONDARY_COLOR_ARRAY_POINTER:kind=GV_SECONDARY;break;
    case GL_FOG_COORDINATE_ARRAY_POINTER:kind=GV_FOG;break;
    case GL_SELECTION_BUFFER_POINTER:*value=gv_direct_selection_buffer()->pointer;return;
    case GL_FEEDBACK_BUFFER_POINTER:*value=gv_direct_feedback_buffer()->pointer;return;
    default:gv_direct_gl_error(GL_INVALID_ENUM);return;
    }
    *value=(void *)arrays->array[kind].pointer;
}

static bool stack_operation(bool pop,GLbitfield mask)
{
    gv_direct_gl_flush();struct gv_direct_reply reply;
    if(!gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_GL_CLIENT_STACK,
        .context=gv_direct_current_context(),.window_flags=pop,.shared=mask},&reply)) {
        gv_direct_gl_error(GL_INVALID_OPERATION);return false;
    }
    return reply.value;
}
void glPushClientAttrib(GLbitfield mask)
{
    struct gv_client_arrays *arrays=client_state();if(!arrays)return;
    struct gv_array_stack *node=malloc(sizeof(*node));
    if(!node){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    if(!stack_operation(false,mask)){free(node);return;}
    node->mask=mask;memcpy(node->array,arrays->array,sizeof(node->array));
    node->next=arrays->stack;arrays->stack=node;
}
void glPopClientAttrib(void)
{
    struct gv_client_arrays *arrays=client_state();if(!arrays)return;
    if(!stack_operation(true,0))return;
    struct gv_array_stack *node=arrays->stack;
    if(!node){gv_direct_gl_error(GL_INVALID_OPERATION);return;}
    if(node->mask&GL_CLIENT_VERTEX_ARRAY_BIT)memcpy(arrays->array,node->array,sizeof(node->array));
    arrays->stack=node->next;free(node);
}

static double element_value(GLenum type,const unsigned char *address)
{
#define VALUE(kind,ctype) case kind: { \
    ctype value;memcpy(&value,address,sizeof(value)); \
    return (double)value; }
    switch(type) {
    VALUE(GL_BYTE,GLbyte)
    VALUE(GL_UNSIGNED_BYTE,GLubyte)
    VALUE(GL_SHORT,GLshort)
    VALUE(GL_UNSIGNED_SHORT,GLushort)
    VALUE(GL_INT,GLint)
    VALUE(GL_UNSIGNED_INT,GLuint)
    VALUE(GL_FLOAT,GLfloat)
    VALUE(GL_DOUBLE,GLdouble)
    default:return 0; /* Types are validated before becoming array state. */
    }
#undef VALUE
}
static bool array_range(const struct gv_vertex_array *array,size_t index)
{
    size_t bytes=element_size(array->type)*(size_t)array->components;
    size_t stride=array->stride ? (size_t)array->stride:bytes;
    if(!array->pointer||!stride||index>(UINTPTR_MAX-bytes)/stride||
        (uintptr_t)array->pointer>UINTPTR_MAX-index*stride-bytes) {
        gv_direct_gl_error(GL_INVALID_OPERATION);return false;
    }
    if(index*stride+bytes>GV_DIRECT_TRANSFER_LIMIT){gv_direct_gl_error(GL_OUT_OF_MEMORY);return false;}
    return true;
}
static bool array_ranges(struct gv_client_arrays *arrays,size_t last)
{
    for(unsigned i=0;i<GV_ARRAYS;++i)
        if(arrays->array[i].enabled&&!array_range(&arrays->array[i],last))return false;
    return true;
}
static void read_array(const struct gv_vertex_array *array,size_t index,double value[4])
{
    size_t unit=element_size(array->type),stride=array->stride ? (size_t)array->stride:unit*array->components;
    const unsigned char *address=(const unsigned char *)array->pointer+index*stride;
    for(int i=0;i<array->components;++i)value[i]=element_value(array->type,address+i*unit);
}
static void array_color(const struct gv_vertex_array *array,size_t index,bool secondary)
{
    size_t bytes=element_size(array->type)*array->components,stride=array->stride ? (size_t)array->stride:bytes;
    const unsigned char *address=(const unsigned char *)array->pointer+index*stride;
    /* Keep typed normalization, including exact signed zero, in the native
     * entry points also used for immediate attributes. */
#define COLOR(kind,ctype,suffix) case kind: {ctype values[4];memcpy(values,address,bytes); \
    if(secondary)glSecondaryColor3##suffix##v(values); \
    else if(array->components==3)glColor3##suffix##v(values);else glColor4##suffix##v(values);break;}
    switch(array->type) {
    COLOR(GL_BYTE,GLbyte,b) COLOR(GL_UNSIGNED_BYTE,GLubyte,ub)
    COLOR(GL_SHORT,GLshort,s) COLOR(GL_UNSIGNED_SHORT,GLushort,us)
    COLOR(GL_INT,GLint,i) COLOR(GL_UNSIGNED_INT,GLuint,ui)
    COLOR(GL_FLOAT,GLfloat,f) COLOR(GL_DOUBLE,GLdouble,d)
    }
#undef COLOR
}
static void draw_vertex(struct gv_client_arrays *arrays,size_t index)
{
    double values[4];
    if(arrays->array[GV_NORMAL].enabled) {
        const struct gv_vertex_array *normal=&arrays->array[GV_NORMAL];
        size_t bytes=3*element_size(normal->type),stride=normal->stride ? (size_t)normal->stride:bytes;
        const unsigned char *address=(const unsigned char *)normal->pointer+index*stride;
        /* Preserve the original type for native signed-normal conversion. */
        if(normal->type==GL_BYTE){GLbyte v[3];memcpy(v,address,sizeof(v));glNormal3bv(v);}
        else if(normal->type==GL_SHORT){GLshort v[3];memcpy(v,address,sizeof(v));glNormal3sv(v);}
        else if(normal->type==GL_INT){GLint v[3];memcpy(v,address,sizeof(v));glNormal3iv(v);}
        else {read_array(normal,index,values);glNormal3d(values[0],values[1],values[2]);}
    }
    if(arrays->array[GV_COLOR].enabled) {
        array_color(&arrays->array[GV_COLOR],index,false);
    }
    if(arrays->array[GV_SECONDARY].enabled) {
        array_color(&arrays->array[GV_SECONDARY],index,true);
    }
    if(arrays->array[GV_TEXCOORD].enabled) {
        values[1]=values[2]=0;values[3]=1;read_array(&arrays->array[GV_TEXCOORD],index,values);
        glTexCoord4d(values[0],values[1],values[2],values[3]);
    }
    if(arrays->array[GV_INDEX].enabled) {
        read_array(&arrays->array[GV_INDEX],index,values);glIndexd(values[0]);
    }
    if(arrays->array[GV_EDGE].enabled) {
        read_array(&arrays->array[GV_EDGE],index,values);glEdgeFlag(values[0]!=0);
    }
    if(arrays->array[GV_FOG].enabled) {
        read_array(&arrays->array[GV_FOG],index,values);glFogCoordd(values[0]);
    }
    if(arrays->array[GV_VERTEX].enabled) {
        values[2]=0;values[3]=1;read_array(&arrays->array[GV_VERTEX],index,values);
        glVertex4d(values[0],values[1],values[2],values[3]);
    }
}
void glArrayElement(GLint index)
{
    struct gv_client_arrays *arrays=gv_direct_client_arrays();if(!arrays)return;
    if(index<0){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    if(array_ranges(arrays,(size_t)index))draw_vertex(arrays,(size_t)index);
}
static struct gv_client_arrays *draw_arrays(GLenum mode,GLsizei count)
{
    struct gv_client_arrays *arrays=client_state();if(!arrays)return NULL;
    if(mode>GL_POLYGON){gv_direct_gl_error(GL_INVALID_ENUM);return NULL;}
    if(count<0){gv_direct_gl_error(GL_INVALID_VALUE);return NULL;}
    if(!count||!arrays->array[GV_VERTEX].enabled)return NULL;
    if((unsigned)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(double)/4){gv_direct_gl_error(GL_OUT_OF_MEMORY);return NULL;}
    return arrays;
}
void glDrawArrays(GLenum mode,GLint first,GLsizei count)
{
    if(first<0){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    struct gv_client_arrays *arrays=draw_arrays(mode,count);if(!arrays)return;
    if(!array_ranges(arrays,(size_t)first+count-1))return;
    glBegin(mode);
    for(GLsizei i=0;i<count;++i)draw_vertex(arrays,(size_t)first+i);
    glEnd();
}
void glDrawElements(GLenum mode,GLsizei count,GLenum type,const void *indices)
{
    if(type!=GL_UNSIGNED_BYTE&&type!=GL_UNSIGNED_SHORT&&type!=GL_UNSIGNED_INT){gv_direct_gl_error(GL_INVALID_ENUM);return;}
    struct gv_client_arrays *arrays=draw_arrays(mode,count);if(!arrays)return;
    size_t stride=element_size(type),span=(size_t)count*stride;
    if(!indices||(uintptr_t)indices>UINTPTR_MAX-span){gv_direct_gl_error(GL_INVALID_OPERATION);return;}
    size_t maximum=0;
    for(GLsizei i=0;i<count;++i) {
        size_t index=element_value(type,(const unsigned char *)indices+(size_t)i*stride);
        if(index>maximum)maximum=index;
    }
    if(!array_ranges(arrays,maximum))return;
    glBegin(mode);
    for(GLsizei i=0;i<count;++i)draw_vertex(arrays,element_value(type,(const unsigned char *)indices+(size_t)i*stride));
    glEnd();
}
