/* Passive key registrations. Each record owns one key and a set of exact
 * modifier combinations; replacing/subtracting a wildcard never expands the
 * modifiers into separate allocations. All access holds window_lock. */
enum { PASSIVE_KEY_LIMIT=65536, PASSIVE_OWNER=1, PASSIVE_POINTER_SYNC=2, PASSIVE_KEYBOARD_SYNC=4 };
struct passive_key {
    Display *client;
    Window window;
    unsigned key,options;
    uint64_t modifiers[4];
    unsigned long serial;
    struct passive_key *next;
};
static struct passive_key *passive_keys[4096];
static unsigned passive_key_count;
static unsigned passive_bucket(Window window,unsigned key)
{
    uint64_t hash=(uint64_t)window*UINT64_C(0x9e3779b97f4a7c15)^key;
    hash^=hash>>30;hash*=UINT64_C(0xbf58476d1ce4e5b9);hash^=hash>>27;
    return hash&4095;
}

static bool passive_modifiers(unsigned modifiers,uint64_t mask[4])
{
    if(modifiers==AnyModifier)for(unsigned i=0;i<4;++i)mask[i]=UINT64_MAX;
    else {
        if(modifiers>255)return false;
        memset(mask,0,4*sizeof(*mask));mask[modifiers>>6]=UINT64_C(1)<<(modifiers&63);
    }
    return true;
}
static bool passive_empty(const uint64_t mask[4])
{ return !(mask[0]|mask[1]|mask[2]|mask[3]); }
static void remove_passive_keys(Display *client,Window window,unsigned first,unsigned last,const uint64_t mask[4])
{
    for(unsigned key=first;key<=last;++key) {
      struct passive_key **link=&passive_keys[passive_bucket(window,key)];
      while(*link) {
        struct passive_key *entry=*link;
        if((!client||entry->client==client)&&entry->window==window&&entry->key==key) {
            for(unsigned i=0;i<4;++i)entry->modifiers[i]&=~mask[i];
            if(passive_empty(entry->modifiers)) {*link=entry->next;free(entry);--passive_key_count;continue;}
        }
        link=&entry->next;
      }
    }
}
static void destroy_passive_keys(Window window)
{
    const uint64_t all[4]={UINT64_MAX,UINT64_MAX,UINT64_MAX,UINT64_MAX};
    remove_passive_keys(NULL,window,0,255,all);
}
int XGrabKey(Display *display,int key,unsigned modifiers,Window window,Bool owner_events,int pointer_mode,int keyboard_mode)
{
    GV_XREQUEST(display,X_GrabKey,false);
    uint64_t mask[4];
    if(!passive_modifiers(modifiers,mask)||(key!=AnyKey&&(key<display->min_keycode||key>display->max_keycode))||
       (owner_events!=False&&owner_events!=True)||(pointer_mode!=GrabModeAsync&&pointer_mode!=GrabModeSync)||
       (keyboard_mode!=GrabModeAsync&&keyboard_mode!=GrabModeSync))return gv_direct_xerror(display,BadValue,key);
    pthread_mutex_lock(&window_lock);input_display=display;
    if(window!=DefaultRootWindow(display)&&!find_window(window)) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadWindow,window);
    }
    unsigned first=key==AnyKey ? display->min_keycode:key,last=key==AnyKey ? display->max_keycode:key;
    unsigned removed=0;
    for(unsigned code=first;code<=last;++code)for(struct passive_key *entry=passive_keys[passive_bucket(window,code)];entry;entry=entry->next) {
        if(entry->window!=window||entry->key!=code)continue;
        if(entry->client!=display){
            for(unsigned i=0;i<4;++i)if(entry->modifiers[i]&mask[i]){
                pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAccess,window);
            }
            continue;
        }
        uint64_t left[4];for(unsigned i=0;i<4;++i)left[i]=entry->modifiers[i]&~mask[i];
        if(passive_empty(left))++removed;
    }
    struct passive_key *fresh=NULL;
    if(passive_key_count-removed+last-first+1>PASSIVE_KEY_LIMIT)goto allocation_failed;
    for(unsigned code=first;code<=last;++code) {
        struct passive_key *entry=malloc(sizeof(*entry));if(!entry)goto allocation_failed;
        *entry=(struct passive_key){.client=display,.window=window,.key=code,.serial=gv_request_scope.serial,.next=fresh,
            .options=(owner_events ? PASSIVE_OWNER:0)|(pointer_mode==GrabModeSync ? PASSIVE_POINTER_SYNC:0)|
                     (keyboard_mode==GrabModeSync ? PASSIVE_KEYBOARD_SYNC:0)};
        memcpy(entry->modifiers,mask,sizeof(mask));fresh=entry;
    }
    /* Allocation is complete before changing a previous registration. */
    remove_passive_keys(display,window,first,last,mask);
    while(fresh) {
        struct passive_key *entry=fresh;fresh=entry->next;unsigned bucket=passive_bucket(window,entry->key);
        entry->next=passive_keys[bucket];passive_keys[bucket]=entry;++passive_key_count;
    }
    pthread_mutex_unlock(&window_lock);return 1;
