/* Core event routing; all helpers run with window_lock held. */
enum { GV_POINTER_MASK=ButtonPressMask|ButtonReleaseMask|EnterWindowMask|LeaveWindowMask|
    PointerMotionMask|PointerMotionHintMask|Button1MotionMask|Button2MotionMask|Button3MotionMask|
    Button4MotionMask|Button5MotionMask|ButtonMotionMask|KeymapStateMask,
    GV_BUTTON_STATE=Button1Mask|Button2Mask|Button3Mask|Button4Mask|Button5Mask };
static Display *input_display;
static Window pointer_hit;
static uint32_t focus_time,keyboard_grab_time;
static bool has_focus_time,has_keyboard_grab_time;
static Bool keyboard_owner_events;
static unsigned keyboard_trigger;
static unsigned char logical_buttons[32];
static unsigned logical_buttons_down;
static unsigned char logical_keys[32];
static bool trace_pointer_input(void)
{
    /* All callers hold window_lock; cache the opt-in check off the hot path. */
    static int enabled=-1;if(enabled<0)enabled=getenv("GVN_DIRECT_TRACE_INPUT")!=NULL;
    return enabled!=0;
}

static void keymap_event(Display *display,Window window)
{
    XEvent event={.xkeymap={.type=KeymapNotify,.display=display,.window=window}};
    memcpy(event.xkeymap.key_vector,logical_keys,sizeof(logical_keys));
    if(display)gv_direct_post_event(display,&event);
    else post_selected(find_window(window),KeymapStateMask,&event);
}

static bool time_valid(uint32_t stamp,uint32_t now,uint32_t previous,bool has_previous)
{ return (int32_t)(stamp-now)<=0&&(!has_previous||(int32_t)(stamp-previous)>=0); }
static bool input_attributes(Display *display,Window id,XWindowAttributes *attributes)
{
    struct local_window *window=find_window(id);
    if(window){*attributes=window->attributes;return true;}
    return id==DefaultRootWindow(display)&&gv_get_root_attributes(display,attributes);
}
static bool input_viewable(Display *display,Window id)
{ return id==DefaultRootWindow(display)||viewable(find_window(id)); }
static Window input_parent(Display *display,Window id)
{
    struct local_window *window=find_window(id);
    (void)display;return window ? window->parent:None;
}
static bool input_descendant(Display *display,Window child,Window ancestor)
{
    for(unsigned depth=0;child&&depth<=256;++depth,child=input_parent(display,child))if(child==ancestor)return true;
    return false;
}
static Window input_child(Display *display,Window ancestor,Window hit)
{
    Window previous=None;
    for(unsigned depth=0;hit&&depth<=256;++depth,hit=input_parent(display,hit)) {
        if(hit==ancestor)return previous;previous=hit;
    }
    return None;
}
static Window hit_pointer_at(Display *display,struct local_window *top,int root_x,int root_y)
{
    Window root=DefaultRootWindow(display);
    if(!viewable(top))return root;
    int x,y;window_origin(top,&x,&y);x=root_x-x;y=root_y-y;
    int border=top->attributes.border_width;
    if(x < -border||y < -border||x>=top->attributes.width+border||y>=top->attributes.height+border||
       !shape_contains(top,ShapeInput,x,y))return root;
    struct local_window *hit=top,*child;
    while((child=child_at(hit->id,x,y))) {
        x-=child->attributes.x+child->attributes.border_width;
        y-=child->attributes.y+child->attributes.border_width;hit=child;
    }
    return hit->id;
}
static long pointer_event_mask(int type,unsigned state)
{
    if(type!=MotionNotify)return type==ButtonPress ? ButtonPressMask:ButtonReleaseMask;
    long mask=PointerMotionMask;
    if(logical_buttons_down||(state&GV_BUTTON_STATE))mask|=ButtonMotionMask|(state&GV_BUTTON_STATE);
    return mask;
}
static Window input_recipient(Display *display,Window target,long mask,Window stop)
{
    for(unsigned depth=0;target&&depth<=256;++depth,target=input_parent(display,target)) {
        XWindowAttributes a;if(!input_attributes(display,target,&a))return None;
        if(a.all_event_masks&mask)return target;
        if(target==stop||(a.do_not_propagate_mask&mask))return None;
    }
    return None;
}
static Window active_pointer_grab(void)
{ return pointer.explicit_grab ? pointer.explicit_grab:pointer.grab; }
static void crossing_event(Display *display,Window id,Window child,int type,int detail,int mode,uint32_t time)
{
    long mask=type==EnterNotify ? EnterWindowMask:LeaveWindowMask;
    Window grab=active_pointer_grab();XWindowAttributes a;
    if(!input_attributes(display,id,&a))return;
    struct local_window *window=find_window(id);
    long selected_mask_value=grab ? selected_mask(window,pointer.client):a.all_event_masks;
    bool selected=(selected_mask_value&mask)!=0;
    if(grab)selected=(pointer.owner_events&&selected)||(id==grab&&(pointer.grab_mask&mask));
    bool keymap=type==EnterNotify&&(selected_mask_value&KeymapStateMask);
    if(grab)keymap=type==EnterNotify&&((pointer.owner_events&&keymap)||(id==grab&&(pointer.grab_mask&KeymapStateMask)));
    if(!selected){if(keymap)keymap_event(grab ? pointer.client:NULL,id);return;}
    int x,y;window_origin(find_window(id),&x,&y);
    bool focus=input_focus==PointerRoot||input_descendant(display,id,input_focus);
    XEvent event={.xcrossing={.type=type,.display=display,.window=id,.root=DefaultRootWindow(display),
        .subwindow=child,.time=time,.x=pointer.x_root-x,.y=pointer.y_root-y,.x_root=pointer.x_root,
        .y_root=pointer.y_root,.mode=mode,.detail=detail,.same_screen=True,.focus=focus,.state=pointer.state}};
    if(grab)gv_direct_post_event(pointer.client,&event);else post_selected(window,mask,&event);
    if(keymap)keymap_event(grab ? pointer.client:NULL,id);
}
static void pointer_crossing_events(Display *display,Window from,Window to,int mode,uint32_t time)
{
    if(from==to)return;
    Window a[258],b[258];unsigned na=0,nb=0;
    for(Window id=from;id&&na<258;id=input_parent(display,id))a[na++]=id;
    for(Window id=to;id&&nb<258;id=input_parent(display,id))b[nb++]=id;
    unsigned common=0;
    while(common<na&&common<nb&&a[na-common-1]==b[nb-common-1])++common;
    unsigned left=na-common,right=nb-common;
    if(!left) {
        crossing_event(display,from,None,LeaveNotify,NotifyInferior,mode,time);
        for(unsigned i=right;i>0;--i)crossing_event(display,b[i-1],i>1 ? b[i-2]:None,
            EnterNotify,i==1 ? NotifyAncestor:NotifyVirtual,mode,time);
    } else if(!right) {
        for(unsigned i=0;i<left;++i)crossing_event(display,a[i],i ? a[i-1]:None,
            LeaveNotify,i ? NotifyVirtual:NotifyAncestor,mode,time);
        crossing_event(display,to,None,EnterNotify,NotifyInferior,mode,time);
    } else {
        for(unsigned i=0;i<left;++i)crossing_event(display,a[i],i ? a[i-1]:None,
            LeaveNotify,i ? NotifyNonlinearVirtual:NotifyNonlinear,mode,time);
        for(unsigned i=right;i>0;--i)crossing_event(display,b[i-1],i>1 ? b[i-2]:None,
            EnterNotify,i==1 ? NotifyNonlinear:NotifyNonlinearVirtual,mode,time);
    }
}
static void pointer_crossing(Display *display,Window from,Window to,int mode,uint32_t time)
{
    pointer_crossing_events(display,from,to,mode,time);
    if(from!=to)gv_direct_reset_motion_hints();
}
/* A layout can move the hit window while the physical pointer is stationary,
 * including during a device freeze. Capture crossings in the layout's event
 * batch; neither logical hit state nor per-client motion hints change early. */
