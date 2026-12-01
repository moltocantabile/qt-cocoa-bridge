/* Independent device freezes. A source bit identifies the grab that owns it. */
enum { FREEZE_POINTER=1,FREEZE_KEYBOARD=2,INPUT_QUEUE_LIMIT=8192,INPUT_TEXT_BYTES=16*1024*1024 };
struct input_text { unsigned refs,bytes;char text[]; };
struct input_key { unsigned refs;uint32_t token;struct input_key *next; };
static struct input_key native_keys[GV_KEY_OFFERS];
static struct input_key *native_key_buckets[4096],*free_native_keys;
static unsigned native_key_slots;
struct pending_input {
    struct gv_direct_event event;
    struct input_text *text;
    struct input_key *key;
    uint64_t order;
    int root_x,root_y;
    unsigned before_buttons,before_modifiers;
    bool queued,before_key,before_button;
    Window replay_below;
};
struct input_queue { struct pending_input events[INPUT_QUEUE_LIMIT+1];unsigned head,count; };
static struct input_queue input_queues[2];
static unsigned pointer_frozen,keyboard_frozen,keyboard_modifiers;
static void set_logical_button(unsigned button,bool down)
{
    if(!button||button>255)return;
    unsigned bit=1u<<(button&7);bool previous=(logical_buttons[button>>3]&bit)!=0;
    if(previous==down)return;
    if(down){logical_buttons[button>>3]|=bit;++logical_buttons_down;}
    else {logical_buttons[button>>3]&=~bit;--logical_buttons_down;}
}
static bool pointer_step,keyboard_step,draining_input,input_settle_needed,recovering_input;
static unsigned both_step;
static struct pending_input pointer_replay,keyboard_replay;
static bool pointer_replay_valid,keyboard_replay_valid;
static uint64_t input_order;
struct freeze_origin { Display *client;unsigned request;unsigned long serial; };
static struct freeze_origin freeze_origins[2];
static unsigned owned_freezes(Display *client)
{ return client ? (pointer.client==client ? FREEZE_POINTER:0)|(keyboard_client==client ? FREEZE_KEYBOARD:0):0; }
static void set_freeze_origin(unsigned source,Display *client,unsigned request,unsigned long serial)
{ freeze_origins[source==FREEZE_KEYBOARD]=(struct freeze_origin){client,request,serial}; }
static void input_error(Display *display)
{
    unsigned frozen=pointer_frozen|keyboard_frozen;
    struct freeze_origin errors[2];unsigned count=0;
    for(unsigned i=0;i<2;++i)if((frozen&(1u<<i))&&freeze_origins[i].client){
        struct freeze_origin error=freeze_origins[i];
        if(count&&errors[0].client==error.client){if(error.serial>errors[0].serial)errors[0]=error;}
        else errors[count++]=error;
    }
    if(!count)errors[count++]=(struct freeze_origin){display,X_AllowEvents,LastKnownRequestProcessed(display)};
    for(unsigned i=0;i<count;++i)gv_direct_async_error(errors[i].client,BadAlloc,errors[i].request,errors[i].serial,0);
}
static void unlock_input_display(Display **display){XUnlockDisplay(*display);}
static size_t input_text_bytes;
static struct input_text *assembling_text;
static struct gv_direct_event assembling_header;
static size_t assembling_received;
static bool dispatch_input_locked(Display *,const struct pending_input *);
static void drain_input_locked(Display *);
static void settle_input_locked(Display *);