allocation_failed:
    while(fresh){struct passive_key *entry=fresh;fresh=entry->next;free(entry);}
    pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadAlloc,window);
}
int XUngrabKey(Display *display,int key,unsigned modifiers,Window window)
{
    GV_XREQUEST(display,X_UngrabKey,false);uint64_t mask[4];
    if(!passive_modifiers(modifiers,mask)||(key!=AnyKey&&(key<display->min_keycode||key>display->max_keycode)))
        return gv_direct_xerror(display,BadValue,key);
    pthread_mutex_lock(&window_lock);
    if(window!=DefaultRootWindow(display)&&!find_window(window)) {
        pthread_mutex_unlock(&window_lock);return gv_direct_xerror(display,BadWindow,window);
    }
    remove_passive_keys(display,window,key==AnyKey ? display->min_keycode:key,key==AnyKey ? display->max_keycode:key,mask);
    pthread_mutex_unlock(&window_lock);return 1;
}
static bool activate_passive_key(Display *display,const struct pending_input *event)
{
    unsigned key=event->event.detail;
    if(recovering_input||!passive_key_count||keyboard_grab||input_focus==None||event->event.type!=GV_DIRECT_KEY_DOWN||
       (logical_keys[key>>3]&(1u<<(key&7))))return false;
    Window hit=pointer_hit ? pointer_hit:DefaultRootWindow(display);
    Window target=input_focus==PointerRoot||input_descendant(display,hit,input_focus) ? hit:input_focus;
    Window path[258];unsigned count=0;
    for(Window id=target;id&&count<258;id=input_parent(display,id))path[count++]=id;
    while(count) {
        Window window=path[--count];
        if(!input_viewable(display,window)||(event->replay_below&&input_descendant(display,event->replay_below,window)))continue;
        for(struct passive_key *entry=passive_keys[passive_bucket(window,key)];entry;entry=entry->next) {
            unsigned modifiers=keyboard_modifiers&255;
            if(entry->window!=window||entry->key!=key||!(entry->modifiers[modifiers>>6]&(UINT64_C(1)<<(modifiers&63))))continue;
            keyboard_grab=window;keyboard_client=entry->client;keyboard_trigger=key;keyboard_owner_events=(entry->options&PASSIVE_OWNER)!=0;
            keyboard_grab_time=event->event.time;has_keyboard_grab_time=true;
            set_freeze_origin(FREEZE_KEYBOARD,entry->client,X_GrabKey,entry->serial);
            freeze_modes(FREEZE_KEYBOARD,entry->options&PASSIVE_POINTER_SYNC ? GrabModeSync:GrabModeAsync,
                entry->options&PASSIVE_KEYBOARD_SYNC ? GrabModeSync:GrabModeAsync);
            /* The activating press is delivered before a synchronous freeze;
             * process_input_locked saves that exact event for ReplayKeyboard. */
            keyboard_step=(entry->options&PASSIVE_KEYBOARD_SYNC)!=0;
            focus_transition(display,input_focus,window,NotifyGrab);return true;
        }
    }
    return false;
}
