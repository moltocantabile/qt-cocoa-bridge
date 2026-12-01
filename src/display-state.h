/* Private client state follows the real Xlib Display prefix. Server-wide atoms,
 * physical input and graphics registries remain outside this object. */
enum { ERROR_QUEUE_LIMIT=4096, EVENT_QUEUE_LIMIT=65536, EVENT_QUEUE_BYTES=64*1024*1024 };
#include "display-queued-event.h"
struct key_translation {
    int type;
    uint64_t identity;
    unsigned long serial;
    Time time;
    Window window;
    unsigned keycode;
    uint32_t unicode;
    struct gv_direct_event native;
    char *long_text;
    size_t text_length;
    char text[sizeof(((struct gv_direct_event *)0)->text)];
};
typedef int (*CloseDisplayHook)(Display *,XExtCodes *);
struct extension_hooks {
    XExtCodes codes;
    CloseDisplayHook close;
    struct extension_hooks *next;
};
struct gv_display_state {
    Display display;
    _XFreeFuncRec free_functions;
    Screen screen;
    ScreenFormat pixmap_formats[5];
    Visual visuals[2];
    Depth depths[5];
    pthread_mutex_t event_lock;
    pthread_cond_t event_ready;
    int event_pipe[2];
    _Atomic bool online;
    _Atomic unsigned long generation;
    bool closing,internal;
    _Atomic unsigned borrowers;
    unsigned references;
    Window motion_hint;
    KeySym keyboard_map[GV_KEYBOARD_CODES][GV_KEYBOARD_COLUMNS];
    bool keyboard_map_valid;
    struct client_resources *resources;
    struct queued_event *event_head,*event_tail;
    unsigned event_reserved;
    size_t event_bytes; /* Queued storage plus reservations held by prepared batches. */
    _Atomic int event_failure;
    XErrorEvent errors[ERROR_QUEUE_LIMIT];
    unsigned error_head,error_count;
    struct key_translation key_translations[128];
    size_t next_key_translation;
    uint64_t next_key_identity;
    struct extension_hooks *extensions;
    XExtCodes *shape_extension,*render_extension;
    int (*after_function)(Display *);
};
static struct gv_display_state local_connection={.internal=true,.event_lock=PTHREAD_MUTEX_INITIALIZER,
    .event_ready=PTHREAD_COND_INITIALIZER,.event_pipe={-1,-1}};
#define local_display local_connection.display
static struct gv_display_state *client_state(Display *display)
{ return (struct gv_display_state *)display; }

/* Reusable connection objects keep mutex/condition addresses stable for waiters.
 * A closed entry is reusable only after request, callback, wait and GL borrows end. */
static struct gv_display_state *client_connections[GV_XID_CLIENT_COUNT];
