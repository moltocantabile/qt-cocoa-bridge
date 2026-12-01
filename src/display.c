/* Process-local display bootstrap for the shipped Qt 4 X11 ABI. */
#define _GNU_SOURCE
#include <X11/Xlibint.h>
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/Xresource.h>
#include <X11/keysym.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "guest.h"
#include "keyboard-symbols.h"
#include "resource-id.h"

static char display_name[] = "qt-cocoa-native";
static char vendor[] = "Qt Cocoa Bridge";
static pthread_once_t display_once = PTHREAD_ONCE_INIT;
static pthread_once_t graphics_once = PTHREAD_ONCE_INIT;
static unsigned native_formats;
#include "display-state.h"
/* A slot can serve successive connections, but its offset never rewinds. Old
 * packets and delayed GL references therefore cannot alias a later resource.
 * Retained owners keep their slot until their public resources are destroyed. */
struct client_id_slot {
    struct gv_id_pool ids;
    _Atomic(Display *) display;
    _Atomic XID owner;
    bool reserved;
};
static struct client_id_slot client_id_slots[GV_XID_CLIENT_COUNT];
static struct client_id_slot *display_id_slot(Display *display)
{
    if(!display||display->resource_base<GV_XID_BASE||display->resource_base>GV_XID_LAST||
       display->resource_mask!=GV_XID_CLIENT_MASK||(display->resource_base&GV_XID_CLIENT_MASK))return NULL;
    struct client_id_slot *slot=&client_id_slots[(display->resource_base-GV_XID_BASE)>>GV_XID_CLIENT_BITS];
    return atomic_load_explicit(&slot->display,memory_order_acquire)==display ? slot:NULL;
}
static XID reserve_display_ids(Display *display,uint32_t count)
{
    struct client_id_slot *slot=display_id_slot(display);
    return slot ? gv_id_reserve_through(&slot->ids,count,display->resource_base|GV_XID_CLIENT_MASK):None;
}
XID gv_direct_alloc_id(Display *display) { return reserve_display_ids(display,1); }
XID gv_direct_client_id(Display *display)
{
    struct client_id_slot *slot=display_id_slot(display);
    return slot ? atomic_load_explicit(&slot->owner,memory_order_relaxed):None;
}
Display *gv_direct_server_display(void) { return &local_display; }
void gv_direct_hold_display(Display *display)
{ if(display)atomic_fetch_add_explicit(&client_state(display)->borrowers,1,memory_order_relaxed); }
void gv_direct_release_display(Display *display)
{ if(display)atomic_fetch_sub_explicit(&client_state(display)->borrowers,1,memory_order_release); }
bool gv_direct_display_live(Display *display)
{ return display&&atomic_load_explicit(&client_state(display)->online,memory_order_acquire); }
static Display *borrow_display(Display *display)
{ XLockDisplay(display);gv_direct_hold_display(display);XUnlockDisplay(display);return display; }
static void release_borrow(Display **display) { gv_direct_release_display(*display); }
/* The display gate protects these helpers against connection teardown. */
Window *gv_direct_motion_hint(Display *display) { return &client_state(display)->motion_hint; }
void gv_direct_reset_motion_hints(void)
{
    for(unsigned i=0;i<GV_XID_CLIENT_COUNT;++i){
        Display *display=atomic_load_explicit(&client_id_slots[i].display,memory_order_acquire);
        if(display)client_state(display)->motion_hint=None;
    }
}
Display *gv_direct_other_client(Display *closing)
{
    for(unsigned i=0;i<GV_XID_CLIENT_COUNT;++i){
        Display *display=atomic_load_explicit(&client_id_slots[i].display,memory_order_acquire);
        if(display&&display!=closing&&atomic_load(&client_state(display)->online))return display;
    }
    return NULL;
}
static XID allocate_resource_id(Display *display)
{
    return gv_direct_alloc_id(display);
}
static void allocate_resource_ids(Display *display,XID *ids,int count)
{
    if(count<=0)return;
    XID first=reserve_display_ids(display,(uint32_t)count);
    for(int i=0;i<count;++i)ids[i]=first ? first+(unsigned)i:None;
}
static const ScreenFormat pixmap_format_templates[]={
    {.depth=1,.bits_per_pixel=1,.scanline_pad=32},
    {.depth=4,.bits_per_pixel=8,.scanline_pad=32},
    {.depth=8,.bits_per_pixel=8,.scanline_pad=32},
    {.depth=24,.bits_per_pixel=32,.scanline_pad=32},
    {.depth=32,.bits_per_pixel=32,.scanline_pad=32}
};
static bool events_started;
static _Atomic(gv_direct_menu_input) menu_input;
static pthread_once_t request_gate_once=PTHREAD_ONCE_INIT;
static pthread_mutex_t request_gate;
static pthread_cond_t server_grab_ready=PTHREAD_COND_INITIALIZER;
static Display *server_grab_owner;
static _Thread_local unsigned request_locks, server_depth;
static _Thread_local struct gv_xrequest *current_request;
static _Thread_local Display *running_after,*draining_display;
static void flush_errors(Display *display);
static volatile sig_atomic_t display_forked;
static int display_fork_setup_error;
/* The workspace glibc exposes this public ABI as a compatibility symbol; its
 * nonshared link stub is not part of the local cross-compile SDK. */
static void display_fork_child(void) { display_forked=1; }
__attribute__((constructor)) static void initialize_process_ownership(void)
{
    int (*register_handler)(void (*)(void),void (*)(void),void (*)(void))=
        dlvsym(RTLD_NEXT,"pthread_atfork","GLIBC_2.2.5");
    display_fork_setup_error=register_handler ? register_handler(NULL,NULL,display_fork_child):ENOSYS;
}
static void require_display_process(void)
{
    if(display_fork_setup_error){
        static const char message[]="gv-direct: could not install native display process ownership guard\n";
        (void)write(STDERR_FILENO,message,sizeof(message)-1);_exit(71);
    }
    if(display_forked){
        /* A forked child has copied mutexes and server resource names, but no
         * reader/broker threads. Only async-signal-safe work is valid until exec. */
        static const char message[]="gv-direct: inherited native display used after fork; exec is required\n";
        (void)write(STDERR_FILENO,message,sizeof(message)-1);_exit(71);
    }
}
static void initialize_request_gate(void)
{
    pthread_mutexattr_t attributes;pthread_mutexattr_init(&attributes);
    pthread_mutexattr_settype(&attributes,PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&request_gate,&attributes);pthread_mutexattr_destroy(&attributes);
}

void XLockDisplay(Display *display)
{
    require_display_process();
    (void)display;pthread_once(&request_gate_once,initialize_request_gate);
    pthread_mutex_lock(&request_gate);++request_locks;
}

void XUnlockDisplay(Display *display)
{
    (void)display;
    if (request_locks) { --request_locks;pthread_mutex_unlock(&request_gate); }
}

void gv_direct_wait_server(Display *display)
{
    if(!display||client_state(display)->internal||server_depth)return;
    unsigned depth=request_locks;
    while(server_grab_owner&&server_grab_owner!=display){
        /* Cond-wait must hold exactly one level of the recursive gate. Other
         * threads of the owning connection remain able to process requests. */
        while(request_locks>1)XUnlockDisplay(display);
        pthread_cond_wait(&server_grab_ready,&request_gate);
        for(unsigned i=1;i<depth;++i)XLockDisplay(display);
    }
}
static void unlock_exchange(Display **display) { XUnlockDisplay(*display); }

void gv_direct_server_enter(void) { ++server_depth; }
void gv_direct_server_leave(unsigned *unused) { (void)unused;--server_depth; }

static int default_error_handler(Display *display, XErrorEvent *error)
{
    char message[256];XGetErrorText(display,error->error_code,message,sizeof(message));
    fprintf(stderr,"X Error: %s; request=%u resource=%#lx serial=%lu\n",
        message,error->request_code,error->resourceid,error->serial);
    exit(1);
}
static _Atomic(XErrorHandler) error_handler=default_error_handler;

XErrorHandler XSetErrorHandler(XErrorHandler handler)
{
    return atomic_exchange(&error_handler,handler ? handler:default_error_handler);
}

static void check_event_failure(Display *display)
{
    int failure=atomic_load(&client_state(display)->event_failure);if(!failure)return;
    /* Producers may hold window/input locks. Report the failed connection at
     * the next client boundary, never from inside a resource-lock callback. */
    static _Thread_local Display *reporting;
    if(reporting==display)_exit(71);
    reporting=display;
    fprintf(stderr,"gv-direct: client input/event delivery failed (%s); delivery cannot continue\n",strerror(failure));
    errno=failure;_XIOError(display);_exit(71);
}
static bool event_delivery_failed(Display *display)
{
    if(!display)return false;
    int failure=errno ? errno:ENOMEM;struct gv_display_state *state=client_state(display);
    pthread_mutex_lock(&state->event_lock);
    if(atomic_load(&state->online)&&!atomic_load(&state->event_failure)) {
        atomic_store(&state->event_failure,failure);
        if(!display->qlen&&!state->error_count){char byte=1;while(write(state->event_pipe[1],&byte,1)<0&&errno==EINTR){}}
        pthread_cond_broadcast(&state->event_ready);
    }
    pthread_mutex_unlock(&state->event_lock);return false;
}
void gv_direct_input_failed(Display *display,int failure)
{
    int saved=errno;errno=failure;event_delivery_failed(display);errno=saved;
}

