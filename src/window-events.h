/* Included by windows.c. Selections belong to the selecting connection, not
 * to the window creator or to the caller that subsequently changes a window.
 * All access holds window_lock (and the display request gate for X calls). */
enum { EVENT_SELECTION_LIMIT=65536 };
struct window_events {
    Display *client;
    long mask;
    bool shape;
    struct window_events *next;
};
static struct window_events *root_events;
static unsigned event_selection_count;
static struct window_events **event_selections(struct local_window *window)
{ return window ? &window->events:&root_events; }
static struct window_events *client_events(struct local_window *window,Display *client)
{
    for(struct window_events *e=*event_selections(window);e;e=e->next)
        if(e->client==client)return e;
    return NULL;
}
static long selected_mask(struct local_window *window,Display *client)
{
    struct window_events *e=client_events(window,client);return e ? e->mask:0;
}
static long combined_mask(struct local_window *window)
{
    long mask=0;
    for(struct window_events *e=*event_selections(window);e;e=e->next)mask|=e->mask;
    return mask;
}
static void refresh_event_masks(struct local_window *window)
{
    if(window){long mask=combined_mask(window);
        /* The registry's descriptor is server state. Public queries substitute
         * the requester's own selection below. Input traversal uses the union. */
        window->attributes.all_event_masks=window->attributes.your_event_mask=mask;}
}
static int select_events(struct local_window *window,Display *client,long mask,int shape)
{
    if(shape<0){
        if(mask&~((1L<<25)-1))return BadValue;
        const long exclusive=ButtonPressMask|SubstructureRedirectMask|ResizeRedirectMask;
        for(struct window_events *e=*event_selections(window);e;e=e->next)
            if(e->client!=client&&(e->mask&mask&exclusive))return BadAccess;
    }
    struct window_events **link=event_selections(window);
    while(*link&&(*link)->client!=client)link=&(*link)->next;
    struct window_events *e=*link;
    if(!e&&(shape<0 ? mask!=0:shape!=0)){
        if(event_selection_count==EVENT_SELECTION_LIMIT)return BadAlloc;
        e=calloc(1,sizeof(*e));if(!e)return BadAlloc;
        e->client=client;*link=e;++event_selection_count;
    }
    if(e){
        if(shape<0)e->mask=mask;else e->shape=shape!=0;
        if(!e->mask&&!e->shape){*link=e->next;free(e);--event_selection_count;}
    }
    refresh_event_masks(window);return Success;
}
static void drop_event_selections(struct local_window *window,Display *client)
{
    struct window_events **link=event_selections(window);
    while(*link){struct window_events *e=*link;
        if(!client||e->client==client){*link=e->next;free(e);--event_selection_count;}
        else link=&e->next;}
    refresh_event_masks(window);
}
static bool post_selected(struct local_window *window,long mask,const XEvent *event)
{
    bool posted=false;
    for(struct window_events *e=*event_selections(window);e;e=e->next)
        if(e->mask&mask)posted=gv_direct_post_event(e->client,event)||posted;
    return posted;
}
static bool post_window_owner(struct local_window *window,const XEvent *event)
{ return window&&window->owner&&gv_direct_post_event(window->owner,event); }
/* Caller already holds window_lock, including gv_get_root_attributes. */
long gv_direct_root_event_mask(Display *client,bool all)
{ return all ? combined_mask(NULL):selected_mask(NULL,client); }
int gv_select_root_input(Display *display,Window window,long mask)
{
    if(window!=DefaultRootWindow(display))return 0;
    int error=select_events(NULL,display,mask,-1);
    if(error)return gv_direct_xerror(display,error,error==BadValue ? (XID)mask:window);
    DefaultScreenOfDisplay(display)->root_input_mask=mask;return 1;
}
bool gv_direct_post_window_event(Window id,long mask,const XEvent *event)
{
    pthread_mutex_lock(&window_lock);struct local_window *window=find_window(id);
    bool posted=false;
    if(window||id==event->xany.display->screens[0].root)
        posted=mask ? post_selected(window,mask,event):post_window_owner(window,event);
    pthread_mutex_unlock(&window_lock);return posted;
}
