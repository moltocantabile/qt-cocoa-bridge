/* Called under the display gate and window lock. Topology, backing storage,
 * cursor and Cocoa lifetime become observable only after one native ack. */
static bool prepare_lifecycle_property(struct local_window *window,Atom name,Atom type,
                                       const uint32_t *words,size_t count,struct window_property **result)
{
    struct window_property *old=*property_link(window->attributes.screen->display,window->id,name);
    if(old&&old->type==type&&old->format==32&&old->size==count*4&&
       (!count||!memcmp(old->data,words,count*4)))return true;
    struct window_property *next=calloc(1,sizeof(*next));if(!next)return false;
    next->data=malloc(count ? count*4:1);if(!next->data){free(next);return false;}
    if(count)memcpy(next->data,words,count*4);
    next->name=name;next->type=type;next->format=32;next->size=count*4;*result=next;return true;
}

static bool prepare_lifecycle_wm(struct local_window *window,int wm_state,uint32_t flags,
                                 struct window_property **net,struct window_property **state)
{
    Display *display=window->attributes.screen->display;
    Atom name=XInternAtom(display,"_NET_WM_STATE",False);
    struct window_property *old=*property_link(display,window->id,name);
    size_t count=old&&old->type==XA_ATOM&&old->format==32 ? old->size/4:0,used=0;
    uint32_t known[sizeof(wm_state_atoms)/sizeof(*wm_state_atoms)];
    if(count>GV_DIRECT_TRANSFER_LIMIT/4-sizeof(known)/sizeof(*known))return false;
    uint32_t *words=malloc(count*4+sizeof(known));if(!words)return false;
    for(size_t i=0;i<sizeof(known)/sizeof(*known);++i)known[i]=XInternAtom(display,wm_state_atoms[i].name,False);
    for(size_t i=0;i<count;++i) {
        uint32_t word=((uint32_t *)old->data)[i];bool recognized=false;
        for(size_t j=0;j<sizeof(known)/sizeof(*known);++j)if(word==known[j])recognized=true;
        if(!recognized)words[used++]=word;
    }
    for(size_t i=0;i<sizeof(known)/sizeof(*known);++i)if(flags&wm_state_atoms[i].flag)words[used++]=known[i];
    bool success=prepare_lifecycle_property(window,name,XA_ATOM,words,used,net);free(words);
    name=XInternAtom(display,"WM_STATE",False);uint32_t values[]={wm_state,None};
    return success&&prepare_lifecycle_property(window,name,name,values,2,state);
}

static void commit_lifecycle_property(struct local_window *window,struct window_property **prepared)
{
    struct window_property *next=*prepared;if(!next)return;
    Display *display=window->attributes.screen->display;
    struct window_property **link=property_link(display,window->id,next->name),*old=*link;
    next->next=old ? old->next:NULL;*link=next;*prepared=NULL;
    if(old){free(old->data);free(old);}
}

