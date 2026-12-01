/* Cocoa window backend for the Linux application session. */
#import <Cocoa/Cocoa.h>
#import <OpenGL/gl.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "protocol.h"
#include "window-hints.h"
#include "gl-query.h"
#include "opcodes.inc"
#include "gl-vector.h"
#include "gl-parameter-query.h"
#include "gl-bulk.h"
#include "pixel-layout.h"

static int event_socket = -1;
static uint64_t event_sequence;
static NSMutableData *event_backlog;
static size_t event_offset;
static dispatch_source_t event_writer;
static dispatch_source_t event_peer_watch;
static uint64_t event_peer_generation;
static double launch_time;
static bool trace_timing;
static bool trace_input;
static bool trace_wm;
static NSMutableDictionary *text_clients;
static bool shape_input_at(uint32_t,int,int);
static void refresh_shape_input(void);
static void reset_key_offers(void);
static void reset_pointer_capture(void);

/* Core X timestamps share the guest's CLOCK_MONOTONIC domain. AppKit event
 * timestamps use awake uptime, whose offset changes across system sleep.
 * Convert by the event's age at receipt instead of retaining a launch offset. */
static uint64_t native_server_milliseconds(void)
{
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC,&now)){perror("gv-direct: monotonic clock");exit(1);}
    return (uint64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}
static uint32_t native_server_time(void)
{ return (uint32_t)native_server_milliseconds(); }
static uint32_t native_event_time(NSTimeInterval timestamp)
{
    double age=NSProcessInfo.processInfo.systemUptime-timestamp;
    uint64_t now=native_server_milliseconds();
    if(!isfinite(age)||age<0)age=0;
    uint64_t elapsed=age>=(double)now/1000.0 ? now:(uint64_t)(age*1000.0);
    return (uint32_t)(now-elapsed);
}

static NSRect screen_root(void)
{
    return NSScreen.screens.firstObject.visibleFrame;
}
static void trace_window_surface(NSWindow *window,const char *reason)
{
    if(!trace_wm)return;
    NSRect frame=window.frame,screen=window.screen.frame;
    fprintf(stderr,"gv-direct: surface %s number=%ld visible=%d mini=%d space=%d occluded=%d active=%d key=%d frame=%.0f,%.0f,%.0f,%.0f screen=%.0f,%.0f,%.0f,%.0f scale=%.1f sharing=%lu\n",
        reason,(long)window.windowNumber,window.isVisible,window.isMiniaturized,window.isOnActiveSpace,
        !(window.occlusionState&NSWindowOcclusionStateVisible),NSApp.isActive,window.isKeyWindow,
        frame.origin.x,frame.origin.y,frame.size.width,frame.size.height,
        screen.origin.x,screen.origin.y,screen.size.width,screen.size.height,
        window.backingScaleFactor,(unsigned long)window.sharingType);
}

static ssize_t write_events(const void *data, size_t length)
{
    ssize_t sent;
    do {
        sent = send(event_socket, data, length, MSG_DONTWAIT|MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);
    return sent;
}

static void reset_event_backlog(void)
{
    if (event_writer)
        dispatch_source_cancel(event_writer);
    event_writer = nil;
    event_backlog = nil;
    event_offset = 0;
}

static bool close_event_channel(const char *reason)
{
    fprintf(stderr, "gv-direct: Cocoa event channel closed: %s\n", reason);
    int descriptor=event_socket;event_socket=-1;
    if(event_peer_watch)dispatch_source_cancel(event_peer_watch);
    event_peer_watch=nil;
    reset_event_backlog();
    reset_key_offers();
    reset_pointer_capture();
    if(descriptor>=0)close(descriptor);
    return false;
}

static void check_event_peer(void)
{
    if(event_socket<0)return;
    char byte;ssize_t count=recv(event_socket,&byte,1,MSG_PEEK|MSG_DONTWAIT);
    if(!count)close_event_channel("input reader disconnected");
    else if(count>0)close_event_channel("unexpected input-channel payload");
    else if(errno!=EINTR&&errno!=EAGAIN&&errno!=EWOULDBLOCK)close_event_channel(strerror(errno));
}

static bool watch_event_peer(void)
{
    int descriptor=event_socket;uint64_t generation=++event_peer_generation;
    event_peer_watch=dispatch_source_create(DISPATCH_SOURCE_TYPE_READ,(uintptr_t)descriptor,0,dispatch_get_main_queue());
    if(!event_peer_watch)return close_event_channel("could not watch input reader lifetime");
    dispatch_source_set_event_handler(event_peer_watch,^{
        if(event_socket==descriptor&&event_peer_generation==generation)check_event_peer();
    });
    dispatch_resume(event_peer_watch);return true;
}

static void flush_events(void)
{
    if (!event_backlog || event_socket < 0)
        return;
    const unsigned char *data = event_backlog.bytes;
    while (event_offset < event_backlog.length) {
        ssize_t sent = write_events(data + event_offset, event_backlog.length - event_offset);
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        if (sent <= 0) {
            close_event_channel(sent < 0 ? strerror(errno) : "zero-byte write");
            return;
        }
        event_offset += (size_t) sent;
    }
    reset_event_backlog();
}

static bool send_native_event(struct gv_direct_event event)
{
#ifdef GV_DIRECT_EVENT_FILTER
    /* Owned diagnostic hosts can separate injected input from the live
     * desktop. The shipped host has no filter and forwards both normally. */
    if(!GV_DIRECT_EVENT_FILTER(event))return true;
#endif
    if(trace_input&&event.type>=GV_DIRECT_MOTION&&event.type<=GV_DIRECT_WHEEL)
        printf("gv-direct: pointer native next=%llu type=%u window=%u local=%d,%d flags=%u button=%u modifiers=%u time=%u backlog=%lu\n",
            (unsigned long long)event_sequence+1,event.type,event.window,event.x,event.y,event.width,event.detail,event.modifiers,event.time,
            (unsigned long)(event_backlog ? event_backlog.length-event_offset:0));
    if (trace_timing && (event.type == GV_DIRECT_MOTION || event.type == GV_DIRECT_BUTTON_DOWN))
        printf("gv-direct: timing input=%u window=%u at=%.6f\n", event.type, event.window,
               NSProcessInfo.processInfo.systemUptime - launch_time);
    if (event_socket < 0)
        return false;
    if(event_sequence==UINT64_MAX)return close_event_channel("input sequence exhausted");
    if (event_backlog) {
        size_t queued = event_backlog.length - event_offset;
        if (event.type == GV_DIRECT_MOTION && queued >= sizeof(event)) {
            unsigned char *last = (unsigned char *) event_backlog.mutableBytes +
                                  event_backlog.length - sizeof(event);
            struct gv_direct_event previous;
            memcpy(&previous, last, sizeof(previous));
            if (previous.type == event.type && previous.window == event.window &&
                previous.modifiers == event.modifiers) {
                memcpy(last, &event, sizeof(event));
                return true;
            }
        }
        if (queued >= 256 * 1024)
            return close_event_channel("input backlog limit");
        if (event_offset >= 4096) {
            [event_backlog replaceBytesInRange:NSMakeRange(0, event_offset) withBytes:NULL length:0];
            event_offset = 0;
        }
        [event_backlog appendBytes:&event length:sizeof(event)];
        ++event_sequence;
        return true;
    }
    ssize_t sent = write_events(&event, sizeof(event));
    if (sent == sizeof(event)) {
        ++event_sequence;
        return true;
    }
    if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
        return close_event_channel(strerror(errno));
    size_t prefix = sent > 0 ? (size_t) sent : 0;
    event_backlog = [NSMutableData dataWithBytes:(const unsigned char *) &event + prefix
                                         length:sizeof(event) - prefix];
    if (!event_backlog)
        return close_event_channel("could not allocate the input backlog");
    event_writer = dispatch_source_create(DISPATCH_SOURCE_TYPE_WRITE, (uintptr_t) event_socket,
                                          0, dispatch_get_main_queue());
    if (!event_writer)
        return close_event_channel("could not watch the input socket");
    dispatch_source_set_event_handler(event_writer, ^{ flush_events(); });
    dispatch_resume(event_writer);
    ++event_sequence;
    return true;
}

static uint32_t pointer_modifiers(NSEventModifierFlags flags)
{
    return ((flags & NSEventModifierFlagShift) ? GV_DIRECT_SHIFT : 0) |
           ((flags & NSEventModifierFlagCapsLock) ? GV_DIRECT_CAPS_LOCK : 0) |
           ((flags & NSEventModifierFlagControl) ? GV_DIRECT_CONTROL : 0) |
           ((flags & NSEventModifierFlagOption) ? GV_DIRECT_OPTION : 0) |
           ((flags & NSEventModifierFlagCommand) ? GV_DIRECT_COMMAND : 0);
}

#include "clipboard-host.h"
#include "keyboard-host.h"

@class DirectWindow;
static void cursor_apply(DirectWindow *,NSPoint);
static void refresh_native_cursor(void);
static DirectWindow *blocking_modal(DirectWindow *receiver);
static unsigned native_other_button(NSInteger number)
{ return number==2 ? 2:number>=3&&number<=250 ? (unsigned)number+5:0; }
static struct gv_direct_input_snapshot native_input_snapshot(void)
{
    struct gv_direct_input_snapshot snapshot={.modifiers=pointer_modifiers(NSEvent.modifierFlags)};
    NSPoint point=NSEvent.mouseLocation;NSRect root=screen_root();
    snapshot.root_x=(int32_t)floor(point.x-NSMinX(root));snapshot.root_y=(int32_t)floor(NSMaxY(root)-point.y);
    for(unsigned code=0;code<128;++code)if(CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState,code)) {
        unsigned key=code+8;snapshot.keys[key>>3]|=1u<<(key&7);
    }
    NSUInteger buttons=NSEvent.pressedMouseButtons;
    for(unsigned code=0;code<sizeof(buttons)*8;++code)if(buttons&((NSUInteger)1<<code)) {
        unsigned button=code==0 ? 1:code==1 ? 3:native_other_button(code);
        if(button)snapshot.buttons[button>>3]|=1u<<(button&7);
    }
    return snapshot;
}
static bool forwarded_command_keys[128];
static void send_native_key_state(void)
{
    struct gv_direct_input_snapshot snapshot=native_input_snapshot();
    for(unsigned code=0;code<128;++code) {
        unsigned key=code+8;
        if(!(snapshot.keys[key>>3]&(1u<<(key&7))))forwarded_command_keys[code]=false;
    }
    struct gv_direct_event event={.type=GV_DIRECT_KEY_STATE,.modifiers=snapshot.modifiers,
        .time=native_server_time()};
    memcpy((char *)&event+offsetof(struct gv_direct_event,x),snapshot.keys,sizeof(snapshot.keys));send_native_event(event);
}
static BOOL capture_native_pointer(NSEvent *);
static NSPoint pointer_screen_point(NSEvent *);
static bool update_pointer_capture(bool,bool);
static bool valid_pointer_confinement(NSData *);
static int apply_pointer_confinement(NSData *);
static bool send_pointer_motion(void);
static void record_native_state(DirectWindow *window, struct gv_direct_wm state);

@class DirectInputView;
static BOOL offer_native_key(NSEvent *,struct gv_direct_event);
static BOOL capture_key_text(DirectInputView *,struct gv_direct_event,NSData *,BOOL *);
static BOOL capture_key_command(DirectInputView *);
static void fail_key_capture(DirectInputView *);
@interface DirectWindow : NSWindow <NSWindowDelegate>
- (void)clearHeldButton:(unsigned)button;
@property(nonatomic) uint32_t guestID;
@property(nonatomic) BOOL unmanaged;
@property(nonatomic) BOOL guestMapped;
@property(nonatomic) BOOL applyingGuestFrame;
@property(nonatomic) struct gv_direct_wm wmHints;
@property(nonatomic) BOOL hasWMHints;
@property(nonatomic) BOOL everMapped;
@property(nonatomic) uint32_t appliedState;
@property(nonatomic) BOOL fullscreenTransition;
@property(nonatomic) BOOL fullscreenRequestPending;
@property(nonatomic) BOOL fullscreenRetryScheduled;
@property(nonatomic) NSRect restoreFrame;
@property(nonatomic) unsigned xBorderWidth;
@property(nonatomic) BOOL inputOnly;
@property(nonatomic) BOOL tooltip;
@property(nonatomic) BOOL rootSurface;
@property(nonatomic,strong) DirectInputView *textInput;
@property(nonatomic,strong) NSColor *normalBackground;
- (void)refreshShapeInput;
- (void)sendGeometry;
- (void)rememberGeometry;
- (void)expectGeometry:(NSRect)content;
- (void)sendWindowState;
- (void)finishFullscreenTransition:(BOOL)failed;
- (BOOL)requestGuestClose;
- (BOOL)sendKey:(NSEvent *)event;
@end

@interface DirectInputView : NSView<NSTextInputClient>
@property(nonatomic,weak) DirectWindow *owner;
@property(nonatomic) uint32_t inputID,generation,guestWindow;
@property(nonatomic) BOOL enabled;
@property(nonatomic) NSRect caretRect;
- (BOOL)handleKey:(NSEvent *)event;
- (void)resetComposition;
- (void)activate;
- (void)deactivate;
@end

@implementation DirectWindow {
    NSMutableIndexSet *heldButtons;
    double verticalScroll, horizontalScroll;
    NSRect reportedContent;
    BOOL hasReportedContent;
}

- (BOOL)canBecomeKeyWindow
{
    return (!self.unmanaged || self.inputOnly) && (!self.hasWMHints || self.wmHints.input) && !blocking_modal(self);
}

- (void)refreshShapeInput
{
    if(self.tooltip){self.ignoresMouseEvents=YES;return;}
    if(heldButtons.count){self.ignoresMouseEvents=NO;return;}
    NSPoint p=[self.contentView convertPoint:[self convertPointFromScreen:NSEvent.mouseLocation] fromView:nil];
    NSRect b=self.contentView.bounds;
    self.ignoresMouseEvents=NSPointInRect(p,b)&&!shape_input_at(self.guestID,
        floor(p.x-NSMinX(b))-self.xBorderWidth,floor(NSMaxY(b)-p.y)-self.xBorderWidth);
}

- (BOOL)sendKey:(NSEvent *)event
{
    struct gv_direct_event input = {
        .type = event.type == NSEventTypeKeyDown ? GV_DIRECT_KEY_DOWN : GV_DIRECT_KEY_UP,
        .window = self.guestID, .time = native_event_time(event.timestamp),
        .modifiers = pointer_modifiers(event.modifierFlags), .detail = event.keyCode + 8,
        .width=GV_DIRECT_KEY_PHYSICAL,.height=pointer_modifiers(event.modifierFlags),
    };
    if (event.modifierFlags & NSEventModifierFlagCommand)
        input.modifiers = (input.modifiers & ~GV_DIRECT_COMMAND) | GV_DIRECT_CONTROL;
    NSString *base = event.charactersIgnoringModifiers;
    if (base.length) {
        unichar first = [base characterAtIndex:0];
        input.unicode = first;
        if (CFStringIsSurrogateHighCharacter(first) && base.length > 1) {
            unichar second = [base characterAtIndex:1];
            if (CFStringIsSurrogateLowCharacter(second))
                input.unicode = CFStringGetLongCharacterForSurrogatePair(first, second);
        }
    }
    if (![event.characters getCString:input.text maxLength:sizeof(input.text) encoding:NSUTF8StringEncoding])
        input.text[0] = 0;
    if(trace_input)printf("gv-direct: native key type=%lu code=%u modifiers=%lu chars=%lu unicode=%#x input=%d\n",
        (unsigned long)event.type,event.keyCode,(unsigned long)event.modifierFlags,
        (unsigned long)event.characters.length,input.unicode,self.textInput.enabled);
    if(event.type==NSEventTypeKeyDown&&self.textInput.enabled&&
       !(event.modifierFlags&(NSEventModifierFlagCommand|NSEventModifierFlagControl)))
        return offer_native_key(event,input);
    BOOL sent=send_native_event(input);
    if(sent&&event.keyCode<128) {
        if(event.type==NSEventTypeKeyUp)forwarded_command_keys[event.keyCode]=false;
        else if(event.modifierFlags&NSEventModifierFlagCommand)forwarded_command_keys[event.keyCode]=true;
    }
    return sent;
}

- (void)sendEvent:(NSEvent *)event
{
    if(capture_native_pointer(event))return;
    DirectWindow *modal = blocking_modal(self);
    if (modal) { [modal makeKeyAndOrderFront:nil]; return; }
    unsigned type, button = 0;
    switch (event.type) {
    case NSEventTypeLeftMouseDown: type = GV_DIRECT_BUTTON_DOWN; button = 1; break;
    case NSEventTypeLeftMouseUp: type = GV_DIRECT_BUTTON_UP; button = 1; break;
    case NSEventTypeRightMouseDown: type = GV_DIRECT_BUTTON_DOWN; button = 3; break;
    case NSEventTypeRightMouseUp: type = GV_DIRECT_BUTTON_UP; button = 3; break;
    case NSEventTypeOtherMouseDown:
        type = GV_DIRECT_BUTTON_DOWN;
        button=native_other_button(event.buttonNumber);
        break;
    case NSEventTypeOtherMouseUp:
        type = GV_DIRECT_BUTTON_UP;
        button=native_other_button(event.buttonNumber);
        break;
    case NSEventTypeMouseEntered:
    case NSEventTypeMouseExited:
    case NSEventTypeMouseMoved:
    case NSEventTypeLeftMouseDragged:
    case NSEventTypeRightMouseDragged:
    case NSEventTypeOtherMouseDragged: type = GV_DIRECT_MOTION; break;
    case NSEventTypeScrollWheel: type = GV_DIRECT_WHEEL; break;
    case NSEventTypeFlagsChanged: {
        unsigned code=event.keyCode;
        if(code>127){[super sendEvent:event];return;}
        bool down=CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState,code);
        struct gv_direct_event input={.type=down ? GV_DIRECT_KEY_DOWN:GV_DIRECT_KEY_UP,.window=self.guestID,
            .time=native_event_time(event.timestamp),.detail=code+8,
            .modifiers=pointer_modifiers(event.modifierFlags),.width=GV_DIRECT_KEY_MODIFIER|GV_DIRECT_KEY_PHYSICAL,
            .height=pointer_modifiers(event.modifierFlags)};
        if(code==57){input.type=GV_DIRECT_KEY_DOWN;send_native_event(input);input.type=GV_DIRECT_KEY_UP;}
        send_native_event(input);return;
    }
    case NSEventTypeKeyDown:
        if (![self sendKey:event])
            [super sendEvent:event];
        return;
    case NSEventTypeKeyUp:
        if (![self sendKey:event])
            [super sendEvent:event];
        return;
    default: [super sendEvent:event]; return;
    }
    NSView *view = self.contentView;
    NSPoint point = event.locationInWindow;
    if (event.window != self)
        point = [self convertPointFromScreen:pointer_screen_point(event)];
    NSPoint location = [view convertPoint:point fromView:nil];
    NSRect bounds = view.bounds;
    BOOL crossing=event.type==NSEventTypeMouseEntered||event.type==NSEventTypeMouseExited;
    if(!crossing&&!heldButtons.count&&!shape_input_at(self.guestID,floor(location.x-NSMinX(bounds))-self.xBorderWidth,
        floor(NSMaxY(bounds)-location.y)-self.xBorderWidth)) { [self refreshShapeInput];return; }
    if (!crossing && !heldButtons.count && !NSPointInRect(location, bounds)) {
        [super sendEvent:event];
        return;
    }
    if ((type == GV_DIRECT_BUTTON_DOWN && !button) ||
        (type == GV_DIRECT_BUTTON_UP && ![heldButtons containsIndex:button])) {
        [super sendEvent:event];
        return;
    }
    struct gv_direct_event input = {
        .type = type, .window = self.guestID, .time = native_event_time(event.timestamp),
        .modifiers = pointer_modifiers(event.modifierFlags),
        .x = (int32_t) floor(location.x - NSMinX(bounds)) - self.xBorderWidth,
        .y = (int32_t) floor(NSMaxY(bounds) - location.y) - self.xBorderWidth,
        .detail = button,
    };
      cursor_apply(self,location);
    if (type == GV_DIRECT_WHEEL) {
        const double step = event.hasPreciseScrollingDeltas ? 10.0 : 1.0;
        if (event.phase == NSEventPhaseBegan)
            verticalScroll = horizontalScroll = 0;
        verticalScroll += event.scrollingDeltaY / step;
        horizontalScroll += event.scrollingDeltaX / step;
        for (unsigned axis = 0; axis < 2; ++axis) {
            double *remainder = axis ? &horizontalScroll : &verticalScroll;
            int clicks = (int) fmin(16, fabs(*remainder));
            input.detail = (axis ? 6 : 4) + (*remainder < 0);
            *remainder -= copysign(clicks, *remainder);
            for (int click = 0; click < clicks; ++click) {
                if (!send_native_event(input))
                    break;
            }
        }
        return;
    }
    if (send_native_event(input)) {
        if (type == GV_DIRECT_BUTTON_DOWN) {
            if(!heldButtons)heldButtons=[NSMutableIndexSet new];[heldButtons addIndex:button];
            if (!self.unmanaged && !self.isKeyWindow)
                [self makeKeyWindow];
        } else if (type == GV_DIRECT_BUTTON_UP) {
            [heldButtons removeIndex:button];
        }
    } else {
        [heldButtons removeAllIndexes];
        [super sendEvent:event];
    }
}