static unsigned input_device(const struct gv_direct_event *event)
{ return event->type>=GV_DIRECT_MOTION&&event->type<=GV_DIRECT_WHEEL ? 0:1; }
static bool device_frozen(unsigned device)
{ return device ? keyboard_frozen!=0:pointer_frozen!=0; }
static void retain_input_text(struct input_text *text) { if(text)++text->refs; }
static void release_input_text(struct input_text *text)
{ if(text&&!--text->refs){input_text_bytes-=sizeof(*text)+(size_t)text->bytes+1;free(text);} }
static void retain_pending(const struct pending_input *event)
{ retain_input_text(event->text);if(event->key)++event->key->refs; }
static void release_pending(const struct pending_input *event)
{
    release_input_text(event->text);
    if(event->key&&!--event->key->refs) {
        struct gv_direct_reply reply;
        if(!gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_KEY_RELEASE,.context=event->key->token},&reply))
            fprintf(stderr,"gv-direct: could not release native key %u\n",event->key->token);
        struct input_key **link=&native_key_buckets[event->key->token&4095];
        while(*link&&*link!=event->key)link=&(*link)->next;
        if(*link)*link=event->key->next;
        event->key->token=0;event->key->next=free_native_keys;free_native_keys=event->key;
    }
}
static struct input_key *retain_native_key(uint32_t token)
{
    if(!token)return NULL;
    unsigned bucket=token&4095;
    for(struct input_key *key=native_key_buckets[bucket];key;key=key->next)if(key->token==token)return NULL;
    struct input_key *key=free_native_keys;
    if(key)free_native_keys=key->next;
    else if(native_key_slots<GV_KEY_OFFERS)key=&native_keys[native_key_slots++];
    else return NULL;
    *key=(struct input_key){.refs=1,.token=token,.next=native_key_buckets[bucket]};native_key_buckets[bucket]=key;
    return key;
}
static void clear_replay(unsigned device)
{
    struct pending_input *saved=device ? &keyboard_replay:&pointer_replay;
    bool *valid=device ? &keyboard_replay_valid:&pointer_replay_valid;
    if(*valid)release_pending(saved);memset(saved,0,sizeof(*saved));*valid=false;
}
static void save_replay(unsigned device,const struct pending_input *event)
{
    clear_replay(device);struct pending_input *saved=device ? &keyboard_replay:&pointer_replay;
    *saved=*event;retain_pending(saved);
    if(device)keyboard_replay_valid=true;else pointer_replay_valid=true;
}
static void freeze_modes(unsigned source,int pointer_mode,int keyboard_mode)
{
    Display *client=source==FREEZE_POINTER ? pointer.client:keyboard_client;
    unsigned owned=owned_freezes(client);
    pointer_frozen&=~source;keyboard_frozen&=~source;
    if(source==FREEZE_POINTER){pointer_step=false;clear_replay(0);if(pointer_mode==GrabModeAsync)pointer_frozen&=~owned;}
    else {keyboard_step=false;clear_replay(1);if(keyboard_mode==GrabModeAsync)keyboard_frozen&=~owned;}
    if(pointer_mode==GrabModeSync)pointer_frozen|=source;
    if(keyboard_mode==GrabModeSync)keyboard_frozen|=source;
    both_step&=~source;
}
static void release_pointer_grab(Display *display,uint32_t time)
{
    Window old=active_pointer_grab();Cursor cursor=pointer.cursor;
    if(!release_cursor_grab())gv_direct_input_failed(pointer.client ? pointer.client:display,EIO);
    pointer.grab=pointer.explicit_grab=pointer.confine=None;pointer.cursor=None;pointer.client=NULL;
    freeze_origins[0]=(struct freeze_origin){0};
    pointer_frozen&=~FREEZE_POINTER;keyboard_frozen&=~FREEZE_POINTER;
    pointer_step=false;clear_replay(0);both_step&=~FREEZE_POINTER;
    gv_direct_release_cursor(cursor);
    if(old)pointer_crossing(display,old,pointer_hit ? pointer_hit:DefaultRootWindow(display),NotifyUngrab,time);
}
static void release_keyboard_grab(Display *display)
{
    Window old=keyboard_grab;keyboard_grab=None;keyboard_trigger=0;keyboard_client=NULL;
    freeze_origins[1]=(struct freeze_origin){0};
    pointer_frozen&=~FREEZE_KEYBOARD;keyboard_frozen&=~FREEZE_KEYBOARD;
    keyboard_step=false;clear_replay(1);both_step&=~FREEZE_KEYBOARD;
    if(old)focus_transition(display,old,input_focus,NotifyUngrab);
}

/* Layouts may invalidate grabs before their focus/crossing notifications. Only
 * expose temporary routing state while the window lock and event batch are held;
 * retain freeze/replay/cursor ownership until the native layout commits. */
