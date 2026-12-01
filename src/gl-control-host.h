/* Keep GLX's side-effect-free Begin/End decision separate from GL queries
 * (which themselves generate INVALID_OPERATION inside a primitive). */
static DirectGLControl *new_gl_control(NSOpenGLContext *context,DirectGLControl *shared)
{
    DirectGLControl *control=[DirectGLControl new];if(!control)return nil;
    control.shared=shared ? shared.shared:[DirectGLLists new];
    if(!control.shared)return nil;
    if(!shared)control.shared.entries=[NSMutableDictionary new];
    if(!control.shared.entries)return nil;
    NSOpenGLContext *previous=NSOpenGLContext.currentContext;
    @try {
        [context makeCurrentContext];
        GLint stack=0,nesting=0;glGetIntegerv(GL_MAX_ATTRIB_STACK_DEPTH,&stack);glGetIntegerv(GL_MAX_LIST_NESTING,&nesting);
        if(glGetError()!=GL_NO_ERROR||stack<1||stack>65536||nesting<1||nesting>1024)return nil;
        control->stack=calloc((size_t)stack,sizeof(*control->stack));if(!control->stack)return nil;
        control->stack_limit=stack;control->nesting_limit=nesting;
    } @finally {if(previous)[previous makeCurrentContext];else [NSOpenGLContext clearCurrentContext];}
    return control;
}