- (void)clearHeldButton:(unsigned)button
{ if(button&&button<=255)[heldButtons removeIndex:button]; }

- (void)windowDidBecomeKey:(NSNotification *)notification
{
    (void) notification;
    trace_window_surface(self,"key");
    [self.textInput activate];
    refresh_native_cursor();
    send_native_key_state();
    send_native_event((struct gv_direct_event){.type = GV_DIRECT_FOCUS_IN, .window = self.guestID});
}

- (void)windowDidResignKey:(NSNotification *)notification
{
    (void) notification;
    trace_window_surface(self,"resign");
    [self.textInput deactivate];
    send_native_event((struct gv_direct_event){.type = GV_DIRECT_FOCUS_OUT, .window = self.guestID});
}

- (void)sendGeometry
{
    if (self.applyingGuestFrame || !self.guestMapped || !self.isVisible)
        return;
    NSRect root = screen_root();
    NSRect content = [self contentRectForFrameRect:self.frame];
    if (hasReportedContent && NSEqualRects(content,reportedContent)) return;
    reportedContent=content;hasReportedContent=YES;
    send_native_event((struct gv_direct_event){
        .type = GV_DIRECT_GEOMETRY, .window = self.guestID,
        .x = (int32_t) lround(NSMinX(content) - NSMinX(root)),
        .y = (int32_t) lround(NSMaxY(root) - NSMaxY(content)),
        .width = (uint32_t) MAX(1,lround(NSWidth(content))-2*self.xBorderWidth),
        .height = (uint32_t) MAX(1,lround(NSHeight(content))-2*self.xBorderWidth),
    });
}

- (void)rememberGeometry
{
    reportedContent=[self contentRectForFrameRect:self.frame];hasReportedContent=YES;
}

- (void)expectGeometry:(NSRect)content
{
    /* The guest knows its request, not AppKit's constrained result. */
    reportedContent=content;hasReportedContent=YES;
}

- (void)windowDidMove:(NSNotification *)notification
{
    (void) notification;
    trace_window_surface(self,"move");
    [self sendGeometry];
}

- (void)windowDidResize:(NSNotification *)notification
{
    (void) notification;
    trace_window_surface(self,"resize");
    [self sendGeometry];
}

- (NSSize)windowWillResize:(NSWindow *)sender toSize:(NSSize)frameSize
{
    (void)sender;
    if (!self.hasWMHints || self.unmanaged || self.applyingGuestFrame) return frameSize;
    NSRect frame = self.frame; frame.size = frameSize;
    return [self constrainedFrame:frame].size;
}

- (NSRect)constrainedFrame:(NSRect)frame
{
    if (!self.hasWMHints || self.unmanaged) return frame;
    NSRect content = [self contentRectForFrameRect:frame];
    int width = lround(content.size.width)-2*self.xBorderWidth, height = lround(content.size.height)-2*self.xBorderWidth;
    struct gv_direct_wm hints = self.wmHints;
    gv_constrain_size(&hints,&width,&height);
    content.origin.y += content.size.height-height-2*self.xBorderWidth;
    content.size = NSMakeSize(width+2*self.xBorderWidth,height+2*self.xBorderWidth);
    return [self frameRectForContentRect:content];
}

- (NSRect)windowWillUseStandardFrame:(NSWindow *)window defaultFrame:(NSRect)frame
{
    (void)window;
    return [self constrainedFrame:frame];
}

- (void)sendWindowState
{
    if(trace_wm)fprintf(stderr,"gv-direct: wm publish window=%u hints=%u applied=%u fullscreen=%d transition=%d mini=%d suppress=%d mapped=%d\n",
        self.guestID,self.wmHints.state,self.appliedState,(self.styleMask&NSWindowStyleMaskFullScreen)!=0,
        self.fullscreenTransition,self.isMiniaturized,self.applyingGuestFrame,self.guestMapped);
    if (self.applyingGuestFrame || !self.guestMapped || self.fullscreenTransition || self.fullscreenRetryScheduled) return;
    struct gv_direct_wm hints = self.wmHints;
    hints.state &= ~(GV_DIRECT_WM_HIDDEN | GV_DIRECT_WM_FULLSCREEN);
    if (self.isMiniaturized) hints.state |= GV_DIRECT_WM_HIDDEN;
    if (self.styleMask & NSWindowStyleMaskFullScreen) hints.state |= GV_DIRECT_WM_FULLSCREEN;
    self.wmHints = hints;
    self.appliedState = hints.state;
    record_native_state(self,hints);
}
- (void)windowDidMiniaturize:(NSNotification *)note { (void)note; [self sendWindowState]; }
- (void)windowDidDeminiaturize:(NSNotification *)note { (void)note; [self sendWindowState]; }
- (void)windowWillEnterFullScreen:(NSNotification *)note { (void)note; self.fullscreenTransition=YES; if(trace_wm)fprintf(stderr,"gv-direct: wm entering window=%u\n",self.guestID); }
- (void)windowWillExitFullScreen:(NSNotification *)note { (void)note; self.fullscreenTransition=YES; if(trace_wm)fprintf(stderr,"gv-direct: wm exiting window=%u\n",self.guestID); }
- (void)finishFullscreenTransition:(BOOL)failed
{
    self.fullscreenTransition=NO;
    bool pending=self.fullscreenRequestPending;self.fullscreenRequestPending=NO;
    bool wanted=(self.wmHints.state&GV_DIRECT_WM_FULLSCREEN)!=0;
    bool actual=(self.styleMask&NSWindowStyleMaskFullScreen)!=0;
    if(!failed&&pending&&self.guestMapped&&wanted!=actual) {
        /* AppKit must finish its completion callback before another transition.
         * Keep one continuation; requests arriving meanwhile update wmHints. */
        self.fullscreenRetryScheduled=YES;
        dispatch_async(dispatch_get_main_queue(),^{
            if(!self.fullscreenRetryScheduled)return;
            self.fullscreenRetryScheduled=NO;
            if(!self.guestMapped){self.fullscreenRequestPending=NO;return;}
            if(self.fullscreenTransition){self.fullscreenRequestPending=YES;return;}
            self.fullscreenRequestPending=NO;
            bool desired=(self.wmHints.state&GV_DIRECT_WM_FULLSCREEN)!=0;
            if(desired!=((self.styleMask&NSWindowStyleMaskFullScreen)!=0))[self toggleFullScreen:nil];
            else [self sendWindowState];
        });
    } else {
        self.fullscreenRetryScheduled=NO;
        [self sendWindowState];
    }
}
- (void)windowDidEnterFullScreen:(NSNotification *)note { (void)note; [self finishFullscreenTransition:NO]; }
- (void)windowDidExitFullScreen:(NSNotification *)note { (void)note; [self finishFullscreenTransition:NO]; }
- (void)windowDidFailToEnterFullScreen:(NSWindow *)window { (void)window; [self finishFullscreenTransition:YES]; }
- (void)windowDidFailToExitFullScreen:(NSWindow *)window { (void)window; [self finishFullscreenTransition:YES]; }
- (BOOL)windowShouldZoom:(NSWindow *)window toFrame:(NSRect)frame
{
    (void)window; (void)frame;
    struct gv_direct_wm hints=self.wmHints;
    if (self.isZoomed) hints.state &= ~GV_DIRECT_WM_MAXIMIZED;
    else { self.restoreFrame=self.frame; hints.state |= GV_DIRECT_WM_MAXIMIZED; }
    self.wmHints=hints; [self sendWindowState]; return YES;
}

- (BOOL)requestGuestClose
{
    return self.guestMapped &&
        send_native_event((struct gv_direct_event){.type = GV_DIRECT_CLOSE, .window = self.guestID});
}

- (BOOL)windowShouldClose:(NSWindow *)window
{
    (void) window;
    return ![self requestGuestClose];
}
@end

/* A zero-size native responder participates in AppKit's text system while
 * the original application continues to paint its text and preedit widgets. */
/* AppKit consumes Command key-up before NSWindow dispatch. Match only keys
 * actually forwarded to the guest, then route their release exactly once. */
@interface DirectApplication : NSApplication
@end
@implementation DirectApplication
- (void)sendEvent:(NSEvent *)event
{
    if(event.type==NSEventTypeKeyUp&&event.keyCode<128&&forwarded_command_keys[event.keyCode]) {
        NSWindow *target=self.keyWindow ?: event.window;
        if([target isKindOfClass:[DirectWindow class]]) {
            [(DirectWindow *)target sendKey:event];
            return;
        }
    }
    [super sendEvent:event];
}
@end

@implementation DirectInputView {
    NSAttributedString *marked;
    NSRange selection;
    NSTextInputContext *nativeContext;
    NSEvent *inputEvent;
    BOOL handled,discarding;
}
- (BOOL)acceptsFirstResponder{return YES;}
- (NSView *)hitTest:(NSPoint)point{(void)point;return nil;}
- (NSTextInputContext *)inputContext
{
    if(!nativeContext)nativeContext=[[NSTextInputContext alloc] initWithClient:self];
    return nativeContext;
}
- (void)activate
{
    if(self.enabled&&self.owner.isKeyWindow&&self.owner.firstResponder!=self){[self.owner makeFirstResponder:self];[self.inputContext activate];}
}
- (void)deactivate
{
    [nativeContext deactivate];
    if(self.owner.firstResponder==self)[self.owner makeFirstResponder:nil];
}
- (BOOL)handleKey:(NSEvent *)event
{
    inputEvent=event;handled=NO;
    BOOL consumed=[self.inputContext handleEvent:event];inputEvent=nil;
    return consumed||handled;
}
- (BOOL)sendText:(NSString *)text kind:(unsigned)kind selected:(NSRange)selected
{
    NSData *bytes=[text dataUsingEncoding:NSUTF8StringEncoding];
    if(!bytes||bytes.length>GV_DIRECT_TEXT_LIMIT||(bytes.length&&memchr(bytes.bytes,0,bytes.length))){fail_key_capture(self);NSBeep();return NO;}
    static uint32_t last_time;
    uint32_t time=native_server_time();
    if((int32_t)(time-last_time)<=0)time=last_time+1;
    if(!time)time=1;last_time=time;
    struct gv_direct_event event={.type=kind,.window=self.guestWindow,.time=time,
        .detail=self.inputID,.unicode=self.generation,.width=(uint32_t)bytes.length,
        .x=selected.location==NSNotFound ? 0:(int32_t)selected.location,.y=(int32_t)selected.length};
    BOOL captured;
    if(capture_key_text(self,event,bytes,&captured))return captured;
    NSUInteger offset=0;
    do {
        NSUInteger count=MIN(sizeof(event.text),bytes.length-offset);event.height=(uint32_t)offset;
        memset(event.text,0,sizeof(event.text));if(count)memcpy(event.text,(const char *)bytes.bytes+offset,count);
        if(!send_native_event(event))return NO;offset+=count;
    }while(offset<bytes.length);
    return YES;
}
- (void)insertText:(id)value replacementRange:(NSRange)range
{
    NSString *text=[value isKindOfClass:NSAttributedString.class] ? [value string]:value;
    handled=YES;if(![text isKindOfClass:NSString.class])return;
    if(range.location!=NSNotFound) {
        if(range.location>marked.length||range.length>marked.length-range.location){NSBeep();return;}
        if(marked.length)text=[marked.string stringByReplacingCharactersInRange:range withString:text];
    }
    if([self sendText:text kind:GV_DIRECT_TEXT_COMMIT selected:NSMakeRange(0,0)]){marked=nil;selection=NSMakeRange(NSNotFound,0);}
}
- (void)setMarkedText:(id)value selectedRange:(NSRange)selected replacementRange:(NSRange)range
{
    NSAttributedString *text=[value isKindOfClass:NSAttributedString.class] ? value:
        [value isKindOfClass:NSString.class] ? [[NSAttributedString alloc] initWithString:value]:nil;
    handled=YES;if(!text)return;
    if(selected.location==NSNotFound||selected.location>text.length)selected=NSMakeRange(text.length,0);
    selected.length=MIN(selected.length,text.length-selected.location);
    if(range.location!=NSNotFound) {
        if(range.location>marked.length||range.length>marked.length-range.location){NSBeep();return;}
        if(marked.length) {
            NSMutableAttributedString *combined=[marked mutableCopy];
            [combined replaceCharactersInRange:range withAttributedString:text];text=combined;
            selected.location+=range.location;
        }
    }
    if([self sendText:text.string kind:GV_DIRECT_PREEDIT selected:selected]){marked=[text copy];selection=selected;}
}
- (void)unmarkText
{
    if(marked.length&&!discarding&&![self sendText:marked.string kind:GV_DIRECT_TEXT_COMMIT selected:NSMakeRange(0,0)])return;
    marked=nil;selection=NSMakeRange(NSNotFound,0);
}
- (void)resetComposition
{
    discarding=YES;[nativeContext discardMarkedText];[self unmarkText];discarding=NO;
}
- (BOOL)hasMarkedText{return marked.length!=0;}
- (NSRange)markedRange{return marked.length ? NSMakeRange(0,marked.length):NSMakeRange(NSNotFound,0);}
- (NSRange)selectedRange{return marked.length ? selection:NSMakeRange(NSNotFound,0);}
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText{return @[];}
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)range actualRange:(NSRangePointer)actual
{
    if(range.location==NSNotFound||range.location>=marked.length){if(actual)*actual=NSMakeRange(NSNotFound,0);return nil;}
    range.length=MIN(range.length,marked.length-range.location);if(actual)*actual=range;
    return [marked attributedSubstringFromRange:range];
}
- (NSUInteger)characterIndexForPoint:(NSPoint)point{(void)point;return NSNotFound;}
- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actual
{
    if(actual)*actual=NSMakeRange(range.location==NSNotFound ? 0:range.location,0);
    NSView *view=self.owner.contentView;NSRect rect=self.caretRect;
    rect.origin.x+=self.owner.xBorderWidth;
    rect.origin.y=NSHeight(view.bounds)-rect.origin.y-self.owner.xBorderWidth;
    return [self.owner convertRectToScreen:[view convertRect:rect toView:nil]];
}
- (NSInteger)windowLevel{return self.owner.level;}
- (BOOL)drawsVerticallyForCharacterAtIndex:(NSUInteger)index{(void)index;return NO;}
- (void)doCommandBySelector:(SEL)selector
{
    (void)selector;handled=YES;
    if(!capture_key_command(self)&&inputEvent)[self.owner sendKey:inputEvent];
}
@end

#include "key-host.h"

static void attach_input_client(DirectInputView *client,DirectWindow *window)
{
    if(client.owner!=window) {
        [client deactivate];
        if(client.owner.textInput==client)client.owner.textInput=nil;
        [client removeFromSuperview];client.owner=window;
        if(window)[window.contentView addSubview:client];
    }
    if(client.enabled&&window) {
        if(window.textInput!=client){[window.textInput deactivate];window.textInput=client;}
        [client activate];
    } else if(window.textInput==client){[client deactivate];window.textInput=nil;}
}

@interface DirectApplicationDelegate : NSObject <NSApplicationDelegate>
@property(nonatomic, weak) DirectWindow *primaryWindow;
@end

@implementation DirectApplicationDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender
{
    (void) sender;
    // The original application decides whether to save, discard, or cancel.
    return [self.primaryWindow requestGuestClose] ? NSTerminateCancel : NSTerminateNow;
}
@end

static DirectApplicationDelegate *application_delegate;

@interface DirectMenuBar : NSMenu
@property(nonatomic,strong) NSEvent *keyEquivalentEvent;
@end

@implementation DirectMenuBar
- (BOOL)performKeyEquivalent:(NSEvent *)event
{
    NSEvent *previous = self.keyEquivalentEvent;
    self.keyEquivalentEvent = event;
    @try {
        return [super performKeyEquivalent:event];
    } @finally {
        self.keyEquivalentEvent = previous;
    }
}
@end

@interface DirectGuestMenu : NSMenu
@property(nonatomic) uint32_t guestAction;
@property(nonatomic) NSUInteger revision;
@end

@implementation DirectGuestMenu
@end

@interface DirectMenus : NSObject <NSMenuDelegate>
- (instancetype)initWithApplication:(NSApplication *)app;
- (BOOL)update:(const struct gv_direct_menu_item *)items count:(NSUInteger)count;
@end

static void place_menu_item(NSMenu *menu, NSMenuItem *item, NSInteger position)
{
    NSInteger previous = [menu indexOfItem:item];
    if (previous == position)
        return;
    if (previous >= 0)
        [menu removeItemAtIndex:previous];
    [menu insertItem:item atIndex:position];
}

@implementation DirectMenus {
    DirectMenuBar *bar;
    NSMenu *window_menu;
    NSMenuItem *window_item;
    NSMenuItem *guest_windows;
    NSMutableArray<NSMenuItem *> *guest_roots;
    NSMutableSet<NSMenu *> *tracking;
    NSData *snapshot;
    NSUInteger revision, installed_revision;
}