struct grab_layout {
    __typeof__(pointer) pointer;
    Window keyboard;Display *keyboard_client;unsigned trigger;
    bool release_pointer,release_keyboard;
};
static struct grab_layout begin_grab_layout(void)
{
    return (struct grab_layout){.pointer=pointer,.keyboard=keyboard_grab,
        .keyboard_client=keyboard_client,.trigger=keyboard_trigger};
}
static bool prepare_grab_layout(Display *display,struct grab_layout *layout)
{
    Window grab=active_pointer_grab();bool invalid=grab&&!input_viewable(display,grab);
    if(grab&&pointer.confine&&!invalid) {
        if(!input_viewable(display,pointer.confine))invalid=true;
        else {
            struct gv_region *region=pointer_confine_region(display,pointer.confine);unsigned count;
            if(!region)return false;gv_region_rectangles(region,&count);gv_region_free(region);invalid=!count;
        }
    }
    if(invalid) {
        layout->release_pointer=true;
        pointer.grab=pointer.explicit_grab=pointer.confine=None;pointer.cursor=None;pointer.client=NULL;
        pointer_crossing_events(display,grab,pointer_hit ? pointer_hit:DefaultRootWindow(display),NotifyUngrab,server_time());
    }
    if(keyboard_grab&&!input_viewable(display,keyboard_grab)) {
        Window old=keyboard_grab;layout->release_keyboard=true;
        keyboard_grab=None;keyboard_trigger=0;keyboard_client=NULL;
        focus_transition(display,old,input_focus,NotifyUngrab);
    }
    return true;
}
static void rollback_grab_layout(const struct grab_layout *layout)
{
    if(layout->release_pointer)pointer=layout->pointer;
    if(layout->release_keyboard){keyboard_grab=layout->keyboard;keyboard_client=layout->keyboard_client;keyboard_trigger=layout->trigger;}
}
static void commit_grab_layout(const struct grab_layout *layout)
{
    if(layout->release_pointer) {
        freeze_origins[0]=(struct freeze_origin){0};pointer_frozen&=~FREEZE_POINTER;keyboard_frozen&=~FREEZE_POINTER;
        pointer_step=false;both_step&=~FREEZE_POINTER;clear_replay(0);
        gv_direct_release_cursor(layout->pointer.cursor);gv_direct_reset_motion_hints();
    }
    if(layout->release_keyboard) {
        freeze_origins[1]=(struct freeze_origin){0};pointer_frozen&=~FREEZE_KEYBOARD;keyboard_frozen&=~FREEZE_KEYBOARD;
        keyboard_step=false;both_step&=~FREEZE_KEYBOARD;clear_replay(1);
    }
    if(layout->release_pointer||layout->release_keyboard)input_settle_needed=true;
}
static void recover_input_queue(Display *display)
{
    /* On capacity exhaustion end the freezes, preserving every queued discrete
     * event and the incoming event. The caller receives an explicit X error. */
    if(recovering_input)return;recovering_input=true;
    input_error(display);
    release_pointer_grab(display,server_time());release_keyboard_grab(display);
    drain_input_locked(display);recovering_input=false;
}
static bool queue_input(Display *display,const struct pending_input *event,bool front)
{
    unsigned device=input_device(&event->event);struct input_queue *queue=&input_queues[device];
    if(queue->count>=INPUT_QUEUE_LIMIT+(front ? 1u:0u))recover_input_queue(display);
    if(queue->count>=INPUT_QUEUE_LIMIT+1)return false;
    if(front)queue->head=(queue->head+INPUT_QUEUE_LIMIT)%(INPUT_QUEUE_LIMIT+1);
    unsigned index=front ? queue->head:(queue->head+queue->count)%(INPUT_QUEUE_LIMIT+1);
    queue->events[index]=*event;queue->events[index].queued=true;retain_pending(event);++queue->count;
    return true;
}
static void process_input_locked(Display *display,const struct pending_input *event)
{
    struct pending_input saved=*event;unsigned device=input_device(&event->event);
    saved.before_buttons=pointer.state&GV_BUTTON_STATE;saved.before_modifiers=keyboard_modifiers;
    unsigned key=event->event.detail;
    saved.before_key=device&&key<256&&(logical_keys[key>>3]&(1u<<(key&7)));
    saved.before_button=!device&&key<256&&(logical_buttons[key>>3]&(1u<<(key&7)));
    bool reported=dispatch_input_locked(display,event);
    bool active=device ? keyboard_grab!=None:active_pointer_grab()!=None;
    if(!reported||!active)return;
    bool button=event->event.type==GV_DIRECT_BUTTON_DOWN||event->event.type==GV_DIRECT_BUTTON_UP;
    bool key_event=event->event.type==GV_DIRECT_KEY_DOWN||event->event.type==GV_DIRECT_KEY_UP||event->event.type==GV_DIRECT_TEXT_COMMIT;
    if((!device&&!button)||(device&&!key_event))return;
    bool freeze=device ? keyboard_step:pointer_step;
    unsigned source=device ? FREEZE_KEYBOARD:FREEZE_POINTER;
    if(both_step&source) {
        /* An already-armed grab keeps ownership of its own freeze. A device
         * without such a grab is frozen on behalf of the triggering grab. */
        unsigned armed=both_step&owned_freezes(device ? keyboard_client:pointer.client);
        pointer_frozen|=armed&FREEZE_POINTER ? FREEZE_POINTER:source;
        keyboard_frozen|=armed&FREEZE_KEYBOARD ? FREEZE_KEYBOARD:source;
        both_step&=~armed;
        if(armed&FREEZE_POINTER)pointer_step=false;
        if(armed&FREEZE_KEYBOARD)keyboard_step=false;
        freeze=true;
    } else if(freeze) {
        if(device){keyboard_frozen|=FREEZE_KEYBOARD;keyboard_step=false;}
        else {pointer_frozen|=FREEZE_POINTER;pointer_step=false;}
    }
    if(freeze)save_replay(device,&saved);
}
static void drain_input_locked(Display *display)
{
    if(draining_input)return;draining_input=true;
    for(;;) {
        bool p=input_queues[0].count&&!pointer_frozen,k=input_queues[1].count&&!keyboard_frozen;
        if(!p&&!k)break;
        unsigned device=!p ? 1:!k ? 0:
            input_queues[0].events[input_queues[0].head].order<=input_queues[1].events[input_queues[1].head].order ? 0:1;
        struct input_queue *queue=&input_queues[device];struct pending_input event=queue->events[queue->head];
        queue->head=(queue->head+1)%(INPUT_QUEUE_LIMIT+1);--queue->count;
        process_input_locked(display,&event);release_pending(&event);
    }
    draining_input=false;
}
static void accept_input_locked(Display *display,struct pending_input event)
{
    event.order=++input_order;
    if(!input_device(&event.event)&&trace_pointer_input())
        fprintf(stderr,"gv-direct: pointer accept order=%llu type=%u window=%u local=%d,%d root=%d,%d frozen=%u queued=%u\n",
            (unsigned long long)event.order,event.event.type,event.event.window,event.event.x,event.event.y,
            event.root_x,event.root_y,pointer_frozen,input_queues[0].count);
    if(device_frozen(input_device(&event.event))) {
        if(!queue_input(display,&event,false))input_error(display);
        drain_input_locked(display);
    } else {process_input_locked(display,&event);drain_input_locked(display);}
    release_pending(&event);
}
static void receive_text_locked(Display *display,const struct gv_direct_event *event)
{
    if(event->width>GV_DIRECT_TEXT_LIMIT||event->height>event->width)goto invalid;
    if(!event->height) {
        release_input_text(assembling_text);assembling_text=NULL;assembling_received=0;
        size_t bytes=sizeof(struct input_text)+(size_t)event->width+1;
        if(bytes>INPUT_TEXT_BYTES-input_text_bytes)recover_input_queue(display);
        if(bytes>INPUT_TEXT_BYTES-input_text_bytes){input_error(display);return;}
        assembling_text=malloc(bytes);if(!assembling_text){input_error(display);return;}
        assembling_text->refs=1;assembling_text->bytes=event->width;input_text_bytes+=bytes;assembling_header=*event;
    }
    if(!assembling_text)return;
    if(event->height!=assembling_received||event->width!=assembling_header.width||event->type!=assembling_header.type||
       event->detail!=assembling_header.detail||event->unicode!=assembling_header.unicode||event->time!=assembling_header.time||
       event->window!=assembling_header.window||event->modifiers!=assembling_header.modifiers)goto invalid;
    size_t bytes=event->width-event->height;if(bytes>sizeof(event->text))bytes=sizeof(event->text);
    memcpy(assembling_text->text+assembling_received,event->text,bytes);assembling_received+=bytes;
    if(assembling_received==event->width) {
        struct input_text *text=assembling_text;text->text[text->bytes]=0;assembling_text=NULL;
        accept_input_locked(display,(struct pending_input){.event=assembling_header,.text=text});
    }
    return;
invalid:
    release_input_text(assembling_text);assembling_text=NULL;assembling_received=0;
}
static void settle_input_locked(Display *display)
{
    input_settle_needed=false;
    if(keyboard_grab&&!input_viewable(display,keyboard_grab))release_keyboard_grab(display);
    if(active_pointer_grab()&&(!input_viewable(display,active_pointer_grab())||!pointer_confine_viewable(display,pointer.confine))) {
        release_pointer_grab(display,server_time());
    }
    drain_input_locked(display);
}
void gv_direct_input_settle(Display *display)
{
    if(!input_settle_needed)return;
    pthread_mutex_lock(&window_lock);settle_input_locked(display);pthread_mutex_unlock(&window_lock);
}
Window gv_direct_input_target(Display *display,Window target)
{
    pthread_mutex_lock(&window_lock);
    if(keyboard_grab) {
        if(keyboard_client!=display)target=None;
        else {
            Window normal=input_recipient(display,target,KeyPressMask,None);
            bool selected=normal&&(selected_mask(find_window(normal),display)&KeyPressMask);
            target=keyboard_owner_events&&selected ? normal:keyboard_grab;
        }
    }
    pthread_mutex_unlock(&window_lock);return target;
}
int XAllowEvents(Display *display,int mode,Time time)
{
    GV_XREQUEST(display,X_AllowEvents,false);
    if(mode<AsyncPointer||mode>SyncBoth)return gv_direct_xerror(display,BadValue,mode);
    pthread_mutex_lock(&window_lock);uint32_t now=server_time(),stamp=time ? (uint32_t)time:now;
    unsigned owned=owned_freezes(display),pf=pointer_frozen&owned,kf=keyboard_frozen&owned;
    if(trace_pointer_input())fprintf(stderr,"gv-direct: allow mode=%d serial=%lu owned=%u pointer=%u keyboard=%u queue=%u,%u hit=%#lx\n",
        mode,gv_request_scope.serial,owned,pointer_frozen,keyboard_frozen,input_queues[0].count,input_queues[1].count,pointer_hit);
    bool own_pointer=(owned&FREEZE_POINTER)!=0,own_keyboard=(owned&FREEZE_KEYBOARD)!=0;
    if((int32_t)(stamp-now)>0||(own_pointer&&!time_valid(stamp,now,pointer.grab_time,pointer.has_grab_time))||
       (own_keyboard&&!time_valid(stamp,now,keyboard_grab_time,has_keyboard_grab_time)))goto done;
    switch(mode) {
    case AsyncPointer:
        if(pf){pointer_frozen&=~owned;if(own_pointer){pointer_step=false;both_step&=~FREEZE_POINTER;clear_replay(0);}}break;
    case AsyncKeyboard:
        if(kf){keyboard_frozen&=~owned;if(own_keyboard){keyboard_step=false;both_step&=~FREEZE_KEYBOARD;clear_replay(1);}}break;
    case AsyncBoth:
    case SyncBoth:
        if(pf&&kf) {
            pointer_frozen&=~owned;keyboard_frozen&=~owned;
            if(own_pointer){pointer_step=false;clear_replay(0);}
            if(own_keyboard){keyboard_step=false;clear_replay(1);}
            both_step=(both_step&~owned)|(mode==SyncBoth ? owned:0);
            if(mode==SyncBoth)for(unsigned source=FREEZE_POINTER;source<=FREEZE_KEYBOARD;source<<=1)
                if(owned&source)set_freeze_origin(source,display,X_AllowEvents,gv_request_scope.serial);
        }break;
    case SyncPointer:
        if(pf&&own_pointer){set_freeze_origin(FREEZE_POINTER,display,X_AllowEvents,gv_request_scope.serial);
            pointer_frozen&=~owned;pointer_step=true;both_step&=~FREEZE_POINTER;clear_replay(0);}break;
    case SyncKeyboard:
        if(kf&&own_keyboard){set_freeze_origin(FREEZE_KEYBOARD,display,X_AllowEvents,gv_request_scope.serial);
            keyboard_frozen&=~owned;keyboard_step=true;both_step&=~FREEZE_KEYBOARD;clear_replay(1);}break;
    case ReplayPointer:
    case ReplayKeyboard: {
        unsigned device=mode==ReplayKeyboard;
        bool eligible=device ? kf&&own_keyboard&&keyboard_replay_valid:pf&&own_pointer&&pointer_replay_valid;
        if(!eligible)break;
        struct pending_input event=device ? keyboard_replay:pointer_replay;retain_pending(&event);
        event.replay_below=device ? keyboard_grab:active_pointer_grab();event.order=0;event.queued=true;
        if(device) {
            release_keyboard_grab(display);keyboard_frozen&=~owned;keyboard_modifiers=event.before_modifiers;
            unsigned key=event.event.detail;if(key<256&&(event.event.type==GV_DIRECT_KEY_DOWN||event.event.type==GV_DIRECT_KEY_UP)) {
                if(event.before_key)logical_keys[key>>3]|=1u<<(key&7);else logical_keys[key>>3]&=~(1u<<(key&7));
            }
        } else {
            release_pointer_grab(display,stamp);pointer_frozen&=~owned;pointer.state=(pointer.state&~GV_BUTTON_STATE)|event.before_buttons;
            set_logical_button(event.event.detail,event.before_button);
        }
        if(!queue_input(display,&event,true))input_error(display);
        release_pending(&event);break;
    }
    }
    drain_input_locked(display);
done:
    pthread_mutex_unlock(&window_lock);return 1;
}
