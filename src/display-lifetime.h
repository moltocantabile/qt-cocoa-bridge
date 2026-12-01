/* Application connections are independent. Native input and clipboard services
 * use the permanent server connection and stable server descriptors. */
#include "client-resources.h"
static void clear_client_events(Display *display)
{
    pthread_mutex_lock(&client_state(display)->event_lock);
    while(client_state(display)->event_head){struct queued_event *event=client_state(display)->event_head;client_state(display)->event_head=event->next;free(event->text);free(event);}
    client_state(display)->event_tail=NULL;client_state(display)->error_head=client_state(display)->error_count=0;display->qlen=0;
    client_state(display)->event_bytes=(size_t)client_state(display)->event_reserved*sizeof(struct queued_event);
    atomic_store(&client_state(display)->event_failure,0);
    for(unsigned i=0;i<sizeof(client_state(display)->key_translations)/sizeof(*client_state(display)->key_translations);++i){
        free(client_state(display)->key_translations[i].long_text);client_state(display)->key_translations[i]=(struct key_translation){0};}
    client_state(display)->next_key_translation=0;client_state(display)->motion_hint=None;
    for(unsigned i=0;i<2;++i){if(client_state(display)->event_pipe[i]>=0)close(client_state(display)->event_pipe[i]);client_state(display)->event_pipe[i]=-1;}
    display->fd=-1;pthread_cond_broadcast(&client_state(display)->event_ready);pthread_mutex_unlock(&client_state(display)->event_lock);
}
static void close_client_extensions(Display *display)
{
    client_state(display)->shape_extension=client_state(display)->render_extension=NULL;
    /* Unlink before invoking a hook. Hooks can query or unregister extensions
     * without keeping a pointer into this list or re-running this same hook. */
    for(;;){
        pthread_mutex_lock(&extension_lock);struct extension_hooks *entry=client_state(display)->extensions;
        if(entry)client_state(display)->extensions=entry->next;pthread_mutex_unlock(&extension_lock);
        if(!entry)break;
        if(entry->close)entry->close(display,&entry->codes);free(entry);
    }
    client_state(display)->shape_extension=client_state(display)->render_extension=NULL;
    /* The shipped library owns caches registered through the real private ABI. */
#define RELEASE_CACHE(field,hook) do { if(display->field&&client_state(display)->free_functions.hook)client_state(display)->free_functions.hook(display); } while(0)
    RELEASE_CACHE(im_filters,im_filters);
    RELEASE_CACHE(cms.clientCmaps,clientCmaps);RELEASE_CACHE(cms.defaultCCCs,defaultCCCs);
    RELEASE_CACHE(cms.perVisualIntensityMaps,intensityMaps);RELEASE_CACHE(atoms,atoms);
    if(client_state(display)->free_functions.modifiermap&&display->modifiermap)client_state(display)->free_functions.modifiermap(display->modifiermap);
    RELEASE_CACHE(key_bindings,key_bindings);RELEASE_CACHE(context_db,context_db);RELEASE_CACHE(xkb_info,xkb);
#undef RELEASE_CACHE
    if(display->db&&(display->flags&XlibDisplayDfltRMDB))XrmDestroyDatabase(display->db);
    free(display->buffer);free(display->keysyms);free(display->xdefaults);
    free(display->error_vec);free(display->scratch_buffer);
    /* Descriptors and extension lists belong to this Display. */
    _XFreeExtData(display->ext_data);display->ext_data=NULL;
    struct gv_display_state *client=client_state(display);
    _XFreeExtData(client->screen.ext_data);client->screen.ext_data=NULL;
    for(unsigned i=0;i<sizeof(client->visuals)/sizeof(*client->visuals);++i){
        _XFreeExtData(client->visuals[i].ext_data);client->visuals[i].ext_data=NULL;}
    for(unsigned i=0;i<sizeof(client->pixmap_formats)/sizeof(*client->pixmap_formats);++i){
        _XFreeExtData(client->pixmap_formats[i].ext_data);client->pixmap_formats[i].ext_data=NULL;}
    client_state(display)->free_functions=(_XFreeFuncRec){0};
}
static bool open_connection(struct gv_display_state *state)
{
    Display *display=&state->display;
    if(resource_client_count==CLIENT_RECORD_LIMIT)return false;
    struct client_resources *client=calloc(1,sizeof(*client));if(!client)return false;
    initialize_display_state(state);
    if(pipe2(state->event_pipe,O_CLOEXEC|O_NONBLOCK)){free(client);return false;}
    display->fd=state->event_pipe[0];
    if(!allocate_client_slot(display,client)){free(client);clear_client_events(display);return false;}
    client->internal=state->internal;client->close_mode=DestroyAll;client->next=resource_clients;
    resource_clients=state->resources=client;++resource_client_count;
    atomic_fetch_add(&state->generation,1);state->references=1;state->closing=false;
    atomic_store(&state->online,true);return true;
}
Display *XOpenDisplay(const char *name)
{
    require_display_process();
    if(name&&*name&&strcmp(name,display_name))return NULL;
    if(pthread_once(&qt_libraries_once,prepare_qt_libraries))return NULL;
    if(pthread_once(&display_once,initialize_display))return NULL;
    XLockDisplay(NULL);
    if(!events_started){
        if(!open_connection(&local_connection)){XUnlockDisplay(NULL);return NULL;}
        if(!start_events()){
            destroy_client_resources(&local_display,local_connection.resources);local_connection.resources=NULL;
            local_connection.references=0;atomic_store(&local_connection.online,false);clear_client_events(&local_display);
            XUnlockDisplay(NULL);return NULL;
        }
        events_started=true;gv_direct_clipboard_open();
    }
    struct gv_display_state *state=NULL;
    for(unsigned i=0;i<GV_XID_CLIENT_COUNT;++i){
        state=client_connections[i];
        if(!state){
            state=calloc(1,sizeof(*state));if(!state)break;
            if(pthread_mutex_init(&state->event_lock,NULL)){free(state);state=NULL;break;}
            if(pthread_cond_init(&state->event_ready,NULL)){pthread_mutex_destroy(&state->event_lock);free(state);state=NULL;break;}
            state->event_pipe[0]=state->event_pipe[1]=-1;client_connections[i]=state;break;
        }
        if(!state->references&&!state->closing&&!atomic_load_explicit(&state->borrowers,memory_order_acquire))break;
        state=NULL;
    }
    Display *display=state&&open_connection(state) ? &state->display:NULL;
    XUnlockDisplay(NULL);
    if(display)fputs("gv-direct: independent display opened\n",stderr);
    return display;
}
static int close_display(Display *display,bool killed)
{
    Display *borrow __attribute__((cleanup(release_borrow)))=borrow_display(display);
    XLockDisplay(display);gv_direct_wait_server(display);
    if(!display||client_state(display)->internal||client_state(display)->closing||!client_state(display)->references){XUnlockDisplay(display);return 0;}
    if(--client_state(display)->references){XUnlockDisplay(display);return 0;}
    client_state(display)->closing=true;atomic_store(&client_state(display)->online,false);
    atomic_fetch_add(&client_state(display)->generation,1);
    display->flags|=XlibDisplayClosing;
    if(server_grab_owner==display){server_grab_owner=NULL;pthread_cond_broadcast(&server_grab_ready);}
    flush_errors(display);
    {
        GV_SERVER_SCOPE();
        gv_direct_xim_close(display);
        gv_direct_window_client_close(display);
        Screen *screen=DefaultScreenOfDisplay(display);
        if(screen->default_gc){XFreeGC(display,screen->default_gc);screen->default_gc=NULL;}
        close_client_extensions(display);
        client_state(display)->resources->range.last=atomic_load_explicit(&client_state(display)->resources->slot->ids.next,memory_order_relaxed);
        gv_direct_unbind_glx(display,client_state(display)->resources->range);
        if(client_state(display)->resources->close_mode==DestroyAll)destroy_client_resources(display,client_state(display)->resources);
        else detach_client_slot(client_state(display)->resources);
        client_state(display)->resources=NULL;
    }
    clear_client_events(display);client_state(display)->after_function=NULL;
    gv_direct_clipboard_changed(&local_display);
    if(!killed){initialize_display_state(client_state(display));client_state(display)->closing=false;}
    XUnlockDisplay(display);return 0;
}
int XCloseDisplay(Display *display) { return close_display(display,false); }

int XGrabServer(Display *display)
{
    GV_XREQUEST(display,X_GrabServer,false);
    server_grab_owner=display;return 1;
}
int XUngrabServer(Display *display)
{
    GV_XREQUEST(display,X_UngrabServer,false);
    if(server_grab_owner==display){server_grab_owner=NULL;pthread_cond_broadcast(&server_grab_ready);}
    return 1;
}
