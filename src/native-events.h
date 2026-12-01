/* The wire reader never enters Xlib/resource locks. A bounded FIFO lets the
 * dispatcher, or a synchronous caller already holding those locks, advance the
 * same native event stream. This avoids waiting on a locked-out dispatcher. */
enum { NATIVE_EVENT_LIMIT=8192 };
struct native_event_record { struct gv_direct_event event;uint64_t sequence; };
static struct native_event_record native_events[NATIVE_EVENT_LIMIT];
static pthread_mutex_t native_event_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t native_event_ready=PTHREAD_COND_INITIALIZER;
static unsigned native_event_head,native_event_count;
static bool native_event_failed,native_backpressure_reported;
static uint64_t native_event_received,native_event_completed,native_fence_previous;

static void dispatch_native_event(const struct gv_direct_event *event)
{
    Display *display=&local_display;
    if(!atomic_load(&client_state(display)->online)) {
        if(event->type==GV_DIRECT_KEY_DOWN&&(event->width&GV_DIRECT_KEY_OFFER)) {
            struct gv_direct_reply reply;
            gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_KEY_RELEASE,.context=(uint32_t)event->x},&reply);
        }
        return;
    }
    if(event->type==GV_DIRECT_MENU_PREPARE||event->type==GV_DIRECT_MENU_TRIGGER||
       event->type==GV_DIRECT_MENU_HOVER||event->type==GV_DIRECT_MENU_CLOSED) {
        /* The installed Qt bridge posts a command to its application thread. */
        gv_direct_menu_input handle=atomic_load(&menu_input);
        if(handle&&!handle(event->type,event->detail))display_io_failure(display,"native menu command queue exhausted");
    } else if(event->type==GV_DIRECT_CLIPBOARD_CHANGED) {
        gv_direct_clipboard_changed(display);
    } else if(event->type==GV_DIRECT_KEYBOARD_CHANGED) {
        XEvent mapping={.xmapping={.type=MappingNotify,.display=display,
            .request=MappingKeyboard,.first_keycode=8,.count=GV_KEYBOARD_CODES}};
        for(unsigned i=0;i<GV_XID_CLIENT_COUNT;++i) {
            Display *client=atomic_load_explicit(&client_id_slots[i].display,memory_order_acquire);
            if(client&&client!=display&&gv_direct_display_live(client))gv_direct_post_event(client,&mapping);
        }
    } else gv_direct_receive_event(display,event);
}

/* Caller owns the display gate before removing a record, so separate callers
 * cannot dispatch successive records in reverse order. No queue lock is held
 * during resource work, callbacks or a command-channel exchange. */
static bool dispatch_queued_native(Display *source,bool wait)
{
    pthread_mutex_lock(&native_event_lock);
    while(wait&&!native_event_count&&!native_event_failed)
        pthread_cond_wait(&native_event_ready,&native_event_lock);
    if(!native_event_count) {
        bool failed=native_event_failed;
        pthread_mutex_unlock(&native_event_lock);
        if(failed)display_io_failure(source,"native input channel closed");
        return false;
    }
    struct native_event_record record=native_events[native_event_head];
    bool was_full=native_event_count==NATIVE_EVENT_LIMIT;
    native_event_head=(native_event_head+1)%NATIVE_EVENT_LIMIT;--native_event_count;
    if(was_full)pthread_cond_broadcast(&native_event_ready);
    pthread_mutex_unlock(&native_event_lock);
    dispatch_native_event(&record.event);
    if(record.sequence>native_event_completed)native_event_completed=record.sequence;
    return true;
}