struct pointer_layout { Window hit,top;bool changed; };
static struct pointer_layout begin_pointer_layout(Display *display)
{
    return (struct pointer_layout){.hit=pointer_hit ? pointer_hit:DefaultRootWindow(display),.top=pointer.top};
}
static void prepare_pointer_layout(Display *display,struct pointer_layout *layout,Window focus)
{
    struct local_window *top=child_at(DefaultRootWindow(display),pointer.x_root,pointer.y_root);
    Window hit=hit_pointer_at(display,top,pointer.x_root,pointer.y_root);
    if(hit!=layout->hit) {
        Window saved_focus=input_focus;input_focus=focus;
        pointer_crossing_events(display,layout->hit,hit,NotifyNormal,server_time());input_focus=saved_focus;
        layout->hit=hit;layout->changed=true;
    }
    layout->top=top ? top->id:DefaultRootWindow(display);
}
static void commit_pointer_layout(const struct pointer_layout *layout)
{
    pointer_hit=layout->hit;pointer.top=layout->top;
    if(layout->changed)gv_direct_reset_motion_hints();
}
static void update_pointer_hit(Display *display,Window hit,uint32_t time)
{
    Window previous=pointer_hit ? pointer_hit:DefaultRootWindow(display);
    pointer_hit=hit;
    pointer_crossing(display,previous,hit,NotifyNormal,time);
}
static bool native_pointer_snapshot(int *x,int *y,unsigned *state,Window *top)
{
    struct gv_direct_reply reply;
    if(!gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_POINTER_QUERY},&reply))return false;
    *x=(int)reply.numbers[0];*y=(int)reply.numbers[1];*state=reply.value;*top=(Window)reply.numbers[2];
    /* The snapshot does not consume or reorder the native event stream. */
    return true;
}