void gv_direct_request_begin(struct gv_xrequest *request, Display *display, unsigned major, bool reply)
{
    if (!display||server_depth||(current_request&&current_request->display==display&&current_request->generation==atomic_load(&client_state(display)->generation))) return;
    XLockDisplay(display);gv_direct_hold_display(display);gv_direct_wait_server(display);
    check_event_failure(display);
    if(!gv_direct_display_live(display)&&!client_state(display)->closing){errno=EPIPE;_XIOError(display);}
    pthread_mutex_lock(&client_state(display)->event_lock);
    if(client_state(display)->error_count==ERROR_QUEUE_LIMIT){pthread_mutex_unlock(&client_state(display)->event_lock);flush_errors(display);pthread_mutex_lock(&client_state(display)->event_lock);}
    *request=(struct gv_xrequest){.display=display,.serial=++display->request,.generation=atomic_load(&client_state(display)->generation),
        .previous=current_request,.major=major,.active=true,.reply=reply};
    pthread_mutex_unlock(&client_state(display)->event_lock);current_request=request;
}

void gv_direct_request_end(struct gv_xrequest *request)
{
    Display *display=request->display;
    if (!request->active) return;
    if(request->generation!=atomic_load(&client_state(display)->generation)){
        current_request=request->previous;XUnlockDisplay(request->display);gv_direct_release_display(display);return;
    }
    gv_direct_input_settle(request->display);
    if(request->generation!=atomic_load(&client_state(display)->generation)){
        current_request=request->previous;XUnlockDisplay(request->display);gv_direct_release_display(display);return;
    }
    check_event_failure(display);
    pthread_mutex_lock(&client_state(display)->event_lock);
    if(request->serial>request->display->last_request_read)
        request->display->last_request_read=request->serial;
    bool full=client_state(display)->error_count==ERROR_QUEUE_LIMIT;
    pthread_mutex_unlock(&client_state(display)->event_lock);current_request=request->previous;
    if (request->reply || full) flush_errors(request->display);
    if (request->generation==atomic_load(&client_state(display)->generation)&&client_state(display)->after_function && running_after!=display) {
        Display *previous_after=running_after;running_after=display;client_state(display)->after_function(display);running_after=previous_after;
    }
    XUnlockDisplay(request->display);gv_direct_release_display(display);
}

void gv_direct_request_minor(struct gv_xrequest *request,unsigned minor)
{
    if(request->active)request->minor=minor;
}

static bool enqueue_xerror(Display *display,unsigned code,unsigned major,unsigned minor,unsigned long serial,XID resource)
{
    pthread_mutex_lock(&client_state(display)->event_lock);
    if(client_state(display)->error_count==ERROR_QUEUE_LIMIT){pthread_mutex_unlock(&client_state(display)->event_lock);return false;}
    client_state(display)->errors[(client_state(display)->error_head+client_state(display)->error_count)%ERROR_QUEUE_LIMIT]=(XErrorEvent){.type=0,.display=display,
        .serial=serial,.error_code=code,.request_code=major,.minor_code=minor,.resourceid=resource};
    if(!client_state(display)->error_count++&&!display->qlen){char byte=1;while(write(client_state(display)->event_pipe[1],&byte,1)<0&&errno==EINTR){}}
    pthread_cond_broadcast(&client_state(display)->event_ready);pthread_mutex_unlock(&client_state(display)->event_lock);return true;
}
int gv_direct_xerror(Display *display,unsigned code,XID resource)
{
    if(!current_request||current_request->display!=display||current_request->generation!=atomic_load(&client_state(display)->generation)||current_request->error||server_depth)return 0;
    current_request->error=true;
    if(client_state(display)->internal){
        fprintf(stderr,"gv-direct: service X error %u request %u resource %#lx\n",code,current_request->major,resource);return 0;
    }
    enqueue_xerror(display,code,current_request->major,current_request->minor,current_request->serial,resource);
    return 0;
}
void gv_direct_async_error(Display *display,unsigned code,unsigned major,unsigned long serial,XID resource)
{
    /* Native input recovery has no current X request. Keep delivery asynchronous
     * so user handlers never run under the window/input resource locks. */
    if(!display||client_state(display)->internal){
        fprintf(stderr,"gv-direct: service asynchronous X error %u request %u serial %lu resource %#lx\n",code,major,serial,resource);return;
    }
    if(!enqueue_xerror(display,code,major,0,serial,resource))
        fprintf(stderr,"gv-direct: asynchronous X error %u request %u serial %lu; error queue full\n",code,major,serial);
}

static void flush_errors(Display *display)
{
    Display *borrow __attribute__((cleanup(release_borrow)))=borrow_display(display);
    check_event_failure(display);
    if (draining_display==display) return;
    Display *previous_draining=draining_display;draining_display=display;
    XLockDisplay(display);
    for (;;) {
        pthread_mutex_lock(&client_state(display)->event_lock);
        if (!client_state(display)->error_count) { pthread_mutex_unlock(&client_state(display)->event_lock);break; }
        XErrorEvent event=client_state(display)->errors[client_state(display)->error_head];client_state(display)->error_head=(client_state(display)->error_head+1)%ERROR_QUEUE_LIMIT;
        if (!--client_state(display)->error_count && !display->qlen) {
            char byte;while(read(client_state(display)->event_pipe[0],&byte,1)<0 && errno==EINTR) {}
        }
        pthread_mutex_unlock(&client_state(display)->event_lock);
        /* A handler may issue its own requests. Do not accidentally fold those
         * into the synchronous caller that is dispatching this older error. */
        struct gv_xrequest *outer=current_request;current_request=NULL;
        atomic_load(&error_handler)(display,&event);
        current_request=outer;
    }
    XUnlockDisplay(display);draining_display=previous_draining;
}

static int synchronized_after(Display *display) { return XSync(display,False); }
int (*XSetAfterFunction(Display *display, int (*procedure)(Display *)))(Display *)
{
    XLockDisplay(display);int (*previous)(Display *)=client_state(display)->after_function;client_state(display)->after_function=procedure;
    XUnlockDisplay(display);return previous;
}
int (*XSynchronize(Display *display, Bool enabled))(Display *)
{
    return XSetAfterFunction(display,enabled ? synchronized_after:NULL);
}
static pthread_mutex_t atom_lock = PTHREAD_MUTEX_INITIALIZER;
static char **atoms;
static size_t atom_count;
static pthread_mutex_t extension_lock = PTHREAD_MUTEX_INITIALIZER;
static const char *const predefined_atoms[] = {
#include "predefined-atoms.inc"
};

static const Visual visual_templates[] = {{
    .visualid = 2,
    .class = TrueColor,
    .red_mask = 0xff0000,
    .green_mask = 0x00ff00,
    .blue_mask = 0x0000ff,
    .bits_per_rgb = 8,
    .map_entries = 256,
}, {
    .visualid = 4,
    .class = TrueColor,
    .red_mask = 0xff0000,
    .green_mask = 0x00ff00,
    .blue_mask = 0x0000ff,
    .bits_per_rgb = 8,
    .map_entries = 256,
}};
static const Depth depth_templates[] = {{.depth=24,.nvisuals=2},
    {.depth=1},{.depth=4},{.depth=8},{.depth=32}};
static const Screen screen_template = {
    .root = 0x80,
    .width = 1280,
    .height = 800,
    .mwidth = 339,
    .mheight = 212,
    .ndepths = sizeof(depth_templates)/sizeof(*depth_templates),
    .root_depth = 24,
    .cmap = 3,
    .white_pixel = 0xffffff,
};

static bool start_events(void);

static void default_io_exit(Display *display,void *data)
{ (void)display;(void)data;exit(1); }
static void initialize_display_state(struct gv_display_state *client)
{
    client->keyboard_map_valid=false;
    Screen geometry=local_connection.screen;
    memcpy(client->visuals,visual_templates,sizeof(visual_templates));
    memcpy(client->depths,depth_templates,sizeof(depth_templates));
    memcpy(client->pixmap_formats,pixmap_format_templates,sizeof(pixmap_format_templates));
    client->depths[0].visuals=client->visuals;
    client->screen=screen_template;client->screen.display=&client->display;
    client->screen.depths=client->depths;client->screen.root_visual=client->visuals;
    if(geometry.width&&geometry.height){
        client->screen.width=geometry.width;client->screen.height=geometry.height;
        client->screen.mwidth=geometry.mwidth;client->screen.mheight=geometry.mheight;
    }
    client->display = (Display){
        .free_funcs = &client->free_functions,
        .exit_handler = default_io_exit,
        .flags = XlibDisplayNoXkb,
        .resource_base = GV_XID_BASE,
        .resource_mask = GV_XID_CLIENT_MASK,
        .resource_alloc = allocate_resource_id,
        .idlist_alloc = allocate_resource_ids,
        .fd = -1,
        .proto_major_version = 11,
        .vendor = vendor,
        .byte_order = LSBFirst,
        .bitmap_unit = 32,
        .bitmap_pad = 32,
        .bitmap_bit_order = LSBFirst,
        .display_name = display_name,
        .nscreens = 1,
        .screens = &client->screen,
        .min_keycode = 8,
        .max_keycode = 255,
        .max_request_size = 65535,
        .nformats = sizeof(pixmap_format_templates)/sizeof(*pixmap_format_templates),
        .pixmap_format = client->pixmap_formats,
    };
}
static void initialize_display(void) { initialize_display_state(&local_connection); }

static int64_t transport_milliseconds(void)
{
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC,&now))return -1;
    return (int64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}
