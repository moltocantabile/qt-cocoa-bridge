/* X selection broker. The worker owns transfer state; UI/event threads only
 * enqueue small notifications. No toolkit callback runs on this worker. */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "guest.h"

enum { EXPORT_LIMIT=16, OUT_LIMIT=32, WORK_LIMIT=2048, PROPERTY_CHUNK=65536 };
enum work_kind {W_OWNER,W_REFRESH,W_CONVERT,W_MANAGER,W_EVENT,W_DESTROY,W_MANAGER_LOST};
struct work {enum work_kind kind;XEvent event;Window window;uint32_t token;Time time;};
struct bytes {unsigned char *data;size_t size,capacity;};
struct saving {
    XSelectionRequestEvent request;
    Atom required[GV_CLIPBOARD_TYPES],pair_type;
    uint32_t pairs[GV_CLIPBOARD_TYPES*2];
    unsigned required_count,pair_count;
    bool automatic,multiple;
};
struct exporting {
    Window window,owner;uint32_t token;Time time;double touched;
    Atom target,type,targets[GV_CLIPBOARD_TYPES];unsigned count,index,format;
    bool waiting,incr,getting_targets,cancelled,utf8;
    struct bytes current,snapshot;uint32_t entries;
    struct saving save;
};
struct outgoing {Window window;Atom property,type;unsigned format;size_t offset;double touched;struct bytes data;};
static Display *clipboard_display;
static Atom clipboard_atom,manager_atom,save_atom,reply_atom,targets_atom,incr_atom,multiple_atom,timestamp_atom;
static _Atomic(Window) native_window,manager_window,export_windows[EXPORT_LIMIT],out_windows[OUT_LIMIT];
static _Atomic(Atom) out_properties[OUT_LIMIT];
static _Atomic(uint32_t) active_token,native_generation,native_timestamp;
static _Atomic(bool) native_owner;
static pthread_mutex_t work_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work_ready=PTHREAD_COND_INITIALIZER;
static struct work work_queue[WORK_LIMIT];
static unsigned work_head,work_count;
/* Control state has fixed mailboxes independent of the data-event FIFO. A
 * full FIFO must not lose an owner change or leave destroyed windows retained. */
static struct work latest_owner;
static bool owner_pending,refresh_pending,destroy_pending;
static Window retired_manager,failed_exports[EXPORT_LIMIT];
static struct {Window window;Atom property;} failed_outgoing[OUT_LIMIT];
static _Atomic(bool) initialized;
static bool stopping;
static pthread_t worker_thread;
static struct exporting exports[EXPORT_LIMIT];
static struct outgoing outgoing[OUT_LIMIT];
static size_t outgoing_bytes,buffer_bytes;
static uint32_t connection_time,last_native_observation;
static uint32_t manager_timestamp,committed_token;
/* Worker-owned retry intent, bounded to the one current uncommitted copy.
 * Each attempt uses a new private requestor and a fresh owner snapshot. */