- (instancetype)initWithApplication:(NSApplication *)app
{
    self = [super init];
    if (!self)
        return nil;
    bar = [[DirectMenuBar alloc] initWithTitle:@""];
    NSMenu *app_menu = [[NSMenu alloc] initWithTitle:@"Qt Cocoa Host"];
    NSMenuItem *quit = [app_menu addItemWithTitle:@"Quit Qt Cocoa Host"
                                         action:@selector(terminate:) keyEquivalent:@"q"];
    quit.target = app;
    NSMenuItem *app_item = [bar addItemWithTitle:@"" action:NULL keyEquivalent:@""];
    app_item.submenu = app_menu;

    window_menu = [[NSMenu alloc] initWithTitle:@"Window"];
    window_menu.delegate = self;
    // AppKit's automatic Windows-menu validation overrides the guest submenu's
    // state. The guest supplies its enabled flags; validate Cocoa actions below.
    window_menu.autoenablesItems = NO;
    [window_menu addItemWithTitle:@"Close Window" action:@selector(performClose:) keyEquivalent:@"w"];
    [window_menu addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [window_menu addItem:NSMenuItem.separatorItem];
    window_item = [bar addItemWithTitle:@"Window" action:NULL keyEquivalent:@""];
    window_item.submenu = window_menu;
    app.mainMenu = bar;
    app.windowsMenu = window_menu;
    guest_roots = [NSMutableArray new];
    tracking = [NSMutableSet new];
    return self;
}

- (void)trigger:(NSMenuItem *)sender
{
    NSEvent *key = bar.keyEquivalentEvent;
    DirectWindow *window = (DirectWindow *)NSApp.keyWindow;
    if (key.type == NSEventTypeKeyDown && [window isKindOfClass:DirectWindow.class]) {
        // Qt must resolve a shortcut against its focused editor before QAction.
        // A menu click has no scoped key event and still activates the action.
        if (trace_input)
            printf("gv-direct: native menu key action=%u title=%s window=%u\n",
                (uint32_t)sender.tag,sender.title.UTF8String,window.guestID);
        [window sendKey:key];
        return;
    }
    if (getenv("GVN_DIRECT_TRACE_INPUT"))
        printf("gv-direct: native menu action=%u title=%s\n", (uint32_t) sender.tag,sender.title.UTF8String);
    send_native_event((struct gv_direct_event){.type = GV_DIRECT_MENU_TRIGGER, .detail = (uint32_t) sender.tag});
}

- (NSMenuItem *)itemAtIndex:(NSUInteger)index reusing:(NSMenuItem *)native
{
    const struct gv_direct_menu_item *items = snapshot.bytes;
    const struct gv_direct_menu_item *item = &items[index];
    if (item->flags & GV_DIRECT_MENU_SEPARATOR)
        return native.isSeparatorItem ? native : NSMenuItem.separatorItem;
    NSString *title = [[NSString alloc] initWithBytes:item->title
                                              length:strnlen(item->title, sizeof(item->title))
                                            encoding:NSUTF8StringEncoding];
    if (!title.length)
        return nil;
    BOOL submenu = (item->flags & GV_DIRECT_MENU_SUBMENU) != 0;
    NSString *key = @"";
    if (item->key >= 0x20 && item->key <= 0x7e) {
        unichar character = (unichar) item->key;
        key = [NSString stringWithCharacters:&character length:1];
    }
    if (!native || native.isSeparatorItem)
        native = [[NSMenuItem alloc] initWithTitle:title action:NULL keyEquivalent:@""];
    native.title = title;
    native.action = submenu ? NULL : @selector(trigger:);
    native.keyEquivalent = submenu ? @"" : key;
    native.tag = item->action;
    native.enabled = (item->flags & GV_DIRECT_MENU_ENABLED) != 0;
    native.state = item->flags & GV_DIRECT_MENU_CHECKED ? NSControlStateValueOn : NSControlStateValueOff;
    if (submenu) {
        DirectGuestMenu *menu = (DirectGuestMenu *) native.submenu;
        if (!menu)
            menu = [[DirectGuestMenu alloc] initWithTitle:title];
        menu.title = title;
        menu.guestAction = item->action;
        menu.autoenablesItems = NO;
        menu.delegate = self;
        [self populate:menu parent:index + 1];
        if (native.submenu != menu)
            native.submenu = menu;
    } else {
        native.submenu = nil;
        native.target = self;
        NSEventModifierFlags modifiers = 0;
        if (item->modifiers & GV_DIRECT_CONTROL)
            modifiers |= NSEventModifierFlagCommand;
        if (item->modifiers & GV_DIRECT_COMMAND)
            modifiers |= NSEventModifierFlagControl;
        if (item->modifiers & GV_DIRECT_SHIFT)
            modifiers |= NSEventModifierFlagShift;
        if (item->modifiers & GV_DIRECT_OPTION)
            modifiers |= NSEventModifierFlagOption;
        native.keyEquivalentModifierMask = modifiers;
    }
    return native;
}

- (void)populate:(DirectGuestMenu *)menu parent:(NSUInteger)parent
{
    const struct gv_direct_menu_item *items = snapshot.bytes;
    NSUInteger count = snapshot.length / sizeof(*items);
    NSInteger position = 0;
    for (NSUInteger index = parent; index < count; ++index) {
        if (items[index].parent != parent)
            continue;
        NSMenuItem *existing = [menu itemWithTag:items[index].action];
        if ((items[index].flags & GV_DIRECT_MENU_SEPARATOR) && position < menu.numberOfItems)
            existing = [menu itemAtIndex:position];
        NSMenuItem *item = [self itemAtIndex:index reusing:existing];
        if (item.isSeparatorItem)
            item.tag = items[index].action;
        if (item)
            place_menu_item(menu, item, position++);
    }
    while (menu.numberOfItems > position)
        [menu removeItemAtIndex:menu.numberOfItems - 1];
    menu.revision = revision;
}

- (void)installLatest
{
    if (tracking.count || installed_revision == revision)
        return;
    const struct gv_direct_menu_item *items = snapshot.bytes;
    NSUInteger count = snapshot.length / sizeof(*items);
    NSInteger position = 1;
    NSMenu *help = nil;
    NSMenuItem *windows = nil;
    NSMutableArray<NSMenuItem *> *roots = [NSMutableArray new];
    for (NSUInteger index = 0; index < count; ++index) {
        if (items[index].parent)
            continue;
        NSMenuItem *existing = guest_windows.tag == items[index].action ? guest_windows : [bar itemWithTag:items[index].action];
        NSMenuItem *item = [self itemAtIndex:index reusing:existing];
        if (!item)
            continue;
        if ([item.title isEqualToString:@"Windows"] || [item.title isEqualToString:@"Window"]) {
            item.title = @"Application Windows";
            // AppKit inserts and arranges its own Window commands. Preserve
            // their resulting order when refreshing the guest submenu.
            if ([window_menu indexOfItem:item] < 0)
                place_menu_item(window_menu, item, MIN(2,window_menu.numberOfItems));
            place_menu_item(bar, window_item, position++);
            windows = item;
        } else {
            place_menu_item(bar, item, position++);
            [roots addObject:item];
            if ([item.title isEqualToString:@"Help"])
                help = item.submenu;
        }
    }
    for (NSMenuItem *item in guest_roots)
        if (![roots containsObject:item])
            [bar removeItem:item];
    if (guest_windows && guest_windows != windows)
        [window_menu removeItem:guest_windows];
    guest_roots = roots;
    guest_windows = windows;
    if (NSApp.helpMenu != help)
        NSApp.helpMenu = help;
    if (!installed_revision)
        printf("gv-direct: Cocoa menu bar installed (%lu actions)\n", (unsigned long) count);
    installed_revision = revision;
}

- (BOOL)update:(const struct gv_direct_menu_item *)items count:(NSUInteger)count
{
    if (count > GV_DIRECT_MENU_LIMIT || (count && !items))
        return NO;
    uint8_t depth[GV_DIRECT_MENU_LIMIT];
    for (NSUInteger index = 0; index < count; ++index) {
        uint32_t parent = items[index].parent;
        if (!items[index].action || parent > index ||
            (parent && !(items[parent - 1].flags & GV_DIRECT_MENU_SUBMENU)))
            return NO;
        depth[index] = parent ? depth[parent - 1] + 1 : 0;
        if (depth[index] > GV_DIRECT_MENU_DEPTH)
            return NO;
    }
    snapshot = [NSData dataWithBytes:items length:count * sizeof(*items)];
    ++revision;
    // The guest prepares lazy menus asynchronously, after menuWillOpen returns.
    // Apply that result to the open menu as well as its children. Waiting for
    // tracking to finish left the first opening with the preceding contents.
    for (NSMenu *menu in tracking.allObjects) {
        if (![menu isKindOfClass:DirectGuestMenu.class])
            continue;
        DirectGuestMenu *guest = (DirectGuestMenu *)menu;
        NSUInteger index = 0;
        while (index < count && items[index].action != guest.guestAction)
            ++index;
        if (index < count && (items[index].flags & GV_DIRECT_MENU_SUBMENU))
            [self populate:guest parent:index + 1];
        else
            [menu cancelTracking];
    }
    // The native Window menu contains the guest's lazily prepared Windows
    // submenu. Refresh that entry while its parent is open, so its initially
    // disabled actions do not make the submenu permanently unreachable.
    if ([tracking containsObject:window_menu] && guest_windows &&
        ![tracking containsObject:guest_windows.submenu]) {
        for (NSUInteger index = 0; index < count; ++index) {
            if (items[index].action == (uint32_t) guest_windows.tag) {
                [self itemAtIndex:index reusing:guest_windows];
                guest_windows.title = @"Application Windows";
                break;
            }
        }
    }
    [self installLatest];
    return YES;
}

- (void)menuNeedsUpdate:(NSMenu *)menu
{
    if (menu == window_menu) {
        for (NSMenuItem *item in menu.itemArray) {
            if (item.submenu || !item.action || item.target == self)
                continue;
            id target = [NSApp targetForAction:item.action to:item.target from:item];
            item.enabled = target != nil;
            if ([target respondsToSelector:@selector(validateMenuItem:)])
                item.enabled = [(id<NSMenuItemValidation>) target validateMenuItem:item];
        }
        return;
    }
    DirectGuestMenu *guest = (DirectGuestMenu *) menu;
    if (guest.revision != revision && ![tracking containsObject:menu]) {
        const struct gv_direct_menu_item *items = snapshot.bytes;
        NSUInteger count = snapshot.length / sizeof(*items);
        NSUInteger index = 0;
        while (index < count && items[index].action != guest.guestAction)
            ++index;
        [self populate:guest parent:index + 1];
    }
}

- (void)menuWillOpen:(NSMenu *)menu
{
    [tracking addObject:menu];
    send_native_event((struct gv_direct_event){.type = GV_DIRECT_MENU_PREPARE,
        .detail = menu == window_menu ? (uint32_t) guest_windows.tag : ((DirectGuestMenu *) menu).guestAction});
}

- (void)menuDidClose:(NSMenu *)menu
{
    send_native_event((struct gv_direct_event){.type = GV_DIRECT_MENU_CLOSED,
        .detail = menu == window_menu ? (uint32_t) guest_windows.tag : ((DirectGuestMenu *) menu).guestAction});
    [tracking removeObject:menu];
    dispatch_async(dispatch_get_main_queue(), ^{ [self installLatest]; });
}

- (void)menu:(NSMenu *)menu willHighlightItem:(NSMenuItem *)item
{
    if(item && !item.isSeparatorItem && (item==guest_windows || [menu isKindOfClass:DirectGuestMenu.class]))
        send_native_event((struct gv_direct_event){.type=GV_DIRECT_MENU_HOVER,.detail=(uint32_t)item.tag});
}
@end

static DirectMenus *application_menus;

@interface DirectRasterView : NSView
@property(nonatomic, strong) NSBitmapImageRep *bitmap;
@property(nonatomic,strong) NSBezierPath *shapeClip;
@end

@implementation DirectRasterView
- (void)drawRect:(NSRect)dirtyRect
{
    (void) dirtyRect;
    [NSGraphicsContext saveGraphicsState];
    if(self.shapeClip)[self.shapeClip addClip];
    [self.bitmap drawInRect:self.bounds];
    [NSGraphicsContext restoreGraphicsState];
}
@end

@interface DirectSurfaceView : NSView
@property(nonatomic) unsigned borderWidth;
@property(nonatomic) uint32_t borderPixel;
@property(nonatomic,strong) NSBitmapImageRep *borderTile;
@property(nonatomic,strong) NSBezierPath *shapeBounding,*shapeInterior;
@end
@implementation DirectSurfaceView
- (void)drawRect:(NSRect)dirtyRect
{
    (void)dirtyRect;
    if (!self.borderWidth&&!self.shapeBounding) return;
    [NSGraphicsContext saveGraphicsState];
    NSBezierPath *ring=self.shapeBounding ? [self.shapeBounding copy]:[NSBezierPath bezierPathWithRect:self.bounds];
    if(self.shapeInterior)[ring appendBezierPath:self.shapeInterior];
    else [ring appendBezierPathWithRect:NSInsetRect(self.bounds,self.borderWidth,self.borderWidth)];
    ring.windingRule=NSEvenOddWindingRule;[ring addClip];
    if (self.borderTile) {
        NSImage *image=[[NSImage alloc] initWithSize:NSMakeSize(self.borderTile.pixelsWide,self.borderTile.pixelsHigh)];
        [image addRepresentation:self.borderTile];
        [[NSGraphicsContext currentContext] setPatternPhase:NSMakePoint(self.borderWidth,NSHeight(self.bounds)-self.borderWidth)];
        [[NSColor colorWithPatternImage:image] setFill];
    } else [[NSColor colorWithSRGBRed:((self.borderPixel>>16)&255)/255.0
        green:((self.borderPixel>>8)&255)/255.0 blue:(self.borderPixel&255)/255.0 alpha:1] setFill];
    NSRectFill(self.bounds);[NSGraphicsContext restoreGraphicsState];
}
@end

@interface DirectClipView : NSClipView
@property(nonatomic) uint32_t stackRank;
@end
@implementation DirectClipView
@end
static NSComparisonResult compare_clips(NSView *left, NSView *right, void *unused)
{
    (void)unused;
    if (![left isKindOfClass:DirectClipView.class] || ![right isKindOfClass:DirectClipView.class])
        return NSOrderedSame;
    uint32_t a = ((DirectClipView *)left).stackRank, b = ((DirectClipView *)right).stackRank;
    return a < b ? NSOrderedAscending : a > b ? NSOrderedDescending : NSOrderedSame;
}
static NSMutableDictionary<NSNumber *, DirectClipView *> *drawable_clips;
static NSMutableDictionary<NSNumber *, NSValue *> *drawable_clip_rects;
static NSMutableDictionary<NSNumber *, NSNumber *> *drawable_ranks;
static NSMutableDictionary<NSNumber *, NSNumber *> *drawable_borders, *drawable_border_pixels;
static NSMutableDictionary<NSNumber *, NSBitmapImageRep *> *border_tiles;
static NSMutableDictionary<NSNumber *, DirectWindow *> *windows;
static NSMutableDictionary<NSNumber *, NSData *> *window_wm;
#include "gl-control-state.h"
@interface DirectGLState : NSObject {
@public
    unsigned errors;
    bool bound;
}
@property(nonatomic,strong) DirectGLControl *control;
@end
@implementation DirectGLState
@end
static NSMutableDictionary<NSNumber *, NSOpenGLContext *> *contexts;
static NSMutableDictionary<NSNumber *, DirectGLState *> *gl_states;
static NSMutableDictionary<NSNumber *, NSMutableData *> *selection_buffers;
static NSMutableDictionary<NSNumber *, NSNumber *> *selection_lengths;
static NSMutableDictionary<NSNumber *, NSMutableData *> *feedback_buffers;
static NSMutableDictionary<NSNumber *, NSNumber *> *feedback_lengths;
static NSMutableDictionary<NSNumber *, NSOpenGLView *> *drawables;
static NSMutableDictionary<NSNumber *, NSWindow *> *offscreen_windows;
static NSMutableDictionary<NSNumber *, DirectRasterView *> *rasters;
static NSMutableDictionary<NSNumber *, NSData *> *drawable_shapes;
static NSMutableDictionary<NSNumber *, DirectRasterView *> *shaped_gl;
static NSTimer *shape_input_timer;
static NSMutableDictionary<NSNumber *, NSNumber *> *drawable_windows;
static NSMutableDictionary<NSNumber *, NSValue *> *drawable_frames;
static NSMutableDictionary<NSNumber *, NSNumber *> *drawable_hidden;
static NSOpenGLPixelFormat *single_format, *double_format;

static const struct gv_direct_box *shape_boxes(NSData *data,unsigned kind,unsigned *count)
{
    const struct gv_direct_shape *header=data.bytes;
    const struct gv_direct_box *boxes=(const void *)(header+1);
    if(kind==0){*count=header->bounding;return boxes;}
    boxes+=header->bounding;
    if(kind==1){*count=header->clip;return boxes;}
    *count=header->input;return boxes+header->clip;
}
static NSBezierPath *shape_path(NSData *data,unsigned kind,unsigned height,unsigned border)
{
    if(!data)return nil;unsigned count;const struct gv_direct_box *boxes=shape_boxes(data,kind,&count);
    NSBezierPath *path=[NSBezierPath bezierPath];
    for(unsigned i=0;i<count;++i)[path appendBezierPathWithRect:NSMakeRect(boxes[i].x1+border,
        (int64_t)height+border-boxes[i].y2,boxes[i].x2-boxes[i].x1,boxes[i].y2-boxes[i].y1)];
    return path;
}
static bool shape_input_at(uint32_t id,int x,int y)
{
    NSData *data=drawable_shapes[@(id)];if(!data)return true;
    unsigned count;const struct gv_direct_box *boxes=shape_boxes(data,2,&count);
    for(unsigned i=0;i<count;++i)if(x>=boxes[i].x1&&x<boxes[i].x2&&y>=boxes[i].y1&&y<boxes[i].y2)return true;
    return false;
}
#include "cursor-host.h"
#include "pointer-host.h"
static void refresh_shape_input(void)
{
    for(DirectWindow *window in windows.allValues)[window refreshShapeInput];
}
static void update_window_shape(DirectWindow *window)
{
    if(!window)return;
    bool shaped=drawable_shapes[@(window.guestID)]!=nil;
    window.opaque=!shaped&&!window.inputOnly;
    window.backgroundColor=(shaped||window.inputOnly) ? NSColor.clearColor:window.normalBackground;
    [window invalidateShadow];[window refreshShapeInput];
    if(drawable_shapes.count&&!shape_input_timer)
        shape_input_timer=[NSTimer scheduledTimerWithTimeInterval:1.0/60 repeats:YES block:^(NSTimer *timer){(void)timer;refresh_shape_input();}];
    else if(!drawable_shapes.count&&shape_input_timer){[shape_input_timer invalidate];shape_input_timer=nil;}
}

static DirectWindow *blocking_modal(DirectWindow *receiver)
{
    for (NSWindow *candidate in NSApp.orderedWindows) {
        if (![candidate isKindOfClass:DirectWindow.class]) continue;
        DirectWindow *modal=(DirectWindow *)candidate;
        if (!modal.guestMapped || !modal.isVisible ||
            !(modal.wmHints.state & GV_DIRECT_WM_MODAL)) continue;
        if (modal == receiver) return nil;
        bool child=false;
        DirectWindow *a=receiver;
        for (NSUInteger depth=0; a && depth<=windows.count; ++depth,a=windows[@(a.wmHints.transient)]) {
            if (a.wmHints.transient == modal.guestID) { child=true;break; }
        }
        if (child) continue;
        uint32_t parent = modal.wmHints.transient;
        if (!parent || !windows[@(parent)]) {
            uint32_t group=modal.wmHints.group;
            if (group && receiver.wmHints.group != group && receiver.guestID != group) continue;
            return modal;
        }
        DirectWindow *ancestor = receiver;
        for (NSUInteger depth=0;ancestor && depth<=windows.count;++depth) {
            if (ancestor.guestID == parent) return modal;
            ancestor = windows[@(ancestor.wmHints.transient)];
        }
    }
    return nil;
}

static void record_native_state(DirectWindow *window, struct gv_direct_wm state)
{
    window_wm[@(window.guestID)] = [NSData dataWithBytes:&state length:sizeof(state)];
    send_native_event((struct gv_direct_event){.type=GV_DIRECT_WM_STATE,.window=window.guestID,.detail=state.state});
}

static void forget_window(NSNumber *key)
{
    DirectWindow *window=windows[key];
    if(!window)return;
    window.guestMapped=NO;
    for(DirectInputView *client in text_clients.allValues)
        if(client.owner==window){[client resetComposition];attach_input_client(client,nil);}
    [window.parentWindow removeChildWindow:window];
    for (NSWindow *child in [window.childWindows copy]) [window removeChildWindow:child];
    [window close];
    [windows removeObjectForKey:key];
    if (application_delegate.primaryWindow == window) {
        application_delegate.primaryWindow=nil;
        for (DirectWindow *candidate in windows.allValues)
            if (!candidate.unmanaged && (!application_delegate.primaryWindow || candidate.guestMapped)) {
                application_delegate.primaryWindow=candidate;
                if (candidate.guestMapped) break;
            }
    }
}

static bool motif_enabled(uint32_t mask, uint32_t bit)
{
    return mask & 1 ? !(mask & bit) : (mask & bit) != 0;
}

static void apply_wm(DirectWindow *window, struct gv_direct_wm hints)
{
    if (!window) return;
    struct gv_direct_wm old_hints=window.wmHints;
    if(trace_wm)fprintf(stderr,"gv-direct: wm apply window=%u old=%u requested=%u applied=%u fullscreen=%d transition=%d\n",
        window.guestID,old_hints.state,hints.state,window.appliedState,(window.styleMask&NSWindowStyleMaskFullScreen)!=0,window.fullscreenTransition);
    if (window.hasWMHints && !memcmp(&old_hints,&hints,sizeof(hints)) &&
        window.appliedState == hints.state && window.parentWindow == windows[@(hints.transient)] &&
        (window.fullscreenTransition||window.fullscreenRetryScheduled||
         ((window.styleMask&NSWindowStyleMaskFullScreen)!=0)==((hints.state&GV_DIRECT_WM_FULLSCREEN)!=0))) return;
    if((window.fullscreenTransition||window.fullscreenRetryScheduled)&&
       ((old_hints.state^hints.state)&GV_DIRECT_WM_FULLSCREEN))window.fullscreenRequestPending=YES;
    uint32_t previous_state = window.appliedState;
    window.wmHints = hints;
    window.hasWMHints = YES;
    if (window.unmanaged) return;
    NSRect content = [window contentRectForFrameRect:window.frame];
    NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    if ((hints.motif_flags & 2) && !motif_enabled(hints.decorations,8)) style = NSWindowStyleMaskBorderless;
    bool resize = !(hints.motif_flags & 1) || motif_enabled(hints.functions,2);
    bool fixed = (hints.normal_flags & ((1u<<4)|(1u<<5))) == ((1u<<4)|(1u<<5)) &&
        hints.min_width == hints.max_width && hints.min_height == hints.max_height;
    if (!resize || fixed) style &= ~NSWindowStyleMaskResizable;
    if ((hints.motif_flags & 1) && !motif_enabled(hints.functions,8)) style &= ~NSWindowStyleMaskMiniaturizable;
    if ((hints.motif_flags & 1) && !motif_enabled(hints.functions,32)) style &= ~NSWindowStyleMaskClosable;
    style |= window.styleMask & NSWindowStyleMaskFullScreen;
    window.applyingGuestFrame = YES;
    if (window.styleMask != style) window.styleMask = style;
    window.movable = !(hints.motif_flags & 1) || motif_enabled(hints.functions,4);
    [window standardWindowButton:NSWindowZoomButton].enabled = resize &&
        (!(hints.motif_flags & 1) || motif_enabled(hints.functions,16));
    int width = (int)lround(content.size.width)-2*window.xBorderWidth, height = (int)lround(content.size.height)-2*window.xBorderWidth;
    gv_constrain_size(&hints,&width,&height);
    content.origin.y += content.size.height - height - 2*window.xBorderWidth;
    content.size = NSMakeSize(width+2*window.xBorderWidth,height+2*window.xBorderWidth);
    NSRect desired_frame=[window frameRectForContentRect:content];
    if (!NSEqualRects(window.frame,desired_frame)) [window setFrame:desired_frame display:YES];
    window.applyingGuestFrame = NO;
    window.contentMinSize = NSMakeSize(gv_hint_clamp(hints.normal_flags & (1u<<4) ? hints.min_width :
                                                    hints.normal_flags & (1u<<8) ? hints.base_width : 1,1,16384),
                                       gv_hint_clamp(hints.normal_flags & (1u<<4) ? hints.min_height :
                                                    hints.normal_flags & (1u<<8) ? hints.base_height : 1,1,16384));
    window.contentMaxSize = NSMakeSize((hints.normal_flags & (1u<<5)) ? gv_hint_clamp(hints.max_width,width,16384) : 16384,
                                       (hints.normal_flags & (1u<<5)) ? gv_hint_clamp(hints.max_height,height,16384) : 16384);
    window.contentMinSize=NSMakeSize(window.contentMinSize.width+2*window.xBorderWidth,window.contentMinSize.height+2*window.xBorderWidth);
    window.contentMaxSize=NSMakeSize(window.contentMaxSize.width+2*window.xBorderWidth,window.contentMaxSize.height+2*window.xBorderWidth);
    DirectWindow *parent = windows[@(hints.transient)];
    for (NSWindow *ancestor=parent;ancestor;ancestor=ancestor.parentWindow)
        if (ancestor == window) { parent=nil; break; }
    if (window.parentWindow != parent) {
        [window.parentWindow removeChildWindow:window];
        if (parent) [parent addChildWindow:window ordered:NSWindowAbove];
    }
    window.level = hints.state & GV_DIRECT_WM_ABOVE ? NSFloatingWindowLevel :
        hints.state & GV_DIRECT_WM_BELOW ? NSNormalWindowLevel - 1 : NSNormalWindowLevel;
    if (window.isVisible || window.isMiniaturized) {
        if ((hints.state & GV_DIRECT_WM_HIDDEN) && !window.isMiniaturized) [window miniaturize:nil];
        else if (!(hints.state & GV_DIRECT_WM_HIDDEN) && window.isMiniaturized) [window deminiaturize:nil];
        bool fullscreen = (window.styleMask & NSWindowStyleMaskFullScreen) != 0;
        if (((hints.state & GV_DIRECT_WM_FULLSCREEN) != 0) != fullscreen && !window.fullscreenTransition && !window.fullscreenRetryScheduled)
            [window toggleFullScreen:nil];
        uint32_t maximize = hints.state & GV_DIRECT_WM_MAXIMIZED;
        if (maximize != (previous_state & GV_DIRECT_WM_MAXIMIZED) && !fullscreen) {
            NSRect frame = window.frame;
            if (!(previous_state & GV_DIRECT_WM_MAXIMIZED)) window.restoreFrame = frame;
            NSRect usable = (window.screen ?: NSScreen.mainScreen).visibleFrame;
            if (maximize & GV_DIRECT_WM_MAX_HORZ) { frame.origin.x=usable.origin.x; frame.size.width=usable.size.width; }
            else { frame.origin.x=window.restoreFrame.origin.x; frame.size.width=window.restoreFrame.size.width; }
            if (maximize & GV_DIRECT_WM_MAX_VERT) { frame.origin.y=usable.origin.y; frame.size.height=usable.size.height; }
            else { frame.origin.y=window.restoreFrame.origin.y; frame.size.height=window.restoreFrame.size.height; }
            [window setFrame:[window constrainedFrame:frame] display:YES];
        }
        window.appliedState=hints.state;
    }
    [window sendGeometry];
}

static bool valid_surface_size(unsigned width, unsigned height, unsigned border)
{
    uint64_t outer_width=(uint64_t)width+2*(uint64_t)border, outer_height=(uint64_t)height+2*(uint64_t)border;
    return width && height && border<=65535 && outer_width<=16384 && outer_height<=16384 &&
        outer_width*outer_height<=GV_DIRECT_TRANSFER_LIMIT/4;
}

static NSRect content_rect(struct gv_direct_request request)
{
    NSRect root = screen_root();
    return NSMakeRect(NSMinX(root) + request.x, NSMaxY(root) - request.y - request.height - 2*request.border_width,
                      request.width+2*request.border_width, request.height+2*request.border_width);
}

static void set_window_frame_display(DirectWindow *window, struct gv_direct_request request,bool display)
{
    window.applyingGuestFrame = YES;
    int border_delta=2*((int)request.border_width-(int)window.xBorderWidth);
    if (border_delta && window.hasWMHints) {
        window.contentMinSize=NSMakeSize(MAX(1,window.contentMinSize.width+border_delta),MAX(1,window.contentMinSize.height+border_delta));
        window.contentMaxSize=NSMakeSize(MAX(1,window.contentMaxSize.width+border_delta),MAX(1,window.contentMaxSize.height+border_delta));
    }
    window.xBorderWidth=request.border_width;
    [window setFrame:[window frameRectForContentRect:content_rect(request)] display:display];
    [window expectGeometry:content_rect(request)];
    window.applyingGuestFrame = NO;
}
static void set_window_frame(DirectWindow *window,struct gv_direct_request request)
{
    set_window_frame_display(window,request,true);
}

static void set_window_title(DirectWindow *window, const char *title, size_t capacity)
{
    size_t length = strnlen(title, capacity);
    NSString *name = [[NSString alloc] initWithBytes:title length:length encoding:NSUTF8StringEncoding];
    if (name)
        window.title = name.length ? name : @"Linux Application";
}

static void drop_drawable(NSNumber *key)
{
    NSOpenGLView *view = drawables[key];
    if (view) {
        for (NSOpenGLContext *context in contexts.allValues) {
            if (context.view == view) {
                if (NSOpenGLContext.currentContext == context)
                    [NSOpenGLContext clearCurrentContext];
                [context clearDrawable];
            }
        }
        [view removeFromSuperview];
        [drawables removeObjectForKey:key];
    }
    [drawable_clips[key] removeFromSuperview];
    [drawable_clips removeObjectForKey:key];
    [drawable_clip_rects removeObjectForKey:key];
    [drawable_ranks removeObjectForKey:key];
    [drawable_borders removeObjectForKey:key];[drawable_border_pixels removeObjectForKey:key];
    [border_tiles removeObjectForKey:key];
    [offscreen_windows[key] close];
    [offscreen_windows removeObjectForKey:key];
    [rasters[key] removeFromSuperview];
    [rasters removeObjectForKey:key];
    [drawable_windows removeObjectForKey:key];
    [drawable_frames removeObjectForKey:key];
    [drawable_hidden removeObjectForKey:key];
    [drawable_shapes removeObjectForKey:key];[shaped_gl[key] removeFromSuperview];[shaped_gl removeObjectForKey:key];
    if(!drawable_shapes.count&&shape_input_timer){[shape_input_timer invalidate];shape_input_timer=nil;}
}

static bool shape_composite(NSNumber *key)
{
    NSData *data=drawable_shapes[key];if(!data)return false;
    unsigned nb,nc;const struct gv_direct_box *b=shape_boxes(data,0,&nb),*c=shape_boxes(data,1,&nc);
    NSRect clip=drawable_clip_rects[key].rectValue,frame=drawable_frames[key].rectValue;
    if(nb!=1||nc!=1)return true;
    return b->x1!=NSMinX(clip)||b->y1!=NSMinY(clip)||b->x2!=NSMaxX(clip)||b->y2!=NSMaxY(clip)||
        c->x1!=MAX(0,NSMinX(clip))||c->y1!=MAX(0,NSMinY(clip))||
        c->x2!=MIN(NSWidth(frame),NSMaxX(clip))||c->y2!=MIN(NSHeight(frame),NSMaxY(clip));
}
static bool snapshot_shape(NSNumber *key);
static void discard_shape_storage(NSNumber *key,NSData *data);
static bool get_drawable_image(struct gv_direct_request request,void *data,struct gv_direct_reply *reply);

static void attach_drawable(NSNumber *key)
{
    NSView *container = windows[drawable_windows[key]].contentView;
    if (!container) {
        /* An unmapped ancestor may never have had a Cocoa shell. Detach its
         * old visible clip, but keep GL attached to a private hidden drawable
         * until that ancestor is mapped. Closing the old shell must not retire
         * the live guest drawable or discard its depth/stencil storage. */
        [drawable_clips[key] removeFromSuperview];
        NSOpenGLView *view=drawables[key];
        if(view) {
            NSSize size=drawable_frames[key].rectValue.size;NSWindow *hidden=offscreen_windows[key];
            if(!hidden) {
                hidden=[[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,size.width,size.height)
                    styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
                if(!hidden)_exit(71);
                hidden.releasedWhenClosed=NO;hidden.excludedFromWindowsMenu=YES;offscreen_windows[key]=hidden;
            }
            if(hidden.contentView!=view){[view removeFromSuperview];hidden.contentView=view;}
            [hidden setContentSize:size];view.frame=NSMakeRect(0,0,size.width,size.height);
            [view.openGLContext update];
            for(NSOpenGLContext *context in contexts.allValues)if(context.view==view)[context update];
        }
        return;
    }
    NSView *gl = drawables[key], *raster = rasters[key];
    NSRect full = drawable_frames[key].rectValue;
    NSRect clip_rect = drawable_clip_rects[key].rectValue;
    unsigned border=[drawable_borders[key] unsignedIntValue];
    NSSize outer=NSMakeSize(full.size.width+2*border,full.size.height+2*border);
    DirectClipView *clip = drawable_clips[key];
    if (!clip) {
        clip = [[DirectClipView alloc] initWithFrame:NSZeroRect];
        clip.drawsBackground = NO;
        clip.copiesOnScroll = NO;
        clip.documentView = [[DirectSurfaceView alloc] initWithFrame:NSMakeRect(0,0,outer.width,outer.height)];
        drawable_clips[key] = clip;
    }
    NSRect frame = NSMakeRect(full.origin.x + clip_rect.origin.x,
        NSHeight(container.bounds) - full.origin.y - NSMaxY(clip_rect),
        clip_rect.size.width, clip_rect.size.height);
    NSPoint origin = NSMakePoint(clip_rect.origin.x+border, full.size.height+border-NSMaxY(clip_rect));
    uint32_t rank = [drawable_ranks[key] unsignedIntValue];
    bool reordered = clip.superview != container || clip.stackRank != rank;
    bool changed = reordered || !NSEqualRects(clip.frame, frame) ||
        !NSEqualPoints(clip.bounds.origin, origin) || !NSEqualSizes(clip.documentView.frame.size, outer);
    clip.stackRank = rank;
    if (clip.superview != container) [container addSubview:clip];
    if (reordered) [container sortSubviewsUsingFunction:compare_clips context:NULL];
    clip.hidden = [drawable_hidden[key] boolValue] || NSIsEmptyRect(clip_rect);
    clip.frame = frame;
    NSRect bounds = NSMakeRect(border,border,full.size.width,full.size.height);
    clip.documentView.frame = NSMakeRect(0,0,outer.width,outer.height);
    [clip scrollToPoint:origin];
    DirectSurfaceView *document = (DirectSurfaceView *)clip.documentView;
    NSData *shape=drawable_shapes[key];
    if(shape||document.shapeBounding) {
        document.shapeBounding=shape_path(shape,0,full.size.height,border);
        document.shapeInterior=shape_path(shape,1,full.size.height,border);
        document.needsDisplay=YES;
    }
    uint32_t pixel=[drawable_border_pixels[key] unsignedIntValue];
    if (document.borderWidth != border || document.borderPixel != pixel || document.borderTile != border_tiles[key]) {
        document.borderWidth=border;document.borderPixel=pixel;document.borderTile=border_tiles[key];document.needsDisplay=YES;
    }
    if (raster && raster.superview != document) [document addSubview:raster positioned:NSWindowBelow relativeTo:nil];
    if (raster) raster.frame = bounds;
    if(raster)((DirectRasterView *)raster).shapeClip=shape_path(shape,1,full.size.height,0);
    if(gl&&shape_composite(key)) {
        /* Native GL keeps its logical-size framebuffer. AppKit composites the
         * shaped result locally, without changing GL state or transporting a frame. */
        NSWindow *hidden=offscreen_windows[key];
        if(!hidden){hidden=[[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,full.size.width,full.size.height)
            styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
            hidden.releasedWhenClosed=NO;hidden.excludedFromWindowsMenu=YES;offscreen_windows[key]=hidden;}
        if(hidden.contentView!=gl){[gl removeFromSuperview];hidden.contentView=gl;changed=true;}
        [hidden setContentSize:full.size];gl.frame=NSMakeRect(0,0,full.size.width,full.size.height);
        DirectRasterView *composite=shaped_gl[key];if(!composite){composite=[DirectRasterView new];shaped_gl[key]=composite;}
        composite.frame=bounds;composite.shapeClip=shape_path(shape,1,full.size.height,0);
        if(composite.superview!=document)[document addSubview:composite];
    } else {
        [shaped_gl[key] removeFromSuperview];[shaped_gl removeObjectForKey:key];
        if(gl&&gl.superview!=document){[document addSubview:gl];changed=true;}
        if(gl)gl.frame=bounds;
        if(gl&&offscreen_windows[key]){[offscreen_windows[key] close];[offscreen_windows removeObjectForKey:key];}
    }
    if (changed) {
        for (NSOpenGLContext *context in contexts.allValues)
            if (context.view == gl) [context update];
    }
}

static bool resize_raster(DirectRasterView *view, unsigned width, unsigned height)
{
    if (view.bitmap.pixelsWide == width && view.bitmap.pixelsHigh == height) return true;
    NSBitmapImageRep *bitmap=[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
        pixelsWide:width pixelsHigh:height bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES
        isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:(NSInteger)width*4 bitsPerPixel:32];
    if (!bitmap) return false;
    memset(bitmap.bitmapData,0,(size_t)bitmap.bytesPerRow*height);
    if (view.bitmap) {
        unsigned rows=MIN(height,view.bitmap.pixelsHigh), cols=MIN(width,view.bitmap.pixelsWide);
        for (unsigned y=0;y<rows;++y)
            memcpy(bitmap.bitmapData+y*bitmap.bytesPerRow,view.bitmap.bitmapData+y*view.bitmap.bytesPerRow,(size_t)cols*4);
    }
    view.bitmap=bitmap;
    view.needsDisplay=YES;
    return true;
}

static bool valid_drawable_geometry(struct gv_direct_request request)
{
    return valid_surface_size(request.width,request.height,request.border_width) &&
        request.clip_x>=-(int64_t)request.border_width && request.clip_y>=-(int64_t)request.border_width &&
        (int64_t)request.clip_x+request.clip_width<=(int64_t)request.width+request.border_width &&
        (int64_t)request.clip_y+request.clip_height<=(int64_t)request.height+request.border_width;
}

static void record_drawable(struct gv_direct_request request)
{
    NSNumber *key = @(request.drawable);
    drawable_windows[key] = @(request.window);
    drawable_hidden[key] = @((request.window_flags & GV_DIRECT_DRAWABLE_HIDDEN) != 0);
    drawable_frames[key] = [NSValue valueWithRect:NSMakeRect(request.x, request.y, request.width, request.height)];
    drawable_clip_rects[key] = [NSValue valueWithRect:NSMakeRect(request.clip_x, request.clip_y,
        request.clip_width, request.clip_height)];
    drawable_ranks[key] = @(request.stack_rank);
    drawable_borders[key]=@(request.border_width);drawable_border_pixels[key]=@(request.border_pixel);
}

static bool remember_drawable(struct gv_direct_request request)
{
    if (!valid_drawable_geometry(request)) return false;
    NSNumber *key=@(request.drawable);
    if (rasters[key] && !resize_raster(rasters[key],request.width,request.height)) return false;
    record_drawable(request);
    return true;
}

static bool validate_shape(struct gv_direct_request request,const void *payload,NSData **result)
{
    if(!request.drawable)return false;
    NSData *next=nil;
    if(request.data_bytes) {
        if(request.data_bytes<sizeof(struct gv_direct_shape))return false;
        const struct gv_direct_shape *h=payload;
        if(h->bounding>GV_SHAPE_RECTANGLE_LIMIT||h->clip>GV_SHAPE_RECTANGLE_LIMIT||h->input>GV_SHAPE_RECTANGLE_LIMIT||
           request.data_bytes!=sizeof(*h)+(size_t)(h->bounding+h->clip+h->input)*sizeof(struct gv_direct_box))return false;
        const struct gv_direct_box *boxes=(const void *)(h+1);
        unsigned counts[3]={h->bounding,h->clip,h->input},offset=0;
        for(unsigned group=0;group<3;++group) {
            for(unsigned i=0;i<counts[group];++i) {
                const struct gv_direct_box *box=boxes+offset+i,*previous=i ? box-1:box;
                if(box->x1>=box->x2||box->y1>=box->y2||box->x1<-(int64_t)request.border_width||
                   box->y1<-(int64_t)request.border_width||box->x2>(int64_t)request.width+request.border_width||
                   box->y2>(int64_t)request.height+request.border_width)return false;
                /* The complement sweep requires disjoint, Y-banded rectangles. */
                if(i && (box->y1==previous->y1 ?
                    box->y2!=previous->y2||box->x1<previous->x2:box->y1<previous->y2))return false;
            }
            offset+=counts[group];
        }
        next=[NSData dataWithBytes:payload length:request.data_bytes];if(!next)return false;
    }
    *result=next;return true;
}


static bool put_border(struct gv_direct_request request, const unsigned char *pixels)
{
    NSNumber *key=@(request.drawable);
    if (!request.drawable) return false;
    if (!request.width && !request.height && !request.pixel_width && !request.pixel_height) {
        [border_tiles removeObjectForKey:key];
    } else {
        if (!request.width || !request.height || request.width>16384 || request.height>16384 ||
            (size_t)request.width*request.height>GV_DIRECT_TRANSFER_LIMIT/4 ||
            request.pixel_x || request.pixel_y || request.pixel_width != request.width ||
            request.pixel_height != request.height || !pixels) return false;
        NSBitmapImageRep *bitmap=border_tiles[key];
        if (bitmap.pixelsWide != request.width || bitmap.pixelsHigh != request.height) {
            DirectRasterView *temporary=[DirectRasterView new];
            if (!resize_raster(temporary,request.width,request.height)) return false;
            bitmap=temporary.bitmap;
        }
        memcpy(bitmap.bitmapData,pixels,(size_t)request.pixel_width*request.pixel_height*4);
        border_tiles[key]=bitmap;
    }
    DirectSurfaceView *surface=(DirectSurfaceView *)drawable_clips[key].documentView;
    surface.borderTile=border_tiles[key];surface.needsDisplay=YES;
    return true;
}

/* The helper contexts are private to the bridge. They never consume a guest
 * application's GL error. OOM makes GL state undefined: end the connection
 * instead of acknowledging a framebuffer whose contents cannot be trusted. */
static bool private_gl_status(const char *operation)
{
    bool success=true;
    for (unsigned i=0;i<32;++i) {
        GLenum error=glGetError();
        if (!error) return success;
        fprintf(stderr,"gv-direct: private GL %s failed error=%#x\n",operation,error);
        if (error==GL_OUT_OF_MEMORY) _exit(71);
        success=false;
    }
    return false;
}

/* Input is already bottom-up RGBA. Scene commits allocate/convert before the
 * first framebuffer write and can use this same path to restore old pixels. */
static bool prepared_raster_to_gl(NSOpenGLView *view, struct gv_direct_request request,const unsigned char *pixels)
{
    NSOpenGLContext *previous=NSOpenGLContext.currentContext, *context=view.openGLContext;
    if(!context)return false;
    NSView *previous_view=context.view;
    if (previous_view != view) { [context setView:view];[context update]; }
    [context makeCurrentContext];
    if (!private_gl_status("raster context")) {
        if (previous_view != view) { [context setView:previous_view];[context update]; }
        if (previous) [previous makeCurrentContext]; else [NSOpenGLContext clearCurrentContext];
        return false;
    }
    glPushAttrib(GL_ALL_ATTRIB_BITS);glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    const GLenum disabled[]={GL_ALPHA_TEST,GL_BLEND,GL_DEPTH_TEST,GL_STENCIL_TEST,
        GL_SCISSOR_TEST,GL_COLOR_LOGIC_OP,GL_DITHER,GL_FOG,GL_TEXTURE_1D,GL_TEXTURE_2D,
        GL_TEXTURE_3D,GL_TEXTURE_CUBE_MAP};
    for (unsigned i=0;i<sizeof(disabled)/sizeof(*disabled);++i) glDisable(disabled[i]);
    glPixelTransferi(GL_MAP_COLOR,GL_FALSE);
    const GLenum scales[]={GL_RED_SCALE,GL_GREEN_SCALE,GL_BLUE_SCALE,GL_ALPHA_SCALE};
    const GLenum biases[]={GL_RED_BIAS,GL_GREEN_BIAS,GL_BLUE_BIAS,GL_ALPHA_BIAS};
    for (unsigned i=0;i<4;++i) { glPixelTransferf(scales[i],1);glPixelTransferf(biases[i],0); }
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glDrawBuffer(GL_FRONT);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS,0);glPixelStorei(GL_UNPACK_SKIP_PIXELS,0);
    glPixelStorei(GL_UNPACK_SWAP_BYTES,GL_FALSE);glPixelZoom(1,1);
    glWindowPos2i(request.pixel_x,request.height-request.pixel_y-request.pixel_height);
    bool success=private_gl_status("raster setup");
    if (success) {
        glDrawPixels(request.pixel_width,request.pixel_height,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        success=private_gl_status("raster upload");
    }
    glPopClientAttrib();glPopAttrib();glFlush();
    if (!private_gl_status("raster restore")) _exit(71);
    if (previous_view != view) { [context setView:previous_view];[context update]; }
    if (previous) [previous makeCurrentContext]; else [NSOpenGLContext clearCurrentContext];
    return success;
}

static bool raster_to_gl(NSOpenGLView *view, struct gv_direct_request request, const unsigned char *source)
{
    size_t row=(size_t)request.pixel_width*4,bytes=row*request.pixel_height;
    unsigned char *pixels=malloc(bytes);if (!pixels) return false;
    for (unsigned y=0;y<request.pixel_height;++y) {
        unsigned char *out=pixels+(request.pixel_height-y-1)*row;
        const unsigned char *in=source+y*row;
        if (request.window_flags&GV_DIRECT_RASTER_BGRX) {
            for (unsigned x=0;x<request.pixel_width;++x) {
                out[x*4]=in[x*4+2];out[x*4+1]=in[x*4+1];out[x*4+2]=in[x*4];out[x*4+3]=255;
            }
        } else memcpy(out,in,row);
    }
    bool success=prepared_raster_to_gl(view,request,pixels);free(pixels);return success;
}

static void copy_raster_pixels(NSBitmapImageRep *bitmap,struct gv_direct_request request,const unsigned char *pixels)
{
    size_t row_bytes = (size_t) request.pixel_width * 4;
    bool bgrx = (request.window_flags & GV_DIRECT_RASTER_BGRX) != 0;
    for (unsigned row = 0; row < request.pixel_height; ++row) {
        size_t offset = ((size_t) request.pixel_y + row) * (size_t) bitmap.bytesPerRow +
                        (size_t) request.pixel_x * 4;
        unsigned char *dest = bitmap.bitmapData + offset;
        const unsigned char *source = pixels + (size_t) row * row_bytes;
        if (bgrx) {
            for (size_t col = 0; col < row_bytes; col += 4) {
                dest[col] = source[col + 2];
                dest[col + 1] = source[col + 1];
                dest[col + 2] = source[col];
                dest[col + 3] = 255;
            }
        } else {
            memcpy(dest, source, row_bytes);
        }
    }
}

static void present_root_surface(DirectWindow *window)
{
    if(!window.rootSurface||window.guestMapped)return;
    window.guestMapped=YES;window.everMapped=YES;[window orderBack:nil];
    printf("gv-direct: root surface published Cocoa window=%ld\n",(long)window.windowNumber);
}

static bool put_raster(struct gv_direct_request request, const unsigned char *pixels)
{
    if (!request.window || !request.drawable || !valid_drawable_geometry(request) ||
        (request.window_flags & ~(GV_DIRECT_RASTER_BGRX | GV_DIRECT_DRAWABLE_HIDDEN)) ||
        !request.pixel_width || !request.pixel_height || request.pixel_x < 0 || request.pixel_y < 0 ||
        (uint64_t) request.pixel_x + request.pixel_width > request.width ||
        (uint64_t) request.pixel_y + request.pixel_height > request.height || !pixels)
        return false;
    NSNumber *key=@(request.drawable);
    DirectRasterView *view=rasters[key];
    NSBitmapImageRep *bitmap=view.bitmap;
    if (!bitmap || bitmap.pixelsWide!=request.width || bitmap.pixelsHigh!=request.height) {
        DirectRasterView *staging=[DirectRasterView new];
        if (!staging) return false;
        staging.bitmap=bitmap;
        if (!resize_raster(staging,request.width,request.height)) return false;
        bitmap=staging.bitmap;
        if (!view) view=staging;
    }
    NSOpenGLView *gl=drawables[key];
    DirectRasterView *shape=shaped_gl[key],*shape_staging=nil;
    /* GL geometry is established by drawable configuration. Do not resize a
     * framebuffer as a side effect of an upload that could still be refused. */
    if (gl && (NSWidth(gl.bounds)!=request.width || NSHeight(gl.bounds)!=request.height)) return false;
    if (shape) {
        shape_staging=[DirectRasterView new];
        if (!shape_staging || !resize_raster(shape_staging,request.width,request.height)) return false;
        struct gv_direct_request read={.drawable=request.drawable,.width=request.width,.height=request.height};
        struct gv_direct_reply reply={0};
        if (!get_drawable_image(read,shape_staging.bitmap.bitmapData,&reply) || !reply.value) return false;
        copy_raster_pixels(shape_staging.bitmap,request,pixels);
        for (size_t i=0;i<(size_t)request.width*request.height;++i) shape_staging.bitmap.bitmapData[i*4+3]=255;
    }
    if (gl && !raster_to_gl(gl,request,pixels)) return false;
    /* All allocations, validation and fallible native work precede publishing
     * either CPU copy. Small existing raster paints keep their original bitmap. */
    copy_raster_pixels(bitmap,request,pixels);
    view.bitmap=bitmap;rasters[key]=view;
    if (shape) { shape.bitmap=shape_staging.bitmap;shape.needsDisplay=YES; }
    record_drawable(request);
    attach_drawable(key);
    if (shape) discard_shape_storage(key,drawable_shapes[key]);
    [view setNeedsDisplayInRect:NSMakeRect(request.pixel_x,
                              request.height - request.pixel_y - request.pixel_height,
                              request.pixel_width, request.pixel_height)];
    present_root_surface(windows[@(request.window)]);
    if (getenv("GVN_DIRECT_TRACE_RASTER"))
        printf("gv-direct: raster window=%u drawable=%u frame=%d,%d,%u,%u pixels=%u,%u layout=%s\n",
               request.window, request.drawable, request.x, request.y, request.width,
                 request.height, request.pixel_width, request.pixel_height,
                 request.window_flags & GV_DIRECT_RASTER_BGRX ? "BGRX" : "RGBA");
    return true;
}

#include "raster-scene-host.h"

static bool valid_integer(double value,double minimum,double maximum)
{
    return isfinite(value)&&value>=minimum&&value<=maximum&&trunc(value)==value;
}
static bool valid_gl_call(const struct gv_gl_call *r)
{
    switch(r->op) {
#include "direct-validation.inc"
    default:return false;
    }
}
static bool dispatch_gl(const struct gv_gl_call *r)
{
    switch (r->op) {
#include "replay-calls.inc"
#include "direct-replay.inc"
    default: return false;
    }
    return true;
}

static void record_gl_error(DirectGLState *state,GLenum error)
{
    if(error>=GL_INVALID_ENUM&&error<=0x0507)state->errors|=1u<<(error-GL_INVALID_ENUM);
    else if(error==0x8031)state->errors|=1u<<8;
}
static bool collect_gl_errors(DirectGLState *state)
{
    bool failed=false;
    for(unsigned i=0;i<16;++i) {
        GLenum error=glGetError();if(!error)break;
        if(error==GL_OUT_OF_MEMORY&&state.control&&state.control->unchecked_commit)_exit(71);
        record_gl_error(state,error);failed=true;
    }
    if(state.control)state.control->unchecked_commit=false;
    return failed;
}
static bool outside_primitive(DirectGLState *state)
{
    /* A list may start or finish a primitive, call another redefined/shared
     * list, or compile Begin without executing it. Ask the driver only when
     * the requested operation is itself illegal inside Begin. An ignored
     * query leaves this sentinel intact and creates precisely that error.
     * Never use this probe for legal per-vertex/list commands. */
    GLdouble index=NAN;glGetDoublev(GL_LIST_INDEX,&index);
    if(!isfinite(index)){record_gl_error(state,GL_INVALID_OPERATION);return false;}
    collect_gl_errors(state);return true;
}
#include "gl-control-host.h"

static NSMutableData *gl_result_buffer(GLsizei words,DirectGLState *state)
{
    NSMutableData *buffer=nil;
    @try {
        buffer=[NSMutableData dataWithLength:(size_t)MAX(1,words)*sizeof(GLuint)];
    } @catch(NSException *exception) {
        if(![exception.name isEqualToString:NSMallocException])@throw;
    }
    /* Do not replace a live driver buffer with NULL when allocation fails.
     * The previous selection/feedback storage and binding must stay alive. */
    if(!buffer)record_gl_error(state,GL_OUT_OF_MEMORY);
    return buffer;
}

static bool gl_query(const struct gv_gl_call *call,struct gv_direct_reply *reply,DirectGLState *state)
{
    if(!outside_primitive(state))return true;
    if(call->op==OP_glGetError&&call->count==0) {
        reply->numbers[0]=1; /* glGetError itself is legal. */
        for(unsigned bit=0;bit<=8;++bit)if(state->errors&(1u<<bit)) {
            state->errors&=~(1u<<bit);reply->value=bit==8 ? 0x8031:GL_INVALID_ENUM+bit;break;
        }
        return true;
    }
    switch(call->op) {
#include "direct-queries.inc"
    default: break;
    }
    const double raw=call->args[0].d;
    if((call->count!=1&&call->count!=3)||!isfinite(raw)||trunc(raw)!=raw||raw<INT32_MIN||raw>UINT32_MAX)return false;
    GLenum parameter=(GLenum)(int64_t)raw;
    if(call->count==1)switch(call->op) {
    case OP_glGetString: {
        /* Report the implemented client/server intersection, not the driver's
         * broader native version. build.py gates all336 core1.1 entry points. */
        if(parameter==GL_SHADING_LANGUAGE_VERSION){record_gl_error(state,GL_INVALID_ENUM);return true;}
        const GLubyte *value=parameter==GL_VERSION ? (const GLubyte *)"1.1 Qt Cocoa Host":
            parameter==GL_EXTENSIONS ? (const GLubyte *)"":glGetString(parameter);
        if(!collect_gl_errors(state)&&value){strlcpy(reply->text,(const char *)value,sizeof(reply->text));reply->value=1;}
        return true;
    }
    case OP_glGenLists:
        if(raw>INT32_MAX)return false;
        reply->value=glGenLists((GLsizei)raw);collect_gl_errors(state);return true;
    case OP_glGenTextures: {
        GLuint names[sizeof(reply->text)/sizeof(GLuint)]={0};
        if(raw<0){record_gl_error(state,GL_INVALID_VALUE);return true;}
        if(parameter>sizeof(names)/sizeof(*names))return false;
        glGenTextures(parameter,names);
        if(!collect_gl_errors(state)){memcpy(reply->text,names,parameter*sizeof(*names));reply->value=1;}
        return true;
    }
    case OP_glIsEnabled: reply->value=glIsEnabled(parameter);reply->numbers[0]=!collect_gl_errors(state);return true;
    case OP_glIsList: reply->value=glIsList(parameter);collect_gl_errors(state);return true;
      case OP_glIsTexture:
          if(raw<0)return false;
          reply->value=glIsTexture(parameter);collect_gl_errors(state);return true;
    }
    unsigned size=gv_gl_query_size(parameter),offset=0,length=size;
    if(!size){record_gl_error(state,GL_INVALID_ENUM);return true;}
    if(size==GV_GL_VARIABLE_QUERY) {
        GLint count=0;glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS,&count);
        if(collect_gl_errors(state))return true;
        if(count<0||count>GV_DIRECT_QUERY_LIMIT){record_gl_error(state,GL_OUT_OF_MEMORY);return true;}
        if(call->count!=3)return false;
        double first=call->args[1].d,n=call->args[2].d;
        if(!isfinite(first)||!isfinite(n)||first<0||n<0||first>count||n>16||n>count-first||trunc(first)!=first||trunc(n)!=n)return false;
        size=count;offset=first;length=n;
    } else if(call->count!=1)return false;
    union {GLboolean b[GV_DIRECT_QUERY_LIMIT];GLint i[GV_DIRECT_QUERY_LIMIT];
        GLfloat f[GV_DIRECT_QUERY_LIMIT];GLdouble d[GV_DIRECT_QUERY_LIMIT];} values;
#define QUERY_CASE(operation,getter,field) \
    case operation: getter(parameter,values.field); \
        if(!collect_gl_errors(state)){for(unsigned i=0;i<length;++i)reply->numbers[i]=values.field[offset+i];reply->value=1;} \
        return true
    switch(call->op) {
    QUERY_CASE(OP_glGetBooleanv,glGetBooleanv,b);
    QUERY_CASE(OP_glGetIntegerv,glGetIntegerv,i);
    QUERY_CASE(OP_glGetFloatv,glGetFloatv,f);
    QUERY_CASE(OP_glGetDoublev,glGetDoublev,d);
    default:return false;
    }
#undef QUERY_CASE
}

/* Internal transfers must not consume an application's client attribute stack.
 * Swap-bytes remains active: wire data is in the client's byte order. */
struct pixel_store {GLint values[7];bool unpack;};
static const GLenum unpack_parameters[]={GL_UNPACK_ALIGNMENT,GL_UNPACK_ROW_LENGTH,
    GL_UNPACK_SKIP_ROWS,GL_UNPACK_SKIP_PIXELS,GL_UNPACK_IMAGE_HEIGHT,GL_UNPACK_SKIP_IMAGES,GL_UNPACK_LSB_FIRST};
static const GLenum pack_parameters[]={GL_PACK_ALIGNMENT,GL_PACK_ROW_LENGTH,
    GL_PACK_SKIP_ROWS,GL_PACK_SKIP_PIXELS,GL_PACK_IMAGE_HEIGHT,GL_PACK_SKIP_IMAGES,GL_PACK_LSB_FIRST};
static struct pixel_store compact_pixel_store(bool unpack)
{
    struct pixel_store saved={.unpack=unpack};
    const GLenum *parameters=unpack ? unpack_parameters:pack_parameters;
    for(unsigned i=0;i<7;++i) {
        glGetIntegerv(parameters[i],&saved.values[i]);
        glPixelStorei(parameters[i],i==0 ? 1:0);
    }
    return saved;
}
static void restore_pixel_store(struct pixel_store saved)
{
    const GLenum *parameters=saved.unpack ? unpack_parameters:pack_parameters;
    for(unsigned i=0;i<7;++i)glPixelStorei(parameters[i],saved.values[i]);
}
static bool gl_unpack(struct gv_direct_reply *reply,bool unpack,DirectGLState *state)
{
    if(!outside_primitive(state))return true;
    for(unsigned i=0;i<7;++i) {
        GLint value=0;glGetIntegerv(unpack ? unpack_parameters[i]:pack_parameters[i],&value);
        reply->numbers[i]=value;
    }
    if(!collect_gl_errors(state))reply->value=1;
    return true;
}

#include "gl-bulk-host.h"

static bool gl_texture(const struct gv_gl_call *call,size_t size,DirectGLState *state)
{
    switch(call->op) {
    case OP_glMap1d:case OP_glMap1f:case OP_glMap2d:case OP_glMap2f:
    case OP_glPixelMapfv:case OP_glPixelMapuiv:case OP_glPixelMapusv:case OP_glCallLists:case OP_glPrioritizeTextures:
        return gl_bulk_upload(call,size,state);
    default:break;
    }
    if(!outside_primitive(state))return true;
    const void *data = size ? call + 1 : NULL;
    const union gv_gl_slot *a = call->args;
    if (call->op == OP_glDeleteTextures) {
        double count = a[0].d;
        if (call->count != 1 || count != size / sizeof(GLuint) || size % sizeof(GLuint))
            return false;
        glDeleteTextures((GLsizei)count, data);
        return true;
    }
    if (call->count > GV_DIRECT_GL_SLOTS)
        return false;
    for (unsigned i = 0; i < call->count; ++i) {
        bool floating=call->op==OP_glBitmap&&i>=2;
        if(!floating&&!valid_integer(a[i].d,INT32_MIN,UINT32_MAX))return false;
    }
    const char *kinds=NULL;
    switch(call->op) {
    case OP_glTexImage1D:kinds="UIIIIUU";break;
    case OP_glTexSubImage1D:kinds="UIIIUU";break;
    case OP_glTexImage2D:case OP_glTexSubImage2D:kinds="UIIIIIUU";break;
    case OP_glDrawPixels:kinds="IIUU";break;
    case OP_glBitmap:kinds="IIFFFF";break;
    case OP_glPolygonStipple:kinds="";break;
    default:return false;
    }
    if(strlen(kinds)!=call->count)return false;
    for(unsigned i=0;i<call->count;++i) {
        if(kinds[i]=='U'&&!valid_integer(a[i].d,0,UINT32_MAX))return false;
        if(kinds[i]=='I'&&!valid_integer(a[i].d,INT32_MIN,INT32_MAX))return false;
    }
    GLint width = 0, height = 1;
    GLenum format = GL_COLOR_INDEX, type = GL_BITMAP;
    switch (call->op) {
    case OP_glTexImage1D:
        if (call->count != 7) return false;
        width = a[3].d; format = a[5].d; type = a[6].d; break;
      case OP_glTexSubImage1D:
          width = a[3].d; format = a[4].d; type = a[5].d; break;
    case OP_glTexImage2D:
        if (call->count != 8) return false;
        width = a[3].d; height = a[4].d; format = a[6].d; type = a[7].d; break;
    case OP_glTexSubImage2D:
        if (call->count != 8) return false;
        width = a[4].d; height = a[5].d; format = a[6].d; type = a[7].d; break;
    case OP_glDrawPixels:
        if (call->count != 4) return false;
        width = a[0].d; height = a[1].d; format = a[2].d; type = a[3].d; break;
    case OP_glBitmap:
        if (call->count != 6) return false;
        width = a[0].d; height = a[1].d; break;
    case OP_glPolygonStipple:
        if (call->count) return false;
        width = height = 32; break;
    default: return false;
    }
    struct gv_pixel_layout layout;
    if (size && (width < 0 || height < 0 ||
        !gv_pixel_layout(width, height, 1, gv_pixel_bits(format, type), 1, 0, 0, 0, 0, 0, &layout) ||
        layout.size != size))
        return false;
    if (!size && ((call->op == OP_glPolygonStipple) ||
          ((call->op == OP_glDrawPixels || call->op == OP_glTexSubImage2D || call->op == OP_glTexSubImage1D) && width > 0 && height > 0)))
        return false;
    struct pixel_store saved=compact_pixel_store(true);
    switch (call->op) {
    case OP_glTexImage1D:
        glTexImage1D(a[0].d, a[1].d, a[2].d, width, a[4].d, format, type, data); break;
      case OP_glTexSubImage1D:
          glTexSubImage1D(a[0].d,a[1].d,a[2].d,width,format,type,data);break;
    case OP_glTexImage2D:
        glTexImage2D(a[0].d, a[1].d, a[2].d, width, height, a[5].d, format, type, data); break;
    case OP_glTexSubImage2D:
        glTexSubImage2D(a[0].d, a[1].d, a[2].d, a[3].d, width, height, format, type, data); break;
    case OP_glDrawPixels:
        glDrawPixels(width, height, format, type, data); break;
    case OP_glBitmap:
        glBitmap(width, height, a[2].d, a[3].d, a[4].d, a[5].d, data); break;
    case OP_glPolygonStipple:
        glPolygonStipple(data); break;
    }
    restore_pixel_store(saved);collect_gl_errors(state);
    return true;
}

static bool gl_get_texture(struct gv_direct_request request, void *pixels, struct gv_direct_reply *reply,DirectGLState *state)
{
    if(!outside_primitive(state))return true;
    GLenum target = request.drawable;
    GLint width = 0, height = 1, depth = 1;
    glGetTexLevelParameteriv(target, request.x, GL_TEXTURE_WIDTH, &width);
    if (target != GL_TEXTURE_1D)
        glGetTexLevelParameteriv(target, request.x, GL_TEXTURE_HEIGHT, &height);
    if (target == GL_TEXTURE_3D)
        glGetTexLevelParameteriv(target, request.x, GL_TEXTURE_DEPTH, &depth);
    if(collect_gl_errors(state))return true;
    struct gv_pixel_layout layout;
    if (width < 0 || height < 0 || depth < 0 ||
        !gv_pixel_layout(width, height, depth, gv_pixel_bits(request.shared, request.background),
                          1, 0, 0, 0, 0, 0, &layout) || layout.size != request.data_bytes)
        return false;
    struct pixel_store saved=compact_pixel_store(false);
    glGetTexImage(target, request.x, request.shared, request.background, pixels);
    restore_pixel_store(saved);
    reply->value=!collect_gl_errors(state);
    return true;
}

static bool gl_pixmap_transfer(struct gv_direct_request request, void *bytes, NSOpenGLContext *context)
{
    NSWindow *window=offscreen_windows[@(request.drawable)];
    if(!window||context.view!=window.contentView||
       (unsigned)NSWidth(window.contentView.bounds)!=request.width||
       (unsigned)NSHeight(window.contentView.bounds)!=request.height)return false;
    bool upload=request.operation==GV_DIRECT_GL_PIXMAP_UPLOAD;
    size_t row=(size_t)request.width*4;unsigned char *pixels=bytes,*flipped=NULL;
    if(upload) {
        flipped=malloc(request.data_bytes);if(!flipped)return false;
        for(unsigned y=0;y<request.height;++y)
            memcpy(flipped+y*row,pixels+(request.height-y-1)*row,row);
        pixels=flipped;
    }
    NSOpenGLContext *previous=NSOpenGLContext.currentContext,*transfer=nil;
    bool attributes=false,client=false,success=false;
    @try {
        glFinish();
        NSOpenGLView *surface=(NSOpenGLView *)window.contentView;transfer=surface.openGLContext;
        if(!transfer)return false;
        if(transfer.view!=surface)[transfer setView:surface];
        [transfer update];[transfer makeCurrentContext];
        if(!private_gl_status("pixmap context"))return false;
        glPushAttrib(GL_ALL_ATTRIB_BITS);attributes=private_gl_status("pixmap attributes");if(!attributes)return false;
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);client=private_gl_status("pixmap client state");if(!client)return false;
        glPixelTransferi(GL_MAP_COLOR,GL_FALSE);glPixelTransferi(GL_MAP_STENCIL,GL_FALSE);
        glPixelTransferi(GL_INDEX_SHIFT,0);glPixelTransferi(GL_INDEX_OFFSET,0);
        const GLenum scales[]={GL_RED_SCALE,GL_GREEN_SCALE,GL_BLUE_SCALE,GL_ALPHA_SCALE,GL_DEPTH_SCALE};
        const GLenum biases[]={GL_RED_BIAS,GL_GREEN_BIAS,GL_BLUE_BIAS,GL_ALPHA_BIAS,GL_DEPTH_BIAS};
        for(unsigned i=0;i<sizeof(scales)/sizeof(*scales);++i){glPixelTransferf(scales[i],1);glPixelTransferf(biases[i],0);}
        if(upload) {
            const GLenum disabled[]={GL_ALPHA_TEST,GL_BLEND,GL_DEPTH_TEST,GL_STENCIL_TEST,GL_SCISSOR_TEST,
                GL_COLOR_LOGIC_OP,GL_DITHER,GL_FOG,GL_TEXTURE_1D,GL_TEXTURE_2D,GL_TEXTURE_3D,GL_TEXTURE_CUBE_MAP};
            for(unsigned i=0;i<sizeof(disabled)/sizeof(*disabled);++i)glDisable(disabled[i]);
            glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glDrawBuffer(GL_FRONT);
            glPixelStorei(GL_UNPACK_ALIGNMENT,1);glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS,0);glPixelStorei(GL_UNPACK_SKIP_PIXELS,0);glPixelStorei(GL_UNPACK_SWAP_BYTES,GL_FALSE);
            glPixelZoom(1,1);glWindowPos2i(0,0);
        } else {
            glReadBuffer(GL_FRONT);glPixelStorei(GL_PACK_ALIGNMENT,1);glPixelStorei(GL_PACK_ROW_LENGTH,0);
            glPixelStorei(GL_PACK_SKIP_ROWS,0);glPixelStorei(GL_PACK_SKIP_PIXELS,0);glPixelStorei(GL_PACK_SWAP_BYTES,GL_FALSE);
        }
        if(!private_gl_status("pixmap transfer setup"))return false;
        if(upload)glDrawPixels(request.width,request.height,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        else glReadPixels(0,0,request.width,request.height,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        glFinish();success=private_gl_status("pixmap transfer");
        if(success&&!upload)for(unsigned y=0;y<request.height/2;++y) {
            unsigned char *top=pixels+y*row,*bottom=pixels+(request.height-y-1)*row;
            for(size_t x=0;x<row;++x){unsigned char value=top[x];top[x]=bottom[x];bottom[x]=value;}
        }
    } @finally {
        @try {
            if(attributes||client) {
                [transfer makeCurrentContext];if(client)glPopClientAttrib();if(attributes)glPopAttrib();
                if(!private_gl_status("pixmap state restore"))_exit(71);
            }
            if(previous)[previous makeCurrentContext];else [NSOpenGLContext clearCurrentContext];
        } @catch(NSException *exception){(void)exception;_exit(71);}
        free(flipped);
    }
    return success;
}

static bool get_drawable_image(struct gv_direct_request request, void *data, struct gv_direct_reply *reply)
{
    NSNumber *key = @(request.drawable);
    NSOpenGLView *view = drawables[key];
    NSBitmapImageRep *bitmap = rasters[key].bitmap;
    unsigned width = view ? NSWidth(view.bounds) : bitmap.pixelsWide;
    unsigned height = view ? NSHeight(view.bounds) : bitmap.pixelsHigh;
    if (!view && !bitmap)
        return true; /* A never-painted drawable uses its guest-side background. */
    if (request.x < 0 || request.y < 0 || (uint64_t)request.x + request.width > width ||
        (uint64_t)request.y + request.height > height)
        return false;
    unsigned char *pixels = data;
    size_t stride = (size_t)request.width * 4;
    if (view) {
        NSOpenGLContext *previous = NSOpenGLContext.currentContext;
        NSOpenGLContext *reading = view.openGLContext;
        if(!reading)return false;
        NSView *previous_view = reading.view;
        if (previous_view != view) { [reading setView:view]; [reading update]; }
        [reading makeCurrentContext];
        bool success=private_gl_status("readback context");
        glPushAttrib(GL_PIXEL_MODE_BIT | GL_COLOR_BUFFER_BIT);
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        glPixelStorei(GL_PACK_ALIGNMENT, 1); glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0); glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_PACK_SWAP_BYTES, GL_FALSE);
        glPixelTransferi(GL_MAP_COLOR, GL_FALSE);
        const GLenum scales[] = {GL_RED_SCALE, GL_GREEN_SCALE, GL_BLUE_SCALE, GL_ALPHA_SCALE};
        const GLenum biases[] = {GL_RED_BIAS, GL_GREEN_BIAS, GL_BLUE_BIAS, GL_ALPHA_BIAS};
        for (unsigned i = 0; i < 4; ++i) { glPixelTransferf(scales[i], 1); glPixelTransferf(biases[i], 0); }
        glReadBuffer(GL_FRONT);
        success=private_gl_status("readback setup") && success;
        if (success) {
            glReadPixels(request.x, height - request.y - request.height, request.width, request.height,
                         GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            success=private_gl_status("readback");
        }
        glPopClientAttrib(); glPopAttrib();
        if (!private_gl_status("readback restore")) _exit(71);
        if (previous_view != view) { [reading setView:previous_view]; [reading update]; }
        if (previous) [previous makeCurrentContext]; else [NSOpenGLContext clearCurrentContext];
        if (!success) return false;
        for (unsigned y = 0; y < request.height / 2; ++y) {
            unsigned char *top = pixels + y * stride, *bottom = pixels + (request.height - y - 1) * stride;
            for (size_t x = 0; x < stride; ++x) { unsigned char byte = top[x]; top[x] = bottom[x]; bottom[x] = byte; }
        }
    } else {
        for (unsigned y = 0; y < request.height; ++y)
            memcpy(pixels + y * stride, bitmap.bitmapData +
                ((size_t)request.y + y) * bitmap.bytesPerRow + request.x * 4, stride);
    }
    reply->value = 1;
    return true;
}

static void clear_shape_rect(NSNumber *key,int left,int top,int right,int bottom,bool gl,unsigned height)
{
    if(right<=left||bottom<=top)return;
    DirectRasterView *views[]={rasters[key],shaped_gl[key]};
    for(unsigned i=0;i<2;++i)if(views[i].bitmap) {
        NSBitmapImageRep *bitmap=views[i].bitmap;
        int r=MIN(right,bitmap.pixelsWide),b=MIN(bottom,bitmap.pixelsHigh);
        if(r>left)for(int y=top;y<b;++y)memset(bitmap.bitmapData+(size_t)y*bitmap.bytesPerRow+left*4,0,(size_t)(r-left)*4);
        views[i].needsDisplay=YES;
    }
    if(gl){glScissor(left,height-bottom,right-left,bottom-top);glClear(GL_COLOR_BUFFER_BIT);}
}
static bool discard_shape_storage_checked(NSNumber *key,NSData *data)
{
    if(!data)return true;
    NSRect frame=drawable_frames[key].rectValue;unsigned width=frame.size.width,height=frame.size.height;
    NSOpenGLView *view=drawables[key];
    NSOpenGLContext *context=view.openGLContext,*previous=NSOpenGLContext.currentContext;
    NSView *previous_view=context.view;
    GLint framebuffer=0,double_buffered=0;bool success=true;
    if(drawables[key]&&!context)return false;
    if(context) {
        [context setView:view];[context update];[context makeCurrentContext];
        glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT,&framebuffer);
        glBindFramebufferEXT(GL_FRAMEBUFFER_EXT,0);
        glPushAttrib(GL_COLOR_BUFFER_BIT|GL_SCISSOR_BIT);glEnable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glClearColor(0,0,0,0);
        [context.pixelFormat getValues:&double_buffered forAttribute:NSOpenGLPFADoubleBuffer forVirtualScreen:context.currentVirtualScreen];
        glDrawBuffer(double_buffered ? GL_FRONT_AND_BACK:GL_FRONT);
        success=private_gl_status("shape clear setup");
    }
    if(!success)goto done;
    unsigned count;const struct gv_direct_box *boxes=shape_boxes(data,0,&count);int y=0;
    for(unsigned i=0;i<count;) {
        unsigned end=i+1;while(end<count&&boxes[end].y1==boxes[i].y1&&boxes[end].y2==boxes[i].y2)++end;
        int top=MAX(0,boxes[i].y1),bottom=MIN((int)height,boxes[i].y2);
        if(bottom>top) {
            if(top>y)clear_shape_rect(key,0,y,width,top,context!=nil,height);
            int x=0;
            for(unsigned j=i;j<end;++j) {
                int left=MAX(0,boxes[j].x1),right=MIN((int)width,boxes[j].x2);
                if(right>left){if(left>x)clear_shape_rect(key,x,top,left,bottom,context!=nil,height);x=MAX(x,right);}
            }
            if(x<(int)width)clear_shape_rect(key,x,top,width,bottom,context!=nil,height);
            y=MAX(y,bottom);
        }
        i=end;
    }
    if(y<(int)height)clear_shape_rect(key,0,y,width,height,context!=nil,height);
 done:
    if(context) {
        success=private_gl_status("shape clear")&&success;
        glPopAttrib();glBindFramebufferEXT(GL_FRAMEBUFFER_EXT,framebuffer);
        if(!private_gl_status("shape clear restore"))_exit(71);
        if(previous_view!=view){[context setView:previous_view];[context update];}
        if(previous)[previous makeCurrentContext];else [NSOpenGLContext clearCurrentContext];
    }
    return success;
}
static void discard_shape_storage(NSNumber *key,NSData *data)
{
    if(!discard_shape_storage_checked(key,data))_exit(71);
}