static int transport_remaining(int64_t deadline)
{
    int64_t now=transport_milliseconds();
    if(now<0)return 0;
    if(now>=deadline){errno=ETIMEDOUT;return 0;}
    return (int)(deadline-now);
}
static bool transport_wait(int socket_fd,short events,int64_t deadline)
{
    for(;;) {
        int remaining=transport_remaining(deadline);if(!remaining)return false;
        struct pollfd ready={.fd=socket_fd,.events=events};
        int result=poll(&ready,1,remaining);
        if(result<0&&errno==EINTR)continue;
        if(!result)errno=ETIMEDOUT;
        if(result>0&&(ready.revents&POLLNVAL)){errno=EBADF;return false;}
        return result>0;
    }
}
static bool send_bytes(int socket_fd, const void *buffer, size_t size,int64_t deadline)
{
    const unsigned char *bytes = buffer;
    while (size) {
        if(deadline&&!transport_remaining(deadline))return false;
        ssize_t count = send(socket_fd, bytes, size, MSG_NOSIGNAL|(deadline ? MSG_DONTWAIT:0));
        if (count < 0 && errno == EINTR)
            continue;
        if(count<0&&deadline&&(errno==EAGAIN||errno==EWOULDBLOCK)) {
            if(!transport_wait(socket_fd,POLLOUT,deadline))return false;
            continue;
        }
        if (count <= 0)
            return false;
        bytes += count;
        size -= (size_t) count;
    }
    return true;
}

static bool receive_bytes(int socket_fd, void *buffer, size_t size,int64_t deadline)
{
    unsigned char *bytes = buffer;
    while (size) {
        if(deadline&&!transport_remaining(deadline))return false;
        ssize_t count = recv(socket_fd, bytes, size, deadline ? MSG_DONTWAIT:0);
        if (count < 0 && errno == EINTR)
            continue;
        if(count<0&&deadline&&(errno==EAGAIN||errno==EWOULDBLOCK)) {
            if(!transport_wait(socket_fd,POLLIN,deadline))return false;
            continue;
        }
        if (count <= 0)
            return false;
        bytes += count;
        size -= (size_t) count;
    }
    return true;
}

static int connect_host(int64_t deadline)
{
    const char *path = getenv("GVN_DIRECT_SOCKET");
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (!path || strlen(path) >= sizeof(address.sun_path))
        return -1;
    strcpy(address.sun_path, path);
    int socket_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | (deadline ? SOCK_NONBLOCK:0), 0);
    if (socket_fd < 0)
        return -1;
    struct timeval timeout = {.tv_sec = 3};
    setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (connect(socket_fd, (struct sockaddr *) &address, sizeof(address)) < 0) {
        int error=0;socklen_t size=sizeof(error);
        if(!deadline||errno!=EINPROGRESS||!transport_wait(socket_fd,POLLOUT,deadline)||
           getsockopt(socket_fd,SOL_SOCKET,SO_ERROR,&error,&size)||error) {
            close(socket_fd);return -1;
        }
    }
    /* Subsequent ordinary commands on this thread retain blocking semantics. */
    if(deadline&&fcntl(socket_fd,F_SETFL,0)<0) {
        close(socket_fd);return -1;
    }
    return socket_fd;
}

static bool exchange_on(int socket_fd, struct gv_direct_request request,
                        const void *payload, size_t size, struct gv_direct_reply *reply,int64_t deadline)
{
    request.magic = GV_DIRECT_MAGIC;
    request.version = GV_DIRECT_VERSION;
    return send_bytes(socket_fd, &request, sizeof(request),deadline) &&
           send_bytes(socket_fd, payload, size,deadline) &&
           receive_bytes(socket_fd, reply, sizeof(*reply),deadline) &&
           reply->magic == GV_DIRECT_MAGIC && reply->version == GV_DIRECT_VERSION &&
           reply->success <= 1;
}

static _Noreturn void display_io_failure(Display *display,const char *reason)
{
    XLockDisplay(display);
    static bool reporting;
    if(reporting)_exit(71);
    reporting=true;
    fprintf(stderr,"gv-direct: native display connection lost: %s; request will not be replayed\n",reason);
    if(!display||client_state(display)->internal||!gv_direct_display_live(display)){
        display=NULL;
        for(unsigned i=0;i<GV_XID_CLIENT_COUNT;++i){
            Display *candidate=atomic_load_explicit(&client_id_slots[i].display,memory_order_acquire);
            if(candidate&&!client_state(candidate)->internal&&gv_direct_display_live(candidate)){display=candidate;break;}
        }
    }
    if(display){errno=EPIPE;_XIOError(display);}
    _exit(71);
}
void gv_direct_lifecycle_failure(Display *display,const char *reason)
{ display_io_failure(display,reason); }

static pthread_key_t connection_key;
static pthread_once_t connection_once = PTHREAD_ONCE_INIT;
static _Thread_local int command_socket = -1;
static _Thread_local pid_t command_owner;

static void close_connection(void *value)
{
    close((int)(intptr_t) value - 1);
    command_socket = -1;
}

static void initialize_connection_key(void)
{
    if (pthread_key_create(&connection_key, close_connection))
        gv_direct_unimplemented("display connection cleanup");
}

static bool exchange_thread_output(Display *source,struct gv_direct_request request,const void *payload,size_t size,
                                   struct gv_direct_reply *reply,void *output,size_t output_size)
{
    bool clipboard=request.operation>=GV_DIRECT_CLIPBOARD_INFO&&request.operation<=GV_DIRECT_CLIPBOARD_WRITE;
    int64_t deadline=0;
    if(clipboard) {
        deadline=transport_milliseconds();if(deadline<0)return false;
        deadline+=3000;
    }
    pid_t process = getpid();
    pthread_once(&connection_once, initialize_connection_key);
    if (command_owner != process) {
        if (command_socket >= 0)
            close(command_socket);
        command_socket = -1;
        pthread_setspecific(connection_key, NULL);
        command_owner = process;
    }
    if (command_socket < 0) {
        command_socket = connect_host(deadline);
        if (command_socket >= 0 && pthread_setspecific(connection_key, (void *)(intptr_t)(command_socket + 1))) {
            close(command_socket);
            command_socket = -1;
        }
    }
    if (command_socket < 0) {
        if(clipboard)fprintf(stderr,"gv-direct: clipboard channel unavailable; conversion failed without replay\n");
        else if(events_started)display_io_failure(source,"command channel unavailable");
        return false;
    }
    bool success = exchange_on(command_socket, request, payload, size, reply,deadline);
    /* A complete failure reply is an operation result, not a broken stream.
     * No output payload follows it; the same connection remains usable. */
    if(success&&!reply->success)return false;
    if(success&&request.operation==GV_DIRECT_KEY_RESOLVE) {
        void **text=output;*text=NULL;
        if(reply->value>GV_KEY_TEXT_BYTES||(reply->numbers[0]!=0&&reply->numbers[0]!=1))success=false;
        else if(reply->value) {
            *text=malloc(reply->value);
            success=*text&&receive_bytes(command_socket,*text,reply->value,deadline);
            if(!success){free(*text);*text=NULL;}
        }
    } else if (success && output_size)
        success = receive_bytes(command_socket, output, output_size,deadline);
    if (!success) {
        // Never replay a partially completed request, especially a UI action.
        close(command_socket);
        command_socket = -1;
        pthread_setspecific(connection_key, NULL);
        if(clipboard)fprintf(stderr,"gv-direct: clipboard reply incomplete or timed out; conversion failed without replay\n");
        else if(events_started)display_io_failure(source,"incomplete or invalid command reply");
    }
    return success;
}
static bool exchange_output(struct gv_direct_request request,const void *payload,size_t size,
                            struct gv_direct_reply *reply,void *output,size_t output_size)
{
    Display *source=current_request ? current_request->display:gv_direct_current_gl_display();
    Display *gate __attribute__((cleanup(unlock_exchange)))=source;XLockDisplay(source);gv_direct_wait_server(source);
    return exchange_thread_output(source,request,payload,size,reply,output,output_size);
}

static bool exchange(struct gv_direct_request request, const void *payload, size_t size,
                     struct gv_direct_reply *reply)
{
    return exchange_output(request, payload, size, reply, NULL, 0);
}

bool gv_direct_read_pixels(struct gv_direct_request request, void *pixels, struct gv_direct_reply *reply)
{
    return exchange_output(request, NULL, 0, reply, pixels, request.data_bytes);
}
bool gv_direct_texture_residency(struct gv_direct_request request,const void *names,void *residences,
                                struct gv_direct_reply *reply)
{
    return exchange_output(request,names,request.data_bytes,reply,residences,request.width);
}

bool gv_direct_key_exchange(struct gv_direct_request request,struct gv_direct_reply *reply,void **text)
{
    *text=NULL;
    return exchange_output(request,NULL,0,reply,text,0);
}

static int publish_menu(const struct gv_direct_menu_item *items, uint32_t count)
{
    if (count > GV_DIRECT_MENU_LIMIT || (count && !items))
        return 0;
    uint32_t size = count * sizeof(*items);
    struct gv_direct_reply reply;
    return exchange((struct gv_direct_request){.operation = GV_DIRECT_MENU_UPDATE, .data_bytes = size},
                    items, size, &reply);
}

