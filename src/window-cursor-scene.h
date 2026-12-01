/* Prepared under window_lock; native publication precedes cache replacement. */
struct cursor_publication {
    struct gv_direct_request request;
    struct gv_cursor_window *scene;
    struct gv_box *boxes;
    void *payload;
    unsigned count,box_count,generation;
};
static void free_cursor_publication(struct cursor_publication *p)
{
    free(p->scene);free(p->boxes);free(p->payload);memset(p,0,sizeof(*p));
}
static void commit_cursor_publication(struct cursor_publication *p)
{
    if(!p->payload)return;
    free(cursor_scene);cursor_scene=p->scene;p->scene=NULL;cursor_scene_count=p->count;
    cursor_scene_grab=p->request.window;cursor_scene_override=p->request.context;
    cursor_scene_fallback=p->request.shared;
    free(cursor_confine_boxes);cursor_confine_boxes=p->boxes;p->boxes=NULL;cursor_confine_count=p->box_count;
    cursor_scene_confine=((struct gv_cursor_scene *)p->payload)->confine;cursor_scene_generation=p->generation;
}
static bool prepare_cursor_publication(struct cursor_publication *p)
{
    Display *display=windows ? windows->attributes.screen->display:input_display;
    if(display&&((keyboard_grab&&!input_viewable(display,keyboard_grab))||
        (active_pointer_grab()&&!input_viewable(display,active_pointer_grab()))))input_settle_needed=true;
    Window grab=pointer.explicit_grab ? pointer.explicit_grab:pointer.grab;
    Window confine=grab ? pointer.confine:None;
    struct gv_region *region=confine ? pointer_confine_region(display,confine):NULL;
    unsigned box_count=0;const struct gv_box *boxes=region ? gv_region_rectangles(region,&box_count):NULL;
    if(confine&&!region) {
        if(!input_viewable(display,confine)){input_settle_needed=true;return true;}
        return false;
    }
    if(confine&&!box_count){gv_region_free(region);input_settle_needed=true;return true;}
    size_t count=0;
    for(struct local_window *w=windows;w;w=w->next)if(viewable(w))++count;
    if(count>GV_CURSOR_WINDOWS){gv_region_free(region);return false;}
    p->scene=count ? calloc(count,sizeof(*p->scene)):NULL;
    if(count&&!p->scene){gv_region_free(region);return false;}
    size_t index=0;
    for(struct local_window *w=windows;w;w=w->next)if(viewable(w)) {
        struct gv_direct_request geometry={0};drawable_geometry(w,&geometry);
        if(geometry.window_flags&GV_DIRECT_DRAWABLE_HIDDEN)continue;
        p->scene[index++]=(struct gv_cursor_window){.id=w->id,.root=geometry.window,.parent=w->parent,
            .cursor=inherited_cursor(w),.rank=w->stack_rank,.x=geometry.x,.y=geometry.y,
            .left=geometry.x+geometry.clip_x,.upper=geometry.y+geometry.clip_y,
            .right=geometry.x+geometry.clip_x+(int32_t)geometry.clip_width,
            .lower=geometry.y+geometry.clip_y+(int32_t)geometry.clip_height};
    }
    Cursor fallback=inherited_cursor(find_window(grab));bool ok=true;
    if(!cursor_scene_generation||index!=cursor_scene_count||grab!=cursor_scene_grab||pointer.cursor!=cursor_scene_override||
       fallback!=cursor_scene_fallback||confine!=cursor_scene_confine||box_count!=cursor_confine_count||
       (box_count&&memcmp(boxes,cursor_confine_boxes,box_count*sizeof(*boxes)))||
       (index&&memcmp(p->scene,cursor_scene,index*sizeof(*p->scene)))) {
        p->count=index;p->box_count=box_count;p->generation=cursor_scene_generation+1;if(!p->generation)p->generation=1;
        size_t bytes=sizeof(struct gv_cursor_scene)+index*sizeof(*p->scene)+box_count*sizeof(*boxes);
        p->payload=malloc(bytes);p->boxes=box_count ? malloc(box_count*sizeof(*boxes)):NULL;
        ok=p->payload&&(!box_count||p->boxes);
        if(ok) {
            *(struct gv_cursor_scene *)p->payload=(struct gv_cursor_scene){index,box_count,p->generation,confine};
            unsigned char *body=(unsigned char *)p->payload+sizeof(struct gv_cursor_scene);
            if(index)memcpy(body,p->scene,index*sizeof(*p->scene));
            if(box_count){memcpy(body+index*sizeof(*p->scene),boxes,box_count*sizeof(*boxes));memcpy(p->boxes,boxes,box_count*sizeof(*boxes));}
            p->request=(struct gv_direct_request){.operation=GV_DIRECT_CURSOR_SCENE,.window=grab,
                .context=pointer.cursor,.shared=fallback,.parent=display ? DefaultRootWindow(display):0,.data_bytes=bytes};
        }
    }
    gv_region_free(region);return ok;
}
static bool publish_cursors(void)
{
    for(struct local_window *w=windows;w;w=w->next)if(viewable(w)&&!publish_shape(w))return false;
    struct cursor_publication p={0};bool ok=prepare_cursor_publication(&p);
    if(ok&&p.payload){struct gv_direct_reply reply;ok=gv_direct_cursor_exchange(p.request,p.payload,&reply);}
    if(ok)commit_cursor_publication(&p);
    free_cursor_publication(&p);return ok;
}
static bool release_cursor_grab(void)
{
    if(!cursor_scene_grab&&!cursor_scene_override&&!cursor_scene_confine)return true;
    unsigned generation=cursor_scene_generation+1;if(!generation)generation=1;
    struct gv_direct_reply reply;
    if(!gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_CURSOR_RELEASE,
        .context=cursor_scene_generation,.shared=generation},&reply))return false;
    cursor_scene_grab=cursor_scene_override=cursor_scene_fallback=cursor_scene_confine=0;
    free(cursor_confine_boxes);cursor_confine_boxes=NULL;cursor_confine_count=0;
    cursor_scene_generation=generation;return true;
}