static bool lifecycle_layout(Display *display,struct local_window *window,bool mapped,
                             Window parent,int x,int y,bool reparent)
{
    size_t count=0;for(struct local_window *w=windows;w;w=w->next)++count;
    if(count>GV_DIRECT_SCENE_LIMIT)return false;
    struct layout_window *saved=calloc(count,sizeof(*saved));
    struct local_window **ordered=reparent ? malloc(count*sizeof(*ordered)):NULL;
    if(!saved||(reparent&&!ordered)){free(saved);free(ordered);return false;}
    size_t i=0;struct local_window *head=windows;
    for(struct local_window *w=windows;w;w=w->next)
        saved[i++]=(struct layout_window){.window=w,.parent=w->parent,.next=w->next,.previous=w->attributes,
            .rank=w->stack_rank,.end=w->stack_end,.client_mapped=w->client_mapped,.native_drawable=w->native_drawable};
    Window old_parent=window->parent;XWindowAttributes previous=window->attributes;
    struct window_property *net=NULL,*state=NULL;
    struct gv_direct_layout header={0};unsigned char *pixels=NULL,*source=NULL;size_t image_bytes=0;
    bool success=false,stale=false;
    struct gv_event_batch events={0};XEvent properties[2]={0};struct window_exposures exposures={0};
    struct pointer_layout pointer_layout=begin_pointer_layout(display);
    struct focus_layout focus_layout=begin_focus_layout();
    struct grab_layout grabs=begin_grab_layout();
    XWindowAttributes proposed=previous;proposed.x=x;proposed.y=y;proposed.map_state=mapped ? IsViewable:IsUnmapped;
    if(parent==previous.root) {
        header.wm=window_wm_state(window);header.wm.state&=~GV_DIRECT_WM_HIDDEN;
        if(mapped&&!previous.override_redirect&&previous.class==InputOutput)
            gv_constrain_size(&header.wm,&proposed.width,&proposed.height);
    }
    if(!begin_window_exposures(window,parent,&proposed,&exposures))goto done;
    if(reparent&&previous.map_state!=IsUnmapped)unview_window_exposures(&exposures,window);
    if((proposed.width!=previous.width||proposed.height!=previous.height)&&
       !gravity_window_exposures(&exposures,window,&previous,&proposed))goto done;
    window->parent=parent;window->attributes=proposed;window->client_mapped=mapped;
    if(parent==previous.root) {
        if(!prepare_lifecycle_wm(window,mapped ? NormalState:WithdrawnState,header.wm.state,&net,&state))goto done;
        if(mapped||!reparent)header.lifecycle=native_window_request(window,mapped ? GV_DIRECT_MAP:GV_DIRECT_UNMAP);
    } else if(reparent&&old_parent==previous.root)
        header.lifecycle=(struct gv_direct_request){.operation=GV_DIRECT_RETIRE_WINDOW,.window=window->id};
    if(reparent) {
        move_stack(window,NULL,false);i=0;for(struct local_window *w=windows;w;w=w->next)ordered[i++]=w;
        uint32_t rank=0;
        for(i=count;i;--i)if(ordered[i-1]->parent==previous.root)assign_stack(ordered[i-1],ordered,count,&rank);
    }
    bool resized=previous.width!=window->attributes.width||previous.height!=window->attributes.height;
    bool clear=mapped&&!reparent&&window_background_defined(window);
    if(mapped&&previous.class==InputOutput&&(clear||(resized&&(window->rgba||window->native_drawable)))) {
        if(resized&&!clear&&previous.bit_gravity!=ForgetGravity) {
            XWindowAttributes next=window->attributes;window->attributes=previous;
            unsigned width=0,height=0;source=layout_copy_pixels(window->id,&width,&height);window->attributes=next;
            if(!source||width!=(unsigned)previous.width||height!=(unsigned)previous.height)goto done;
            if(window->native_drawable) {
                struct gv_direct_request read={.operation=GV_DIRECT_GET_IMAGE,.drawable=window->id,
                    .width=width,.height=height,.data_bytes=(size_t)width*height*4};
                unsigned char *actual=malloc(read.data_bytes);struct gv_direct_reply reply;
                if(!actual)goto done;
                if(!gv_direct_read_pixels(read,actual,&reply)){free(actual);goto done;}
                if(reply.value){free(source);source=actual;}else free(actual);
            }
        }
        image_bytes=(size_t)window->attributes.width*window->attributes.height*4;
        if(image_bytes>GV_DIRECT_TRANSFER_LIMIT)goto done;
        pixels=malloc(image_bytes);if(!pixels||!fill_window_background(window,pixels,window->attributes.width,window->attributes.height))goto done;
        if(source) {
            XWindowAttributes next=window->attributes;int dx,dy;
            gravity_shift(next.bit_gravity,next.width-previous.width,next.height-previous.height,
                next.x+next.border_width-previous.x-previous.border_width,
                next.y+next.border_width-previous.y-previous.border_width,&dx,&dy);
            int left=dx>0 ? dx:0,top=dy>0 ? dy:0,right=dx+previous.width,bottom=dy+previous.height;
            if(right>next.width)right=next.width;if(bottom>next.height)bottom=next.height;
            if(right>left)for(int row=top;row<bottom;++row)
                memcpy(pixels+((size_t)row*next.width+left)*4,source+((size_t)(row-dy)*previous.width+left-dx)*4,(size_t)(right-left)*4);
        }
        if(has_shape(window)) {
            struct gv_region *bounds=effective_shape(window,ShapeBounding);if(!bounds)goto done;
            for(int row=0;row<window->attributes.height;++row)for(int col=0;col<window->attributes.width;++col)
                if(!gv_region_contains(bounds,col,row))memset(pixels+((size_t)row*window->attributes.width+col)*4,0,4);
            gv_region_free(bounds);
        }
        window->native_drawable=true;
    }
    if(mapped&&window->attributes.border_width)window->native_drawable=true;
    if(!gv_direct_event_batch_begin(&events))goto done;
    struct window_property *prepared[]={net,state};
    for(unsigned n=0;n<2;++n)if(prepared[n]) {
        properties[n].xproperty=(XPropertyEvent){.type=PropertyNotify,.display=display,.window=window->id,
            .atom=prepared[n]->name,.time=server_time(),.state=PropertyNewValue};
        post_selected(window,PropertyChangeMask,&properties[n]);
    }
    if(reparent) {
        if(previous.map_state!=IsUnmapped) {
            XWindowAttributes next=window->attributes;window->attributes=previous;window->parent=old_parent;
              post_mapping_events(display,window,false);
            window->attributes.map_state=IsUnmapped;
            if(!prepare_grab_layout(display,&grabs))goto done;
            prepare_focus_layout(display,&focus_layout);
            prepare_pointer_layout(display,&pointer_layout,focus_layout.focus);
            window->attributes=next;window->parent=parent;
        }
        XEvent event={.xreparent={.type=ReparentNotify,.display=display,.window=window->id,.parent=parent,
            .x=x,.y=y,.override_redirect=previous.override_redirect}};
        post_structure(display,window,&event);
        if(old_parent!=parent){event.xreparent.event=old_parent;post_selected(find_window(old_parent),SubstructureNotifyMask,&event);}
        if(mapped)post_mapping_events(display,window,true);
    } else {
        post_mapping_events(display,window,mapped);
    }
    if(!prepare_grab_layout(display,&grabs))goto done;
    prepare_focus_layout(display,&focus_layout);
    prepare_pointer_layout(display,&pointer_layout,focus_layout.focus);
    if(!prepare_window_exposures(display,&exposures))goto done;
    if(!gv_direct_event_batch_seal(&events))goto done;
    if(!publish_layout(window,reparent,saved,count,header,&pixels,image_bytes,&stale)||stale)goto done;
    commit_lifecycle_property(window,&net);commit_lifecycle_property(window,&state);
    commit_focus_layout(&focus_layout);
    commit_pointer_layout(&pointer_layout);
    commit_grab_layout(&grabs);
    gv_direct_event_batch_commit(&events);
    /* Observers may start further requests; all prepared state and events must
     * already be committed before the clipboard broker sees property changes. */
    for(unsigned n=0;n<2;++n)if(properties[n].type)gv_direct_clipboard_event(&properties[n]);
    success=true;
done:
    free_window_exposures(&exposures);
    gv_direct_event_batch_discard(&events);
    if(!success) {
        rollback_grab_layout(&grabs);
        windows=head;
        for(i=0;i<count;++i) {
            struct layout_window *s=&saved[i];struct local_window *w=s->window;
            w->parent=s->parent;w->attributes=s->previous;w->next=s->next;w->stack_rank=s->rank;w->stack_end=s->end;
            w->client_mapped=s->client_mapped;w->native_drawable=s->native_drawable;
        }
    }
    for(i=0;i<count;++i){free(saved[i].shape);free(saved[i].pixels);free(saved[i].tile);free(saved[i].repaint);}
    if(net){free(net->data);free(net);}if(state){free(state->data);free(state);}
    free(source);free(pixels);free(saved);free(ordered);return success;
}