static bool snapshot_shape(NSNumber *key)
{
    DirectRasterView *view=shaped_gl[key];if(!view)return true;
    NSRect frame=drawable_frames[key].rectValue;
    if(!resize_raster(view,frame.size.width,frame.size.height))return false;
    discard_shape_storage(key,drawable_shapes[key]);
    struct gv_direct_request request={.drawable=key.unsignedIntValue,.width=frame.size.width,.height=frame.size.height};
    struct gv_direct_reply reply={0};
    if(!get_drawable_image(request,view.bitmap.bitmapData,&reply)||!reply.value)return false;
    size_t count=(size_t)request.width*request.height;
    /* X output windows are opaque. Preserve the application's GL alpha in its
     * framebuffer and normalize only the AppKit presentation copy. */
    for(size_t i=0;i<count;++i)view.bitmap.bitmapData[i*4+3]=255;
    view.needsDisplay=YES;return true;
}

#include "lifecycle-host.h"
#include "layout-host.h"
#include "glx-bind-host.h"

static bool put_shape(struct gv_direct_request request,const void *payload)
{
    size_t bytes=sizeof(struct gv_direct_layout)+sizeof(struct gv_direct_layout_entry)+request.data_bytes;
    if(bytes>GV_DIRECT_TRANSFER_LIMIT)return false;
    unsigned char *message=malloc(bytes);if(!message)return false;
    struct gv_direct_layout header={.count=1};memcpy(message,&header,sizeof(header));
    struct gv_direct_layout_entry entry={.geometry=request,.shape_bytes=request.data_bytes};
    entry.geometry.operation=GV_DIRECT_DRAWABLE_UPDATE;entry.geometry.data_bytes=0;
    memcpy(message+sizeof(header),&entry,sizeof(entry));
    if(request.data_bytes)memcpy(message+sizeof(header)+sizeof(entry),payload,request.data_bytes);
    struct gv_direct_reply reply={0};
    bool success=put_layout((struct gv_direct_request){.data_bytes=bytes},message,&reply);
    free(message);return success;
}


