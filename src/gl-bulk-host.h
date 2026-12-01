/* Native consumers of fully received, bounded fixed-function data. */
static bool bulk_buffer_unbound(GLenum binding,DirectGLState *state)
{
    GLint buffer=0;glGetIntegerv(binding,&buffer);
    if(collect_gl_errors(state))return false;
    if(buffer){record_gl_error(state,GL_INVALID_OPERATION);return false;}
    return true;
}
static bool gl_bulk_upload(const struct gv_gl_call *call,size_t bytes,DirectGLState *state)
{
    const union gv_gl_slot *a=call->args;const void *data=bytes ? call+1:NULL;
    if(call->op==OP_glCallLists) {
        if(call->count!=2||!valid_integer(a[0].d,0,INT32_MAX)||!valid_integer(a[1].d,0,UINT32_MAX))return false;
        unsigned width=gv_list_element_size((unsigned)a[1].d);
        if(!width||(size_t)a[0].d>GV_DIRECT_TRANSFER_LIMIT/width||(size_t)a[0].d*width!=bytes)return false;
        if(!control_call_lists(state,(GLsizei)a[0].d,(GLenum)a[1].d,data))return false;
        /* List execution may leave Begin active. Defer error collection to
         * the next operation requiring an outside-primitive state. */
        return true;
    }
    if(!outside_primitive(state))return true;
    if(call->op==OP_glPrioritizeTextures) {
        if(call->count!=1||!valid_integer(a[0].d,0,INT32_MAX)||
            (size_t)a[0].d>GV_DIRECT_TRANSFER_LIMIT/(sizeof(GLuint)+sizeof(GLfloat))||
            (size_t)a[0].d*(sizeof(GLuint)+sizeof(GLfloat))!=bytes)return false;
        GLsizei count=a[0].d;
        glPrioritizeTextures(count,data,count ? (const GLfloat *)((const GLuint *)data+count):NULL);
        collect_gl_errors(state);return true;
    }
    if(call->op==OP_glPixelMapfv||call->op==OP_glPixelMapuiv||call->op==OP_glPixelMapusv) {
        if(call->count!=2||!valid_integer(a[0].d,0,UINT32_MAX)||!valid_integer(a[1].d,1,INT32_MAX))return false;
        GLenum target=a[0].d;GLsizei count=a[1].d;unsigned width=call->op==OP_glPixelMapusv ? 2:4;
        if(!gv_pixel_map_size_parameter(target)||(size_t)count>GV_DIRECT_TRANSFER_LIMIT/width||
            (size_t)count*width!=bytes)return false;
        GLint maximum=0;glGetIntegerv(GL_MAX_PIXEL_MAP_TABLE,&maximum);if(collect_gl_errors(state))return true;
        if(count>maximum||(gv_pixel_map_power_of_two(target)&&(count&(count-1)))) {
            record_gl_error(state,GL_INVALID_VALUE);return true;
        }
        if(!bulk_buffer_unbound(GL_PIXEL_UNPACK_BUFFER_BINDING,state))return true;
        if(call->op==OP_glPixelMapfv)glPixelMapfv(target,count,data);
        else if(call->op==OP_glPixelMapuiv)glPixelMapuiv(target,count,data);
        else glPixelMapusv(target,count,data);
        collect_gl_errors(state);return true;
    }
    bool two=call->op==OP_glMap2d||call->op==OP_glMap2f;
    bool wide=call->op==OP_glMap1d||call->op==OP_glMap2d;
    if(!two&&!wide&&call->op!=OP_glMap1f)return false;
    if(call->count!=(two ? 7u:4u)||!valid_integer(a[0].d,0,UINT32_MAX)||
        !valid_integer(a[3].d,1,INT32_MAX)||(two&&!valid_integer(a[6].d,1,INT32_MAX)))return false;
    unsigned dimension=0,components=gv_map_components(a[0].d,&dimension),width=wide ? 8:4;
    if(!components||dimension!=(two ? 2u:1u))return false;
    unsigned u=a[3].d,v=two ? a[6].d:1;uint64_t count=(uint64_t)u*v*components;
    if(count>GV_DIRECT_TRANSFER_LIMIT/width||count*width!=bytes)return false;
    GLint maximum=0;glGetIntegerv(GL_MAX_EVAL_ORDER,&maximum);if(collect_gl_errors(state))return true;
    if(maximum<1||u>(unsigned)maximum||v>(unsigned)maximum) {record_gl_error(state,GL_INVALID_VALUE);return true;}
    /* v varies fastest in the compact copied control-point lattice. */
    if(two) {
        if(wide)glMap2d(a[0].d,a[1].d,a[2].d,components*v,u,a[4].d,a[5].d,components,v,data);
        else glMap2f(a[0].d,a[1].d,a[2].d,components*v,u,a[4].d,a[5].d,components,v,data);
    } else if(wide)glMap1d(a[0].d,a[1].d,a[2].d,components,u,data);
    else glMap1f(a[0].d,a[1].d,a[2].d,components,u,data);
    collect_gl_errors(state);return true;
}