static bool control_append(DirectGLCode *code,const uint32_t *words,size_t count)
{
    /* This is metadata, capped independently of the already bounded wire.
     * Preflight before dispatch: an allocation refusal never loses a native
     * control instruction that was actually executed/compiled. */
    const size_t maximum=16*1024*1024/sizeof(uint32_t);
    if(count>maximum-code->length)return false;
    size_t wanted=code->length+count;
    if(wanted>code->capacity) {
        size_t capacity=MAX(wanted,MIN(maximum,MAX((size_t)32,code->capacity*2)));
        size_t extra=(capacity-code->capacity)*sizeof(uint32_t);
        if(extra>GV_DIRECT_TRANSFER_LIMIT-code.owner.bytes)return false;
        void *memory=realloc(code->words,capacity*sizeof(uint32_t));if(!memory)return false;
        code.owner.bytes+=extra;
        code->words=memory;code->capacity=capacity;
    }
    if(count)memcpy(code->words+code->length,words,count*sizeof(uint32_t));
    code->length=wanted;return true;
}
static void control_execute(DirectGLControl *control,const uint32_t *words,size_t length,unsigned nesting);
static void control_call(DirectGLControl *control,GLuint name,unsigned nesting)
{
    if(nesting>=control->nesting_limit)return;
    DirectGLCode *code=control.shared.entries[@(name)].code;
    if(code)control_execute(control,code->words,code->length,nesting+1);
}
static void control_execute(DirectGLControl *c,const uint32_t *words,size_t length,unsigned nesting)
{
    for(size_t i=0;i<length;) {
        unsigned op=words[i++],value=words[i++];
        switch(op) {
        case OP_glBegin: if(value<=GL_POLYGON)c->inside=true;break;
        case OP_glEnd: c->inside=false;break;
        case OP_glCallList:control_call(c,value,nesting);break;
        case OP_glCallLists: {
            for(unsigned j=0;j<value;++j)control_call(c,c->base+words[i++],nesting);
            break;
        }
        case OP_glListBase:if(!c->inside)c->base=value;break;
        case OP_glPushAttrib:
            if(!c->inside&&!(value&~GL_ALL_ATTRIB_BITS)&&c->depth<c->stack_limit)
                c->stack[c->depth++]=(struct direct_list_attrib){c->base,(value&GL_LIST_BIT)!=0};
            break;
        case OP_glPopAttrib:
            if(!c->inside&&c->depth){struct direct_list_attrib a=c->stack[--c->depth];if(a.saved)c->base=a.base;}
            break;
        }
    }
}
static void control_remove_empty(DirectGLControl *c,GLuint name,DirectGLList *entry)
{
    if(!entry.compilers&&(!entry.code||!entry.code->length)&&c.shared.entries[@(name)]==entry)
        [c.shared.entries removeObjectForKey:@(name)];
}
static bool control_dispatch(const struct gv_gl_call *call,DirectGLState *state)
{
    switch(call->op) {
    case OP_glNewList:case OP_glEndList:case OP_glDeleteLists:case OP_glBegin:case OP_glEnd:
    case OP_glCallList:case OP_glListBase:case OP_glPushAttrib:case OP_glPopAttrib:break;
    default:return dispatch_gl(call);
    }
    DirectGLControl *c=state.control;
    unsigned op=call->op;GLuint value=call->count ? call->args[0].d:0;
    if(op==OP_glNewList) {
        unsigned mode=call->args[1].d;
        if(c->inside||c->list||!value||(mode!=GL_COMPILE&&mode!=GL_COMPILE_AND_EXECUTE))return dispatch_gl(call);
        DirectGLCode *pending=nil;DirectGLList *target=nil;
        @try {
            pending=[DirectGLCode new];pending.owner=c.shared;target=c.shared.entries[@(value)];
            if(!target&&c.shared.entries.count<65536){target=[DirectGLList new];if(target)c.shared.entries[@(value)]=target;}
        } @catch(NSException *e){if(![e.name isEqualToString:NSMallocException])@throw;}
        if(!pending||!target||c.shared.entries[@(value)]!=target){if(target)control_remove_empty(c,value,target);record_gl_error(state,GL_OUT_OF_MEMORY);return true;}
        dispatch_gl(call);
        GLint index=0;glGetIntegerv(GL_LIST_INDEX,&index);collect_gl_errors(state);
        if((GLuint)index==value){c->list=value;c->mode=mode;c.pending=pending;c.target=target;target.compilers++;}
        else control_remove_empty(c,value,target);
        return true;
    }
    if(op==OP_glEndList) {
        if(!c->list)return dispatch_gl(call);
        if(!c->inside)collect_gl_errors(state);
        dispatch_gl(call);
        bool commit=true;
        if(c->inside)c->unchecked_commit=true;
        else {
            /* OOM at EndList preserves the old definition per GL1.1. */
            for(unsigned i=0;i<16;++i){GLenum e=glGetError();if(!e)break;record_gl_error(state,e);if(e==GL_OUT_OF_MEMORY)commit=false;}
        }
        if(commit)c.target.code=c.pending;
        c.target.compilers--;control_remove_empty(c,c->list,c.target);
        c.pending=nil;c.target=nil;c->list=0;c->mode=0;
        return true;
    }
    if(op==OP_glDeleteLists) {
        NSArray<NSNumber *> *keys=nil;
        if(!c->inside&&call->args[1].d>0) {
            @try {keys=c.shared.entries.allKeys;}
            @catch(NSException *e){if(![e.name isEqualToString:NSMallocException])@throw;}
            if(!keys){record_gl_error(state,GL_OUT_OF_MEMORY);return true;}
        }
        dispatch_gl(call);
        if(keys) {
            uint64_t end=(uint64_t)value+(unsigned)call->args[1].d;
            for(NSNumber *key in keys)if(key.unsignedIntValue>=value&&key.unsignedIntValue<end) {
                DirectGLList *entry=c.shared.entries[key];entry.code=nil;control_remove_empty(c,key.unsignedIntValue,entry);
            }
        }
        return true;
    }
    uint32_t words[]={op,value};
    if(c->list&&!control_append(c.pending,words,2)){record_gl_error(state,GL_OUT_OF_MEMORY);return true;}
    dispatch_gl(call);
    if(!c->list||c->mode==GL_COMPILE_AND_EXECUTE)control_execute(c,words,2,0);
    return true;
}
static bool control_call_lists(DirectGLState *state,GLsizei count,GLenum type,const void *data)
{
    if(!count){glCallLists(0,type,NULL);return true;}
    DirectGLControl *c=state.control;
    /* One conversion feeds both native GL and the control stream, avoiding
     * architecture-dependent signed casts for large floating point offsets. */
    size_t words=(size_t)count+2;if(words>16*1024*1024/sizeof(uint32_t)){record_gl_error(state,GL_OUT_OF_MEMORY);return true;}
    uint32_t *code=malloc(words*sizeof(uint32_t));if(!code){record_gl_error(state,GL_OUT_OF_MEMORY);return true;}
    code[0]=OP_glCallLists;code[1]=count;
    unsigned width=gv_list_element_size(type);
    for(GLsizei i=0;i<count;++i) {
        const unsigned char *p=(const unsigned char *)data+(size_t)i*width;GLuint value=0;
        switch(type) {
#define CONTROL_LIST_NUMBER(kind,ctype) case kind: {ctype number;memcpy(&number,p,sizeof(number));value=(GLuint)number;break;}
        CONTROL_LIST_NUMBER(GL_BYTE,GLbyte) CONTROL_LIST_NUMBER(GL_UNSIGNED_BYTE,GLubyte)
        CONTROL_LIST_NUMBER(GL_SHORT,GLshort) CONTROL_LIST_NUMBER(GL_UNSIGNED_SHORT,GLushort)
        CONTROL_LIST_NUMBER(GL_INT,GLint) CONTROL_LIST_NUMBER(GL_UNSIGNED_INT,GLuint)
#undef CONTROL_LIST_NUMBER
        case GL_FLOAT:{GLfloat number;memcpy(&number,p,4);double n=isfinite(number) ? fmod(trunc((double)number),4294967296.0):0;if(n<0)n+=4294967296.0;value=(GLuint)n;break;}
        default:for(unsigned j=0;j<width;++j)value=(value<<8)|p[j];break;
        }
        code[i+2]=value;
    }
    if(c->list&&!control_append(c.pending,code,words)){free(code);record_gl_error(state,GL_OUT_OF_MEMORY);return true;}
    glCallLists(count,GL_UNSIGNED_INT,code+2);
    if(!c->list||c->mode==GL_COMPILE_AND_EXECUTE)control_execute(c,code,words,0);
    free(code);return true;
}