static struct gv_direct_reply respond(struct gv_direct_request request, uint32_t legacy_gl,
                                      const void *payload)
{
    if (trace_timing && (request.operation == GV_DIRECT_MAP || request.operation == GV_DIRECT_RASTER ||
                        request.operation == GV_DIRECT_GL_PRESENT))
        printf("gv-direct: timing operation=%u window=%u at=%.6f\n", request.operation, request.window,
               NSProcessInfo.processInfo.systemUptime - launch_time);
    const struct gv_gl_call *calls = payload;
    struct gv_direct_reply reply = {.magic = GV_DIRECT_MAGIC, .version = GV_DIRECT_VERSION,
                                     .success = 1};
    NSNumber *key = @(request.window);
    DirectWindow *window = windows[key];
    switch (request.operation) {
      case GV_DIRECT_EVENT_FENCE:
          reply.success=event_socket>=0&&!request.calls&&!request.data_bytes;
          if(reply.success)memcpy(reply.text,&event_sequence,sizeof(event_sequence));
          break;
      case GV_DIRECT_KEY_RESOLVE:
          reply.success=resolve_native_key(request,&reply);break;
      case GV_DIRECT_KEY_RELEASE:
          reply.success=release_native_key(request);break;
      case GV_DIRECT_POINTER_QUERY: {
          if(request.calls||request.data_bytes){reply.success=0;break;}
          pointer_snapshot(&reply);
          struct gv_direct_input_snapshot initial=native_input_snapshot();
          memcpy(reply.text,&initial,sizeof(initial));
          break;
      }
      case GV_DIRECT_POINTER_WARP:
          reply.success=warp_native_pointer(request,&reply);break;
      case GV_DIRECT_POINTER_CAPS:
          if(request.calls||request.data_bytes){reply.success=0;break;}
          reply.value=pointer_capabilities();break;
      case GV_DIRECT_KEYBOARD_MAP:
          reply.success=keyboard_map_request(request,&reply);break;
      case GV_DIRECT_CURSOR_IMAGE:
      case GV_DIRECT_CURSOR_FREE:
      case GV_DIRECT_CURSOR_SCENE:
      case GV_DIRECT_CURSOR_RELEASE:
          reply.success=cursor_request(request,payload);
          break;
      case GV_DIRECT_BELL:
          NSBeep();
          break;
      case GV_DIRECT_LOWER:
          // The guest root contains this application's windows. Lower within
          // that group, not behind unrelated macOS applications.
          for (NSWindow *candidate in NSApp.orderedWindows.reverseObjectEnumerator) {
              if (candidate != window && [candidate isKindOfClass:DirectWindow.class] &&
                  !((DirectWindow *) candidate).unmanaged && candidate.isVisible && !candidate.isMiniaturized) {
                  [window orderWindow:NSWindowBelow relativeTo:candidate.windowNumber];
                  break;
              }
          }
          break;
    case GV_DIRECT_MENU_UPDATE:
        reply.success = [application_menus update:payload count:request.data_bytes / sizeof(struct gv_direct_menu_item)];
        break;
    case GV_DIRECT_PROBE:
        reply.value = legacy_gl;
        printf("gv-direct: native OpenGL capability=%u\n", legacy_gl);
        break;
    case GV_DIRECT_INPUT_STATE: {
        if(!request.context||request.window_flags&~7u||request.width>65535||request.height>65535) {reply.success=0;break;}
        NSNumber *inputKey=@(request.context);DirectInputView *client=text_clients[inputKey];
        if(request.window_flags&4) {
            [client resetComposition];attach_input_client(client,nil);
            [text_clients removeObjectForKey:inputKey];break;
        }
        if(!client) {
            if(text_clients.count>=4096){reply.success=0;break;}
            client=[[DirectInputView alloc] initWithFrame:NSZeroRect];client.inputID=request.context;
            text_clients[inputKey]=client;
        }
        if(request.window_flags&GV_DIRECT_INPUT_RESET)[client resetComposition];
        client.generation=request.shared;client.guestWindow=request.window;
        client.enabled=(request.window_flags&GV_DIRECT_INPUT_ENABLED)!=0;
        NSRect caret=NSMakeRect(request.x,request.y,MAX(1,request.width),MAX(1,request.height));
        BOOL moved=!NSEqualRects(client.caretRect,caret);client.caretRect=caret;
        attach_input_client(client,window);
        if(moved&&client.enabled&&window)[client.inputContext invalidateCharacterCoordinates];
        break;
    }
    case GV_DIRECT_ROOT: {
        NSRect bounds=screen_root();bool conflict=window&&!window.rootSurface;
        for(DirectWindow *candidate in windows.allValues)
            if(candidate.rootSurface&&candidate.guestID!=request.window)conflict=true;
        if(conflict||!request.window||request.calls||request.data_bytes||request.border_width||request.x||request.y||
           request.width!=lround(NSWidth(bounds))||request.height!=lround(NSHeight(bounds))||
           !valid_surface_size(request.width,request.height,0)){reply.success=0;break;}
        request.window_flags=GV_DIRECT_WINDOW_ROOT;
        window=prepare_mapped_window(request);if(!window){reply.success=0;break;}
        reply.value=(uint32_t)window.windowNumber;break;
    }
    case GV_DIRECT_MAP: {
        if(!request.window||!valid_surface_size(request.width,request.height,request.border_width)){reply.success=0;break;}
        window=prepare_mapped_window(request);if(!window){reply.success=0;break;}
        for(NSNumber *drawable in drawable_windows)if([drawable_windows[drawable] isEqual:key])attach_drawable(drawable);
        commit_mapped_window(window,request,window_wm[key]);reply.value=(uint32_t)window.windowNumber;break;
    }
    case GV_DIRECT_WM: {
        if (request.data_bytes != sizeof(struct gv_direct_wm) || request.calls || !payload) { reply.success=0; break; }
        struct gv_direct_wm hints; memcpy(&hints,payload,sizeof(hints));
        window_wm[key] = [NSData dataWithBytes:&hints length:sizeof(hints)];
        apply_wm(window,hints);
        break;
    }
    case GV_DIRECT_STACK: {
        DirectWindow *sibling = windows[@(request.shared)];
        if (window && window.isVisible) {
            if (sibling && sibling.isVisible) [window orderWindow:request.x ? NSWindowBelow : NSWindowAbove relativeTo:sibling.windowNumber];
            else if (!request.x) [window orderFront:nil];
            else {
                DirectWindow *lowest = nil;
                for (NSWindow *candidate in NSApp.orderedWindows)
                    if ([candidate isKindOfClass:DirectWindow.class] && candidate != window) lowest=(DirectWindow *)candidate;
                if (lowest) [window orderWindow:NSWindowBelow relativeTo:lowest.windowNumber];
            }
        }
        break;
    }
    case GV_DIRECT_RETIRE_WINDOW:
        for (NSNumber *drawable in [drawable_windows allKeysForObject:key]) [drawable_clips[drawable] removeFromSuperview];
        forget_window(key);
        break;
    case GV_DIRECT_CONFIGURE:
        if (!window || !valid_surface_size(request.width,request.height,request.border_width)) {
            reply.success = 0;
            break;
        }
        set_window_frame(window, request);
        break;
    case GV_DIRECT_TITLE:
        reply.success = window != nil;
        set_window_title(window, request.title, sizeof(request.title));
        break;
    case GV_DIRECT_REQUEST_FOCUS:
        if (window.isMiniaturized)
            [window deminiaturize:nil];
        reply.success = window.isVisible && (!window.unmanaged || window.inputOnly);
        if (reply.success && !window.isKeyWindow)
            [window makeKeyAndOrderFront:nil];
        break;
    case GV_DIRECT_UNMAP:
        window.guestMapped = NO;
        if (window.isMiniaturized) [window deminiaturize:nil];
        [window orderOut:nil];
        break;
    case GV_DIRECT_DESTROY:
        window.guestMapped = NO;
        for (NSNumber *drawable in [drawable_windows allKeysForObject:key])
            drop_drawable(drawable);
        forget_window(key);
        [window_wm removeObjectForKey:key];
        break;
    case GV_DIRECT_DROP_DRAWABLE:
        drop_drawable(@(request.drawable));
        break;
    case GV_DIRECT_GL_CREATE: {
        NSOpenGLPixelFormat *format = request.drawable == GV_DIRECT_GL_DOUBLE ? double_format
                                     : request.drawable == GV_DIRECT_GL_SINGLE ? single_format : nil;
        NSOpenGLContext *shared = contexts[@(request.shared)];
        if (!request.context || contexts[@(request.context)] || !format ||
            (request.shared && !shared)) {
            reply.success = 0;
            break;
        }
        NSNumber *key=@(request.context);
        bool committed=false;
        @try {
            DirectGLState *state=[DirectGLState new];
            NSOpenGLContext *created=state ? [[NSOpenGLContext alloc] initWithFormat:format shareContext:shared]:nil;
            if(created)state.control=new_gl_control(created,gl_states[@(request.shared)].control);
            if(created&&state.control) {
                contexts[key]=created;
                gl_states[key]=state;
                committed=true;
            }
        } @catch(NSException *exception) {
            if(![exception.name isEqualToString:NSMallocException])@throw;
        }
        if (!committed) {
            /* Either insertion can allocate. Keep both registries in agreement
             * and release the new context if publication could not complete. */
            [contexts removeObjectForKey:key];[gl_states removeObjectForKey:key];
            reply.success = 0;
            break;
        }
        printf("gv-direct: created Cocoa OpenGL context=%u share=%u\n", request.context, request.shared);
        break;
    }
    case GV_DIRECT_GL_DESTROY: {
        NSOpenGLContext *context = contexts[@(request.context)];
        NSOpenGLView *view=(NSOpenGLView *)context.view;
        /* clearDrawable can invalidate live surface attachments even with its
         * private context pinned. Destroy has no recoverable failure result;
         * preserve the drawable or terminate through the display I/O path. */
        DirectLayoutGL *buffers=view ? layout_gl_snapshot(view):nil;
        if(view&&!buffers)_exit(71);
        if (NSOpenGLContext.currentContext == context)
            [NSOpenGLContext clearCurrentContext];
        [context clearDrawable];
        if(view&&!layout_gl_transfer(view,buffers,true))_exit(71);
          [selection_buffers removeObjectForKey:@(request.context)];
          [selection_lengths removeObjectForKey:@(request.context)];
          [feedback_buffers removeObjectForKey:@(request.context)];
          [feedback_lengths removeObjectForKey:@(request.context)];
        [contexts removeObjectForKey:@(request.context)];
        [gl_states removeObjectForKey:@(request.context)];
        break;
    }
    case GV_DIRECT_DRAWABLE_UPDATE: {
        NSNumber *drawable = @(request.drawable);
        if (!remember_drawable(request)) { reply.success=0; break; }
        attach_drawable(drawable);
        break;
    }
    case GV_DIRECT_GL_BIND:
        reply.success=bind_gl_context(request,payload);
        break;
    case GV_DIRECT_GL_STATE: {
        DirectGLState *state=gl_states[@(request.context)];
        if(request.calls||request.data_bytes||!state){reply.success=0;break;}
        /* Never probe with an illegal GL query to discover an active Begin. */
        if(!state.control->inside) {
            NSOpenGLContext *previous=NSOpenGLContext.currentContext;
            [contexts[@(request.context)] makeCurrentContext];
            if(!outside_primitive(state))_exit(71); /* mirror/driver disagreement */
            if(previous)[previous makeCurrentContext];else [NSOpenGLContext clearCurrentContext];
        }
        reply.value=1;reply.numbers[0]=state.control->inside;
        break;
    }
    case GV_DIRECT_GL_BATCH:
    case GV_DIRECT_GL_CLIENT_STACK:
    case GV_DIRECT_GL_QUERY:
    case GV_DIRECT_GL_UNPACK:
    case GV_DIRECT_GL_TEXTURE:
    case GV_DIRECT_GL_GET_TEXTURE:
    case GV_DIRECT_GL_DATA_QUERY:
    case GV_DIRECT_GL_RESIDENCY:
    case GV_DIRECT_GL_PIXMAP_UPLOAD:
    case GV_DIRECT_GL_PIXMAP_READ:
      case GV_DIRECT_GL_SELECT_BUFFER:
      case GV_DIRECT_GL_FEEDBACK_BUFFER:
      case GV_DIRECT_GL_RENDER_MODE:
      case GV_DIRECT_GL_SELECT_READ:
      case GV_DIRECT_GL_READ_PIXELS:
    case GV_DIRECT_GL_PRESENT: {
        NSOpenGLContext *context = contexts[@(request.context)];
        if (!context && request.operation == GV_DIRECT_GL_PRESENT) {
            NSOpenGLView *view=drawables[@(request.drawable)];
            /* An untouched valid window has no allocated GL buffers to swap. */
            if(!request.context&&!view&&window)break;
            for(NSOpenGLContext *candidate in contexts.allValues)
                if(candidate.view==view){context=candidate;break;}
            if(!context)context=view.openGLContext;
        }
        if (!context) {
            reply.success = 0;
            break;
        }
        [context makeCurrentContext];
        DirectGLState *state=gl_states[@(request.context)];
        if(!state&&request.operation==GV_DIRECT_GL_PRESENT) {
            NSNumber *owner=[contexts allKeysForObject:context].firstObject;
            if(owner)state=gl_states[owner];
        }
          if (request.operation == GV_DIRECT_GL_RESIDENCY) {
              if(!outside_primitive(state))break;
              GLboolean *residences=request.width ? (GLboolean *)payload+request.data_bytes:NULL;
              GLboolean resident=glAreTexturesResident((GLsizei)request.width,payload,residences);
              if(!collect_gl_errors(state)){reply.value=1;reply.numbers[0]=resident;}
          } else if (request.operation == GV_DIRECT_GL_DATA_QUERY) {
              reply.success=gl_bulk_read(request,(void *)payload,&reply,state);
          } else if (request.operation == GV_DIRECT_GL_PIXMAP_UPLOAD || request.operation == GV_DIRECT_GL_PIXMAP_READ) {
              reply.success = gl_pixmap_transfer(request, (void *)payload, context);
          } else if (request.operation == GV_DIRECT_GL_GET_TEXTURE) {
              reply.success = gl_get_texture(request,(void *)payload,&reply,state);
          } else if (request.operation == GV_DIRECT_GL_READ_PIXELS) {
              if(!outside_primitive(state))break;
              struct pixel_store saved=compact_pixel_store(false);
              if(request.shared==GL_BITMAP&&request.width&&request.height) {
                  /* Index transfer/mapping stays in the driver. Pack its byte
                   * indices explicitly, so each wire row has a defined stride. */
                  size_t count=(size_t)request.width*request.height;
                  unsigned char *indices=count<=GV_DIRECT_TRANSFER_LIMIT ? malloc(count):NULL;
                  if(!indices)record_gl_error(state,GL_OUT_OF_MEMORY);
                  else {
                      glReadPixels(request.x,request.y,request.width,request.height,
                                   request.drawable,GL_UNSIGNED_BYTE,indices);
                      if(!collect_gl_errors(state)) {
                          size_t row=((size_t)request.width+7)/8;
                          unsigned char *output=(void *)payload;memset(output,0,request.data_bytes);
                          for(unsigned y=0;y<request.height;++y)for(unsigned x=0;x<request.width;++x)
                              output[y*row+x/8]|=(indices[(size_t)y*request.width+x]&1)<<(7-x%8);
                          reply.value=1;
                      }
                      free(indices);
                  }
              } else {
                  glReadPixels(request.x,request.y,request.width,request.height,
                               request.drawable,request.shared,(void *)payload);
                  reply.value=!collect_gl_errors(state);
              }
              restore_pixel_store(saved);
              if(collect_gl_errors(state))reply.value=0;
          } else if(request.operation==GV_DIRECT_GL_CLIENT_STACK) {
              if(!outside_primitive(state))break;
              if(request.window_flags)glPopClientAttrib();else glPushClientAttrib(request.shared);
              reply.value=!collect_gl_errors(state);
          } else if (request.operation == GV_DIRECT_GL_FEEDBACK_BUFFER) {
              if(!outside_primitive(state))break;
              GLint mode = GL_RENDER;
              glGetIntegerv(GL_RENDER_MODE, &mode);
              NSMutableData *buffer = feedback_buffers[@(request.context)];
              bool valid_type = request.drawable == GL_2D || request.drawable == GL_3D ||
                  request.drawable == GL_3D_COLOR || request.drawable == GL_3D_COLOR_TEXTURE ||
                  request.drawable == GL_4D_COLOR_TEXTURE;
              if (request.x < 0 || mode == GL_FEEDBACK || !valid_type) {
                  glFeedbackBuffer(request.x, request.drawable, buffer.mutableBytes);
              } else if ((uint32_t)request.x > GV_DIRECT_SELECT_LIMIT) {
                  record_gl_error(state,GL_OUT_OF_MEMORY);
              } else {
                  buffer = gl_result_buffer(request.x,state);
                  if(!buffer)break;
                  glFeedbackBuffer(request.x, request.drawable, buffer.mutableBytes);
                  if (!collect_gl_errors(state)) {
                      feedback_buffers[@(request.context)] = buffer;
                      feedback_lengths[@(request.context)] = @0;
                      reply.value = 1;
                  }
              }
          } else if (request.operation == GV_DIRECT_GL_SELECT_BUFFER) {
              if(!outside_primitive(state))break;
              GLint mode = GL_RENDER;
              glGetIntegerv(GL_RENDER_MODE, &mode);
              NSMutableData *buffer = selection_buffers[@(request.context)];
              if (request.x < 0 || mode == GL_SELECT) {
                  // Preserve the driver's error and the existing client state.
                  glSelectBuffer(request.x, buffer.mutableBytes);
              } else if ((uint32_t) request.x > GV_DIRECT_SELECT_LIMIT) {
                  record_gl_error(state,GL_OUT_OF_MEMORY);
              } else {
                  buffer = gl_result_buffer(request.x,state);
                  if(!buffer)break;
                  glSelectBuffer(request.x, buffer.mutableBytes);
                  if (!collect_gl_errors(state)) {
                      selection_buffers[@(request.context)] = buffer;
                      selection_lengths[@(request.context)] = @0;
                      reply.value = 1;
                  }
              }
          } else if (request.operation == GV_DIRECT_GL_RENDER_MODE) {
              if(!outside_primitive(state))break;
              GLint previous = GL_RENDER, current = GL_RENDER;
              glGetIntegerv(GL_RENDER_MODE, &previous);
              GLint hits = glRenderMode(request.drawable);
              if(collect_gl_errors(state))break;
              reply.numbers[2]=1;
              glGetIntegerv(GL_RENDER_MODE, &current);
              reply.value = (uint32_t) hits;
              bool feedback = previous == GL_FEEDBACK;
              NSMutableData *buffer = feedback ? feedback_buffers[@(request.context)] : selection_buffers[@(request.context)];
              GLint buffer_size = 0;
              glGetIntegerv(feedback ? GL_FEEDBACK_BUFFER_SIZE : GL_SELECTION_BUFFER_SIZE, &buffer_size);
              uint32_t words = 0, capacity = (uint32_t) buffer_size;
              if (feedback && current == (GLint)request.drawable) {
                  words = hits < 0 ? capacity : (uint32_t)hits;
                  if (words > capacity || words * sizeof(GLfloat) > buffer.length)
                      reply.success = 0;
              } else if (previous == GL_SELECT && current == (GLint) request.drawable) {
                  if (hits < 0) {
                      words = capacity;
                  } else {
                      const GLuint *data = buffer.bytes;
                      for (GLint hit = 0; hit < hits; ++hit) {
                          if (capacity - words < 3 || data[words] > capacity - words - 3) {
                              reply.success = 0;
                              break;
                          }
                          words += 3 + data[words];
                      }
                  }
              }
              (feedback ? feedback_lengths : selection_lengths)[@(request.context)] = @(words);
              reply.numbers[0] = words;
              reply.numbers[1] = previous;
              if (getenv("GVN_DIRECT_TRACE_INPUT")) {
                  GLint viewport[4];
                  glGetIntegerv(GL_VIEWPORT, viewport);
                  printf("gv-direct: selection context=%u mode=%#x hits=%d words=%u viewport=%d,%d,%d,%d\n",
                         request.context, request.drawable, hits, words, viewport[0], viewport[1], viewport[2], viewport[3]);
              }
          } else if (request.operation == GV_DIRECT_GL_SELECT_READ) {
              bool feedback = request.shared == GL_FEEDBACK;
              NSMutableData *buffer = (feedback ? feedback_buffers : selection_buffers)[@(request.context)];
              uint32_t words = [(feedback ? feedback_lengths : selection_lengths)[@(request.context)] unsignedIntValue];
              if (request.calls||request.data_bytes||(request.shared!=GL_SELECT&&request.shared!=GL_FEEDBACK)||
                  !buffer || request.width > words || request.height > words - request.width ||
                  request.height > sizeof(reply.text) / sizeof(GLuint)) {
                  reply.success = 0;
              } else {
                  memcpy(reply.text, (const GLuint *) buffer.bytes + request.width,
                         request.height * sizeof(GLuint));
              }
          } else if (request.operation == GV_DIRECT_GL_QUERY) {
            reply.success = request.calls == 1 && gl_query(calls, &reply,gl_states[@(request.context)]);
        } else if (request.operation == GV_DIRECT_GL_UNPACK) {
            reply.success = gl_unpack(&reply,!request.window_flags,state);
        } else if (request.operation == GV_DIRECT_GL_TEXTURE) {
            reply.success = request.calls == 1 && gl_texture(calls,request.data_bytes,state);
        } else if (request.operation == GV_DIRECT_GL_BATCH) {
            for (unsigned i = 0; i < request.calls; ++i) {
                const struct gv_gl_call *call = &calls[i];
                if (call->count > GV_DIRECT_GL_SLOTS || call->op == OP_glDrawArrays ||
                    call->op == OP_glEnableClientState) {
                    reply.success = 0;
                    break;
                }
                if (!valid_gl_call(call) || !control_dispatch(call,state)) {
                    const char *name = call->op < sizeof(op_names) / sizeof(*op_names)
                                           ? op_names[call->op] : "unknown";
                    fprintf(stderr, "gv-direct: unsupported OpenGL batch operation %s\n", name);
                    reply.success = 0;
                    break;
                }
                bool flush=call->op==OP_glFlush||call->op==OP_glFinish;
                if(flush&&!outside_primitive(state))continue;
                if(flush) {
                    NSNumber *drawable=[drawables allKeysForObject:(NSOpenGLView *)context.view].firstObject;
                    if(drawable)present_root_surface(windows[drawable_windows[drawable]]);
                }
                if(shaped_gl.count&&flush) {
                    NSNumber *key=[drawables allKeysForObject:(NSOpenGLView *)context.view].firstObject;
                    if(key&&!snapshot_shape(key)){reply.success=0;break;}
                }
            }
        } else {
            if(state&&!outside_primitive(state))break;
            if (getenv("GVN_DIRECT_TRACE_VIEWPORT") && context.view.window) {
                GLint viewport[4];
                glGetIntegerv(GL_VIEWPORT, viewport);
                NSRect bounds = context.view.bounds;
                printf("gv-direct: viewport=%d,%d,%d,%d view=%.0fx%.0f scale=%.0f\n",
                       viewport[0], viewport[1], viewport[2], viewport[3],
                       bounds.size.width, bounds.size.height, context.view.window.backingScaleFactor);
            }
            [context flushBuffer];
            if(shaped_gl.count) {
                NSNumber *shape_key=[drawables allKeysForObject:(NSOpenGLView *)context.view].firstObject;
                if(shape_key&&!snapshot_shape(shape_key))reply.success=0;
            }
            unsigned context_id = request.context ?: [[contexts allKeysForObject:context].firstObject unsignedIntValue];
            NSNumber *presented_drawable=request.drawable ? @(request.drawable):[drawables allKeysForObject:(NSOpenGLView *)context.view].firstObject;
            DirectWindow *presented_window=presented_drawable ? windows[drawable_windows[presented_drawable]]:nil;
            present_root_surface(presented_window);
            printf("gv-direct: present context=%u Cocoa window=%ld\n", context_id,
                   presented_window.guestMapped&&presented_window.isVisible&&![drawable_hidden[presented_drawable] boolValue] ?
                       (long)presented_window.windowNumber:0L);
        }
        break;
    }
    case GV_DIRECT_GET_IMAGE:
        reply.success = get_drawable_image(request, (void *)payload, &reply);
        break;
    case GV_DIRECT_SHAPE:
        reply.success=put_shape(request,payload);
        if(reply.success)refresh_native_cursor();
        break;
    case GV_DIRECT_RASTER:
        reply.success = put_raster(request, payload);
        break;
    case GV_DIRECT_RASTER_SCENE:
        reply.success = put_raster_scene(request,payload);
        break;
    case GV_DIRECT_LAYOUT:
        reply.success = put_layout(request,payload,&reply);
        break;
    case GV_DIRECT_BORDER:
        reply.success=put_border(request,payload);
        break;
    default:
        reply.success = 0;
        break;
    }
    return reply;
}

