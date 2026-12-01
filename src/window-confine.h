/* A confine window uses its bounding border region, clipped by ancestor
 * interiors/bounding shapes and the root, not by drawing or input masks. */
static struct gv_region *pointer_confine_region(Display *display,Window id)
{
    Window root=DefaultRootWindow(display);struct local_window *window=find_window(id);
    if(!id||(!window&&id!=root)||!input_viewable(display,id))return NULL;
    struct gv_region *region=window ? own_shape(display,window,ShapeBounding):default_shape(display,NULL,ShapeBounding);
    if(!region)return NULL;
    int x,y;window_origin(window,&x,&y);
    if(!gv_region_translate(region,x,y))goto failed;
    for(struct local_window *parent=window ? find_window(window->parent):NULL;parent;parent=find_window(parent->parent)) {
        struct gv_region *clip=default_shape(display,parent,ShapeClip);
        bool ok=clip&&(!parent->shapes[ShapeBounding]||intersect_region(&clip,parent->shapes[ShapeBounding]));
        window_origin(parent,&x,&y);
        ok=ok&&gv_region_translate(clip,x,y)&&intersect_region(&region,clip);gv_region_free(clip);
        if(!ok)goto failed;
    }
    struct gv_region *clip=default_shape(display,NULL,ShapeBounding);
    bool ok=clip&&intersect_region(&region,clip);gv_region_free(clip);
    if(!ok)goto failed;
    return region;
failed:
    gv_region_free(region);return NULL;
}
static bool pointer_confine_viewable(Display *display,Window id)
{
    if(!id)return true;
    struct gv_region *region=pointer_confine_region(display,id);unsigned count=0;
    if(region)gv_region_rectangles(region,&count);gv_region_free(region);return count!=0;
}
static bool native_pointer_confinement(void)
{
    struct gv_direct_reply reply;
    return gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_POINTER_CAPS},&reply)&&
        (reply.value&GV_POINTER_CONFINEMENT)!=0;
}