typedef bool (*qt_clipboard_preparer)(bool (*)(Display *),bool (*)(Display *,XEvent *));
typedef void (*qt_line_paster)(void *,int,void (*)(void *,int),const void **);
static _Atomic(qt_clipboard_preparer) prepare_qt_clipboard;
static _Atomic(qt_line_paster) paste_qt_line;
static _Thread_local const void *paste_clipboard_snapshot;
static pthread_once_t clipboard_reader_once=PTHREAD_ONCE_INIT;
static const void *(*original_clipboard_reader)(const void *,int);
static void (*original_line_paste)(void *,int);
extern bool gv_direct_qt_mime_reading(void);
extern void gv_direct_qt_mime_set_idle(void (*callback)(void));
static void initialize_clipboard_reader(void)
{
    original_clipboard_reader=dlsym(RTLD_NEXT,"_ZNK10QClipboard8mimeDataENS_4ModeE");
    if(!original_clipboard_reader)gv_direct_unimplemented("QClipboard::mimeData");
    original_line_paste=dlsym(RTLD_NEXT,"_ZN12QLineControl5pasteEN10QClipboard4ModeE");
    if(!original_line_paste)gv_direct_unimplemented("QLineControl::paste");
}
static Bool clipboard_clear_event(Display *display,XEvent *event,XPointer atom)
{
    (void)display;
    return event->type==SelectionClear&&event->xselectionclear.selection==(Atom)(uintptr_t)atom;
}
static bool take_clipboard_clear(Display *display,XEvent *event)
{
    Atom atom=XInternAtom(display,"CLIPBOARD",False);
    return XCheckIfEvent(display,event,clipboard_clear_event,(XPointer)(uintptr_t)atom)!=False;
}
const void *qt_clipboard_mime_data(const void *,int) __asm__("_ZNK10QClipboard8mimeDataENS_4ModeE");
const void *qt_clipboard_mime_data(const void *clipboard,int mode)
{
    pthread_once(&clipboard_reader_once,initialize_clipboard_reader);
    if(mode==0&&paste_clipboard_snapshot) {
        const void *snapshot=paste_clipboard_snapshot;paste_clipboard_snapshot=NULL;return snapshot;
    }
    qt_clipboard_preparer prepare=atomic_load(&prepare_qt_clipboard);
    static _Thread_local bool preparing;
    if(mode==0&&prepare&&!preparing&&!gv_direct_qt_mime_reading()) {
        /* The native dispatcher and XSync retain their normal event ordering.
         * A failed clipboard read returns Qt's empty result instead
         * of falling back to a cached value whose ownership is unknown. */
        if(request_locks){fprintf(stderr,"gv-direct: clipboard read refused inside an X request\n");return NULL;}
        preparing=true;bool valid=prepare(gv_direct_clipboard_prepare_read,take_clipboard_clear);preparing=false;
        if(!valid){fprintf(stderr,"gv-direct: clipboard freshness unavailable; read refused\n");return NULL;}
    }
    return original_clipboard_reader(clipboard,mode);
}
void qt_line_paste(void *,int) __asm__("_ZN12QLineControl5pasteEN10QClipboard4ModeE");
void qt_line_paste(void *control,int mode)
{
    pthread_once(&clipboard_reader_once,initialize_clipboard_reader);
    qt_line_paster paste=atomic_load(&paste_qt_line);
    if(mode==0&&atomic_load(&prepare_qt_clipboard)) {
        if(paste)paste(control,mode,original_line_paste,&paste_clipboard_snapshot);
        else fprintf(stderr,"gv-direct: Qt line paste integration unavailable; paste refused\n");
        return;
    }
    original_line_paste(control,mode);
}

int qt_application_exec(void) __asm__("_ZN12QApplication4execEv");
int qt_application_exec(void)
{
    int (*execute)(void) = dlsym(RTLD_NEXT, "_ZN12QApplication4execEv");
    if (!execute)
        gv_direct_unimplemented("QApplication::exec");
    // Only the Qt application loads this companion. Non-Qt command-line tools
    // inherit the display provider without loading Qt.
    void *module = dlopen("qt-appearance.so", RTLD_NOW | RTLD_LOCAL);
    gv_direct_menu_input (*install)(gv_direct_menu_publish) =
        module ? dlsym(module, "gv_direct_install_appearance") : NULL;
    if (install)
        atomic_store(&menu_input, install(publish_menu));
    else
        fprintf(stderr, "gv-direct: Qt appearance could not start: %s\n", dlerror());
    atomic_store(&paste_qt_line,module ? dlsym(module,"gv_direct_paste_qt_line"):NULL);
    atomic_store(&prepare_qt_clipboard,module ? dlsym(module,"gv_direct_prepare_qt_clipboard"):NULL);
    void (*configure_mime)(bool (*)(void))=module ? dlsym(module,"gv_direct_configure_mime_reading"):NULL;
    if(configure_mime)configure_mime(gv_direct_qt_mime_reading);
    gv_direct_qt_mime_set_idle(module ? dlsym(module,"gv_direct_qt_mime_idle"):NULL);
    int result = execute();
    gv_direct_qt_mime_set_idle(NULL);
    atomic_store(&prepare_qt_clipboard,NULL);
    atomic_store(&paste_qt_line,NULL);
    atomic_store(&menu_input, NULL);
    return result;
}

#include "native-events.h"

static bool start_events(void)
{
    int socket_fd = connect_host(0);
    if (socket_fd < 0)
        return false;
    struct gv_direct_reply reply;
    struct timeval timeout = {0};
    if (!exchange_on(socket_fd, (struct gv_direct_request){.operation = GV_DIRECT_EVENTS},
                       NULL, 0, &reply,0)||!reply.success) {
        close(socket_fd);
        return false;
    }
    if (reply.numbers[0] > 0 && reply.numbers[0] <= 65535 &&
        reply.numbers[1] > 0 && reply.numbers[1] <= 65535) {
        local_connection.screen.width = (int) reply.numbers[0];
        local_connection.screen.height = (int) reply.numbers[1];
        local_connection.screen.mwidth = local_connection.screen.width * 254 / 960;
        local_connection.screen.mheight = local_connection.screen.height * 254 / 960;
    }
    struct gv_direct_input_snapshot initial;
    memcpy(&initial,reply.text,sizeof(initial));gv_direct_initialize_input(&initial);
    if (setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout))) {
        close(socket_fd);
        return false;
    }
    return start_event_workers(socket_fd);
}

bool gv_direct_exchange_gl(struct gv_direct_request request, const struct gv_gl_call *calls,
                          struct gv_direct_reply *reply)
{
    return exchange(request, calls, request.calls * sizeof(*calls), reply);
}

bool gv_direct_exchange(struct gv_direct_request request, struct gv_direct_reply *reply)
{
    return exchange(request, NULL, 0, reply);
}

bool gv_direct_clipboard_exchange(struct gv_direct_request request,const void *payload,
                                  struct gv_direct_reply *reply,void *output)
{
    if(request.data_bytes>GV_CLIPBOARD_CHUNK)return false;
    bool write=request.operation==GV_DIRECT_CLIPBOARD_WRITE;
    if(!request_locks) {
        /* Broker-owned buffers and generation-tagged pasteboard messages do
         * not mutate X resources. A slow external provider must not hold the
         * display gate while this worker waits on its own command channel.
         * Callers already holding X locks retain their normal serialization. */
        XLockDisplay(NULL);gv_direct_wait_server(NULL);XUnlockDisplay(NULL);
        return exchange_thread_output(NULL,request,write ? payload:NULL,write ? request.data_bytes:0,
                                      reply,output,output ? request.data_bytes:0);
    }
    return exchange_output(request,write ? payload:NULL,write ? request.data_bytes:0,
                           reply,output,output ? request.data_bytes:0);
}

bool gv_direct_exchange_wm(struct gv_direct_request request, const struct gv_direct_wm *state,
                          struct gv_direct_reply *reply)
{
    request.operation = GV_DIRECT_WM;
    request.data_bytes = sizeof(*state);
    return exchange(request, state, sizeof(*state), reply);
}

bool gv_direct_exchange_shape(struct gv_direct_request request,const void *payload,struct gv_direct_reply *reply)
{
    return exchange(request,payload,request.data_bytes,reply);
}
bool gv_direct_cursor_exchange(struct gv_direct_request request,const void *payload,struct gv_direct_reply *reply)
{
    if(request.data_bytes>GV_CURSOR_DIM*GV_CURSOR_DIM*4)return false;
    return exchange(request,payload,request.data_bytes,reply);
}

bool gv_direct_exchange_pixels(struct gv_direct_request request, const unsigned char *pixels,
                              struct gv_direct_reply *reply)
{
    if (request.pixel_width>16384 || request.pixel_height>16384 ||
        (uint64_t)request.pixel_width*request.pixel_height>GV_DIRECT_TRANSFER_LIMIT/4)
        return false;
    return exchange(request, pixels, (size_t) request.pixel_width * request.pixel_height * 4, reply);
}

bool gv_direct_exchange_texture(struct gv_direct_request request, const void *message,
                               struct gv_direct_reply *reply)
{
    return exchange(request, message, sizeof(struct gv_gl_call) + request.data_bytes, reply);
}

bool gv_direct_exchange_scene(const void *payload,size_t bytes,struct gv_direct_reply *reply)
{
    if (!payload || bytes<sizeof(struct gv_direct_raster_scene) || bytes>GV_DIRECT_TRANSFER_LIMIT) return false;
    struct gv_direct_request request={.operation=GV_DIRECT_RASTER_SCENE,.data_bytes=bytes};
    return exchange(request,payload,bytes,reply);
}

bool gv_direct_exchange_layout(const void *payload,size_t bytes,struct gv_direct_reply *reply)
{
    if (!payload || bytes<sizeof(struct gv_direct_layout) || bytes>GV_DIRECT_TRANSFER_LIMIT) return false;
    struct gv_direct_request request={.operation=GV_DIRECT_LAYOUT,.data_bytes=bytes};
    return exchange(request,payload,bytes,reply);
}

static void probe_graphics(void)
{
    struct gv_direct_reply reply;
    if (gv_direct_exchange((struct gv_direct_request){.operation = GV_DIRECT_PROBE}, &reply))
        native_formats = reply.value;
    fprintf(stderr, "gv-direct: host OpenGL formats=%#x\n", native_formats);
}