static bool gl_bulk_read(struct gv_direct_request request,void *data,struct gv_direct_reply *reply,DirectGLState *state)
{
    if(!outside_primitive(state))return true;
    unsigned operation=request.drawable,width=gv_bulk_query_size(operation);uint64_t count=0;
    if(!width)return false;
    GLenum target=request.shared,parameter=request.background;
    if(operation==OP_glGetPolygonStipple) {
        if(target||parameter)return false;
        if(!bulk_buffer_unbound(GL_PIXEL_PACK_BUFFER_BINDING,state))return true;
        count=128;
    } else if(operation==OP_glGetPixelMapfv||operation==OP_glGetPixelMapuiv||operation==OP_glGetPixelMapusv) {
        if(parameter)return false;
        GLenum size_parameter=gv_pixel_map_size_parameter(target);
        if(!size_parameter){record_gl_error(state,GL_INVALID_ENUM);return true;}
        GLint size=0;glGetIntegerv(size_parameter,&size);if(collect_gl_errors(state))return true;
        if(size<1){record_gl_error(state,GL_INVALID_OPERATION);return true;}count=size;
        if(!bulk_buffer_unbound(GL_PIXEL_PACK_BUFFER_BINDING,state))return true;
    } else {
        unsigned dimension=0,components=gv_map_components(target,&dimension);
        if(!components||(parameter!=GL_COEFF&&parameter!=GL_ORDER&&parameter!=GL_DOMAIN)) {
            record_gl_error(state,GL_INVALID_ENUM);return true;
        }
        if(parameter==GL_ORDER)count=dimension;
        else if(parameter==GL_DOMAIN)count=dimension*2;
        else {
            GLint order[2]={1,1};glGetMapiv(target,GL_ORDER,order);if(collect_gl_errors(state))return true;
            if(order[0]<1||order[1]<1){record_gl_error(state,GL_INVALID_OPERATION);return true;}
            count=(uint64_t)order[0]*order[1]*components;
        }
    }
    if(count>GV_DIRECT_TRANSFER_LIMIT/width){record_gl_error(state,GL_OUT_OF_MEMORY);return true;}
    reply->numbers[0]=count;
    if(!request.data_bytes){reply->value=1;return true;}
    if(count*width!=request.data_bytes)return false;
    switch(operation) {
    case OP_glGetMapdv:glGetMapdv(target,parameter,data);break;
    case OP_glGetMapfv:glGetMapfv(target,parameter,data);break;
    case OP_glGetMapiv:glGetMapiv(target,parameter,data);break;
    case OP_glGetPixelMapfv:glGetPixelMapfv(target,data);break;
    case OP_glGetPixelMapuiv:glGetPixelMapuiv(target,data);break;
    case OP_glGetPixelMapusv:glGetPixelMapusv(target,data);break;
    case OP_glGetPolygonStipple: {
        struct pixel_store saved=compact_pixel_store(false);
        glGetPolygonStipple(data);restore_pixel_store(saved);break;
    }
    }
    reply->value=!collect_gl_errors(state);return true;
}
