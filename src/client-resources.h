/* Included by display.c. The display gate protects owner records and save sets.
 * The native window manager remains alive between application connections. */
enum { CLIENT_RECORD_LIMIT=GV_XID_CLIENT_COUNT, SAVE_SET_LIMIT=65536 };
struct saved_window { Window id;struct saved_window *next; };
struct client_resources {
    struct gv_resource_range range;
    int close_mode;
    bool internal;
    struct client_id_slot *slot;
    struct saved_window *saved;
    struct client_resources *next;
};
static struct client_resources *resource_clients;
static unsigned resource_client_count,saved_window_count;
static int close_display(Display *,bool);

static bool allocate_client_slot(Display *display,struct client_resources *client)
{
    for(unsigned n=0;n<GV_XID_CLIENT_COUNT;++n){
        unsigned i=client_state(display)->internal ? GV_XID_CLIENT_COUNT-1-n:n;
        struct client_id_slot *slot=&client_id_slots[i];if(slot->reserved)continue;
        uint32_t base=GV_XID_BASE+(i<<GV_XID_CLIENT_BITS),last=base|GV_XID_CLIENT_MASK;
        if(!atomic_load_explicit(&slot->ids.next,memory_order_relaxed))atomic_store(&slot->ids.next,base);
        XID owner=gv_id_reserve_through(&slot->ids,1,last);if(!owner)continue;
        client->slot=slot;client->range=(struct gv_resource_range){owner,last+1};
        display->resource_base=base;display->resource_mask=GV_XID_CLIENT_MASK;
        slot->reserved=true;atomic_store(&slot->owner,owner);
        atomic_store_explicit(&slot->display,display,memory_order_release);return true;
    }
    return false;
}
static void detach_client_slot(struct client_resources *client)
{
    atomic_store_explicit(&client->slot->display,NULL,memory_order_release);
    atomic_store(&client->slot->owner,None);
}

void gv_direct_forget_saved_window(Window id)
{
    for(struct client_resources *client=resource_clients;client;client=client->next){
        struct saved_window **link=&client->saved;
        while(*link){struct saved_window *entry=*link;
            if(entry->id==id){*link=entry->next;free(entry);--saved_window_count;break;}
            link=&entry->next;
        }
    }
}

static void destroy_client_resources(Display *display,struct client_resources *client)
{
    GV_SERVER_SCOPE();
    while(client->saved){struct saved_window *saved=client->saved;client->saved=saved->next;
        Window id=saved->id;free(saved);--saved_window_count;
        gv_direct_save_window(display,id,client->range);
    }
    gv_direct_drop_glx(display,client->range);
    gv_direct_drop_raster(display,client->range);
    gv_direct_drop_colors(client->range);
    gv_direct_drop_windows(display,client->range);
    gv_direct_drop_cursors(display,client->range);
    gv_direct_drop_fonts(display,client->range);
    struct client_resources **link=&resource_clients;
    while(*link!=client)link=&(*link)->next;
    detach_client_slot(client);client->slot->reserved=false;
    *link=client->next;free(client);--resource_client_count;
}

int XSetCloseDownMode(Display *display,int mode)
{
    GV_XREQUEST(display,X_SetCloseDownMode,false);
    mode=(unsigned char)mode;
    if(mode!=DestroyAll&&mode!=RetainPermanent&&mode!=RetainTemporary)
        return gv_direct_xerror(display,BadValue,mode);
    client_state(display)->resources->close_mode=mode;return 1;
}

int XChangeSaveSet(Display *display,Window window,int mode)
{
    GV_XREQUEST(display,X_ChangeSaveSet,false);
    window=(uint32_t)window;mode=(unsigned char)mode;
    XWindowAttributes attributes;if(!XGetWindowAttributes(display,window,&attributes))return 0;
    if(gv_id_owned(window,client_state(display)->resources->range))return gv_direct_xerror(display,BadMatch,window);
    if(mode!=SetModeInsert&&mode!=SetModeDelete)return gv_direct_xerror(display,BadValue,mode);
    struct saved_window **link=&client_state(display)->resources->saved;
    while(*link&&(*link)->id!=window)link=&(*link)->next;
    if(mode==SetModeInsert&&!*link){
        if(saved_window_count==SAVE_SET_LIMIT||!(*link=malloc(sizeof(**link))))
            return gv_direct_xerror(display,BadAlloc,window);
        **link=(struct saved_window){.id=window};++saved_window_count;
    } else if(mode==SetModeDelete&&*link){
        struct saved_window *entry=*link;*link=entry->next;free(entry);--saved_window_count;
    }
    return 1;
}
int XAddToSaveSet(Display *display,Window window)
{ return XChangeSaveSet(display,window,SetModeInsert); }
int XRemoveFromSaveSet(Display *display,Window window)
{ return XChangeSaveSet(display,window,SetModeDelete); }

static bool public_resource(XID id)
{
    return gv_direct_windows_resource(id)||gv_direct_raster_resource(id)||
        gv_direct_fonts_resource(id)||gv_direct_cursors_resource(id)||gv_direct_glx_resource(id);
}
int XKillClient(Display *display,XID id)
{
    GV_XREQUEST(display,X_KillClient,false);id=(uint32_t)id;
    if(id==AllTemporary){
        for(struct client_resources *client=resource_clients,*next;client;client=next){next=client->next;
            if(!client->internal&&!atomic_load(&client->slot->display)&&client->close_mode==RetainTemporary)destroy_client_resources(display,client);
        }
        return 1;
    }
    struct client_resources *client=resource_clients;
    while(client&&!gv_id_owned(id,client->range))client=client->next;
    if(!client||client->internal||!public_resource(id))return gv_direct_xerror(display,BadValue,id);
    Display *victim=atomic_load_explicit(&client->slot->display,memory_order_acquire);
    if(!victim){destroy_client_resources(display,client);return 1;}
    close_display(victim,true);errno=EPIPE;
    _XIOError(victim);return 1;
}