static int destruction_order(const void *left,const void *right)
{
    unsigned a=((const struct layout_window *)left)->destroy_depth,b=((const struct layout_window *)right)->destroy_depth;
    return a>b ? -1:a<b;
}
static bool destroy_layout(Display *display,struct local_window *window)
{
    size_t count=0;for(struct local_window *w=windows;w;w=w->next)++count;
    if(count>GV_DIRECT_SCENE_LIMIT)return false;
    struct layout_window *saved=calloc(count,sizeof(*saved));if(!saved)return false;
    size_t i=0;
    for(struct local_window *w=windows;w;w=w->next) {
        unsigned depth=1;struct local_window *ancestor=w;
        while(ancestor&&ancestor!=window){ancestor=find_window(ancestor->parent);++depth;}
        saved[i++]=(struct layout_window){.window=w,.next=w->next,.previous=w->attributes,
            .client_mapped=w->client_mapped,.destroy_depth=ancestor ? depth:0};
    }
    /* Notifications are descendant-first, independent of registry list order. */
    qsort(saved,count,sizeof(*saved),destruction_order);
    struct gv_event_batch events={0};struct focus_layout focus=begin_focus_layout();struct window_exposures exposures={0};
    struct grab_layout grabs=begin_grab_layout();
    struct pointer_layout hit=begin_pointer_layout(display);bool success=false,stale=false;
    XWindowAttributes previous=window->attributes;unsigned char *pixels=NULL;
    if(!begin_window_exposures(window,None,NULL,&exposures))goto done;
    if(!gv_direct_event_batch_begin(&events))goto done;
    window->attributes.map_state=IsUnmapped;window->client_mapped=false;
    if(previous.map_state!=IsUnmapped) {
        post_mapping_events(display,window,false);
    }
    if(!prepare_grab_layout(display,&grabs))goto done;
    prepare_focus_layout(display,&focus);prepare_pointer_layout(display,&hit,focus.focus);
    for(i=0;i<count&&saved[i].destroy_depth;++i) {
        XEvent event={.xdestroywindow={.type=DestroyNotify,.display=display,.window=saved[i].window->id}};
        post_structure(display,saved[i].window,&event);
    }
    if(!prepare_window_exposures(display,&exposures))goto done;
    if(!gv_direct_event_batch_seal(&events))goto done;
    struct gv_direct_layout header={0};
    if(window->parent==previous.root)header.lifecycle=(struct gv_direct_request){.operation=GV_DIRECT_DESTROY,.window=window->id};
    if(!publish_layout(window,false,saved,count,header,&pixels,0,&stale)||stale)goto done;
    /* Keep ancestry through ack. Mark and unlink in linear passes, then release
     * in notification order without another native deletion request. */
    for(i=0;i<count&&saved[i].destroy_depth;++i)saved[i].window->destroy_committed=true;
    struct local_window **link=&windows;
    while(*link){if((*link)->destroy_committed)*link=(*link)->next;else link=&(*link)->next;}
    commit_focus_layout(&focus);commit_pointer_layout(&hit);
    commit_grab_layout(&grabs);
    gv_direct_event_batch_commit(&events);
    for(i=0;i<count&&saved[i].destroy_depth;++i)free_window(saved[i].window);
    success=true;
done:
    free_window_exposures(&exposures);
    gv_direct_event_batch_discard(&events);
    if(!success){rollback_grab_layout(&grabs);window->attributes=previous;
        for(i=0;i<count;++i)saved[i].window->client_mapped=saved[i].client_mapped;}
    for(i=0;i<count;++i){free(saved[i].shape);free(saved[i].pixels);free(saved[i].tile);free(saved[i].repaint);}
    free(saved);return success;
}