static int open_listener(const char *path)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(address.sun_path))
        return -1;
    strcpy(address.sun_path, path);
    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0 || bind(listener, (struct sockaddr *) &address, sizeof(address)) < 0 ||
        listen(listener, 4) < 0) {
        perror("gv-direct: native endpoint");
        if (listener >= 0)
            close(listener);
        return -1;
    }
    return listener;
}

static bool read_bytes(int fd, void *data, size_t size)
{
    unsigned char *bytes = data;
    while (size) {
        ssize_t count = recv(fd, bytes, size, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        bytes += count;
        size -= (size_t) count;
    }
    return true;
}

static bool send_bytes(int fd, const void *data, size_t size)
{
    const unsigned char *bytes = data;
    while (size) {
        ssize_t count = send(fd, bytes, size, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        bytes += count;
        size -= (size_t) count;
    }
    return true;
}

static void serve_connection(int socket_fd, uint32_t legacy_gl)
{
    uid_t uid;
    gid_t gid;
    int on = 1;
    struct timeval timeout = {.tv_sec = 3};
    if(setsockopt(socket_fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)))
        fprintf(stderr,"gv-direct: native per-socket SIGPIPE suppression unavailable: %s; using per-send suppression\n",strerror(errno));
    setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (getpeereid(socket_fd, &uid, &gid) || uid != getuid()) {
        close(socket_fd);
        return;
    }
    for (;;) {
        // An idle application keeps its connection. Partial messages still time out.
        struct pollfd ready = {.fd = socket_fd, .events = POLLIN};
        int status;
        do { status = poll(&ready, 1, -1); } while (status < 0 && errno == EINTR);
        struct gv_direct_request query;
        if (status <= 0 || !read_bytes(socket_fd, &query, sizeof(query)) ||
            query.magic != GV_DIRECT_MAGIC || query.version != GV_DIRECT_VERSION ||
            query.calls > GV_DIRECT_GL_BATCH_LIMIT)
            break;
        if (query.operation == GV_DIRECT_EVENTS) {
            __block bool accepted = false;
            dispatch_sync(dispatch_get_main_queue(), ^{
                /* Initial client worker creation can fail after its handshake.
                 * Notice the abandoned reader before rejecting an immediate retry. */
                check_event_peer();
                struct gv_direct_reply reply = {
                    .magic = GV_DIRECT_MAGIC, .version = GV_DIRECT_VERSION,
                    .success = event_socket < 0 && !query.calls,
                };
                NSRect root = screen_root();
                reply.numbers[0] = NSWidth(root);
                reply.numbers[1] = NSHeight(root);
                struct gv_direct_input_snapshot initial=native_input_snapshot();
                memcpy(reply.text,&initial,sizeof(initial));
                if (send(socket_fd, &reply, sizeof(reply), MSG_DONTWAIT|MSG_NOSIGNAL) == sizeof(reply) && reply.success) {
                    event_socket = socket_fd;
                    event_sequence = 0;
                    watch_event_peer();
                    accepted = true;
                }
            });
            if (accepted)
                return; // The input channel now owns this descriptor.
            break;
        }
        size_t size = query.calls * sizeof(struct gv_gl_call);
        if (query.operation == GV_DIRECT_RASTER || query.operation == GV_DIRECT_BORDER) {
            bool clear=query.operation == GV_DIRECT_BORDER && !query.width && !query.height && !query.pixel_width && !query.pixel_height;
            if (query.calls || (!clear && (!query.pixel_width || !query.pixel_height)) ||
                query.pixel_width > 16384 || query.pixel_height > 16384 ||
                (size_t) query.pixel_width * query.pixel_height > GV_DIRECT_TRANSFER_LIMIT / 4)
                break;
            size = (size_t) query.pixel_width * query.pixel_height * 4;
        } else if (query.operation == GV_DIRECT_RASTER_SCENE || query.operation == GV_DIRECT_LAYOUT) {
            size_t minimum=query.operation==GV_DIRECT_LAYOUT ? sizeof(struct gv_direct_layout):sizeof(struct gv_direct_raster_scene);
            if (query.calls || query.data_bytes<minimum ||
                query.data_bytes>GV_DIRECT_TRANSFER_LIMIT) break;
            size=query.data_bytes;
        } else if (query.operation == GV_DIRECT_CURSOR_IMAGE) {
            if(query.calls||!query.width||!query.height||query.width>GV_CURSOR_DIM||query.height>GV_CURSOR_DIM||
               query.data_bytes!=(size_t)query.width*query.height*4)break;
            size=query.data_bytes;
        } else if(query.operation==GV_DIRECT_CURSOR_SCENE) {
            if(query.calls||query.data_bytes<sizeof(struct gv_cursor_scene)||
               query.data_bytes>sizeof(struct gv_cursor_scene)+(size_t)GV_CURSOR_WINDOWS*sizeof(struct gv_cursor_window)+
                   (size_t)GV_SHAPE_RECTANGLE_LIMIT*sizeof(struct gv_direct_box))break;
            size=query.data_bytes;
        } else if(query.operation==GV_DIRECT_CURSOR_FREE||query.operation==GV_DIRECT_CURSOR_RELEASE) {
            if(query.calls||query.data_bytes)break;
        } else if (query.operation == GV_DIRECT_SHAPE) {
            if(query.calls||query.data_bytes>sizeof(struct gv_direct_shape)+(size_t)3*GV_SHAPE_RECTANGLE_LIMIT*sizeof(struct gv_direct_box))break;
            size=query.data_bytes;
        } else if (query.operation == GV_DIRECT_WM) {
            if (query.calls || query.data_bytes != sizeof(struct gv_direct_wm)) break;
            size = sizeof(struct gv_direct_wm);
        } else if (query.operation == GV_DIRECT_GL_TEXTURE) {
            if (query.calls != 1 || query.data_bytes > GV_DIRECT_TRANSFER_LIMIT)
                break;
            size += query.data_bytes;
        } else if (query.operation == GV_DIRECT_MENU_UPDATE) {
            if (query.calls ||
                query.data_bytes % sizeof(struct gv_direct_menu_item) ||
                query.data_bytes / sizeof(struct gv_direct_menu_item) > GV_DIRECT_MENU_LIMIT)
                break;
            size = query.data_bytes;
          } else if(query.operation>=GV_DIRECT_CLIPBOARD_INFO&&query.operation<=GV_DIRECT_CLIPBOARD_WRITE) {
              if(query.calls||query.data_bytes>GV_CLIPBOARD_CHUNK)break;
              if(query.operation==GV_DIRECT_CLIPBOARD_TYPES&&query.data_bytes>GV_CLIPBOARD_TYPES*sizeof(struct gv_clipboard_name))break;
              if((query.operation==GV_DIRECT_CLIPBOARD_INFO||query.operation==GV_DIRECT_CLIPBOARD_CLAIM)&&query.data_bytes)break;
              size=query.data_bytes;
        }
        bool readback = query.operation == GV_DIRECT_GL_READ_PIXELS || query.operation == GV_DIRECT_GL_GET_TEXTURE ||
                          query.operation == GV_DIRECT_GL_DATA_QUERY ||
                          query.operation == GV_DIRECT_GL_PIXMAP_READ || query.operation == GV_DIRECT_GET_IMAGE ||
                          query.operation == GV_DIRECT_CLIPBOARD_TYPES || query.operation == GV_DIRECT_CLIPBOARD_READ;
        if (query.operation == GV_DIRECT_GL_READ_PIXELS) {
            struct gv_pixel_layout layout;
            if(query.calls||query.width>INT32_MAX||query.height>INT32_MAX||
                !gv_pixel_layout(query.width,query.height,1,gv_pixel_bits(query.drawable,query.shared),
                                 1,0,0,0,0,0,&layout)||
                layout.size!=query.data_bytes||query.data_bytes>GV_DIRECT_PIXEL_LIMIT)break;
            size=query.data_bytes;
        }
        if (query.operation == GV_DIRECT_GL_GET_TEXTURE) {
            struct gv_pixel_layout layout;
            if (query.calls || !gv_pixel_layout(query.width, query.height, query.pixel_height,
                gv_pixel_bits(query.shared, query.background), 1, 0, 0, 0, 0, 0, &layout) ||
                layout.size != query.data_bytes)
                break;
            size = query.data_bytes;
        }
        if(query.operation==GV_DIRECT_GL_DATA_QUERY) {
            if(query.calls||query.data_bytes>GV_DIRECT_TRANSFER_LIMIT)break;
            size=query.data_bytes;
        }
        if(query.operation==GV_DIRECT_GL_BIND) {
            if(query.calls||query.data_bytes>GV_DIRECT_TRANSFER_LIMIT)break;
            size=query.data_bytes;
        }
        if (query.operation == GV_DIRECT_GL_PIXMAP_UPLOAD || query.operation == GV_DIRECT_GL_PIXMAP_READ ||
            query.operation == GV_DIRECT_GET_IMAGE) {
            if (query.calls || !query.width || !query.height || query.width > 16384 || query.height > 16384 ||
                (size_t)query.width * query.height > GV_DIRECT_TRANSFER_LIMIT / 4 ||
                query.data_bytes != (size_t)query.width * query.height * 4)
                break;
            size = query.data_bytes;
        }
        bool residency=query.operation==GV_DIRECT_GL_RESIDENCY;
        if(residency) {
            if(query.calls||query.width>GV_DIRECT_TRANSFER_LIMIT/(sizeof(GLuint)+sizeof(GLboolean))||
                query.data_bytes!=(size_t)query.width*sizeof(GLuint))break;
            size=query.data_bytes;
        }
        size_t allocation=size+(residency ? query.width:0);
        void *payload = allocation ? calloc(1, allocation) : NULL;
        if (size && (!payload || (!readback && !read_bytes(socket_fd, payload, size)))) {
            free(payload);
            break;
        }
        __block struct gv_direct_reply reply;
        __block NSData *key_output=nil;
          if(query.operation>=GV_DIRECT_CLIPBOARD_INFO&&query.operation<=GV_DIRECT_CLIPBOARD_WRITE)
              reply=clipboard_respond(query,payload,socket_fd);
          else dispatch_sync(dispatch_get_main_queue(), ^{
            @autoreleasepool {
                reply = respond(query, legacy_gl, payload);
                if(query.operation==GV_DIRECT_KEY_RESOLVE&&reply.success&&reply.value)
                    key_output=key_offers[@(query.context)].result;
            }
        });
        bool sent = send_bytes(socket_fd, &reply, sizeof(reply));
        if(sent&&query.operation==GV_DIRECT_KEY_RESOLVE&&reply.success&&reply.value)
            sent=key_output.length==reply.value&&send_bytes(socket_fd,key_output.bytes,key_output.length);
        if (sent && readback && reply.success)
            sent = send_bytes(socket_fd, payload, size);
        if(sent&&residency&&reply.success&&query.width)
            sent=send_bytes(socket_fd,(const unsigned char *)payload+size,query.width);
        free(payload);
        if (!sent)
            break;
    }
    close(socket_fd);
}

static void serve(int listener, uint32_t legacy_gl)
{
    for (;;) {
        int socket_fd = accept(listener, NULL, NULL);
        if (socket_fd < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr,"gv-direct: native accept failed: %s (%d)\n",strerror(errno),errno);
            dispatch_async(dispatch_get_main_queue(), ^{
                NSApp.delegate = nil;
                [NSApp terminate:nil];
            });
            return;
        }
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            serve_connection(socket_fd, legacy_gl);
        });
    }
}