unsigned gv_direct_graphics_formats(void)
{
    pthread_once(&graphics_once, probe_graphics);
    return native_formats;
}

char *XDisplayName(const char *name)
{
    return name && *name ? (char *) name : display_name;
}

int XConnectionNumber(Display *display)
{
    return ConnectionNumber(display);
}

long XMaxRequestSize(Display *display)
{
    return display ? display->max_request_size : 0;
}

long XExtendedMaxRequestSize(Display *display)
{
    (void)display;
    return 0; /* BIG-REQUESTS is not advertised by this process-local display. */
}

static pthread_once_t error_database_once=PTHREAD_ONCE_INIT;
static XrmDatabase error_database;
static void load_error_database(void)
{
    XrmInitialize();
    error_database=XrmGetFileDatabase("/usr/share/X11/XErrorDB");
}

int XGetErrorDatabaseText(Display *display, const char *name, const char *type,
                           const char *fallback, char *buffer, int capacity)
{
    (void)display;
    if (!buffer || capacity<=0) return 0;
    const char *text=fallback ? fallback : "";
    size_t length=strlen(text);
    pthread_once(&error_database_once,load_error_database);
    if (error_database && name && type) {
        size_t a=strnlen(name,65536),b=strnlen(type,65536);
        if (a+b<65536) {
            char *key=malloc(a+b+2);
            if (key) {
                memcpy(key,name,a);key[a]='.';memcpy(key+a+1,type,b);key[a+b+1]=0;
                XrmValue value;char *representation=NULL;
                if (XrmGetResource(error_database,key,key,&representation,&value) && value.addr) {
                    text=value.addr;length=strnlen(value.addr,value.size);
                }
                free(key);
            }
        }
    }
    size_t copied=length<(size_t)capacity-1 ? length:(size_t)capacity-1;
    memcpy(buffer,text,copied);buffer[copied]=0;return 0;
}

int XGetErrorText(Display *display, int code, char *buffer, int capacity)
{
    static const char *const descriptions[]={"Success","BadRequest (invalid request code)",
        "BadValue (integer parameter out of range)","BadWindow (invalid Window parameter)",
        "BadPixmap (invalid Pixmap parameter)","BadAtom (invalid Atom parameter)",
        "BadCursor (invalid Cursor parameter)","BadFont (invalid Font parameter)",
        "BadMatch (invalid parameter attributes)","BadDrawable (invalid Pixmap or Window parameter)",
        "BadAccess (attempt to access private resource denied)","BadAlloc (insufficient resources)",
        "BadColor (invalid Colormap parameter)","BadGC (invalid GC parameter)",
        "BadIDChoice (invalid resource ID chosen for this connection)","BadName (named color or font does not exist)",
        "BadLength (poly request too large or internal Xlib length error)","BadImplementation (server does not implement operation)"};
    char number[32];snprintf(number,sizeof(number),"%d",code);
    const char *fallback=code>=0 && (unsigned)code<sizeof(descriptions)/sizeof(*descriptions) ? descriptions[code]:number;
    static const char *const glx_descriptions[]={"GLXBadContext","GLXBadContextState","GLXBadDrawable",
        "GLXBadPixmap","GLXBadContextTag","GLXBadCurrentWindow","GLXBadRenderRequest","GLXBadLargeRequest",
        "GLXUnsupportedPrivateRequest","GLXBadFBConfig","GLXBadPbuffer","GLXBadCurrentDrawable",
        "GLXBadWindow","GLXBadProfileARB"};
    if(code>=GV_GLX_ERROR&&(unsigned)(code-GV_GLX_ERROR)<sizeof(glx_descriptions)/sizeof(*glx_descriptions))
        fallback=glx_descriptions[code-GV_GLX_ERROR];
    return XGetErrorDatabaseText(display,"XProtoError",number,fallback,buffer,capacity);
}

unsigned long XNextRequest(Display *display)
{
    pthread_mutex_lock(&client_state(display)->event_lock);
    unsigned long serial = NextRequest(display);
    pthread_mutex_unlock(&client_state(display)->event_lock);
    return serial;
}

unsigned long XLastKnownRequestProcessed(Display *display)
{
    pthread_mutex_lock(&client_state(display)->event_lock);
    unsigned long serial = LastKnownRequestProcessed(display);
    pthread_mutex_unlock(&client_state(display)->event_lock);
    return serial;
}

int XEventsQueued(Display *display, int mode)
{
    Display *borrow __attribute__((cleanup(release_borrow)))=borrow_display(display);
    check_event_failure(display);
    pthread_mutex_lock(&client_state(display)->event_lock);
    int count = QLength(display);
    pthread_mutex_unlock(&client_state(display)->event_lock);
    if(count||mode==QueuedAlready)return count;
    flush_errors(display);
    XLockDisplay(display);read_pending_native_events(display);XUnlockDisplay(display);
    check_event_failure(display);
    pthread_mutex_lock(&client_state(display)->event_lock);count=QLength(display);
    pthread_mutex_unlock(&client_state(display)->event_lock);
    return count;
}

int XPending(Display *display)
{
    return XEventsQueued(display, QueuedAfterFlush);
}

int XFlush(Display *display)
{
    flush_errors(display);
    return 1;
}

int XSync(Display *display, Bool discard)
{
    GV_XREQUEST(display,X_GetInputFocus,true);
    unsigned long generation=atomic_load(&client_state(display)->generation);
    flush_errors(display);
    if(generation!=atomic_load(&client_state(display)->generation))return 0;
    Display *gate __attribute__((cleanup(unlock_exchange)))=display;XLockDisplay(display);
    if(!sync_native_events(display,generation))return 0;
    if (discard) {
        pthread_mutex_lock(&client_state(display)->event_lock);
        while (client_state(display)->event_head) {
            struct queued_event *node = client_state(display)->event_head;
            client_state(display)->event_head = node->next;
            free(node->text);
            free(node);
        }
        client_state(display)->event_tail = NULL;
        client_state(display)->event_bytes=(size_t)client_state(display)->event_reserved*sizeof(struct queued_event);
        display->qlen = 0;
        char byte;
        if (!client_state(display)->error_count) while (read(client_state(display)->event_pipe[0], &byte, 1) < 0 && errno == EINTR) {}
        pthread_mutex_unlock(&client_state(display)->event_lock);
    }
    return 1;
}

/* The caller holds this client's event lock while using the returned storage. */
static struct key_translation *find_key_translation(struct gv_display_state *state,const XKeyEvent *event)
{
    size_t capacity=sizeof(state->key_translations)/sizeof(*state->key_translations);
    for(size_t offset=0;offset<capacity&&offset<state->next_key_translation;++offset) {
        struct key_translation *p=&state->key_translations[(state->next_key_translation-offset-1)%capacity];
        if(p->type==event->type&&p->serial==event->serial&&p->time==event->time&&p->window==event->window&&p->keycode==event->keycode)return p;
    }
    return NULL;
}
static bool enqueue_text(Display *display,const XEvent *event,bool first,const struct gv_direct_event *key,const char *text,size_t length)
{
    if(!display){errno=EPIPE;return false;}
    struct gv_display_state *state=client_state(display);
    if(length>GV_DIRECT_TEXT_LIMIT){errno=EOVERFLOW;return false;}
    pthread_mutex_lock(&state->event_lock);
    if(!atomic_load(&state->online)||atomic_load(&state->event_failure)) {
        pthread_mutex_unlock(&state->event_lock);errno=EPIPE;return false;
    }
    uint64_t identity=0;
    if(first&&(event->type==KeyPress||event->type==KeyRelease)) {
        struct key_translation *translation=find_key_translation(state,&event->xkey);
        if(translation) {
            /* Put-back events must own their input payload again: later key
             * lookups may evict the temporary translation-cache entry. */
            key=&translation->native;text=translation->long_text;length=translation->text_length;
            identity=translation->identity;
        }
    }
    size_t bytes=sizeof(struct queued_event)+(text ? length+1:0);
    if((unsigned)display->qlen+state->event_reserved>=EVENT_QUEUE_LIMIT||state->event_bytes>EVENT_QUEUE_BYTES-bytes) {
        if(!first&&getenv("GVN_DIRECT_TRACE_INPUT"))fprintf(stderr,
            "gv-direct: event capacity refusal type=%d window=%lu queued=%d reserved=%u bytes=%zu requested=%zu\n",
            event->type,event->xany.window,display->qlen,state->event_reserved,state->event_bytes,bytes);
        pthread_mutex_unlock(&state->event_lock);errno=ENOBUFS;return false;
    }
    struct queued_event *node = malloc(sizeof(*node));
    if (!node){pthread_mutex_unlock(&state->event_lock);errno=ENOMEM;return false;}
    node->text=text ? malloc(length+1):NULL;
    if(text&&!node->text){free(node);pthread_mutex_unlock(&state->event_lock);errno=ENOMEM;return false;}
    if(text){memcpy(node->text,text,length);node->text[length]=0;}
    node->text_length=text ? length:0;
    node->payload = *event;
    node->next = NULL;
    node->has_key=key != NULL;
    if (key) {
        node->key=*key;
        /* Distinct IME callbacks may share the original physical key time.
         * Preserve identity across peek/remove/put-back without altering X time. */
        if(!identity){identity=++state->next_key_identity;if(!identity)identity=++state->next_key_identity;}
    }
    node->key_identity=identity;
    state->event_bytes+=bytes;
    if (!first) {
        node->payload.xany.display=display;
        node->payload.xany.serial = current_request&&current_request->display==display ? current_request->serial : display->last_request_read;
    }
    if (first) {
        node->next = client_state(display)->event_head;
        client_state(display)->event_head = node;
        if (!client_state(display)->event_tail)
            client_state(display)->event_tail = node;
    } else {
        if (client_state(display)->event_tail)
            client_state(display)->event_tail->next = node;
        else
            client_state(display)->event_head = node;
        client_state(display)->event_tail = node;
    }
    if (display->qlen++ == 0 && !client_state(display)->error_count) {
        char byte = 1;
        while (write(client_state(display)->event_pipe[1], &byte, 1) < 0 && errno == EINTR) {}
    }
    pthread_cond_broadcast(&client_state(display)->event_ready);
    pthread_mutex_unlock(&client_state(display)->event_lock);
    return true;
}