static int native_state_layout(Display *display,struct local_window *window,uint32_t observed)
{
    struct gv_direct_wm previous_wm=window_wm_state(window);
    struct gv_direct_layout header={.flags=GV_LAYOUT_NATIVE_STATE,.wm=previous_wm,
        .lifecycle={.operation=GV_DIRECT_WM,.window=window->id,.shared=observed,.context=previous_wm.state}};
    header.wm.state=observed;
    XWindowAttributes previous=window->attributes;
    bool mapped=window->client_mapped&&!(observed&GV_DIRECT_WM_HIDDEN),success=false,stale=false;
    size_t count=0;for(struct local_window *w=windows;w;w=w->next)++count;
    struct layout_window *saved=count<=GV_DIRECT_SCENE_LIMIT ? calloc(count,sizeof(*saved)):NULL;
    struct window_property *net=NULL,*state=NULL;struct gv_event_batch events={0};XEvent properties[2]={0};
    struct window_exposures exposures={0};
    struct grab_layout grabs=begin_grab_layout();struct focus_layout focus=begin_focus_layout();
    struct pointer_layout hit=begin_pointer_layout(display);unsigned char *pixels=NULL;
    if(!saved)goto done;
    if(!begin_window_exposures(window,None,NULL,&exposures))goto done;
    size_t i=0;for(struct local_window *w=windows;w;w=w->next)saved[i++]=(struct layout_window){.window=w};
    if(!prepare_lifecycle_wm(window,window->client_mapped ? (mapped ? NormalState:IconicState):WithdrawnState,observed,&net,&state))goto done;
    if(!gv_direct_event_batch_begin(&events))goto done;
    window->attributes.map_state=mapped ? IsViewable:IsUnmapped;
    struct window_property *prepared[]={net,state};
    for(unsigned n=0;n<2;++n)if(prepared[n]) {
        properties[n].xproperty=(XPropertyEvent){.type=PropertyNotify,.display=display,.window=window->id,
            .atom=prepared[n]->name,.time=server_time(),.state=PropertyNewValue};
        post_selected(window,PropertyChangeMask,&properties[n]);
    }
    if(mapped!=(previous.map_state!=IsUnmapped)) {
        post_mapping_events(display,window,mapped);
    }
    if(!prepare_grab_layout(display,&grabs))goto done;
    prepare_focus_layout(display,&focus);prepare_pointer_layout(display,&hit,focus.focus);
    if(!prepare_window_exposures(display,&exposures))goto done;
    if(!gv_direct_event_batch_seal(&events))goto done;
    if(!publish_layout(window,false,saved,count,header,&pixels,0,&stale)||stale)goto done;
    commit_lifecycle_property(window,&net);commit_lifecycle_property(window,&state);
    commit_focus_layout(&focus);commit_pointer_layout(&hit);commit_grab_layout(&grabs);
    gv_direct_event_batch_commit(&events);
    for(unsigned n=0;n<2;++n)if(properties[n].type)gv_direct_clipboard_event(&properties[n]);
    success=true;
done:
    free_window_exposures(&exposures);
    gv_direct_event_batch_discard(&events);
    if(!success){rollback_grab_layout(&grabs);window->attributes=previous;}
    if(saved)for(size_t n=0;n<count;++n){free(saved[n].shape);free(saved[n].pixels);free(saved[n].tile);free(saved[n].repaint);}
    free(saved);if(net){free(net->data);free(net);}if(state){free(state->data);free(state);}
    if(success||stale)return 1;
    /* Preparation can fail before any native command. Restore only if this
     * observed state is still current, so a newer OS action is never undone. */
    header.flags|=GV_LAYOUT_ABORT;header.wm=previous_wm;struct gv_direct_reply reply;
    return gv_direct_exchange_layout(&header,sizeof(header),&reply) ? 0:-1;
}