static void *read_events(void *argument)
{
    int socket_fd=(int)(intptr_t)argument;
    struct gv_direct_event event;
    while(receive_bytes(socket_fd,&event,sizeof(event),0)) {
        pthread_mutex_lock(&native_event_lock);
        if(native_event_count==NATIVE_EVENT_LIMIT&&!native_backpressure_reported) {
            native_backpressure_reported=true;
            if(getenv("GVN_DIRECT_TRACE_INPUT"))
                fprintf(stderr,"gv-direct: native input FIFO full at %u records; applying backpressure\n",NATIVE_EVENT_LIMIT);
        }
        while(native_event_count==NATIVE_EVENT_LIMIT&&!native_event_failed)
            pthread_cond_wait(&native_event_ready,&native_event_lock);
        if(native_event_failed||native_event_received==UINT64_MAX) {
            pthread_mutex_unlock(&native_event_lock);break;
        }
        native_events[(native_event_head+native_event_count)%NATIVE_EVENT_LIMIT]=
            (struct native_event_record){.event=event,.sequence=++native_event_received};
        if(!native_event_count++)pthread_cond_broadcast(&native_event_ready);
        pthread_mutex_unlock(&native_event_lock);
    }
    close(socket_fd);
    pthread_mutex_lock(&native_event_lock);native_event_failed=true;
    pthread_cond_broadcast(&native_event_ready);pthread_mutex_unlock(&native_event_lock);
    return NULL;
}

static void *dispatch_events(void *unused)
{
    (void)unused;
    for(;;) {
        pthread_mutex_lock(&native_event_lock);
        while(!native_event_count&&!native_event_failed)
            pthread_cond_wait(&native_event_ready,&native_event_lock);
        pthread_mutex_unlock(&native_event_lock);
        XLockDisplay(&local_display);
        dispatch_queued_native(&local_display,false);
        XUnlockDisplay(&local_display);
    }
    return NULL;
}

/* Takes ownership of the descriptor on both success and failure. No dispatcher
 * exists yet if the second thread cannot be created; the reader is joined. */
static bool start_event_workers(int socket_fd)
{
    pthread_mutex_lock(&native_event_lock);
    native_event_head=native_event_count=0;native_event_failed=native_backpressure_reported=false;
    native_event_received=native_event_completed=native_fence_previous=0;
    pthread_mutex_unlock(&native_event_lock);
    pthread_t reader,dispatcher;
    /* Keep our own descriptor until startup commits. The reader can observe
     * EOF and close its copy at any time; rollback must not shutdown a reused FD. */
    int reader_fd=fcntl(socket_fd,F_DUPFD_CLOEXEC,0);
    if(reader_fd<0){close(socket_fd);return false;}
    if(pthread_create(&reader,NULL,read_events,(void *)(intptr_t)reader_fd)) {
        close(reader_fd);close(socket_fd);return false;
    }
    if(pthread_create(&dispatcher,NULL,dispatch_events,NULL)) {
        pthread_mutex_lock(&native_event_lock);native_event_failed=true;
        pthread_cond_broadcast(&native_event_ready);pthread_mutex_unlock(&native_event_lock);
        shutdown(socket_fd,SHUT_RDWR);pthread_join(reader,NULL);close(socket_fd);return false;
    }
    close(socket_fd);
    pthread_detach(reader);pthread_detach(dispatcher);return true;
}

static bool sync_native_events(Display *display,unsigned long generation)
{
    struct gv_direct_reply reply;
    if(!gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_EVENT_FENCE},&reply))return false;
    uint64_t target;memcpy(&target,reply.text,sizeof(target));
    if(target<native_fence_previous||target<native_event_completed)
        display_io_failure(display,"invalid native input fence");
    native_fence_previous=target;
    while(native_event_completed<target) {
        dispatch_queued_native(display,true);
        if(generation!=atomic_load(&client_state(display)->generation))return false;
    }
    return true;
}

static void read_pending_native_events(Display *display)
{
    pthread_mutex_lock(&native_event_lock);uint64_t target=native_event_received;
    pthread_mutex_unlock(&native_event_lock);
    while(native_event_completed<target&&dispatch_queued_native(display,false)) {}
}