static bool enqueue(Display *display,const XEvent *event,bool first,const struct gv_direct_event *key)
{
    return enqueue_text(display,event,first,key,NULL,0);
}
bool gv_direct_post_text_event(Display *display,const XEvent *event,const struct gv_direct_event *native,const char *text,size_t length)
{
    if(length>GV_DIRECT_TEXT_LIMIT)return false;
    return enqueue_text(display,event,false,native,text,length)||event_delivery_failed(display);
}


#include "display-event-batch.h"

bool gv_direct_post_event(Display *display, const XEvent *event)
{
    if(display==&local_display){
        /* Clipboard selection/property notifications are observed once at
         * their source, before subscriber fanout. A second broker delivery
         * would consume the next INCR chunk or complete a transfer early. */
        return true;
    }
    return capturing_events ? prepare_event(display,event):
        enqueue(display,event,false,NULL)||event_delivery_failed(display);
}

bool gv_direct_post_key_event(Display *display, const XEvent *event, const struct gv_direct_event *key)
{
    return enqueue(display, event, false, key)||event_delivery_failed(display);
}

static bool take_event_wait(Display *display, XEvent *event, Window window, int type,
                       Bool (*predicate)(Display *, XEvent *, XPointer), XPointer arg, bool wait, bool remove)
{
    Display *borrow __attribute__((cleanup(release_borrow)))=borrow_display(display);
    unsigned long generation=atomic_load(&client_state(display)->generation);
    flush_errors(display);
    pthread_mutex_lock(&client_state(display)->event_lock);
retry:
    if(atomic_load(&client_state(display)->event_failure)){
        pthread_mutex_unlock(&client_state(display)->event_lock);check_event_failure(display);return false;
    }
    if(generation!=atomic_load(&client_state(display)->generation)){
        pthread_mutex_unlock(&client_state(display)->event_lock);return false;
    }
    struct queued_event *previous = NULL;
    struct queued_event *node = client_state(display)->event_head;
    while (node) {
        XEvent *candidate = &node->payload;
        if ((!window || candidate->xany.window == window) &&
            (!type || candidate->type == type) &&
            (!predicate || predicate(display, candidate, arg)))
            break;
        previous = node;
        node = node->next;
    }
    bool found = node != NULL;
    if (!found && wait && atomic_load(&client_state(display)->online)) {
        if (client_state(display)->error_count) {
            pthread_mutex_unlock(&client_state(display)->event_lock);flush_errors(display);pthread_mutex_lock(&client_state(display)->event_lock);goto retry;
        }
        unsigned locks=request_locks;
        while(request_locks) XUnlockDisplay(display);
        pthread_cond_wait(&client_state(display)->event_ready, &client_state(display)->event_lock);
        pthread_mutex_unlock(&client_state(display)->event_lock);
        while(locks--) XLockDisplay(display);
        pthread_mutex_lock(&client_state(display)->event_lock);
        goto retry;
    }
    if (found) {
        size_t bytes=sizeof(*node)+(node->text ? node->text_length+1:0);
        *event = node->payload;
        if (node->has_key) {
            /* Removal transfers the owned text to the bounded lookup cache.
             * Only peeking needs a copy; it must leave queue ownership intact. */
            char *copy=remove ? node->text:node->text ? malloc(node->text_length+1):NULL;
            if(node->text&&!copy){
                pthread_mutex_unlock(&client_state(display)->event_lock);errno=ENOMEM;
                event_delivery_failed(display);check_event_failure(display);return false;
            }
            struct key_translation *translation=&client_state(display)->key_translations[client_state(display)->next_key_translation++ % (sizeof(client_state(display)->key_translations)/sizeof(*client_state(display)->key_translations))];
            if(copy&&!remove)memcpy(copy,node->text,node->text_length+1);
            free(translation->long_text);
            *translation=(struct key_translation){.type=event->type,.identity=node->key_identity,.serial=event->xkey.serial,.time=event->xkey.time,
                .window=event->xkey.window,.keycode=event->xkey.keycode,.unicode=node->key.unicode,
                .native=node->key,.long_text=copy,.text_length=node->text_length};
            memcpy(translation->text,node->key.text,sizeof(translation->text));
            if(remove)node->text=NULL;
        }
        if (!remove) { pthread_mutex_unlock(&client_state(display)->event_lock);return true; }
        if (previous)
            previous->next = node->next;
        else
            client_state(display)->event_head = node->next;
        if (client_state(display)->event_tail == node)
            client_state(display)->event_tail = previous;
        if (--display->qlen == 0 && !client_state(display)->error_count) {
            char byte;
            while (read(client_state(display)->event_pipe[0], &byte, 1) < 0 && errno == EINTR) {}
        }
        client_state(display)->event_bytes-=bytes;
        free(node->text);free(node);
    }
    pthread_mutex_unlock(&client_state(display)->event_lock);
    return found;
}

static bool take_event(Display *display, XEvent *event, Window window, int type,
                       Bool (*predicate)(Display *, XEvent *, XPointer), XPointer arg)
{
    return take_event_wait(display, event, window, type, predicate, arg, false, true);
}

int XPutBackEvent(Display *display, XEvent *event)
{
    return enqueue(display, event, true, NULL) ? 0 : -1;
}

int XNextEvent(Display *display, XEvent *event)
{
    take_event_wait(display, event, None, 0, NULL, NULL, true, true);
    return 0;
}

int XPeekEvent(Display *display, XEvent *event)
{
    take_event_wait(display,event,None,0,NULL,NULL,true,false);return 0;
}

int XIfEvent(Display *display, XEvent *event, Bool (*predicate)(Display *, XEvent *, XPointer), XPointer arg)
{
    take_event_wait(display,event,None,0,predicate,arg,true,true);return 0;
}

int XPeekIfEvent(Display *display, XEvent *event, Bool (*predicate)(Display *, XEvent *, XPointer), XPointer arg)
{
    take_event_wait(display,event,None,0,predicate,arg,true,false);return 0;
}

Bool XCheckTypedWindowEvent(Display *display, Window window, int type, XEvent *event)
{
    return take_event(display, event, window, type, NULL, NULL);
}

Bool XCheckTypedEvent(Display *display, int type, XEvent *event)
{
    return XCheckTypedWindowEvent(display, None, type, event);
}

Bool XCheckIfEvent(Display *display, XEvent *event,
                   Bool (*predicate)(Display *, XEvent *, XPointer), XPointer arg)
{
    return take_event(display, event, None, 0, predicate, arg);
}

static Bool matches_mask(Display *display, XEvent *event, XPointer argument)
{
    (void) display;
    long mask = *(const long *) argument;
    switch (event->type) {
    case KeyPress: return (mask & KeyPressMask) != 0;
    case KeyRelease: return (mask & KeyReleaseMask) != 0;
    case KeymapNotify: return (mask & KeymapStateMask) != 0;
    case ButtonPress: return (mask & ButtonPressMask) != 0;
    case ButtonRelease: return (mask & ButtonReleaseMask) != 0;
    case MotionNotify: {
        unsigned buttons = event->xmotion.state & (Button1Mask | Button2Mask | Button3Mask |
                                                   Button4Mask | Button5Mask);
        return (mask & (PointerMotionMask | (buttons ? ButtonMotionMask | buttons : 0))) != 0;
    }
    case EnterNotify: return (mask & EnterWindowMask) != 0;
    case LeaveNotify: return (mask & LeaveWindowMask) != 0;
    case FocusIn:
    case FocusOut: return (mask & FocusChangeMask) != 0;
    case Expose: return (mask & ExposureMask) != 0;
    case CreateNotify: return (mask & SubstructureNotifyMask) != 0;
    case MapNotify:
    case UnmapNotify:
    case DestroyNotify:
    case ConfigureNotify:
    case ReparentNotify:
    case GravityNotify:
    case CirculateNotify:
        /* These notifications share the event/window fields. */
        return (mask & (event->xmap.event == event->xmap.window ? StructureNotifyMask:SubstructureNotifyMask)) != 0;
    case MapRequest:
    case ConfigureRequest:
    case CirculateRequest: return (mask & SubstructureRedirectMask) != 0;
    case ResizeRequest: return (mask & ResizeRedirectMask) != 0;
    case VisibilityNotify: return (mask & VisibilityChangeMask) != 0;
    case ColormapNotify: return (mask & ColormapChangeMask) != 0;
    case PropertyNotify: return (mask & PropertyChangeMask) != 0;
    default: return False;
    }
}

Bool XCheckMaskEvent(Display *display, long mask, XEvent *event)
{
    return take_event(display, event, None, 0, matches_mask, (XPointer) &mask);
}

Bool XCheckWindowEvent(Display *display, Window window, long mask, XEvent *event)
{
    return take_event(display,event,window,0,matches_mask,(XPointer)&mask);
}