static struct {struct work owner;double due;unsigned failures;bool pending;} export_retry;
/* Protected by the display gate; also changes for an unsuccessful local claim. */
static uint64_t ownership_revision;
static double monotonic(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
void gv_direct_clipboard_open(void){connection_time=(uint32_t)(uint64_t)(monotonic()*1000);last_native_observation=connection_time;}
static void free_bytes(struct bytes *b){buffer_bytes-=b->capacity;free(b->data);*b=(struct bytes){0};}
/* Only the broker worker (or cleanup after joining it) owns these buffers. */
static bool reserve_bytes(struct bytes *b,size_t capacity)
{
    if(capacity<=b->capacity)return true;
    size_t extra=capacity-b->capacity;
    if(extra>GV_DIRECT_TRANSFER_LIMIT-buffer_bytes)return false;
    void *p=realloc(b->data,capacity);if(!p)return false;
    b->data=p;b->capacity=capacity;buffer_bytes+=extra;return true;
}
static bool append(struct bytes *b,const void *data,size_t size)
{
    if(size>GV_DIRECT_TRANSFER_LIMIT-b->size)return false;
    size_t needed=b->size+size;
    if(needed>b->capacity){size_t capacity=b->capacity ? b->capacity:4096;
        while(capacity<needed){if(capacity>GV_DIRECT_TRANSFER_LIMIT/2){capacity=GV_DIRECT_TRANSFER_LIMIT;break;}capacity*=2;}
        if(capacity-b->capacity>GV_DIRECT_TRANSFER_LIMIT-buffer_bytes)capacity=needed;
        if(!reserve_bytes(b,capacity))return false;}
    if(size)memcpy(b->data+b->size,data,size);b->size=needed;return true;
}
static bool enqueue(struct work work)
{
    pthread_mutex_lock(&work_lock);
    if(stopping){pthread_mutex_unlock(&work_lock);return false;}
    bool ok=true;
    switch(work.kind) {
    case W_OWNER:latest_owner=work;owner_pending=true;break;
    case W_REFRESH:refresh_pending=true;break;
    case W_DESTROY:destroy_pending=true;break;
    case W_MANAGER_LOST:retired_manager=work.window;break;
    default:
        ok=work_count<WORK_LIMIT;
        if(ok)work_queue[(work_head+work_count++)%WORK_LIMIT]=work;
        else if(work.kind==W_EVENT) {
            Window window=work.event.type==SelectionNotify ? work.event.xselection.requestor:work.event.xproperty.window;
            for(unsigned i=0;i<EXPORT_LIMIT;++i)if(window==atomic_load(&export_windows[i]))failed_exports[i]=window;
            if(work.event.type==PropertyNotify)for(unsigned i=0;i<OUT_LIMIT;++i)
                if(window==atomic_load(&out_windows[i])&&work.event.xproperty.atom==atomic_load(&out_properties[i])) {
                    failed_outgoing[i].window=window;failed_outgoing[i].property=work.event.xproperty.atom;
                }
        }
        break;
    }
    pthread_cond_signal(&work_ready);
    pthread_mutex_unlock(&work_lock);return ok;
}
static bool is_clipboard(Display *display,Atom atom)
{
    if(initialized)return atom==clipboard_atom;
    char *name=XGetAtomName(display,atom);bool match=name&&!strcmp(name,"CLIPBOARD");XFree(name);return match;
}
static void *clipboard_worker(void *unused);
/* Called with the display request gate held, so initialization cannot race an
 * application clipboard request. The event reader only queues refresh work. */
static bool initialize(Display *display)
{
    if(initialized)return true;
    display=gv_direct_server_display();
    clipboard_display=display;clipboard_atom=XInternAtom(display,"CLIPBOARD",False);
    reply_atom=XInternAtom(display,"_GV_NATIVE_CLIPBOARD_DATA",False);
    targets_atom=XInternAtom(display,"TARGETS",False);incr_atom=XInternAtom(display,"INCR",False);
    multiple_atom=XInternAtom(display,"MULTIPLE",False);timestamp_atom=XInternAtom(display,"TIMESTAMP",False);
    manager_atom=XInternAtom(display,"CLIPBOARD_MANAGER",False);save_atom=XInternAtom(display,"SAVE_TARGETS",False);
    Window window=XCreateSimpleWindow(display,DefaultRootWindow(display),0,0,1,1,0,0,0);
    if(!window)return false;
    atomic_store(&native_window,window);initialized=true;
    if(pthread_create(&worker_thread,NULL,clipboard_worker,NULL)){initialized=false;atomic_store(&native_window,0);XDestroyWindow(display,window);return false;}
    if(!gv_direct_local_selection_owner(manager_atom)) {
        Window manager=XCreateSimpleWindow(display,DefaultRootWindow(display),0,0,1,1,0,0,0);
        if(manager) {
            atomic_store(&manager_window,manager);manager_timestamp=connection_time;
            XSetSelectionOwner(display,manager_atom,manager,manager_timestamp);
            XEvent announcement={.xclient={.type=ClientMessage,.display=display,.window=DefaultRootWindow(display),
                .message_type=XInternAtom(display,"MANAGER",False),.format=32}};
            announcement.xclient.data.l[0]=manager_timestamp;announcement.xclient.data.l[1]=manager_atom;
            announcement.xclient.data.l[2]=manager;XSendEvent(display,DefaultRootWindow(display),False,StructureNotifyMask,&announcement);
        }
    }
    return true;
}
static bool native_info(struct gv_direct_reply *reply)
{
    return gv_direct_clipboard_exchange((struct gv_direct_request){.operation=GV_DIRECT_CLIPBOARD_INFO},NULL,reply,NULL)&&
           reply->value&&reply->numbers[0]>=0&&reply->numbers[0]<=GV_CLIPBOARD_TYPES;
}
static void apply_native_info(const struct gv_direct_reply *reply,uint32_t observed)
{
    ++ownership_revision;
    uint32_t previous=atomic_exchange(&native_generation,reply->value);
    if(previous!=reply->value&&!reply->numbers[2])fprintf(stderr,"gv-direct: native clipboard formats exceed the supported bound or changed during enumeration\n");
    bool retained=reply->numbers[1]!=0&&reply->numbers[0]>0&&!atomic_load(&native_owner)&&
        !gv_direct_local_selection_owner(clipboard_atom);
    if((reply->numbers[1]==0&&previous!=reply->value)||retained) {
        atomic_store(&active_token,0);atomic_store(&native_owner,reply->numbers[0]>0);
        /* NSPasteboard reports a generation, not the instant it changed. Use
         * the preceding observation as the conservative acquisition bound;
         * dating a newly observed generation at this query can make the very
         * paste that discovered it look stale. Generation checks still refuse
         * transfers if the contents change while a conversion is in flight. */
        atomic_store(&native_timestamp,gv_direct_selection_native(clipboard_display,clipboard_atom,
            reply->numbers[0]>0 ? atomic_load(&native_window):None,last_native_observation));
    }
    last_native_observation=observed;
}
static void refresh_native(void)
{
    XLockDisplay(clipboard_display);uint64_t revision=ownership_revision;XUnlockDisplay(clipboard_display);
    uint32_t observed=(uint32_t)(uint64_t)(monotonic()*1000);
    struct gv_direct_reply reply;if(!native_info(&reply))return;
    XLockDisplay(clipboard_display);
    if(revision==ownership_revision)apply_native_info(&reply,observed);
    else enqueue((struct work){.kind=W_REFRESH});
    XUnlockDisplay(clipboard_display);
}
/* Qt calls this at the data-read boundary, outside X request/input locks.
 * Keep the Display alive across the external query and reject a snapshot
 * superseded by another local claim or native refresh. The caller can retry
 * on its next read; failure must not expose Qt's previous cached contents. */
bool gv_direct_clipboard_prepare_read(Display *display)
{
    XLockDisplay(display);
    if(!gv_direct_display_live(display)||!initialize(display)){XUnlockDisplay(display);return false;}
    gv_direct_hold_display(display);uint64_t revision=ownership_revision;
    XUnlockDisplay(display);
    uint32_t observed=(uint32_t)(uint64_t)(monotonic()*1000);
    struct gv_direct_reply reply;bool valid=native_info(&reply);
    XLockDisplay(display);
    valid=valid&&initialized&&gv_direct_display_live(display)&&revision==ownership_revision;
    if(valid)apply_native_info(&reply,observed);
    else if(initialized)enqueue((struct work){.kind=W_REFRESH});
    gv_direct_release_display(display);XUnlockDisplay(display);return valid;
}
void gv_direct_clipboard_sync(Display *display,Atom atom)
{
    if(!initialized) {
        char *name=XGetAtomName(display,atom);
        bool relevant=name&&(!strcmp(name,"CLIPBOARD")||!strcmp(name,"CLIPBOARD_MANAGER"));XFree(name);
        if(!relevant||!initialize(display))return;
    }
    if(atom!=clipboard_atom)return;
    uint32_t observed=(uint32_t)(uint64_t)(monotonic()*1000);
    struct gv_direct_reply reply;if(!native_info(&reply))return;
    apply_native_info(&reply,observed);
}
void gv_direct_clipboard_owner(Display *display,Atom atom,Window owner,Time time)
{
    if(initialized&&atom==manager_atom) {
        Window manager=atomic_load(&manager_window);
        if(manager&&owner!=manager){atomic_store(&manager_window,0);enqueue((struct work){.kind=W_MANAGER_LOST,.window=manager});}
        return;
    }
    if(!is_clipboard(display,atom)||!initialize(display))return;
    ++ownership_revision;
    atomic_store(&native_owner,false);atomic_store(&active_token,0);
    struct gv_direct_reply reply;uint32_t observed=(uint32_t)(uint64_t)(monotonic()*1000);
    if(!gv_direct_clipboard_exchange((struct gv_direct_request){.operation=GV_DIRECT_CLIPBOARD_CLAIM,
        .window_flags=owner ? 0:1},NULL,&reply,NULL))return;
    atomic_store(&native_generation,reply.value);
    last_native_observation=observed;
    if(owner){atomic_store(&active_token,reply.value);enqueue((struct work){.kind=W_OWNER,.window=owner,.token=reply.value,.time=time});}
}
static void notify_selection(const XSelectionRequestEvent *request,Atom property)
{
    XEvent event={.xselection={.type=SelectionNotify,.display=clipboard_display,.requestor=request->requestor,
        .selection=request->selection,.target=request->target,.property=property,.time=request->time,.send_event=True}};
    XLockDisplay(clipboard_display);
    if(gv_direct_window_exists(clipboard_display,request->requestor))gv_direct_post_window_event(request->requestor,NoEventMask,&event);
    XUnlockDisplay(clipboard_display);
}
bool gv_direct_clipboard_convert(Display *display,Atom selection,Atom target,Atom property,Window requestor,Time time)
{
    if(!initialized)gv_direct_clipboard_sync(display,selection);
    bool manager=initialized&&selection==manager_atom&&atomic_load(&manager_window);
    if(!manager&&(!initialized||selection!=clipboard_atom||!atomic_load(&native_owner)))return false;
    struct work work={.kind=manager ? W_MANAGER:W_CONVERT,
        .token=atomic_load(manager ? &active_token:&native_generation),
        .event.xselectionrequest={.type=SelectionRequest,.display=display,
        .owner=atomic_load(manager ? &manager_window:&native_window),.requestor=requestor,
        .selection=selection,.target=target,.property=property,.time=time}};
    if(!enqueue(work))notify_selection(&work.event.xselectionrequest,None);
    return true;
}
bool gv_direct_clipboard_event(const XEvent *event)
{
    if(!initialized)return false;
    if(event->type==SelectionNotify||event->type==PropertyNotify) {
        Window window=event->type==SelectionNotify ? event->xselection.requestor:event->xproperty.window;
        for(unsigned i=0;i<EXPORT_LIMIT;++i)if(window&&window==atomic_load(&export_windows[i])) {
            if(event->type==SelectionNotify||event->xproperty.state==PropertyNewValue) {
                if(!enqueue((struct work){.kind=W_EVENT,.event=*event}))fprintf(stderr,"gv-direct: clipboard event queue full\n");
                return true;
            }
        }
        if(event->type==PropertyNotify&&event->xproperty.state==PropertyDelete)
            for(unsigned i=0;i<OUT_LIMIT;++i)if(window==atomic_load(&out_windows[i])&&event->xproperty.atom==atomic_load(&out_properties[i])) {
                enqueue((struct work){.kind=W_EVENT,.event=*event});break;
            }
    }return false;
}
void gv_direct_clipboard_changed(Display *display)
{
    (void)display;if(initialized)enqueue((struct work){.kind=W_REFRESH});
}
void gv_direct_clipboard_destroy(Window window)
{
    if(!initialized)return;
    bool tracked=window==atomic_load(&native_window)||window==atomic_load(&manager_window);
    for(unsigned i=0;i<EXPORT_LIMIT&&!tracked;++i)tracked=window==atomic_load(&export_windows[i]);
    for(unsigned i=0;i<OUT_LIMIT&&!tracked;++i)tracked=window==atomic_load(&out_windows[i]);
    if(tracked)enqueue((struct work){.kind=W_DESTROY,.window=window});
}

static bool read_property(Window window,Atom property,struct bytes *bytes,Atom *type,unsigned *format,bool remove,size_t limit)
{
    unsigned long offset=0;bool ok=true;*type=None;*format=0;
    for(;;) {
        Atom actual;int bits;unsigned long count,after;unsigned char *data=NULL;
        XLockDisplay(clipboard_display);
        if(!gv_direct_window_exists(clipboard_display,window)){XUnlockDisplay(clipboard_display);return false;}
        int result=XGetWindowProperty(clipboard_display,window,property,offset,PROPERTY_CHUNK/4,False,AnyPropertyType,&actual,&bits,&count,&after,&data);
        XUnlockDisplay(clipboard_display);
        if(result!=Success||!actual||(bits!=8&&bits!=16&&bits!=32)||(*type&&(*type!=actual||*format!=(unsigned)bits))) {XFree(data);ok=false;break;}
        *type=actual;*format=bits;size_t size=count*(bits/8);
        if(after>limit||size>limit-after||bytes->size>limit-size){XFree(data);ok=false;break;}
        if(bits==32)for(unsigned long i=0;i<count;++i){uint32_t value=((unsigned long *)data)[i];if(!append(bytes,&value,4)){ok=false;break;}}
        else ok=append(bytes,data,size);
        XFree(data);if(!ok||!after)break;
        if(!size||size%4){ok=false;break;}offset+=size/4;
    }
    if(remove){XLockDisplay(clipboard_display);if(gv_direct_window_exists(clipboard_display,window))XDeleteProperty(clipboard_display,window,property);XUnlockDisplay(clipboard_display);}
    return ok;
}
static bool write_property(Window window,Atom property,Atom type,unsigned format,const void *data,size_t size)
{
    if(!type||!property||(format!=8&&format!=16&&format!=32)||size%(format/8)||size>PROPERTY_CHUNK)return false;
    unsigned long *wide=NULL;
    if(format==32&&size){wide=malloc(size/4*sizeof(*wide));if(!wide)return false;
        for(size_t i=0;i<size/4;++i){uint32_t value;memcpy(&value,(const char *)data+i*4,4);wide[i]=value;}data=wide;}
    XLockDisplay(clipboard_display);
    bool ok=gv_direct_window_exists(clipboard_display,window)&&XChangeProperty(clipboard_display,window,property,type,format,PropModeReplace,data,size/(format/8));
    XUnlockDisplay(clipboard_display);free(wide);return ok;
}
static void finish_save(struct saving *save,bool success)
{
    if(!save->request.requestor)return;
    Atom property=save->request.property ? save->request.property:save->request.target;
    if(save->multiple) {
        for(unsigned i=0;i<save->pair_count;i+=2)if(save->pairs[i]==save_atom&&save->pairs[i+1])
            if(!success||!write_property(save->request.requestor,save->pairs[i+1],XA_ATOM,32,NULL,0))save->pairs[i+1]=None;
        success=write_property(save->request.requestor,property,save->pair_type,32,save->pairs,save->pair_count*4);
    } else if(success)success=write_property(save->request.requestor,property,XA_ATOM,32,NULL,0);
    notify_selection(&save->request,success ? property:None);save->request.requestor=0;
}
static bool handoff(uint32_t token,Window owner)
{
    bool success=false;
    XLockDisplay(clipboard_display);
    struct gv_direct_reply info;
    if(token==atomic_load(&active_token)&&atomic_load(&manager_window)&&
       gv_direct_local_selection_owner(clipboard_atom)==owner&&native_info(&info)&&
       info.value==token&&info.numbers[1]&&info.numbers[2]) {
        atomic_store(&active_token,0);atomic_store(&native_owner,true);
        atomic_store(&native_timestamp,gv_direct_selection_native(clipboard_display,clipboard_atom,atomic_load(&native_window),0));
        success=true;
    }
    XUnlockDisplay(clipboard_display);return success;
}
static void end_export(struct exporting *x)
{
    unsigned index=(unsigned)(x-exports);Window window=x->window;atomic_store(&export_windows[index],0);
    finish_save(&x->save,false);
    free_bytes(&x->current);free_bytes(&x->snapshot);*x=(struct exporting){0};
    XLockDisplay(clipboard_display);if(gv_direct_window_exists(clipboard_display,window))XDestroyWindow(clipboard_display,window);XUnlockDisplay(clipboard_display);
}
static void schedule_export_retry(struct work owner)
{
    if(!owner.token||owner.token!=atomic_load(&active_token)||owner.token==committed_token)return;
    if(export_retry.owner.token!=owner.token||export_retry.owner.window!=owner.window)
        export_retry=(__typeof__(export_retry)){.owner=owner};
    if(export_retry.pending)return;
    double delay=.25*(1u<<export_retry.failures);if(delay>30)delay=30;
    if(export_retry.failures<7)++export_retry.failures;
    export_retry.due=monotonic()+delay;export_retry.pending=true;
    fprintf(stderr,"gv-direct: current clipboard export retry scheduled in %.2fs\n",delay);
}
static void retry_export(struct exporting *x)
{
    if(!x->cancelled)schedule_export_retry((struct work){.kind=W_OWNER,.window=x->owner,.token=x->token,.time=x->time});
    end_export(x);
}
static void cancel_export(struct exporting *x)
{
    x->cancelled=true;finish_save(&x->save,false);
    free_bytes(&x->current);free_bytes(&x->snapshot);
}
static struct exporting *available_export(void)
{
    struct exporting *oldest=NULL;
    for(unsigned i=0;i<EXPORT_LIMIT;++i) {
        struct exporting *x=&exports[i];
        if(!x->window)return x;
        if(x->cancelled&&(!oldest||x->touched<oldest->touched))oldest=x;
    }
    /* Superseded requestors normally finish draining an old INCR exchange.
     * At the bound, retire the least recently active cancelled requestor so
     * an unresponsive former owner cannot prevent the user's newest copy.
     * Its window is destroyed, never reused for a different transfer. */
    if(oldest)end_export(oldest);
    return oldest;
}
static bool publish_export(struct exporting *x)
{
    if(x->token!=atomic_load(&active_token)||x->cancelled)return false;
    memcpy(x->snapshot.data,&x->entries,4);
    struct gv_direct_request request={.operation=GV_DIRECT_CLIPBOARD_WRITE,.shared=x->token,.width=x->snapshot.size};
    for(size_t offset=0;offset<x->snapshot.size;) {
        if(x->token!=atomic_load(&active_token))return false;
        size_t size=x->snapshot.size-offset;if(size>GV_CLIPBOARD_CHUNK)size=GV_CLIPBOARD_CHUNK;
        request.x=offset;request.data_bytes=size;struct gv_direct_reply reply;
        if(!gv_direct_clipboard_exchange(request,x->snapshot.data+offset,&reply,NULL))return false;
        offset+=size;
    }committed_token=x->token;
    if(export_retry.owner.token==x->token){export_retry.pending=false;export_retry.failures=0;}
    return true;
}
static bool skip_target(Atom atom,bool utf8)
{
    if(!gv_direct_valid_atom(atom))return true;
    char *name=XGetAtomName(clipboard_display,atom);if(!name)return true;
    static const char *blocked[]={"TARGETS","MULTIPLE","TIMESTAMP","TARGET_SIZES","SAVE_TARGETS","DELETE","INSERT_SELECTION","INSERT_PROPERTY",
        "PIXMAP","BITMAP","DRAWABLE","WINDOW","ATOM","COLORMAP","CURSOR","FONT","VISUALID"};
    bool skip=strlen(name)>=GV_CLIPBOARD_NAME;
    for(unsigned i=0;i<sizeof(blocked)/sizeof(*blocked);++i)if(!strcmp(name,blocked[i]))skip=true;
    if(utf8&&(!strcmp(name,"STRING")||!strcmp(name,"TEXT")||!strcmp(name,"COMPOUND_TEXT")))skip=true;
    XFree(name);return skip;
}
static bool required_target(const struct exporting *x,Atom target)
{
    for(unsigned i=0;i<x->save.required_count;++i)if(x->save.required[i]==target)return true;
    return false;
}
static void next_target(struct exporting *x)
{
    free_bytes(&x->current);x->type=None;x->format=0;x->incr=false;x->waiting=false;
    if(x->cancelled||x->token!=atomic_load(&active_token)){end_export(x);return;}
    while(x->index<x->count&&!required_target(x,x->targets[x->index])&&skip_target(x->targets[x->index],x->utf8))++x->index;
    if(x->index==x->count){bool saved=publish_export(x);
        if(x->save.request.requestor)finish_save(&x->save,saved&&handoff(x->token,x->owner));
        if(saved)end_export(x);else retry_export(x);return;}
    x->target=x->targets[x->index++];x->waiting=true;x->touched=monotonic();
    XConvertSelection(clipboard_display,clipboard_atom,x->target,reply_atom,x->window,CurrentTime);
}
static void finish_target(struct exporting *x)
{
    if(x->getting_targets) {
        if(x->type!=XA_ATOM||x->format!=32||x->current.size%4||x->current.size/4>GV_CLIPBOARD_TYPES){end_export(x);return;}
        x->count=x->current.size/4;
        Atom utf8=XInternAtom(clipboard_display,"UTF8_STRING",False);
        unsigned count=x->count;x->count=0;
        for(unsigned i=0;i<count;++i){uint32_t target;memcpy(&target,x->current.data+i*4,4);
            bool duplicate=false;for(unsigned j=0;j<x->count;++j)if(x->targets[j]==target)duplicate=true;
            if(!duplicate)x->targets[x->count++]=target;if(target==utf8)x->utf8=true;}
        for(unsigned i=0;i<x->save.required_count;++i) {
            Atom target=x->save.required[i];bool exists=false;
            for(unsigned j=0;j<x->count;++j)if(x->targets[j]==target)exists=true;
            if(!exists){if(x->count==GV_CLIPBOARD_TYPES){end_export(x);return;}x->targets[x->count++]=target;}
        }
        x->getting_targets=false;
    } else if(!x->cancelled) {
        char *target=XGetAtomName(clipboard_display,x->target),*type=XGetAtomName(clipboard_display,x->type);
        if(target&&type&&strlen(target)<GV_CLIPBOARD_NAME&&strlen(type)<GV_CLIPBOARD_NAME&&x->entries<GV_CLIPBOARD_TYPES) {
            struct gv_clipboard_entry entry={.format=x->format,.size=x->current.size};strcpy(entry.target,target);strcpy(entry.type,type);
            if(!append(&x->snapshot,&entry,sizeof(entry))||!append(&x->snapshot,x->current.data,x->current.size)) {
                XFree(target);XFree(type);retry_export(x);return;
            }
            else ++x->entries;
        } else if(required_target(x,x->target))x->cancelled=true;
        XFree(target);XFree(type);
    }
    next_target(x);
}
static void export_event(struct exporting *x,const XEvent *event)
{
    if(x->token!=atomic_load(&active_token)&&!x->cancelled)cancel_export(x);
    if(event->type==SelectionNotify) {
        if(!x->waiting||event->xselection.target!=x->target||event->xselection.selection!=clipboard_atom)return;
        x->waiting=false;
        if(event->xselection.property!=reply_atom){if(x->getting_targets||required_target(x,x->target))end_export(x);else next_target(x);return;}
    } else if(event->type!=PropertyNotify||event->xproperty.atom!=reply_atom||event->xproperty.state!=PropertyNewValue||!x->incr)return;
    x->touched=monotonic();struct bytes chunk={0};Atom type;unsigned format;
    size_t limit=x->getting_targets ? GV_CLIPBOARD_TYPES*4:GV_DIRECT_TRANSFER_LIMIT-x->snapshot.size;
    if(!read_property(x->window,reply_atom,&chunk,&type,&format,true,limit)){free_bytes(&chunk);end_export(x);return;}
    if(type==incr_atom&&!x->incr) {
        uint32_t lower=0;if(chunk.size==4)memcpy(&lower,chunk.data,4);
        if(format!=32||chunk.size!=4||lower>GV_DIRECT_TRANSFER_LIMIT){free_bytes(&chunk);end_export(x);return;}
        x->incr=true;free_bytes(&chunk);return;
    }
    if(!x->type){x->type=type;x->format=format;}
    bool valid=x->type==type&&x->format==format;
    if(!x->cancelled&&valid)valid=x->current.size<=limit&&chunk.size<=limit-x->current.size&&append(&x->current,chunk.data,chunk.size);
    bool finished=!x->incr||!chunk.size;free_bytes(&chunk);
    if(!valid){end_export(x);return;}if(finished)finish_target(x);
}
static void begin_export(struct work work)
{
    if(work.token!=atomic_load(&active_token))return;
    if(export_retry.owner.token!=work.token||export_retry.owner.window!=work.window)
        export_retry=(__typeof__(export_retry)){.owner=work};
    for(unsigned i=0;i<EXPORT_LIMIT;++i)if(exports[i].window)cancel_export(&exports[i]);
    struct exporting *x=available_export();
    if(!x){fprintf(stderr,"gv-direct: clipboard transfer limit reached\n");schedule_export_retry(work);return;}
    Window window=XCreateSimpleWindow(clipboard_display,DefaultRootWindow(clipboard_display),0,0,1,1,0,0,0);
    if(!window){schedule_export_retry(work);return;}
    *x=(struct exporting){.window=window,.owner=work.window,.token=work.token,.time=work.time,.target=targets_atom,.getting_targets=true,.waiting=true,.touched=monotonic()};
    uint32_t count=0;if(!append(&x->snapshot,&count,4)){retry_export(x);return;}
    atomic_store(&export_windows[x-exports],window);
    XSelectInput(clipboard_display,window,PropertyChangeMask);
    XConvertSelection(clipboard_display,clipboard_atom,targets_atom,reply_atom,window,CurrentTime);
}
static void retry_due_export(double now)
{
    if(!export_retry.pending)return;
    struct work owner=export_retry.owner;
    if(owner.token!=atomic_load(&active_token)||owner.token==committed_token){export_retry.pending=false;return;}
    if(now<export_retry.due)return;
    export_retry.pending=false;
    for(unsigned i=0;i<EXPORT_LIMIT;++i)
        if(exports[i].window&&!exports[i].cancelled&&exports[i].token==owner.token)return;
    XLockDisplay(clipboard_display);
    bool current=gv_direct_local_selection_owner(clipboard_atom)==owner.window&&
        gv_direct_window_exists(clipboard_display,owner.window);
    XUnlockDisplay(clipboard_display);
    if(current)begin_export(owner);
}
static bool load_native_targets(uint32_t *generation,struct gv_clipboard_name **names,unsigned *count)
{
    struct gv_direct_reply info;*names=NULL;*count=0;
    if(!native_info(&info)||!info.numbers[2])return false;
    *generation=info.value;*count=info.numbers[0];
    if(!*count)return true;
    *names=calloc(*count,sizeof(**names));if(!*names)return false;
    if(!gv_direct_clipboard_exchange((struct gv_direct_request){.operation=GV_DIRECT_CLIPBOARD_TYPES,.shared=*generation,
        .data_bytes=*count*sizeof(**names)},NULL,&info,*names)){free(*names);*names=NULL;return false;}
    for(unsigned i=0;i<*count;++i)if(!(*names)[i].name[0]||strnlen((*names)[i].name,GV_CLIPBOARD_NAME)==GV_CLIPBOARD_NAME){free(*names);*names=NULL;return false;}
    return true;
}
static bool load_native_data(uint32_t generation,unsigned index,struct bytes *data,Atom *type,unsigned *format)
{
    struct gv_direct_request request={.operation=GV_DIRECT_CLIPBOARD_READ,.shared=generation,.context=index};struct gv_direct_reply reply;
    if(!gv_direct_clipboard_exchange(request,NULL,&reply,NULL)||reply.value>GV_DIRECT_TRANSFER_LIMIT||
       (reply.numbers[0]!=8&&reply.numbers[0]!=16&&reply.numbers[0]!=32)||
       !reply.text[0]||strnlen(reply.text,sizeof(reply.text))==sizeof(reply.text))return false;
    size_t size=reply.value;*format=reply.numbers[0];if(size%(*format/8)||size>GV_DIRECT_TRANSFER_LIMIT-outgoing_bytes)return false;
    *type=XInternAtom(clipboard_display,reply.text,False);
    if(!reserve_bytes(data,size ? size:1))return false;data->size=size;
    for(size_t offset=0;offset<size;) {
        size_t count=size-offset;if(count>GV_CLIPBOARD_CHUNK)count=GV_CLIPBOARD_CHUNK;
        request.x=offset;request.data_bytes=count;
        if(!gv_direct_clipboard_exchange(request,NULL,&reply,data->data+offset)||reply.value!=size||reply.numbers[0]!=*format){free_bytes(data);return false;}
        offset+=count;
    }return true;
}
static void end_outgoing(struct outgoing *x)
{
    unsigned index=x-outgoing;atomic_store(&out_windows[index],0);atomic_store(&out_properties[index],0);
    outgoing_bytes-=x->data.size;free_bytes(&x->data);*x=(struct outgoing){0};
}
static bool send_data(Window window,Atom property,Atom type,unsigned format,struct bytes *data)
{
    if(data->size<=PROPERTY_CHUNK)return write_property(window,property,type,format,data->data,data->size);
    struct outgoing *x=NULL;
    for(unsigned i=0;i<OUT_LIMIT;++i) {
        if(outgoing[i].window==window&&outgoing[i].property==property)return false;
        if(!outgoing[i].window&&!x)x=&outgoing[i];
    }
    if(!x||data->size>GV_DIRECT_TRANSFER_LIMIT-outgoing_bytes)return false;
    *x=(struct outgoing){.window=window,.property=property,.type=type,.format=format,.touched=monotonic(),.data=*data};*data=(struct bytes){0};
    outgoing_bytes+=x->data.size;unsigned index=x-outgoing;
    atomic_store(&out_properties[index],property);atomic_store(&out_windows[index],window);
    uint32_t size=x->data.size;
    if(!write_property(window,property,incr_atom,32,&size,4)){end_outgoing(x);return false;}return true;
}
static void outgoing_deleted(struct outgoing *x)
{
    size_t size=x->data.size-x->offset;if(size>PROPERTY_CHUNK)size=PROPERTY_CHUNK;
    bool ok=write_property(x->window,x->property,x->type,x->format,x->data.data+x->offset,size);
    x->offset+=size;x->touched=monotonic();if(!ok||!size)end_outgoing(x);
}
static bool convert_target(const XSelectionRequestEvent *request,Atom target,Atom property,
                           uint32_t generation,const struct gv_clipboard_name *names,unsigned count)
{
    if(!gv_direct_valid_atom(property)||!gv_direct_valid_atom(target))return false;
    if(target==targets_atom) {
        uint32_t values[GV_CLIPBOARD_TYPES+4];unsigned n=0;
        for(unsigned i=0;i<count;++i)values[n++]=XInternAtom(clipboard_display,names[i].name,False);
        values[n++]=targets_atom;values[n++]=multiple_atom;values[n++]=timestamp_atom;values[n++]=save_atom;
        return write_property(request->requestor,property,XA_ATOM,32,values,n*4);
    }
    if(target==timestamp_atom) {
        uint32_t stamp=atomic_load(&native_timestamp);
        return write_property(request->requestor,property,XA_INTEGER,32,&stamp,4);
    }
    if(target==save_atom)return write_property(request->requestor,property,save_atom,8,NULL,0);
    char *name=XGetAtomName(clipboard_display,target);if(!name)return false;
    unsigned index=0;while(index<count&&strcmp(name,names[index].name))++index;XFree(name);if(index==count)return false;
    struct bytes data={0};Atom type;unsigned format;
    bool ok=load_native_data(generation,index,&data,&type,&format)&&send_data(request->requestor,property,type,format,&data);
    free_bytes(&data);return ok;
}
static void convert_native(struct work work)
{
    XSelectionRequestEvent request=work.event.xselectionrequest;
    struct gv_clipboard_name *names;uint32_t generation;unsigned count;
    if(!load_native_targets(&generation,&names,&count)){notify_selection(&request,None);return;}
    uint32_t now=(uint32_t)(uint64_t)(monotonic()*1000);
    if(!atomic_load(&native_owner)||generation!=work.token||
       (request.time&&((int32_t)((uint32_t)request.time-atomic_load(&native_timestamp))<0||
                      (int32_t)((uint32_t)request.time-now)>0))) {
        if(getenv("GVN_DIRECT_TRACE_INPUT"))fprintf(stderr,"gv-direct: clipboard conversion refused owner=%d generation=%u/%u request=%u acquired=%u now=%u\n",
            atomic_load(&native_owner),generation,work.token,(uint32_t)request.time,atomic_load(&native_timestamp),now);
        free(names);notify_selection(&request,None);return;
    }
    Atom property=request.property ? request.property:request.target;
    bool ok=false;
    if(request.target==multiple_atom) {
        struct bytes pairs={0};Atom type;unsigned format;
        if(request.property&&read_property(request.requestor,property,&pairs,&type,&format,false,GV_CLIPBOARD_TYPES*8)&&format==32&&
           (type==XA_ATOM||type==XInternAtom(clipboard_display,"ATOM_PAIR",False))&&pairs.size%8==0&&pairs.size<=GV_CLIPBOARD_TYPES*8) {
            uint32_t *words=(uint32_t *)pairs.data;
            for(size_t i=0;i<pairs.size/4;i+=2) {
                bool unique=words[i+1]&&words[i+1]!=property&&words[i]!=multiple_atom;
                for(size_t j=1;j<i&&unique;j+=2)if(words[j]==words[i+1])unique=false;
                if(!unique||!convert_target(&request,words[i],words[i+1],generation,names,count))words[i+1]=None;
            }
            ok=write_property(request.requestor,property,type,32,pairs.data,pairs.size);
        }free_bytes(&pairs);
    } else ok=convert_target(&request,request.target,property,generation,names,count);
    free(names);notify_selection(&request,ok ? property:None);
}
static bool manager_value(Window window,Atom target,Atom property)
{
    if(target==targets_atom) {
        uint32_t values[]={targets_atom,timestamp_atom,multiple_atom,save_atom};
        return write_property(window,property,XA_ATOM,32,values,sizeof(values));
    }
    if(target==timestamp_atom)return write_property(window,property,XA_INTEGER,32,&manager_timestamp,4);
    return false;
}
static bool collect_saved_targets(Window window,Atom property,struct saving *save)
{
    Atom type=None;int format;unsigned long count,after;unsigned char *data=NULL;
    XLockDisplay(clipboard_display);
    bool ok=gv_direct_window_exists(clipboard_display,window)&&
        XGetWindowProperty(clipboard_display,window,property,0,GV_CLIPBOARD_TYPES,False,AnyPropertyType,
                           &type,&format,&count,&after,&data)==Success;
    XUnlockDisplay(clipboard_display);
    unsigned initial=save->required_count;
    if(ok&&!type)save->automatic=true;
    else if(ok) {
        ok=type==XA_ATOM&&format==32&&!after&&count<=GV_CLIPBOARD_TYPES;
        for(unsigned long i=0;ok&&i<count;++i) {
            Atom target=((unsigned long *)data)[i];
            if(skip_target(target,false)){ok=false;break;}
            bool duplicate=false;for(unsigned j=0;j<save->required_count;++j)if(save->required[j]==target)duplicate=true;
            if(!duplicate){if(save->required_count==GV_CLIPBOARD_TYPES){ok=false;break;}save->required[save->required_count++]=target;}
        }
    }
    if(!ok)save->required_count=initial;
    XFree(data);return ok;
}
static void save_targets(struct work work,struct saving save)
{
    if(!atomic_load(&manager_window)){finish_save(&save,false);return;}
    /* A completed native snapshot is already independent of the source client.
     * Explicit lists are checked before acknowledging; unavailable targets fail. */
    if(atomic_load(&native_owner)) {
        struct gv_clipboard_name *names=NULL;unsigned count=0;uint32_t generation=0;
        struct gv_direct_reply info;bool ok=native_info(&info)&&info.numbers[1]&&
            load_native_targets(&generation,&names,&count);
        for(unsigned i=0;ok&&i<save.required_count;++i) {
            char *name=XGetAtomName(clipboard_display,save.required[i]);bool found=false;
            for(unsigned j=0;name&&j<count;++j)if(!strcmp(name,names[j].name))found=true;
            XFree(name);ok=found;
        }
        free(names);finish_save(&save,ok);return;
    }
    if(!work.token||work.token!=atomic_load(&active_token)){finish_save(&save,false);return;}
    Window owner=gv_direct_local_selection_owner(clipboard_atom);
    if(!owner){finish_save(&save,false);return;}
    struct exporting *existing=NULL;
    for(unsigned i=0;i<EXPORT_LIMIT;++i) {
        struct exporting *x=&exports[i];
        if(x->window&&x->token==work.token&&!x->cancelled) {
            if(x->save.request.requestor){finish_save(&save,false);return;}existing=x;
        }
    }
    if(!save.required_count&&save.automatic) {
        if(existing){existing->save=save;return;}
        if(committed_token==work.token){finish_save(&save,handoff(work.token,owner));return;}
    }
    struct exporting *slot=available_export();
    if(!slot){finish_save(&save,false);return;}
    Window window=XCreateSimpleWindow(clipboard_display,DefaultRootWindow(clipboard_display),0,0,1,1,0,0,0);
    if(!window){finish_save(&save,false);return;}
    if(existing)cancel_export(existing);
    *slot=(struct exporting){.window=window,.owner=owner,.token=work.token,.time=work.event.xselectionrequest.time,
        .save=save,.getting_targets=save.automatic,.touched=monotonic()};
    uint32_t count=0;if(!append(&slot->snapshot,&count,4)){end_export(slot);return;}
    atomic_store(&export_windows[slot-exports],window);XSelectInput(clipboard_display,window,PropertyChangeMask);
    if(save.automatic) {
        slot->target=targets_atom;slot->waiting=true;
        XConvertSelection(clipboard_display,clipboard_atom,targets_atom,reply_atom,window,CurrentTime);
    } else {
        slot->count=save.required_count;memcpy(slot->targets,save.required,save.required_count*sizeof(Atom));next_target(slot);
    }
}
static void convert_manager(struct work work)
{
    XSelectionRequestEvent request=work.event.xselectionrequest;
    uint32_t now=(uint32_t)(uint64_t)(monotonic()*1000);
    if(!atomic_load(&manager_window)||(request.time&&((int32_t)((uint32_t)request.time-manager_timestamp)<0||
                                                   (int32_t)((uint32_t)request.time-now)>0))) {
        notify_selection(&request,None);return;
    }
    Atom property=request.property ? request.property:request.target;
    struct saving save={.request=request};bool needed=false;
    if(request.target==multiple_atom) {
        struct bytes pairs={0};Atom type;unsigned format;
        bool valid=request.property&&read_property(request.requestor,property,&pairs,&type,&format,false,sizeof(save.pairs))&&format==32&&
            (type==XA_ATOM||type==XInternAtom(clipboard_display,"ATOM_PAIR",False))&&pairs.size%8==0&&pairs.size<=sizeof(save.pairs);
        if(!valid){free_bytes(&pairs);notify_selection(&request,None);return;}
        save.multiple=true;save.pair_type=type;save.pair_count=pairs.size/4;
        if(pairs.size)memcpy(save.pairs,pairs.data,pairs.size);free_bytes(&pairs);
        for(unsigned i=0;i<save.pair_count;i+=2) {
            Atom target=save.pairs[i],destination=save.pairs[i+1];
            bool ok=gv_direct_valid_atom(target)&&gv_direct_valid_atom(destination)&&destination!=property&&target!=multiple_atom;
            for(unsigned j=1;j<i&&ok;j+=2)if(save.pairs[j]==destination)ok=false;
            if(ok&&target==save_atom){ok=collect_saved_targets(request.requestor,destination,&save);if(ok)needed=true;}
            else if(ok)ok=manager_value(request.requestor,target,destination);
            if(!ok)save.pairs[i+1]=None;
        }
    } else if(request.target==save_atom)needed=collect_saved_targets(request.requestor,property,&save);
    else {bool ok=manager_value(request.requestor,request.target,property);notify_selection(&request,ok ? property:None);return;}
    if(needed)save_targets(work,save);
    else finish_save(&save,save.multiple);
}
static void *clipboard_worker(void *unused)
{
    (void)unused;
    for(;;) {
        struct work work={0},owner={0};bool have=false,refresh=false,destroy=false,have_owner=false;
        Window manager=0,failed_export[EXPORT_LIMIT]={0};
        __typeof__(failed_outgoing) failed_output={0};
        pthread_mutex_lock(&work_lock);
        if(stopping){pthread_mutex_unlock(&work_lock);break;}
        if(!work_count&&!owner_pending&&!refresh_pending&&!destroy_pending&&!retired_manager){struct timespec until;clock_gettime(CLOCK_REALTIME,&until);until.tv_nsec+=100000000;
            if(until.tv_nsec>=1000000000){++until.tv_sec;until.tv_nsec-=1000000000;}pthread_cond_timedwait(&work_ready,&work_lock,&until);}
        if(stopping){pthread_mutex_unlock(&work_lock);break;}
        owner=latest_owner;have_owner=owner_pending;owner_pending=false;
        refresh=refresh_pending;refresh_pending=false;destroy=destroy_pending;destroy_pending=false;
        manager=retired_manager;retired_manager=0;
        memcpy(failed_export,failed_exports,sizeof(failed_export));memset(failed_exports,0,sizeof(failed_exports));
        memcpy(failed_output,failed_outgoing,sizeof(failed_output));memset(failed_outgoing,0,sizeof(failed_outgoing));
        if(work_count){work=work_queue[work_head];work_head=(work_head+1)%WORK_LIMIT;--work_count;have=true;}
        pthread_mutex_unlock(&work_lock);
        for(unsigned i=0;i<EXPORT_LIMIT;++i)if(exports[i].window&&
            (exports[i].window==failed_export[i]||(manager&&exports[i].save.request.requestor)||
             (destroy&&!gv_direct_window_exists(clipboard_display,exports[i].window)))) {
            if(exports[i].window==failed_export[i])fprintf(stderr,"gv-direct: clipboard export cancelled after notification overflow\n");
            retry_export(&exports[i]);
        }
        for(unsigned i=0;i<OUT_LIMIT;++i)if(outgoing[i].window&&
            ((outgoing[i].window==failed_output[i].window&&outgoing[i].property==failed_output[i].property)||
             (destroy&&!gv_direct_window_exists(clipboard_display,outgoing[i].window)))) {
            if(outgoing[i].window==failed_output[i].window)fprintf(stderr,"gv-direct: clipboard incremental transfer cancelled after notification overflow\n");
            end_outgoing(&outgoing[i]);
        }
        if(manager||destroy) {
            XLockDisplay(clipboard_display);
            if(manager&&gv_direct_window_exists(clipboard_display,manager))XDestroyWindow(clipboard_display,manager);
            Window hidden=atomic_load(&native_window);
            if(hidden&&!gv_direct_window_exists(clipboard_display,hidden)){atomic_store(&native_window,0);atomic_store(&native_owner,false);}
            hidden=atomic_load(&manager_window);
            if(hidden&&!gv_direct_window_exists(clipboard_display,hidden))atomic_store(&manager_window,0);
            XUnlockDisplay(clipboard_display);
        }
        if(refresh)refresh_native();
        if(have_owner)begin_export(owner);
        if(have)switch(work.kind) {
        case W_OWNER:begin_export(work);break;
        case W_REFRESH:refresh_native();break;
        case W_CONVERT:convert_native(work);break;
        case W_MANAGER:convert_manager(work);break;
        case W_EVENT:
            for(unsigned i=0;i<EXPORT_LIMIT;++i)if(exports[i].window&&exports[i].window==
                (work.event.type==SelectionNotify ? work.event.xselection.requestor:work.event.xproperty.window)){export_event(&exports[i],&work.event);break;}
            if(work.event.type==PropertyNotify&&work.event.xproperty.state==PropertyDelete)
                for(unsigned i=0;i<OUT_LIMIT;++i)if(outgoing[i].window==work.event.xproperty.window&&outgoing[i].property==work.event.xproperty.atom){outgoing_deleted(&outgoing[i]);break;}
            break;
        case W_DESTROY:case W_MANAGER_LOST:break; /* Fixed control mailboxes above. */
        }
        double now=monotonic();
        for(unsigned i=0;i<EXPORT_LIMIT;++i)if(exports[i].window&&!exports[i].cancelled&&exports[i].token!=atomic_load(&active_token))cancel_export(&exports[i]);
        for(unsigned i=0;i<EXPORT_LIMIT;++i)if(exports[i].window&&now-exports[i].touched>5){fprintf(stderr,"gv-direct: clipboard owner timed out\n");retry_export(&exports[i]);}
        for(unsigned i=0;i<OUT_LIMIT;++i)if(outgoing[i].window&&now-outgoing[i].touched>5)end_outgoing(&outgoing[i]);
        retry_due_export(now);
    }return NULL;
}

/* The caller has marked the display closing and released every recursive
 * display lock before joining; a worker may currently be finishing an X call. */
void gv_direct_clipboard_close(void)
{
    if(!initialized)return;
    pthread_mutex_lock(&work_lock);stopping=true;pthread_cond_broadcast(&work_ready);pthread_mutex_unlock(&work_lock);
    pthread_join(worker_thread,NULL);
    for(unsigned i=0;i<EXPORT_LIMIT;++i)if(exports[i].window)end_export(&exports[i]);
    for(unsigned i=0;i<OUT_LIMIT;++i)if(outgoing[i].window)end_outgoing(&outgoing[i]);
    Window hidden[2]={atomic_exchange(&native_window,0),atomic_exchange(&manager_window,0)};
    for(unsigned i=0;i<2;++i)if(hidden[i]&&gv_direct_window_exists(clipboard_display,hidden[i]))
        XDestroyWindow(clipboard_display,hidden[i]);
    atomic_store(&native_owner,false);atomic_store(&active_token,0);atomic_store(&native_generation,0);atomic_store(&native_timestamp,0);
    committed_token=manager_timestamp=0;clipboard_display=NULL;
    export_retry=(__typeof__(export_retry)){0};
    pthread_mutex_lock(&work_lock);work_head=work_count=0;stopping=false;initialized=false;
    latest_owner=(struct work){0};owner_pending=refresh_pending=destroy_pending=false;retired_manager=0;
    memset(failed_exports,0,sizeof(failed_exports));memset(failed_outgoing,0,sizeof(failed_outgoing));
    pthread_mutex_unlock(&work_lock);
}
