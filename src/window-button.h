/* Passive pointer grabs share the bounded modifier bitmap used by key grabs.
 * Registration owns the cursor; activation takes a separate reference. */
enum { PASSIVE_BUTTON_LIMIT=65536 };
struct passive_button {
    Display *client;
    Window window,confine;
    Cursor cursor;
    unsigned button,options,mask;
    uint64_t modifiers[4];
    unsigned long serial;
    struct passive_button *next;
};
static struct passive_button *passive_buttons[4096];
static unsigned passive_button_count;
static void remove_passive_buttons(Display *client,Window window,unsigned first,unsigned last,const uint64_t mask[4])
{
    for(unsigned button=first;button<=last;++button) {
        struct passive_button **link=&passive_buttons[passive_bucket(window,button)];
        while(*link) {
            struct passive_button *entry=*link;
            if((!client||entry->client==client)&&entry->window==window&&entry->button==button) {
                for(unsigned i=0;i<4;++i)entry->modifiers[i]&=~mask[i];
                if(passive_empty(entry->modifiers)) {
                    *link=entry->next;gv_direct_release_cursor(entry->cursor);free(entry);--passive_button_count;continue;
                }
            }
            link=&entry->next;
        }
    }
}
static void destroy_passive_buttons(Window window)
{
    const uint64_t all[4]={UINT64_MAX,UINT64_MAX,UINT64_MAX,UINT64_MAX};
    remove_passive_buttons(NULL,window,1,255,all);
}
int XGrabButton(Display *display,unsigned button,unsigned modifiers,Window window,Bool owner_events,
                unsigned event_mask,int pointer_mode,int keyboard_mode,Window confine_to,Cursor cursor)
{
    GV_XREQUEST(display,X_GrabButton,false);uint64_t mask[4];
    button=(uint8_t)button;modifiers=(uint16_t)modifiers;event_mask=(uint16_t)event_mask;
    if(pointer_mode!=GrabModeAsync&&pointer_mode!=GrabModeSync)return gv_direct_xerror(display,BadValue,pointer_mode);
    if(keyboard_mode!=GrabModeAsync&&keyboard_mode!=GrabModeSync)return gv_direct_xerror(display,BadValue,keyboard_mode);
    if(!passive_modifiers(modifiers,mask))return gv_direct_xerror(display,BadValue,modifiers);
    if(owner_events!=False&&owner_events!=True)return gv_direct_xerror(display,BadValue,owner_events);
    if(event_mask&~GV_POINTER_MASK)return gv_direct_xerror(display,BadValue,event_mask);
    pthread_mutex_lock(&window_lock);input_display=display;
    Window bad=window!=DefaultRootWindow(display)&&!find_window(window) ? window:
        confine_to&&confine_to!=DefaultRootWindow(display)&&!find_window(confine_to) ? confine_to:None;
    if(bad||window==None){pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadWindow,bad);}
    if(!gv_direct_valid_cursor(cursor)){pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadCursor,cursor);}
    if(confine_to&&!native_pointer_confinement()) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadImplementation,confine_to);
    }
    unsigned first=button==AnyButton ? 1:button,last=button==AnyButton ? 255:button,removed=0;
    for(unsigned code=first;code<=last;++code)for(struct passive_button *entry=passive_buttons[passive_bucket(window,code)];entry;entry=entry->next) {
        if(entry->window!=window||entry->button!=code)continue;
        if(entry->client!=display){
            for(unsigned i=0;i<4;++i)if(entry->modifiers[i]&mask[i]){
                pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAccess,window);
            }
            continue;
        }
        uint64_t left[4];for(unsigned i=0;i<4;++i)left[i]=entry->modifiers[i]&~mask[i];
        if(passive_empty(left))++removed;
    }
    struct passive_button *fresh=NULL;
    if(passive_button_count-removed+last-first+1>PASSIVE_BUTTON_LIMIT)goto allocation_failed;
    for(unsigned code=first;code<=last;++code) {
        struct passive_button *entry=malloc(sizeof(*entry));if(!entry)goto allocation_failed;
        if(!gv_direct_retain_cursor(cursor)){free(entry);goto allocation_failed;}
        *entry=(struct passive_button){.client=display,.window=window,.confine=confine_to,.cursor=cursor,.button=code,.mask=event_mask,
            .serial=gv_request_scope.serial,.next=fresh,.options=(owner_events ? PASSIVE_OWNER:0)|
            (pointer_mode==GrabModeSync ? PASSIVE_POINTER_SYNC:0)|(keyboard_mode==GrabModeSync ? PASSIVE_KEYBOARD_SYNC:0)};
        memcpy(entry->modifiers,mask,sizeof(mask));fresh=entry;
    }
    remove_passive_buttons(display,window,first,last,mask);
    while(fresh) {
        struct passive_button *entry=fresh;fresh=entry->next;unsigned bucket=passive_bucket(window,entry->button);
        entry->next=passive_buttons[bucket];passive_buttons[bucket]=entry;++passive_button_count;
    }
    pthread_mutex_unlock(&window_lock);return 1;