int XWindowEvent(Display *display, Window window, long mask, XEvent *event)
{
    take_event_wait(display, event, window, 0, matches_mask, (XPointer) &mask, true, true);
    return 0;
}

int XMaskEvent(Display *display, long mask, XEvent *event)
{
    take_event_wait(display,event,None,0,matches_mask,(XPointer)&mask,true,true);return 0;
}

int XBell(Display *display, int percent)
{
    GV_XREQUEST(display,X_Bell,false);
    (void) display;
    if (percent < -100 || percent > 100)
        return 0;
    struct gv_direct_reply reply;
    return gv_direct_exchange((struct gv_direct_request){.operation = GV_DIRECT_BELL}, &reply);
}

int XFree(void *data)
{
    if(gv_direct_input_free(data))return 1;
    free(data);
    return 1;
}

int XDefaultScreen(Display *display)
{
    return DefaultScreen(display);
}

int XDefaultDepth(Display *display, int screen)
{
    return DefaultDepth(display, screen);
}

Visual *XDefaultVisual(Display *display, int screen)
{
    return DefaultVisual(display, screen);
}

XPixmapFormatValues *XListPixmapFormats(Display *display, int *count)
{
    XPixmapFormatValues *result = malloc((size_t)display->nformats*sizeof(*result));
    *count = 0;
    if (result) {
        for(int i=0;i<display->nformats;++i)result[i]=(XPixmapFormatValues){
            display->pixmap_format[i].depth,display->pixmap_format[i].bits_per_pixel,display->pixmap_format[i].scanline_pad};
        *count = display->nformats;
    }
    return result;
}

XVisualInfo *XGetVisualInfo(Display *display, long mask, XVisualInfo *query, int *count)
{
    *count = 0;
    struct gv_display_state *client=client_state(display);
    XVisualInfo matches[sizeof(client->visuals) / sizeof(*client->visuals)];
    for (int i = 0; i < client->depths[0].nvisuals; ++i) {
        Visual *visual = &client->visuals[i];
        XVisualInfo info = {.visual = visual, .visualid = visual->visualid,
                           .depth = client->depths[0].depth, .class = visual->class,
                           .red_mask = visual->red_mask, .green_mask = visual->green_mask,
                           .blue_mask = visual->blue_mask, .colormap_size = visual->map_entries,
                           .bits_per_rgb = visual->bits_per_rgb};
#define MATCH(flag, field) (!(mask & (flag)) || query->field == info.field)
        if (MATCH(VisualIDMask, visualid) && MATCH(VisualScreenMask, screen) &&
            MATCH(VisualDepthMask, depth) && MATCH(VisualClassMask, class) &&
            MATCH(VisualRedMaskMask, red_mask) && MATCH(VisualGreenMaskMask, green_mask) &&
            MATCH(VisualBlueMaskMask, blue_mask) && MATCH(VisualColormapSizeMask, colormap_size) &&
            MATCH(VisualBitsPerRGBMask, bits_per_rgb))
            matches[(*count)++] = info;
#undef MATCH
    }
    if (!*count)
        return NULL;
    size_t size = (size_t) *count * sizeof(*matches);
    XVisualInfo *result = malloc(size);
    if (result)
        memcpy(result, matches, size);
    else
        *count = 0;
    return result;
}

VisualID XVisualIDFromVisual(Visual *visual)
{
    return visual->visualid;
}

Atom XInternAtom(Display *display, const char *name, Bool only_if_exists)
{
    GV_XREQUEST(display,X_InternAtom,true);
    if (!name) { gv_direct_xerror(display,BadValue,0);return None; }
    (void) display;
    for (Atom atom = 1; atom <= XA_LAST_PREDEFINED; ++atom) {
        if (!strcmp(name, predefined_atoms[atom]))
            return atom;
    }

    pthread_mutex_lock(&atom_lock);
    Atom result = None;
    for (size_t i = 0; i < atom_count; ++i) {
        if (!strcmp(name, atoms[i])) {
            result = XA_LAST_PREDEFINED + 1 + i;
            break;
        }
    }
    if (!result && !only_if_exists) {
        char *copy = strdup(name);
        if (copy) {
            char **grown = reallocarray(atoms, atom_count + 1, sizeof(*atoms));
            if (grown) {
                atoms = grown;
                atoms[atom_count] = copy;
                result = XA_LAST_PREDEFINED + 1 + atom_count++;
            } else {
                free(copy);
            }
        }
    }
    pthread_mutex_unlock(&atom_lock);
    if (!result && !only_if_exists) gv_direct_xerror(display,BadAlloc,0);
    return result;
}

bool gv_direct_valid_atom(Atom atom)
{
    pthread_mutex_lock(&atom_lock);
    bool valid=atom && atom<=XA_LAST_PREDEFINED+atom_count;
    pthread_mutex_unlock(&atom_lock);return valid;
}

char *XGetAtomName(Display *display, Atom atom)
{
    GV_XREQUEST(display,X_GetAtomName,true);
    (void) display;
    if (!gv_direct_valid_atom(atom)) { gv_direct_xerror(display,BadAtom,atom);return NULL; }
    if (atom <= XA_LAST_PREDEFINED)
        return strdup(predefined_atoms[atom]);
    pthread_mutex_lock(&atom_lock);
    size_t index = atom - XA_LAST_PREDEFINED - 1;
    char *name = index < atom_count ? strdup(atoms[index]) : NULL;
    pthread_mutex_unlock(&atom_lock);
    return name;
}

Status XInternAtoms(Display *display, char **names, int count, Bool only_if_exists,
                    Atom *result)
{
    for (int i = 0; i < count; ++i)
        result[i] = XInternAtom(display, names[i], only_if_exists);
    return 1;
}

Status XGetRGBColormaps(Display *display, Window window, XStandardColormap **maps,
                       int *count, Atom property)
{
    (void) display;
    (void) window;
    (void) property;
    *maps = NULL;
    *count = 0;
    /* The local TrueColor visual has no window-manager standard colormap. */
    return 0;
}

char *XResourceManagerString(Display *display)
{
    return display->xdefaults;
}

char *XGetDefault(Display *display, const char *program, const char *option)
{
    (void) display;
    (void) program;
    (void) option;
    return NULL;
}

Bool XQueryExtension(Display *display, const char *name, int *opcode, int *event,
                     int *error)
{
    GV_XREQUEST(display,X_QueryExtension,true);
    (void) display;
    *opcode = 0;
    *event = 0;
    *error = 0;
    if(name&&!strcmp(name,"SHAPE")&&gv_region_available()) {
        *opcode=GV_SHAPE_OPCODE;*event=GV_SHAPE_EVENT;return True;
    }
    if(name&&!strcmp(name,"RENDER")&&gv_direct_render_available()) {
        *opcode=GV_RENDER_OPCODE;*error=GV_RENDER_ERROR;return True;
    }
    return False;
}

XExtCodes *XInitExtension(Display *display, const char *name)
{
    int opcode,event,error;
    if(!XQueryExtension(display,name,&opcode,&event,&error))return NULL;
    XExtCodes **slot=opcode==GV_SHAPE_OPCODE ? &client_state(display)->shape_extension:&client_state(display)->render_extension;
    XLockDisplay(display);
    if(!*slot){*slot=XAddExtension(display);if(*slot){(*slot)->major_opcode=opcode;(*slot)->first_event=event;(*slot)->first_error=error;}}
    XUnlockDisplay(display);return *slot;
}

char **XListExtensions(Display *display,int *count)
{
    GV_XREQUEST(display,X_ListExtensions,true);
    if(!count)return NULL;*count=0;
    const char *names[2];int n=0;
    if(gv_region_available())names[n++]="SHAPE";
    if(gv_direct_render_available())names[n++]="RENDER";
    if(!n)return NULL;
    char **list=calloc(n+1,sizeof(*list));char *data=malloc(13);
    if(!list||!data){free(list);free(data);return NULL;}
    for(int i=0;i<n;++i){list[i]=data;size_t length=strlen(names[i])+1;memcpy(data,names[i],length);data+=length;}
    *count=n;return list;
}
int XFreeExtensionList(char **list)
{
    if(list){free(list[0]);free(list);}return 1;
}

XExtCodes *XAddExtension(Display *display)
{
    XLockDisplay(display);
    if(client_state(display)->closing){XUnlockDisplay(display);return NULL;}
    struct extension_hooks *entry = calloc(1, sizeof(*entry));
    if (!entry){
        XUnlockDisplay(display);
        return NULL;
    }
    pthread_mutex_lock(&extension_lock);
    entry->codes.extension = client_state(display)->extensions ? client_state(display)->extensions->codes.extension + 1 : 1;
    entry->next = client_state(display)->extensions;
    client_state(display)->extensions = entry;
    pthread_mutex_unlock(&extension_lock);
    XUnlockDisplay(display);
    return &entry->codes;
}

CloseDisplayHook XESetCloseDisplay(Display *display, int extension, CloseDisplayHook hook)
{
    (void) display;
    CloseDisplayHook previous = NULL;
    pthread_mutex_lock(&extension_lock);
    for (struct extension_hooks *entry = client_state(display)->extensions; entry; entry = entry->next) {
        if (entry->codes.extension == extension) {
            previous = entry->close;
            entry->close = hook;
            break;
        }
    }
    pthread_mutex_unlock(&extension_lock);
    return previous;
}

Status XSyncQueryExtension(Display *display, int *event, int *error)
{
    int opcode;
    return XQueryExtension(display, "SYNC", &opcode, event, error);
}

Bool XRenderQueryExtension(Display *display, int *event, int *error)
{
    int opcode;
    return XQueryExtension(display, "RENDER", &opcode, event, error);
}