static void focus_event(Display *display,Window id,int type,int detail,int mode)
{
    XWindowAttributes a;
    if(!input_attributes(display,id,&a))return;
    XEvent event={.xfocus={.type=type,.display=display,.window=id,.mode=mode,.detail=detail}};
    post_selected(find_window(id),FocusChangeMask,&event);
    if(type==FocusIn&&(a.all_event_masks&KeymapStateMask))keymap_event(NULL,id);
}
static void focus_pointer_path(Display *display,Window boundary,bool include_boundary,int type,int mode)
{
    Window hit=pointer_hit ? pointer_hit:DefaultRootWindow(display);
    if(!input_descendant(display,hit,boundary))return;
    Window path[258];unsigned count=0;
    for(Window id=hit;id&&count<258;id=input_parent(display,id)) {
        if(id==boundary){if(include_boundary)path[count++]=id;break;}path[count++]=id;
    }
    for(unsigned i=0;i<count;++i)focus_event(display,path[type==FocusOut ? i:count-i-1],type,NotifyPointer,mode);
}
static void focus_transition(Display *display,Window from,Window to,int mode)
{
    if(from==to)return;
    Window root=DefaultRootWindow(display),hit=pointer_hit ? pointer_hit:root;
    if(from<=PointerRoot||to<=PointerRoot) {
        if(from==PointerRoot)focus_pointer_path(display,root,true,FocusOut,mode);
        else if(from>PointerRoot)focus_pointer_path(display,from,false,FocusOut,mode);
        if(from<=PointerRoot)focus_event(display,root,FocusOut,from==None ? NotifyDetailNone:NotifyPointerRoot,mode);
        else for(Window id=from;id;id=input_parent(display,id))
            focus_event(display,id,FocusOut,id==from ? NotifyNonlinear:NotifyNonlinearVirtual,mode);
        if(to<=PointerRoot)focus_event(display,root,FocusIn,to==None ? NotifyDetailNone:NotifyPointerRoot,mode);
        else {
            Window path[258];unsigned count=0;
            for(Window id=to;id&&count<258;id=input_parent(display,id))path[count++]=id;
            while(count){--count;focus_event(display,path[count],FocusIn,count ? NotifyNonlinearVirtual:NotifyNonlinear,mode);}
        }
        if(to==PointerRoot)focus_pointer_path(display,root,true,FocusIn,mode);
        else if(to>PointerRoot)focus_pointer_path(display,to,false,FocusIn,mode);
        return;
    }
    Window a[258],b[258];unsigned na=0,nb=0;
    for(Window id=from;id&&na<258;id=input_parent(display,id))a[na++]=id;
    for(Window id=to;id&&nb<258;id=input_parent(display,id))b[nb++]=id;
    unsigned common=0;while(common<na&&common<nb&&a[na-common-1]==b[nb-common-1])++common;
    unsigned left=na-common,right=nb-common;
    if(!left) {
        if(!input_descendant(display,hit,to)&&!input_descendant(display,to,hit))
            focus_pointer_path(display,from,false,FocusOut,mode);
        focus_event(display,from,FocusOut,NotifyInferior,mode);
        for(unsigned i=right;i>0;--i)focus_event(display,b[i-1],FocusIn,i==1 ? NotifyAncestor:NotifyVirtual,mode);
    } else if(!right) {
        for(unsigned i=0;i<left;++i)focus_event(display,a[i],FocusOut,i ? NotifyVirtual:NotifyAncestor,mode);
        focus_event(display,to,FocusIn,NotifyInferior,mode);
        if(!input_descendant(display,hit,from)&&!input_descendant(display,from,hit))
            focus_pointer_path(display,to,false,FocusIn,mode);
    } else {
        focus_pointer_path(display,from,false,FocusOut,mode);
        for(unsigned i=0;i<left;++i)focus_event(display,a[i],FocusOut,i ? NotifyNonlinearVirtual:NotifyNonlinear,mode);
        for(unsigned i=right;i>0;--i)focus_event(display,b[i-1],FocusIn,i==1 ? NotifyNonlinear:NotifyNonlinearVirtual,mode);
        focus_pointer_path(display,to,false,FocusIn,mode);
    }
}
/* Stage automatic reversion while the old ancestry still exists. Reparenting
 * must visit its implicit unmap even if the final window is viewable again. */
struct focus_layout { Window focus;int revert; };
static struct focus_layout begin_focus_layout(void)
{ return (struct focus_layout){input_focus,focus_revert}; }
static void prepare_focus_layout(Display *display,struct focus_layout *layout)
{
    if(layout->focus<=PointerRoot||input_viewable(display,layout->focus))return;
    Window next=None;
    if(layout->revert==RevertToPointerRoot)next=PointerRoot;
    else if(layout->revert==RevertToParent) {
        next=input_parent(display,layout->focus);
        while(next&&!input_viewable(display,next))next=input_parent(display,next);
        layout->revert=RevertToNone;
    }
    focus_transition(display,layout->focus,next,keyboard_grab ? NotifyWhileGrabbed:NotifyNormal);
    layout->focus=next;
}
static void commit_focus_layout(const struct focus_layout *layout)
{ input_focus=layout->focus;focus_revert=layout->revert; }
