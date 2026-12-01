/* Included by windows.c: shapes share the window registry lock and lifetime. */
#define SHAPE_REQUEST(d,minor,reply) GV_XREQUEST(d,GV_SHAPE_OPCODE,reply);gv_direct_request_minor(&gv_request_scope,minor)

static bool has_shape(const struct local_window *window)
{
    for(;window;window=find_window(window->parent))
        if(window->shapes[0]||window->shapes[1]||window->shapes[2])return true;
    return root_shapes[1]||root_shapes[2];
}
bool gv_direct_shaped(Drawable id)
{
    pthread_mutex_lock(&window_lock);bool shaped=has_shape(find_window(id));pthread_mutex_unlock(&window_lock);return shaped;
}
static struct gv_region *default_shape(Display *display,const struct local_window *window,int kind)
{
    XWindowAttributes attributes;if(window)attributes=window->attributes;else gv_get_root_attributes(display,&attributes);
    unsigned border=kind==ShapeClip ? 0:attributes.border_width;
    return gv_region_rect(-(int)border,-(int)border,attributes.width+2*border,attributes.height+2*border);
}
static bool intersect_region(struct gv_region **target,const struct gv_region *other)
{
    struct gv_region *result=gv_region_combine(*target,other,ShapeIntersect);if(!result)return false;
    gv_region_free(*target);*target=result;return true;
}
static struct gv_region *own_shape(Display *display,const struct local_window *window,int kind)
{
    struct gv_region *r=default_shape(display,window,kind);if(!r)return NULL;
    struct gv_region *const *shapes=window&&window!=&root_window ? window->shapes:root_shapes;
    if((shapes[ShapeBounding]&&!intersect_region(&r,shapes[ShapeBounding])) ||
       (kind!=ShapeBounding&&shapes[kind]&&!intersect_region(&r,shapes[kind]))) {gv_region_free(r);return NULL;}
    return r;
}
static struct gv_region *effective_shape(const struct local_window *window,int kind)
{
    Display *display=window->attributes.screen->display;
    struct gv_region *r=own_shape(display,window,kind);if(!r)return NULL;
    /* The root clip limits its graphics/children, not its own bounding or
     * input region. Ordinary descendants inherit that clip below. */
    if(window==&root_window)return r;
    int dx=0,dy=0;const struct local_window *ancestor=window,*parent;
    while((parent=find_window(ancestor->parent))) {
        dx+=ancestor->attributes.x+ancestor->attributes.border_width;
        dy+=ancestor->attributes.y+ancestor->attributes.border_width;
        struct gv_region *clip=own_shape(display,parent,ShapeClip);
        if(clip&&kind==ShapeInput&&parent->shapes[ShapeInput])
            if(!intersect_region(&clip,parent->shapes[ShapeInput])){gv_region_free(clip);clip=NULL;}
        bool ok=clip&&gv_region_translate(clip,-dx,-dy)&&intersect_region(&r,clip);
        gv_region_free(clip);if(!ok){gv_region_free(r);return NULL;}
        ancestor=parent;
    }
    dx+=ancestor->attributes.x+ancestor->attributes.border_width;
    dy+=ancestor->attributes.y+ancestor->attributes.border_width;
    for(int k=ShapeClip;k<=ShapeInput;++k)if(root_shapes[k]&&(k==ShapeClip||kind==ShapeInput)) {
        struct gv_region *clip=gv_region_clone(root_shapes[k]);
        bool ok=clip&&gv_region_translate(clip,-dx,-dy)&&intersect_region(&r,clip);
        gv_region_free(clip);if(!ok){gv_region_free(r);return NULL;}
    }
    return r;
}
static bool shape_contains(const struct local_window *window,int kind,int x,int y)
{
    const XWindowAttributes *a=&window->attributes;
    struct gv_region *const *shapes=window==&root_window ? root_shapes:window->shapes;
    int border=kind==ShapeClip ? 0:a->border_width;
    return x>=-border&&y>=-border&&x<a->width+border&&y<a->height+border &&
        (!shapes[ShapeBounding]||gv_region_contains(shapes[ShapeBounding],x,y)) &&
        (kind==ShapeBounding||!shapes[kind]||gv_region_contains(shapes[kind],x,y));
}
static bool prepare_shape(struct local_window *window,void **result,size_t *bytes)
{
    bool shaped=has_shape(window);
    struct gv_region *regions[3]={NULL,NULL,NULL};unsigned counts[3]={0};void *payload=NULL;
    size_t size=0;bool success=true;
    if(shaped) {
        for(unsigned i=0;i<3;++i){regions[i]=effective_shape(window,i);if(!regions[i]){success=false;goto done;}gv_region_rectangles(regions[i],&counts[i]);}
        size=sizeof(struct gv_direct_shape)+(size_t)(counts[0]+counts[1]+counts[2])*sizeof(struct gv_box);
        payload=malloc(size);if(!payload){success=false;goto done;}
        *(struct gv_direct_shape *)payload=(struct gv_direct_shape){counts[0],counts[1],counts[2]};
        unsigned char *out=(unsigned char *)payload+sizeof(struct gv_direct_shape);
        for(unsigned i=0;i<3;++i){unsigned count;const struct gv_box *boxes=gv_region_rectangles(regions[i],&count);memcpy(out,boxes,count*sizeof(*boxes));out+=count*sizeof(*boxes);}
    }
 done:
    for(unsigned i=0;i<3;++i)gv_region_free(regions[i]);
    if(!success){free(payload);return false;}
    *result=payload;*bytes=size;return true;
}
static bool publish_shape(struct local_window *window)
{
    bool shaped=has_shape(window);
    if(!shaped&&!window->shape_native)return true;
    struct gv_direct_request request={.operation=GV_DIRECT_SHAPE};drawable_geometry(window,&request);
    void *payload=NULL;size_t size=0;
    if(!prepare_shape(window,&payload,&size))return false;
    if(window->shape_native==shaped&&size==window->shape_published_size&&(!size||!memcmp(payload,window->shape_published,size))) {
        free(payload);return true;
    }
    request.data_bytes=size;struct gv_direct_reply reply;
    bool success=gv_direct_exchange_shape(request,payload,&reply);
    if(success){free(window->shape_published);window->shape_published=payload;payload=NULL;window->shape_published_size=size;window->shape_native=shaped;}
    free(payload);return success;
}
static int shape_target(Display *display,Window id,int kind,struct local_window **window,struct gv_region ***shapes)
{
    *window=find_window(id);
    if(!*window&&id!=DefaultRootWindow(display))return BadWindow;
    if(kind<ShapeBounding||kind>ShapeInput)return BadValue;
    if(*window&&kind==ShapeClip&&(*window)->attributes.class==InputOnly)return BadMatch;
    *shapes=*window ? (*window)->shapes:root_shapes;return Success;
}
static void shape_notify(Display *display,Window id,struct local_window *window,int kind,struct gv_region *shape)
{
    bool selected=false;
    for(struct window_events *e=*event_selections(window);e;e=e->next)if(e->shape){selected=true;break;}
    if(!selected)return;
    struct gv_box b;
    if(shape)b=gv_region_extents(shape);
    else {
        XWindowAttributes a;if(window)a=window->attributes;else gv_get_root_attributes(display,&a);
        int border=kind==ShapeClip ? 0:a.border_width;
        b=(struct gv_box){-border,-border,a.width+border,a.height+border};
    }
    XEvent event={0};*(XShapeEvent *)&event=(XShapeEvent){.type=GV_SHAPE_EVENT+ShapeNotify,.display=display,.window=id,
        .kind=kind,.x=(int16_t)b.x1,.y=(int16_t)b.y1,.width=(uint16_t)(b.x2-b.x1),.height=(uint16_t)(b.y2-b.y1),.time=server_time(),.shaped=shape!=NULL};
    for(struct window_events *e=*event_selections(window);e;e=e->next)
        if(e->shape)gv_direct_post_event(e->client,&event);
}
static int unchanged_shape_notify(Display *display,Window id,struct local_window *window,int kind)
{
    struct gv_event_batch events={0};
    if(!gv_direct_event_batch_begin(&events))return BadAlloc;
    shape_notify(display,id,window,kind,NULL);
    if(!gv_direct_event_batch_seal(&events)){gv_direct_event_batch_discard(&events);return BadAlloc;}
    gv_direct_event_batch_commit(&events);return Success;
}
#include "window-exposure.h"
static int apply_shape_locked(Display *display,Window id,int kind,struct gv_region *source,int op,bool reset)
{
    struct local_window *window;struct gv_region **shapes;
    int error=shape_target(display,id,kind,&window,&shapes);if(error)return error;
    if(!reset&&(op<ShapeSet||op>ShapeInvert))return BadValue;
    if(!window&&kind==ShapeBounding)return Success; /* Root bounding changes may be ignored by SHAPE. */
    struct gv_region *next=NULL,*old=shapes[kind];
    if(reset&&!old)return Success;
    if(!reset) {
        /* An absent client region is not a snapshot of the current geometry.
         * Set/Intersect retain the whole source for later window resizes. */
        if(!old&&op==ShapeUnion)return unchanged_shape_notify(display,id,window,kind);
        if(op==ShapeSet||(!old&&op==ShapeIntersect))next=gv_region_clone(source);
        else if(!old&&op==ShapeInvert)next=gv_region_boxes(NULL,0);
        else {
            struct gv_region *fallback=old ? NULL:default_shape(display,window,kind);
            if(!old&&!fallback)return BadAlloc;
            next=gv_region_combine(old ? old:fallback,source,op);gv_region_free(fallback);
        }
        if(!next)return BadAlloc;
    }
    struct gv_event_batch events={0};struct window_exposures exposures={0};
    struct pointer_layout pointer_layout=begin_pointer_layout(display);
    struct grab_layout grabs=begin_grab_layout();
    if(!gv_direct_event_batch_begin(&events)){gv_region_free(next);return BadAlloc;}
    if(kind!=ShapeInput&&!begin_window_exposures(window,None,NULL,&exposures)) {
        free_window_exposures(&exposures);gv_direct_event_batch_discard(&events);gv_region_free(next);return BadAlloc;
    }
    shapes[kind]=next;
    if(!prepare_grab_layout(display,&grabs)) {
        free_window_exposures(&exposures);gv_direct_event_batch_discard(&events);rollback_grab_layout(&grabs);shapes[kind]=old;gv_region_free(next);return BadAlloc;
    }
    prepare_pointer_layout(display,&pointer_layout,input_focus);
    shape_notify(display,id,window,kind,next);
    bool exposed=prepare_window_exposures(display,&exposures);free_window_exposures(&exposures);
    if(!exposed||!gv_direct_event_batch_seal(&events)||!publish_appearance(window,kind!=ShapeInput)) {
        gv_direct_event_batch_discard(&events);rollback_grab_layout(&grabs);shapes[kind]=old;gv_region_free(next);return BadAlloc;
    }
    gv_region_free(old);commit_pointer_layout(&pointer_layout);commit_grab_layout(&grabs);
    gv_direct_event_batch_commit(&events);return Success;
}
static void apply_shape(Display *d,Window id,int kind,struct gv_region *r,int x,int y,int op,bool reset)
{
    int error=(!reset&&(!r||!gv_region_translate(r,(int16_t)x,(int16_t)y))) ? BadAlloc:Success;
    pthread_mutex_lock(&window_lock);if(!error)error=apply_shape_locked(d,id,kind,r,op,reset);pthread_mutex_unlock(&window_lock);
    gv_region_free(r);if(error)gv_direct_xerror(d,error,id);
}
Bool XShapeQueryExtension(Display *d,int *event,int *error)
{
    int opcode;return XQueryExtension(d,"SHAPE",&opcode,event,error);
}
Status XShapeQueryVersion(Display *d,int *major,int *minor)
{
    SHAPE_REQUEST(d,X_ShapeQueryVersion,true);if(!gv_region_available())return 0;*major=1;*minor=1;return 1;
}
void XShapeCombineRectangles(Display *d,Window id,int kind,int x,int y,XRectangle *rectangles,int count,int op,int order)
{
    SHAPE_REQUEST(d,X_ShapeRectangles,false);
    if(count<0||(count&&!rectangles)||order<Unsorted||order>YXBanded){gv_direct_xerror(d,BadValue,order);return;}
    if(count>GV_REGION_LIMIT){gv_direct_xerror(d,BadAlloc,id);return;}
    struct gv_box *boxes=count ? malloc((size_t)count*sizeof(*boxes)):NULL;
    if(count&&!boxes){gv_direct_xerror(d,BadAlloc,id);return;}
    for(int i=0;i<count;++i)boxes[i]=(struct gv_box){rectangles[i].x,rectangles[i].y,rectangles[i].x+rectangles[i].width,rectangles[i].y+rectangles[i].height};
    struct gv_region *r=gv_region_boxes(boxes,count);free(boxes);apply_shape(d,id,kind,r,x,y,op,false);
}
void XShapeCombineRegion(Display *d,Window id,int kind,int x,int y,Region input,int op)
{
    SHAPE_REQUEST(d,X_ShapeRectangles,false);
    if(!input||input->numRects<0||input->numRects>GV_REGION_LIMIT){gv_direct_xerror(d,BadValue,0);return;}
    unsigned count=input->numRects;struct gv_box *boxes=count ? malloc(count*sizeof(*boxes)):NULL;
    if(count&&!boxes){gv_direct_xerror(d,BadAlloc,id);return;}
    for(unsigned i=0;i<count;++i)boxes[i]=(struct gv_box){input->rects[i].x1,input->rects[i].y1,input->rects[i].x2,input->rects[i].y2};
    struct gv_region *r=gv_region_boxes(boxes,count);free(boxes);apply_shape(d,id,kind,r,x,y,op,false);
}
void XShapeCombineMask(Display *d,Window id,int kind,int x,int y,Pixmap bitmap,int op)
{
    SHAPE_REQUEST(d,X_ShapeMask,false);
    if(!bitmap){apply_shape(d,id,kind,NULL,x,y,op,true);return;}
    unsigned depth=0;int error=gv_direct_pixmap_depth(bitmap,&depth);
    if(!error&&depth!=1)error=BadMatch;
    if(error){gv_direct_xerror(d,error,bitmap);return;}
    unsigned w=0,h=0;unsigned char *pixels=gv_direct_copy_pixmap(bitmap,&w,&h);
    if(!pixels){gv_direct_xerror(d,BadAlloc,bitmap);return;}
    /* Bitmap runs are already sorted; coalesce adjacent rows through Pixman. */
    struct gv_box *boxes=NULL;unsigned count=0,capacity=0;
    for(unsigned row=0;row<h&&!error;++row)for(unsigned col=0;col<w;) {
        if(!(pixels[((size_t)row*w+col)*4+2]&1)){++col;continue;}
        unsigned start=col;while(col<w&&(pixels[((size_t)row*w+col)*4+2]&1))++col;
        if(count==capacity){unsigned next=capacity ? capacity*2:64;if(next>GV_REGION_LIMIT){error=BadAlloc;break;}struct gv_box *b=realloc(boxes,next*sizeof(*b));if(!b){error=BadAlloc;break;}boxes=b;capacity=next;}
        boxes[count++]=(struct gv_box){start,row,col,row+1};
    }
    free(pixels);struct gv_region *r=error ? NULL:gv_region_boxes(boxes,count);free(boxes);
    apply_shape(d,id,kind,r,x,y,op,false);
}
void XShapeCombineShape(Display *d,Window id,int kind,int x,int y,Window source,int source_kind,int op)
{
    SHAPE_REQUEST(d,X_ShapeCombine,false);
    pthread_mutex_lock(&window_lock);struct local_window *window;struct gv_region **shapes;
    int error=shape_target(d,source,source_kind,&window,&shapes);
    struct gv_region *r=error ? NULL:shapes[source_kind] ? gv_region_clone(shapes[source_kind]):default_shape(d,window,source_kind);
    pthread_mutex_unlock(&window_lock);
    if(error){gv_direct_xerror(d,error,source);return;}apply_shape(d,id,kind,r,x,y,op,false);
}
void XShapeOffsetShape(Display *d,Window id,int kind,int x,int y)
{
    SHAPE_REQUEST(d,X_ShapeOffset,false);
    pthread_mutex_lock(&window_lock);struct local_window *window;struct gv_region **shapes;
    int error=shape_target(d,id,kind,&window,&shapes);
    if(!error&&shapes[kind]) {
        struct gv_region *r=gv_region_clone(shapes[kind]);
        if(!r||!gv_region_translate(r,(int16_t)x,(int16_t)y))error=BadAlloc;
        else error=apply_shape_locked(d,id,kind,r,ShapeSet,false);
        gv_region_free(r);
    } else if(!error)error=unchanged_shape_notify(d,id,window,kind);
    pthread_mutex_unlock(&window_lock);if(error)gv_direct_xerror(d,error,id);
}
XRectangle *XShapeGetRectangles(Display *d,Window id,int kind,int *count,int *order)
{
    SHAPE_REQUEST(d,X_ShapeGetRectangles,true);*count=0;*order=YXBanded;
    pthread_mutex_lock(&window_lock);struct local_window *window;struct gv_region **shapes;
    int error=shape_target(d,id,kind,&window,&shapes);struct gv_region *fallback=NULL;
    XRectangle *result=NULL;
    if(!error) {
        fallback=shapes[kind] ? NULL:default_shape(d,window,kind);
        if(!shapes[kind]&&!fallback)error=BadAlloc;
        unsigned n;const struct gv_box *boxes=gv_region_rectangles(shapes[kind] ? shapes[kind]:fallback,&n);
        result=error ? NULL:calloc(n ? n:1,sizeof(*result));if(!result)error=BadAlloc;
        else {for(unsigned i=0;i<n;++i)result[i]=(XRectangle){boxes[i].x1,boxes[i].y1,boxes[i].x2-boxes[i].x1,boxes[i].y2-boxes[i].y1};*count=n;}
    }
    gv_region_free(fallback);pthread_mutex_unlock(&window_lock);if(error)gv_direct_xerror(d,error,id);return result;
}
Status XShapeQueryExtents(Display *d,Window id,Bool *bs,int *bx,int *by,unsigned *bw,unsigned *bh,
                           Bool *cs,int *cx,int *cy,unsigned *cw,unsigned *ch)
{
    SHAPE_REQUEST(d,X_ShapeQueryExtents,true);
    pthread_mutex_lock(&window_lock);struct local_window *w=find_window(id);int error=!w&&id!=DefaultRootWindow(d) ? BadWindow:Success;
    if(!error) {
        struct gv_region **shapes=w ? w->shapes:root_shapes;
        struct gv_region *a=shapes[0] ? NULL:default_shape(d,w,0),*b=shapes[1] ? NULL:default_shape(d,w,1);
        if((!shapes[0]&&!a)||(!shapes[1]&&!b))error=BadAlloc;
        else {struct gv_box ra=gv_region_extents(shapes[0] ? shapes[0]:a),rb=gv_region_extents(shapes[1] ? shapes[1]:b);
            *bs=shapes[0]!=NULL;*cs=shapes[1]!=NULL;*bx=(int16_t)ra.x1;*by=(int16_t)ra.y1;*bw=(uint16_t)(ra.x2-ra.x1);*bh=(uint16_t)(ra.y2-ra.y1);
            *cx=(int16_t)rb.x1;*cy=(int16_t)rb.y1;*cw=(uint16_t)(rb.x2-rb.x1);*ch=(uint16_t)(rb.y2-rb.y1);}
        gv_region_free(a);gv_region_free(b);
    }
    pthread_mutex_unlock(&window_lock);if(error)gv_direct_xerror(d,error,id);return !error;
}
void XShapeSelectInput(Display *d,Window id,unsigned long mask)
{
    SHAPE_REQUEST(d,X_ShapeSelectInput,false);
    if(mask & ~ShapeNotifyMask){gv_direct_xerror(d,BadValue,mask);return;}
    pthread_mutex_lock(&window_lock);struct local_window *w=find_window(id);
    int error=!w&&id!=DefaultRootWindow(d) ? BadWindow:Success;
    if(!error)error=select_events(w,d,0,mask!=0);
    pthread_mutex_unlock(&window_lock);if(error)gv_direct_xerror(d,error,id);
}
unsigned long XShapeInputSelected(Display *d,Window id)
{
    SHAPE_REQUEST(d,X_ShapeInputSelected,true);
    pthread_mutex_lock(&window_lock);struct local_window *w=find_window(id);
    int error=!w&&id!=DefaultRootWindow(d) ? BadWindow:Success;
    struct window_events *e=error ? NULL:client_events(w,d);
    bool selected=e&&e->shape;
    pthread_mutex_unlock(&window_lock);if(error)gv_direct_xerror(d,error,id);return selected ? ShapeNotifyMask:0;
}
#undef SHAPE_REQUEST
