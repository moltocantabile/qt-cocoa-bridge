/* Included by display.c. The caller keeps the display gate throughout prepare,
 * native exchange and publication; event consumers may still drain queues.
 * Reservations share the ordinary queue's record and byte limits.
 * Batches are bounded to 65536 notifications (including subscriber fanout). */
enum { EVENT_BATCH_LIMIT=65536 };
struct gv_event_recipient {
    Display *display;
    struct queued_event *head,*tail;
    unsigned count;
    struct gv_event_recipient *next;
};
static _Thread_local struct gv_event_batch *capturing_events;

bool gv_direct_event_batch_begin(struct gv_event_batch *batch)
{
    if(capturing_events){batch->failed=true;return false;}
    capturing_events=batch;return true;
}
bool gv_direct_event_batch_seal(struct gv_event_batch *batch)
{
    if(capturing_events!=batch)return false;
    capturing_events=NULL;return !batch->failed;
}
static bool prepare_event(Display *display,const XEvent *event)
{
    struct gv_event_batch *batch=capturing_events;
    if(batch->failed)return false;
    if(batch->count==EVENT_BATCH_LIMIT||!gv_direct_display_live(display))goto failed;
    struct gv_event_recipient *recipient=batch->recipients;
    while(recipient&&recipient->display!=display)recipient=recipient->next;
    if(!recipient) {
        recipient=calloc(1,sizeof(*recipient));if(!recipient)goto failed;
        recipient->display=display;gv_direct_hold_display(display);
        recipient->next=batch->recipients;batch->recipients=recipient;
    }
    struct queued_event *node=malloc(sizeof(*node));if(!node)goto failed;
    *node=(struct queued_event){.payload=*event};
    struct gv_display_state *state=client_state(display);
    pthread_mutex_lock(&state->event_lock);
    if(!atomic_load(&state->online)||atomic_load(&state->event_failure)||
       (unsigned)display->qlen+state->event_reserved>=EVENT_QUEUE_LIMIT||state->event_bytes>EVENT_QUEUE_BYTES-sizeof(*node)) {
        pthread_mutex_unlock(&state->event_lock);free(node);goto failed;
    }
    ++state->event_reserved;
    state->event_bytes+=sizeof(*node);
    node->payload.xany.display=display;
    node->payload.xany.serial=current_request&&current_request->display==display ? current_request->serial:display->last_request_read;
    pthread_mutex_unlock(&state->event_lock);
    if(recipient->tail)recipient->tail->next=node;else recipient->head=node;
    recipient->tail=node;++recipient->count;++batch->count;return true;
failed:
    batch->failed=true;return false;
}
static void finish_event_batch(struct gv_event_batch *batch,bool publish)
{
    if(capturing_events==batch)capturing_events=NULL;
    for(struct gv_event_recipient *r=batch->recipients,*next;r;r=next) {
        next=r->next;Display *display=r->display;struct gv_display_state *state=client_state(display);
        /* The gate excludes close/reuse. Treat a violated connection lifetime
         * as I/O failure, rather than silently discarding committed events. */
        if(publish&&!gv_direct_display_live(display)){errno=EPIPE;_XIOError(display);}
        pthread_mutex_lock(&state->event_lock);state->event_reserved-=r->count;
        if(!publish)state->event_bytes-=(size_t)r->count*sizeof(struct queued_event);
        if(publish&&r->count) {
            if(state->event_tail)state->event_tail->next=r->head;else state->event_head=r->head;
            state->event_tail=r->tail;
            bool signal=!display->qlen&&!state->error_count;display->qlen+=(int)r->count;
            if(signal){char byte=1;while(write(state->event_pipe[1],&byte,1)<0&&errno==EINTR){}}
            pthread_cond_broadcast(&state->event_ready);
        }
        pthread_mutex_unlock(&state->event_lock);
        if(!publish)for(struct queued_event *node=r->head,*following;node;node=following){following=node->next;free(node);}
        gv_direct_release_display(display);free(r);
    }
    *batch=(struct gv_event_batch){0};
}
void gv_direct_event_batch_commit(struct gv_event_batch *batch) { finish_event_batch(batch,true); }
void gv_direct_event_batch_discard(struct gv_event_batch *batch) { finish_event_batch(batch,false); }