int main(int argc, char **argv)
{
    if(argc==2&&!strcmp(argv[1],"--pointer-capabilities")) {
        @autoreleasepool {
            [DirectApplication sharedApplication];unsigned capabilities=pointer_capabilities();
            printf("{\"local\":true,\"exclusive\":%s,\"confinement\":%s}\n",
                capabilities&GV_POINTER_EXCLUSIVE ? "true":"false",capabilities&GV_POINTER_CONFINEMENT ? "true":"false");
            reset_pointer_capture();return 0;
        }
    }
    if (argc != 2)
        return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    @autoreleasepool {
        launch_time = NSProcessInfo.processInfo.systemUptime;
        trace_timing = getenv("GVN_DIRECT_TRACE_TIMING") != NULL;
        trace_input = getenv("GVN_DIRECT_TRACE_INPUT") != NULL;
        trace_wm = getenv("GVN_DIRECT_TRACE_WM") != NULL;
        NSApplication *app = [DirectApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        application_delegate = [DirectApplicationDelegate new];
        app.delegate = application_delegate;
        id becameActive=[[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidBecomeActiveNotification
            object:app queue:nil usingBlock:^(NSNotification *note){(void)note;refresh_native_cursor();}];
        id resignedActive=[[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidResignActiveNotification
            object:app queue:nil usingBlock:^(NSNotification *note){(void)note;refresh_native_cursor();}];
        id keyboardChanged=[[NSDistributedNotificationCenter defaultCenter]
            addObserverForName:(__bridge NSString *)kTISNotifySelectedKeyboardInputSourceChanged object:nil
            queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *note){(void)note;invalidate_keyboard_map();}];
        application_menus = [[DirectMenus alloc] initWithApplication:app];
        windows = [NSMutableDictionary new];
        window_wm = [NSMutableDictionary new];
        contexts = [NSMutableDictionary new];
        gl_states = [NSMutableDictionary new];
        text_clients=[NSMutableDictionary dictionary];
        clipboard_queue=dispatch_queue_create("local.qt-cocoa.clipboard",DISPATCH_QUEUE_SERIAL);
        clipboard_requests=dispatch_semaphore_create(16);
        selection_buffers = [NSMutableDictionary new];
        selection_lengths = [NSMutableDictionary new];
        feedback_buffers = [NSMutableDictionary new];
        feedback_lengths = [NSMutableDictionary new];
        drawables = [NSMutableDictionary new];
        offscreen_windows = [NSMutableDictionary new];
        rasters = [NSMutableDictionary new];
        drawable_shapes=[NSMutableDictionary new];shaped_gl=[NSMutableDictionary new];
        drawable_windows = [NSMutableDictionary new];
        drawable_frames = [NSMutableDictionary new];
        drawable_hidden = [NSMutableDictionary new];
        drawable_clips = [NSMutableDictionary new];
        drawable_clip_rects = [NSMutableDictionary new];
        drawable_ranks = [NSMutableDictionary new];
        drawable_borders=[NSMutableDictionary new];drawable_border_pixels=[NSMutableDictionary new];border_tiles=[NSMutableDictionary new];
        // Borderless Qt popups never become key windows. Route motion into the
        // visible popup under the pointer instead of waiting for a click.
          id motionMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:pointer_event_mask()
            handler:^NSEvent *(NSEvent *event) {
                  if(capture_native_pointer(event))return nil;
                  if(event.type!=NSEventTypeMouseMoved)return event;
                if(drawable_shapes.count)refresh_shape_input();
                NSPoint screen = event.window ? [event.window convertPointToScreen:event.locationInWindow]
                                              : NSEvent.mouseLocation;
                for (NSWindow *candidate in NSApp.orderedWindows) {
                    if (![candidate isKindOfClass:DirectWindow.class])
                        continue;
                    DirectWindow *popup = (DirectWindow *) candidate;
                    if (popup.unmanaged && popup.guestMapped && popup.isVisible && !popup.ignoresMouseEvents &&
                        NSPointInRect(screen, popup.frame)) {
                        [popup sendEvent:event];
                        return nil;
                    }
                }
                return event;
            }];
        NSOpenGLPixelFormatAttribute attributes[] = {
            NSOpenGLPFAAccelerated, NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8,
            NSOpenGLPFADepthSize, 24, NSOpenGLPFAStencilSize, 8, 0, 0,
        };
        single_format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
        attributes[sizeof(attributes) / sizeof(*attributes) - 2] = NSOpenGLPFADoubleBuffer;
        double_format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
        uint32_t legacy_gl = (single_format ? GV_DIRECT_GL_SINGLE : 0) |
                             (double_format ? GV_DIRECT_GL_DOUBLE : 0);
        int listener = open_listener(argv[1]);
        if (listener < 0)
            return 2;
        if (trace_timing)
            printf("gv-direct: timing ready=%.6f\n", NSProcessInfo.processInfo.systemUptime - launch_time);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            serve(listener, legacy_gl);
        });
        [app run];
        [[NSNotificationCenter defaultCenter] removeObserver:becameActive];
        [[NSNotificationCenter defaultCenter] removeObserver:resignedActive];
        [[NSDistributedNotificationCenter defaultCenter] removeObserver:keyboardChanged];
        [NSEvent removeMonitor:motionMonitor];
          reset_pointer_capture();
        close(listener);
    }
    return 0;
}