allocation_failed:
    while(fresh){struct passive_button *entry=fresh;fresh=entry->next;gv_direct_release_cursor(entry->cursor);free(entry);}
    pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,window);
}
int XUngrabButton(Display *display,unsigned button,unsigned modifiers,Window window)
{
    GV_XREQUEST(display,X_UngrabButton,false);uint64_t mask[4];button=(uint8_t)button;modifiers=(uint16_t)modifiers;
    if(!passive_modifiers(modifiers,mask))return gv_direct_xerror(display,BadValue,modifiers);
    pthread_mutex_lock(&window_lock);
    if(window!=DefaultRootWindow(display)&&!find_window(window)) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadWindow,window);
    }
    remove_passive_buttons(display,window,button==AnyButton ? 1:button,button==AnyButton ? 255:button,mask);
    pthread_mutex_unlock(&window_lock);return 1;
}
static bool activate_passive_button(Display *display,Window hit,const struct pending_input *event)
{
    if(recovering_input||!passive_button_count||active_pointer_grab()||logical_buttons_down||event->event.type!=GV_DIRECT_BUTTON_DOWN)return false;
    Window path[258];unsigned count=0,button=event->event.detail,modifiers=keyboard_modifiers&255;
    for(Window id=hit;id&&count<258;id=input_parent(display,id))path[count++]=id;
    while(count) {
        Window window=path[--count];
        if(!input_viewable(display,window)||(event->replay_below&&input_descendant(display,event->replay_below,window)))continue;
        for(struct passive_button *entry=passive_buttons[passive_bucket(window,button)];entry;entry=entry->next) {
            if(entry->window!=window||entry->button!=button||!(entry->modifiers[modifiers>>6]&(UINT64_C(1)<<(modifiers&63))))continue;
            if(!pointer_confine_viewable(display,entry->confine))continue;
            if(!gv_direct_ref_cursor(entry->cursor)){gv_direct_async_error(entry->client,BadAlloc,X_GrabButton,entry->serial,window);return false;}
            __typeof__(pointer) previous=pointer;
            pointer.grab=window;pointer.client=entry->client;pointer.explicit_grab=None;pointer.grab_mask=entry->mask;
            pointer.confine=entry->confine;
            pointer.owner_events=(entry->options&PASSIVE_OWNER)!=0;pointer.cursor=entry->cursor;
            pointer.grab_time=event->event.time;pointer.has_grab_time=true;
            if(!publish_cursors()) {
                pointer=previous;gv_direct_release_cursor(entry->cursor);
                gv_direct_async_error(entry->client,BadAlloc,X_GrabButton,entry->serial,window);return false;
            }
            set_freeze_origin(FREEZE_POINTER,entry->client,X_GrabButton,entry->serial);
            freeze_modes(FREEZE_POINTER,entry->options&PASSIVE_POINTER_SYNC ? GrabModeSync:GrabModeAsync,
                entry->options&PASSIVE_KEYBOARD_SYNC ? GrabModeSync:GrabModeAsync);
            pointer_step=(entry->options&PASSIVE_POINTER_SYNC)!=0;
            pointer_crossing(display,hit,window,NotifyGrab,event->event.time);return true;
        }
    }
    return false;
}