Cursor XcursorLibraryLoadCursor(Display *display, const char *name)
{
    (void) display;
    (void) name;
    /* Qt uses the core glyph cursor when there is no native Xcursor theme. */
    return None;
}

Bool XkbQueryExtension(Display *display, int *opcode, int *event, int *error,
                       int *major, int *minor)
{
    *major = 0;
    *minor = 0;
    return XQueryExtension(display, "XKEYBOARD", opcode, event, error);
}

Bool XkbUseExtension(Display *display,int *major,int *minor)
{
    /* The shipped libX11 binds its internal XInitExtension directly, bypassing
     * our provider. Keep this public probe on the local capability path. */
    int opcode,event,error,mj=XkbMajorVersion,mn=XkbMinorVersion;
    Bool available=XkbQueryExtension(display,&opcode,&event,&error,&mj,&mn);
    if(major)*major=mj;if(minor)*minor=mn;return available;
}

int XDisplayKeycodes(Display *display, int *minimum, int *maximum)
{
    *minimum = display->min_keycode;
    *maximum = display->max_keycode;
    return 1;
}

/* Stable physical function/keypad/modifier identities. The current native
 * input source supplies every printable mapping. */
static const KeySym physical_key_symbols[GV_KEYBOARD_CODES][GV_KEYBOARD_COLUMNS] = {
    [36] = {XK_Return}, [48] = {XK_Tab, XK_ISO_Left_Tab}, [51] = {XK_BackSpace},
    [53] = {XK_Escape}, [54] = {XK_Super_R}, [55] = {XK_Super_L},
    [56] = {XK_Shift_L}, [57] = {XK_Caps_Lock}, [58] = {XK_Alt_L},
    [59] = {XK_Control_L}, [60] = {XK_Shift_R}, [61] = {XK_Alt_R},
    [62] = {XK_Control_R}, [64] = {XK_F17}, [65] = {XK_KP_Decimal},
    [67] = {XK_KP_Multiply}, [69] = {XK_KP_Add}, [71] = {XK_Num_Lock},
    [75] = {XK_KP_Divide}, [76] = {XK_KP_Enter}, [78] = {XK_KP_Subtract},
    [79] = {XK_F18}, [80] = {XK_F19}, [81] = {XK_KP_Equal},
    [82] = {XK_KP_0}, [83] = {XK_KP_1}, [84] = {XK_KP_2},
    [85] = {XK_KP_3}, [86] = {XK_KP_4}, [87] = {XK_KP_5},
    [88] = {XK_KP_6}, [89] = {XK_KP_7}, [90] = {XK_F20},
    [91] = {XK_KP_8}, [92] = {XK_KP_9}, [95] = {XK_KP_Separator},
    [96] = {XK_F5}, [97] = {XK_F6}, [98] = {XK_F7},
    [99] = {XK_F3}, [100] = {XK_F8}, [101] = {XK_F9},
    [102] = {XK_Eisu_toggle}, [103] = {XK_F11}, [104] = {XK_Hiragana_Katakana},
    [105] = {XK_F13}, [106] = {XK_F16}, [107] = {XK_F14},
    [109] = {XK_F10}, [111] = {XK_F12}, [113] = {XK_F15},
    [114] = {XK_Insert}, [115] = {XK_Home}, [116] = {XK_Page_Up},
    [117] = {XK_Delete}, [118] = {XK_F4}, [119] = {XK_End},
    [120] = {XK_F2}, [121] = {XK_Page_Down}, [122] = {XK_F1},
    [123] = {XK_Left}, [124] = {XK_Right}, [125] = {XK_Down},
    [126] = {XK_Up},
};

#include "keyboard-map.h"

KeySym XKeycodeToKeysym(Display *display, KeyCode code, int index)
{
    return key_symbol(display,code,index);
}

KeySym XLookupKeysym(XKeyEvent *event, int index)
{
    return event&&event->keycode<=255 ? key_symbol(event->display,(KeyCode)event->keycode,index):NoSymbol;
}

KeyCode XKeysymToKeycode(Display *display, KeySym symbol)
{
    XLockDisplay(display);KeyCode found=0;
    if(symbol&&load_keyboard_map(display))for(unsigned column=0;column<GV_KEYBOARD_COLUMNS&&!found;++column)
        for(int code=display->min_keycode;code<=display->max_keycode;++code)
            if(mapped_key_symbol(display,(KeyCode)code,column)==symbol){found=code;break;}
    XUnlockDisplay(display);return found;
}

bool gv_direct_key_text(const XKeyEvent *event,struct gv_direct_event *native,char **text,size_t *length,uint64_t *identity)
{
    bool found=false;*text=NULL;*length=0;if(identity)*identity=0;
    if(!event||!event->display)return false;
    Display *display=event->display;
    pthread_mutex_lock(&client_state(display)->event_lock);
    struct key_translation *p=find_key_translation(client_state(display),event);
    if(p) {
        *native=p->native;if(identity)*identity=p->identity;
        *length=p->long_text ? p->text_length:strnlen(p->text,sizeof(p->text));
        *text=malloc(*length+1);
        if(*text){memcpy(*text,p->long_text ? p->long_text:p->text,*length);(*text)[*length]=0;found=true;}
    }
    pthread_mutex_unlock(&client_state(display)->event_lock);return found;
}

int XLookupString(XKeyEvent *event, char *buffer, int length, KeySym *symbol, XComposeStatus *compose)
{
    (void) compose;
    /* XIM commits use the reserved keycode 0 and must be read through the
     * length-aware Xmb/Xutf8/Xwc APIs, never as a truncated raw keystroke. */
    if(!event||!event->keycode||event->keycode>255){if(symbol)*symbol=NoSymbol;return 0;}
    Display *display=event->display;
    KeySym key;
    if(!XkbLookupKeySym(event->display,event->keycode,event->state,NULL,&key)){if(symbol)*symbol=NoSymbol;return 0;}
    pthread_mutex_lock(&client_state(display)->event_lock);
    struct key_translation *translation=find_key_translation(client_state(display),event);
    bool found=translation!=NULL;uint32_t unicode=found ? translation->unicode:0;
    pthread_mutex_unlock(&client_state(display)->event_lock);
    if (found) {
        uint32_t character = unicode;
        if ((key < 0xfd00 || key >= 0x01000100) && character >= 0x20 && character != 0x7f &&
            (character < 0xf700 || character > 0xf8ff))
            key=unicode_keysym(character);
    }
    if(symbol)*symbol=key;
    if(length<=0||!buffer||!key)return 0;
    unsigned character;
    if(key<=255)character=key;
    else if(key==XK_KP_Space)character=' ';
    else if((key>=XK_BackSpace&&key<=XK_Clear)||key==XK_Return||key==XK_Escape||
            key==XK_KP_Tab||key==XK_KP_Enter||(key>=XK_KP_Multiply&&key<=XK_KP_9)||
            key==XK_KP_Equal||key==XK_Delete)character=key&127;
    else return 0;
    if(event->state&ControlMask) {
        if((character>='@'&&character<127)||character==' ')character&=31;
        else if(character=='2')character=0;
        else if(character>='3'&&character<='7')character=character-'3'+27;
        else if(character=='8')character=127;
        else if(character=='/')character=31;
    }
    *buffer=(char)character;return 1;
}

KeySym *XGetKeyboardMapping(Display *display, KeyCode first, int count, int *width)
{
    GV_XREQUEST(display,X_GetKeyboardMapping,true);
    *width = 0;
    count=(unsigned char)count;
    if(first<display->min_keycode||first>display->max_keycode) {
        gv_direct_xerror(display,BadValue,first);return NULL;
    }
    if(count>display->max_keycode-first+1){gv_direct_xerror(display,BadValue,count);return NULL;}
    KeySym current[GV_KEYBOARD_CODES][GV_KEYBOARD_COLUMNS];
    if(!fetch_keyboard_map(current))return NULL;
    if(!count){*width=GV_KEYBOARD_COLUMNS;return NULL;}
    KeySym *mapping=calloc((size_t)count*GV_KEYBOARD_COLUMNS,sizeof(*mapping));
    if (mapping) {
        *width = 2;
        for (int i = 0; i < count; ++i) {
            if(first+i-8<GV_KEYBOARD_CODES)memcpy(mapping+GV_KEYBOARD_COLUMNS*i,current[first+i-8],sizeof(current[0]));
        }
    }
    return mapping;
}

XModifierKeymap *XGetModifierMapping(Display *display)
{
    GV_XREQUEST(display,X_GetModifierMapping,true);
    (void) display;
    static const KeyCode keys[] = {
        56 + 8, 60 + 8, 57 + 8, 0, 59 + 8, 62 + 8, 58 + 8, 61 + 8,
        71 + 8, 0, 0, 0, 55 + 8, 54 + 8, 0, 0,
    };
    XModifierKeymap *mapping = malloc(sizeof(*mapping));
    if (!mapping)
        return NULL;
    mapping->modifiermap = malloc(sizeof(keys));
    if (!mapping->modifiermap) {
        free(mapping);
        return NULL;
    }
    mapping->max_keypermod = 2;
    memcpy(mapping->modifiermap, keys, sizeof(keys));
    return mapping;
}

int XFreeModifiermap(XModifierKeymap *mapping)
{
    free(mapping->modifiermap);
    free(mapping);
    return 1;
}

__attribute__((visibility("hidden"), noreturn))
void gv_direct_unimplemented(const char *api)
{
    fprintf(stderr, "gv-direct: display API pending: %s\n", api);
    _exit(78);
}

#include "startup-libraries.h"
#include "display-lifetime.h"
