/* Copied variable-size fixed-function data. Included after pixel helpers. */
static bool bulk_outside_primitive(void)
{
    return gv_direct_gl_outside();
}
static unsigned bulk_limit(GLenum parameter)
{
    struct gv_state_values state;
    if(!get_state(OP_glGetIntegerv,parameter,&state))return 0;
    double value=state.fixed[0];
    if(!(value>0&&value<=INT32_MAX)||value!=(unsigned)value) {
        gv_direct_gl_error(GL_INVALID_OPERATION);return 0;
    }
    return (unsigned)value;
}
static void upload_map(unsigned operation,GLenum target,double u1,double u2,GLint ustride,GLint uorder,
                       double v1,double v2,GLint vstride,GLint vorder,const void *points,unsigned width,unsigned dims)
{
    if(!bulk_outside_primitive())return;
    unsigned dimension=0,components=gv_map_components(target,&dimension);
    if(!components||dimension!=dims){gv_direct_gl_error(GL_INVALID_ENUM);return;}
    if(u1==u2||(dims==2&&v1==v2)||uorder<1||vorder<1||ustride<(int)components||
        (dims==2&&vstride<(int)components)){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    unsigned maximum=bulk_limit(GL_MAX_EVAL_ORDER);if(!maximum)return;
    if((unsigned)uorder>maximum||(unsigned)vorder>maximum){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    uint64_t elements=(uint64_t)uorder*vorder*components;
    if(elements>GV_DIRECT_TRANSFER_LIMIT/width){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    uint64_t span=(uint64_t)(uorder-1)*ustride+(uint64_t)(vorder-1)*vstride+components;
    if(!points||span>UINTPTR_MAX/width||(uintptr_t)points>UINTPTR_MAX-span*width) {
        gv_direct_gl_error(GL_INVALID_VALUE);return;
    }
    struct gv_gl_call call={.op=operation,.count=dims==1 ? 4:7,
        .args={{.d=target},{.d=u1},{.d=u2},{.d=uorder},{.d=v1},{.d=v2},{.d=vorder}}};
    size_t size=(size_t)elements*width;struct texture_message *message=texture_message(call,size);if(!message)return;
    for(unsigned u=0;u<(unsigned)uorder;++u)for(unsigned v=0;v<(unsigned)vorder;++v)
        memcpy(message->data+((size_t)u*vorder+v)*components*width,
               (const unsigned char *)points+((size_t)u*ustride+(size_t)v*vstride)*width,components*width);
    send_texture(message,size);
}
#define GV_MAP_WRAPPERS(suffix,ctype) \
void glMap1##suffix(GLenum target,ctype u1,ctype u2,GLint stride,GLint order,const ctype *points) \
{upload_map(OP_glMap1##suffix,target,u1,u2,stride,order,0,1,0,1,points,sizeof(ctype),1);} \
void glMap2##suffix(GLenum target,ctype u1,ctype u2,GLint us,GLint uo,ctype v1,ctype v2,GLint vs,GLint vo,const ctype *points) \
{upload_map(OP_glMap2##suffix,target,u1,u2,us,uo,v1,v2,vs,vo,points,sizeof(ctype),2);}
GV_MAP_WRAPPERS(d,GLdouble)
GV_MAP_WRAPPERS(f,GLfloat)
#undef GV_MAP_WRAPPERS

static void upload_pixel_map(unsigned operation,GLenum map,GLsizei count,const void *values,unsigned width)
{
    if(!bulk_outside_primitive())return;
    if(!gv_pixel_map_size_parameter(map)){gv_direct_gl_error(GL_INVALID_ENUM);return;}
    if(count<1||(gv_pixel_map_power_of_two(map)&&(count&(count-1)))){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    unsigned maximum=bulk_limit(GL_MAX_PIXEL_MAP_TABLE);if(!maximum)return;
    if((unsigned)count>maximum){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    if((unsigned)count>GV_DIRECT_TRANSFER_LIMIT/width){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    size_t size=(size_t)count*width;
    if(!values||(uintptr_t)values>UINTPTR_MAX-size){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    struct texture_message *message=texture_message((struct gv_gl_call){.op=operation,.count=2,
        .args={{.d=map},{.d=count}}},size);if(!message)return;
    memcpy(message->data,values,size);send_texture(message,size);
}
#define GV_PIXEL_MAP_WRAPPER(suffix,ctype) \
void glPixelMap##suffix(GLenum map,GLsizei count,const ctype *values) \
{upload_pixel_map(OP_glPixelMap##suffix,map,count,values,sizeof(ctype));}
GV_PIXEL_MAP_WRAPPER(fv,GLfloat)
GV_PIXEL_MAP_WRAPPER(uiv,GLuint)
GV_PIXEL_MAP_WRAPPER(usv,GLushort)
#undef GV_PIXEL_MAP_WRAPPER

void glCallLists(GLsizei count,GLenum type,const void *lists)
{
    if(!active_arrays)return;
    if(count<0){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    unsigned width=gv_list_element_size(type);if(!width){gv_direct_gl_error(GL_INVALID_ENUM);return;}
    if((unsigned)count>GV_DIRECT_TRANSFER_LIMIT/width){gv_direct_gl_error(GL_OUT_OF_MEMORY);return;}
    size_t size=(size_t)count*width;
    if(size&&(!lists||(uintptr_t)lists>UINTPTR_MAX-size)){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    struct texture_message *message=texture_message((struct gv_gl_call){.op=OP_glCallLists,.count=2,
        .args={{.d=count},{.d=type}}},size);if(!message)return;
    if(size)memcpy(message->data,lists,size);
    active_arrays->outside_known=false;send_texture(message,size);
}

static bool read_bulk_data(unsigned operation,GLenum target,GLenum parameter,void *values)
{
    if(!bulk_outside_primitive())return false;
    gv_direct_gl_flush();
    struct gv_direct_request request={.operation=GV_DIRECT_GL_DATA_QUERY,.context=gv_direct_current_context(),
        .drawable=operation,.shared=target,.background=parameter};
    struct gv_direct_reply reply;unsigned dimension=0;double count=0;
    unsigned width=gv_bulk_query_size(operation);
    if(operation==OP_glGetPolygonStipple)count=128;
    else if((operation==OP_glGetMapdv||operation==OP_glGetMapfv||operation==OP_glGetMapiv)&&
            gv_map_components(target,&dimension)&&(parameter==GL_ORDER||parameter==GL_DOMAIN))
        count=dimension*(parameter==GL_DOMAIN ? 2:1);
    else {
        if(!gv_direct_read_pixels(request,NULL,&reply)){gv_direct_gl_error(GL_INVALID_OPERATION);return false;}
        if(!reply.value)return false;
        count=reply.numbers[0];
    }
    if(!width||!(count>0&&count<=GV_DIRECT_TRANSFER_LIMIT/width)||count!=(uint32_t)count) {
        gv_direct_gl_error(GL_INVALID_OPERATION);return false;
    }
    size_t size=(size_t)count*width;
    if(!values||(uintptr_t)values>UINTPTR_MAX-size){gv_direct_gl_error(GL_INVALID_VALUE);return false;}
    void *staged=malloc(size);if(!staged){gv_direct_gl_error(GL_OUT_OF_MEMORY);return false;}
    request.data_bytes=size;bool success=gv_direct_read_pixels(request,staged,&reply);
    if(!success)gv_direct_gl_error(GL_INVALID_OPERATION);
    if(success&&reply.value&&(reply.value!=1||reply.numbers[0]!=count)) {
        gv_direct_gl_error(GL_INVALID_OPERATION);success=false;
    }
    success=success&&reply.value==1;
    if(success)memcpy(values,staged,size);
    free(staged);return success;
}
#define GV_GET_MAP_WRAPPER(suffix,ctype) \
void glGetMap##suffix(GLenum target,GLenum parameter,ctype *values) \
{read_bulk_data(OP_glGetMap##suffix,target,parameter,values);}
GV_GET_MAP_WRAPPER(dv,GLdouble)
GV_GET_MAP_WRAPPER(fv,GLfloat)
GV_GET_MAP_WRAPPER(iv,GLint)
#undef GV_GET_MAP_WRAPPER
#define GV_GET_PIXEL_MAP_WRAPPER(suffix,ctype) \
void glGetPixelMap##suffix(GLenum target,ctype *values) \
{read_bulk_data(OP_glGetPixelMap##suffix,target,0,values);}
GV_GET_PIXEL_MAP_WRAPPER(fv,GLfloat)
GV_GET_PIXEL_MAP_WRAPPER(uiv,GLuint)
GV_GET_PIXEL_MAP_WRAPPER(usv,GLushort)
#undef GV_GET_PIXEL_MAP_WRAPPER

void glGetPolygonStipple(GLubyte *mask)
{
    if(!bulk_outside_primitive())return;
    struct gv_pixel_layout layout;bool lsb;
    if(!client_pixel_layout(32,32,1,GL_COLOR_INDEX,GL_BITMAP,false,false,&layout,&lsb))return;
    if(!mask||(uintptr_t)mask>UINTPTR_MAX-layout.span){gv_direct_gl_error(GL_INVALID_VALUE);return;}
    GLubyte packed[128];
    if(read_bulk_data(OP_glGetPolygonStipple,0,0,packed))copy_pixel_rows(mask,packed,&layout,32,32,1,lsb,false);
}
