/* Included after the shape helpers. All regions use window-local coordinates;
 * the affected rectangle bounds work and remains in root coordinates. */
struct window_exposure {
    struct local_window *window;
    struct gv_region *before;
    long mask;
    int visibility;
};
struct window_exposures {
    struct window_exposure *items;
    size_t count;
    struct gv_box affected;
};
static void free_window_exposures(struct window_exposures *saved)
{
    for(size_t i=0;i<saved->count;++i)gv_region_free(saved->items[i].before);
    free(saved->items);*saved=(struct window_exposures){0};
}
static struct gv_box exposure_screen_box(void)
{
    struct local_window *root=root_window_locked();
    return (struct gv_box){0,0,root->attributes.width,root->attributes.height};
}
static struct gv_region *visible_window_region(struct local_window *window,struct gv_box affected,int kind,bool ignore_children)
{
    int x,y;window_origin(window,&x,&y);
    struct gv_region *visible=effective_shape(window,kind);
    struct gv_region *scope=gv_region_rect(affected.x1-x,affected.y1-y,
        affected.x2-affected.x1,affected.y2-affected.y1);
    if(!visible||!scope||!intersect_region(&visible,scope))goto failed;
    gv_region_free(scope);scope=NULL;
    /* Global ranks are a bottom-to-top depth-first ordering. Higher windows
     * include this window's children and occluding sibling/ancestor branches. */
    for(struct local_window *other=windows;other;other=other->next) {
        if(other->stack_rank<=window->stack_rank||other->attributes.class!=InputOutput||!viewable(other))continue;
        if(ignore_children&&other->stack_rank<=window->stack_end)continue;
        struct gv_box extent=gv_region_extents(visible);
        if(extent.x1==extent.x2||extent.y1==extent.y2)break;
        int ox,oy;window_origin(other,&ox,&oy);int border=other->attributes.border_width;
        int dx=ox-x,dy=oy-y;
        if(dx-border>=extent.x2||dy-border>=extent.y2||
           dx+other->attributes.width+border<=extent.x1||dy+other->attributes.height+border<=extent.y1)continue;
        scope=effective_shape(other,ShapeBounding);
        if(!scope||!gv_region_translate(scope,dx,dy))goto failed;
        struct gv_region *next=gv_region_combine(visible,scope,ShapeSubtract);
        if(!next)goto failed;
        gv_region_free(visible);visible=next;gv_region_free(scope);scope=NULL;
    }
    return visible;
failed:
    gv_region_free(scope);gv_region_free(visible);return NULL;
}
static bool window_visibility(struct local_window *window,int *state)
{
    *state=-1;if(!viewable(window))return true;
    struct gv_region *visible=visible_window_region(window,exposure_screen_box(),ShapeBounding,true);
    if(!visible)return false;
    unsigned count;gv_region_rectangles(visible,&count);
    if(!count){gv_region_free(visible);*state=VisibilityFullyObscured;return true;}
    struct gv_region *whole=own_shape(window->attributes.screen->display,window,ShapeBounding);
    struct gv_region *hidden=whole ? gv_region_combine(whole,visible,ShapeSubtract):NULL;
    gv_region_free(whole);gv_region_free(visible);if(!hidden)return false;
    gv_region_rectangles(hidden,&count);*state=count ? VisibilityPartiallyObscured:VisibilityUnobscured;
    gv_region_free(hidden);return true;
}
static struct gv_box exposure_window_box(Window parent,const XWindowAttributes *attributes)
{
    int px,py;window_origin(find_window(parent),&px,&py);struct gv_box screen=exposure_screen_box();
    int64_t edges[]={px+(int64_t)attributes->x,py+(int64_t)attributes->y,
        px+(int64_t)attributes->x+attributes->width+2*attributes->border_width,
        py+(int64_t)attributes->y+attributes->height+2*attributes->border_width};
    for(unsigned i=0;i<4;++i){int limit=(i&1) ? screen.y2:screen.x2;if(edges[i]<0)edges[i]=0;if(edges[i]>limit)edges[i]=limit;}
    return (struct gv_box){edges[0],edges[1],edges[2],edges[3]};
}
static bool window_exposure_candidate(struct local_window *window,struct local_window *changed,struct gv_box affected)
{
    long mask=combined_mask(window==&root_window ? NULL:window);
    if(window->attributes.class!=InputOutput||!(mask&(ExposureMask|VisibilityChangeMask)))return false;
    /* Mapping an off-screen window still changes its visibility from not
     * viewable to fully obscured. Keep its selected descendant records too. */
    if((mask&VisibilityChangeMask)&&(!changed||
        (window->stack_rank>=changed->stack_rank&&window->stack_rank<=changed->stack_end)))return true;
    struct gv_box box=window==&root_window ? exposure_screen_box():exposure_window_box(window->parent,&window->attributes);
    return box.x1<affected.x2&&box.y1<affected.y2&&box.x2>affected.x1&&box.y2>affected.y1;
}
static bool begin_window_exposures(struct local_window *changed,Window next_parent,
                                   const XWindowAttributes *next,struct window_exposures *saved)
{
    if(changed&&changed->attributes.class==InputOnly)return true;
    struct local_window *root=root_window_locked();saved->affected=exposure_screen_box();
    if(changed) {
        saved->affected=exposure_window_box(changed->parent,&changed->attributes);
        if(next) {
            struct gv_box box=exposure_window_box(next_parent,next);
            if(saved->affected.x1==saved->affected.x2||saved->affected.y1==saved->affected.y2)saved->affected=box;
            else if(box.x1<box.x2&&box.y1<box.y2) {
                if(box.x1<saved->affected.x1)saved->affected.x1=box.x1;if(box.y1<saved->affected.y1)saved->affected.y1=box.y1;
                if(box.x2>saved->affected.x2)saved->affected.x2=box.x2;if(box.y2>saved->affected.y2)saved->affected.y2=box.y2;
            }
        }
    }
    size_t capacity=0;
    for(struct local_window *w=root;w;w=w==root ? windows:w->next)
        if(window_exposure_candidate(w,changed,saved->affected))++capacity;
    if(capacity>GV_DIRECT_SCENE_LIMIT)return false;
    saved->items=capacity ? calloc(capacity,sizeof(*saved->items)):NULL;
    if(capacity&&!saved->items)return false;
    size_t bytes=capacity*sizeof(*saved->items);
    for(struct local_window *w=root;w;w=w==root ? windows:w->next) {
        if(!window_exposure_candidate(w,changed,saved->affected))continue;
        struct window_exposure *item=&saved->items[saved->count++];item->window=w;
        item->mask=combined_mask(w==root ? NULL:w);item->visibility=-1;
        if((item->mask&VisibilityChangeMask)&&!window_visibility(w,&item->visibility))return false;
        if(!(item->mask&ExposureMask)||!viewable(w))continue;
        item->before=visible_window_region(w,saved->affected,ShapeClip,false);if(!item->before)return false;
        unsigned count;gv_region_rectangles(item->before,&count);bytes+=(size_t)count*sizeof(struct gv_box);
        if(bytes>GV_DIRECT_TRANSFER_LIMIT-4*GV_REGION_LIMIT*sizeof(struct gv_box))return false;
    }
    return true;
}
static bool gravity_window_exposures(struct window_exposures *saved,struct local_window *window,
                                     const XWindowAttributes *previous,const XWindowAttributes *next)
{
    for(size_t i=0;i<saved->count;++i)if(saved->items[i].window==window&&saved->items[i].before) {
        struct gv_region **region=&saved->items[i].before;
        if(next->bit_gravity==ForgetGravity){gv_region_free(*region);*region=NULL;}
        else {
            int dx,dy;gravity_shift(next->bit_gravity,next->width-previous->width,next->height-previous->height,
                next->x+next->border_width-previous->x-previous->border_width,
                next->y+next->border_width-previous->y-previous->border_width,&dx,&dy);
            if(!gv_region_translate(*region,dx,dy))return false;
        }
    }
    return true;
}
static void unview_window_exposures(struct window_exposures *saved,const struct local_window *window)
{
    for(size_t i=0;i<saved->count;++i) {
        struct local_window *w=saved->items[i].window;
        if(w->stack_rank>=window->stack_rank&&w->stack_rank<=window->stack_end)saved->items[i].visibility=-1;
    }
}
static bool prepare_window_exposures(Display *display,const struct window_exposures *saved)
{
    for(size_t i=0;i<saved->count;++i) {
        const struct window_exposure *item=&saved->items[i];struct local_window *w=item->window;
        if(!viewable(w))continue;
        if(item->mask&VisibilityChangeMask) {
            int state;if(!window_visibility(w,&state))return false;
            if(state!=item->visibility) {
                XEvent event={.xvisibility={.type=VisibilityNotify,.display=display,.window=w->id,.state=state}};
                post_selected(w==&root_window ? NULL:w,VisibilityChangeMask,&event);
            }
        }
        if(!(item->mask&ExposureMask))continue;
        struct gv_region *after=visible_window_region(w,saved->affected,ShapeClip,false);
        struct gv_region *exposed=item->before&&after ? gv_region_combine(after,item->before,ShapeSubtract):after;
        if(item->before)gv_region_free(after);if(!exposed)return false;
        unsigned count;const struct gv_box *boxes=gv_region_rectangles(exposed,&count);
        for(unsigned j=0;j<count;++j) {
            struct gv_box b=boxes[j];
            XEvent event={.xexpose={.type=Expose,.display=display,.window=w->id,.x=b.x1,.y=b.y1,
                .width=b.x2-b.x1,.height=b.y2-b.y1,.count=count-j-1}};
            post_selected(w==&root_window ? NULL:w,ExposureMask,&event);
        }
        gv_region_free(exposed);
    }
    return true;
}
