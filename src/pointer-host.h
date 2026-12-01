/* Native hit testing, capture and confinement share one root coordinate space.
 * A privileged active tap is optional; the global monitor only observes. */
static id global_pointer_monitor;
static double captured_vertical_scroll,captured_horizontal_scroll;
static CFMachPortRef pointer_tap;
static CFRunLoopSourceRef pointer_tap_source;
static void lose_pointer_capture(void);

static NSEventMask pointer_event_mask(void)
{
    return NSEventMaskMouseMoved|NSEventMaskLeftMouseDown|NSEventMaskLeftMouseUp|
        NSEventMaskRightMouseDown|NSEventMaskRightMouseUp|NSEventMaskOtherMouseDown|NSEventMaskOtherMouseUp|
        NSEventMaskLeftMouseDragged|NSEventMaskRightMouseDragged|NSEventMaskOtherMouseDragged|NSEventMaskScrollWheel;
}
static NSPoint pointer_screen_point(NSEvent *event)
{
    if(event.window)return [event.window convertPointToScreen:event.locationInWindow];
    if(event.CGEvent) {
        CGPoint point=CGEventGetLocation(event.CGEvent);
        return NSMakePoint(point.x,NSMaxY(NSScreen.screens.firstObject.frame)-point.y);
    }
    return event.locationInWindow;
}
static DirectWindow *pointer_window_at(NSPoint point)
{
    NSInteger below=0;
    for(NSUInteger i=0;i<=windows.count&&i<=GV_CURSOR_WINDOWS;++i) {
        NSInteger number=[NSWindow windowNumberAtPoint:point belowWindowWithWindowNumber:below];
        if(number<=0||number==below)return nil;
        NSWindow *candidate=[NSApp windowWithWindowNumber:number];
        if(![candidate isKindOfClass:DirectWindow.class])return nil;
        DirectWindow *window=(DirectWindow *)candidate;below=number;
        if(!window.guestMapped||window.inputOnly||window.tooltip)continue;
        NSView *view=window.contentView;
        NSPoint local=[view convertPoint:[window convertPointFromScreen:point] fromView:nil];
        if(!NSPointInRect(local,view.bounds))return nil;
        int x=floor(local.x-NSMinX(view.bounds))-window.xBorderWidth;
        int y=floor(NSMaxY(view.bounds)-local.y)-window.xBorderWidth;
        if(shape_input_at(window.guestID,x,y))return window;
    }
    return nil;
}
static void pointer_snapshot(struct gv_direct_reply *reply)
{
    NSPoint point=NSEvent.mouseLocation;NSRect root=screen_root();
    reply->numbers[0]=floor(point.x-NSMinX(root));reply->numbers[1]=floor(NSMaxY(root)-point.y);
    NSUInteger buttons=NSEvent.pressedMouseButtons;
    reply->value=pointer_modifiers(NSEvent.modifierFlags)|((buttons&1) ? 1u<<8:0)|
        ((buttons&2) ? 1u<<10:0)|((buttons&4) ? 1u<<9:0);
    reply->numbers[2]=pointer_window_at(point).guestID;
    reply->numbers[3]=native_server_time();
}
static bool valid_pointer_confinement(NSData *region)
{
    if(!region.length||region.length%sizeof(struct gv_direct_box)||
       region.length/sizeof(struct gv_direct_box)>GV_SHAPE_RECTANGLE_LIMIT)return false;
    NSRect root=screen_root();const struct gv_direct_box *boxes=region.bytes;
    for(size_t i=0;i<region.length/sizeof(*boxes);++i) {
        struct gv_direct_box b=boxes[i];
        if(b.x1<0||b.y1<0||b.x1>=b.x2||b.y1>=b.y2||b.x2>floor(NSWidth(root))||b.y2>floor(NSHeight(root)))return false;
        if(i) {
            struct gv_direct_box p=boxes[i-1];
            if(b.y1==p.y1){if(b.y2!=p.y2||b.x1<p.x2)return false;}
            else if(b.y1<p.y2)return false;
        }
    }
    return true;
}
static bool confine_pointer_point(NSData *region,NSPoint *point)
{
    if(!region.length)return false;
    NSRect root=screen_root();double x=floor(point->x-NSMinX(root)),y=floor(NSMaxY(root)-point->y);
    const struct gv_direct_box *boxes=region.bytes;double best=INFINITY,bx=0,by=0;
    for(size_t i=0;i<region.length/sizeof(*boxes);++i) {
        struct gv_direct_box b=boxes[i];
        if(x>=b.x1&&x<b.x2&&y>=b.y1&&y<b.y2)return false;
        double cx=fmax(b.x1,fmin(b.x2-1,x)),cy=fmax(b.y1,fmin(b.y2-1,y));
        double distance=(cx-x)*(cx-x)+(cy-y)*(cy-y);
        if(distance<best){best=distance;bx=cx;by=cy;}
    }
    *point=NSMakePoint(NSMinX(root)+bx+.5,NSMaxY(root)-by-.5);return true;
}
static bool move_native_pointer(NSPoint point)
{ return CGWarpMouseCursorPosition(CGPointMake(point.x,NSMaxY(NSScreen.screens.firstObject.frame)-point.y))==kCGErrorSuccess; }
static int apply_pointer_confinement(NSData *region)
{
    if(!region.length)return 0;
    NSPoint point=NSEvent.mouseLocation;
    if(!confine_pointer_point(region,&point))return 0;
    return move_native_pointer(point) ? 1:-1;
}
static bool send_pointer_motion(void)
{
    struct gv_direct_reply reply={0};pointer_snapshot(&reply);
    return send_native_event((struct gv_direct_event){.type=GV_DIRECT_MOTION,
        .window=reply.numbers[2] ? (uint32_t)reply.numbers[2]:native_pointer_root,
        .time=(uint32_t)reply.numbers[3],.modifiers=reply.value&255,
        .x=(int32_t)reply.numbers[0],.y=(int32_t)reply.numbers[1],.width=GV_DIRECT_POINTER_ROOT});
}
static BOOL capture_native_pointer(NSEvent *event)
{
    if(!cursor_grab||!native_pointer_root)return NO;
    unsigned type,button=0;
    switch(event.type) {
    case NSEventTypeLeftMouseDown:type=GV_DIRECT_BUTTON_DOWN;button=1;break;
    case NSEventTypeLeftMouseUp:type=GV_DIRECT_BUTTON_UP;button=1;break;
    case NSEventTypeRightMouseDown:type=GV_DIRECT_BUTTON_DOWN;button=3;break;
    case NSEventTypeRightMouseUp:type=GV_DIRECT_BUTTON_UP;button=3;break;
    case NSEventTypeOtherMouseDown:type=GV_DIRECT_BUTTON_DOWN;button=native_other_button(event.buttonNumber);break;
    case NSEventTypeOtherMouseUp:type=GV_DIRECT_BUTTON_UP;button=native_other_button(event.buttonNumber);break;
    case NSEventTypeMouseMoved:case NSEventTypeLeftMouseDragged:case NSEventTypeRightMouseDragged:
    case NSEventTypeOtherMouseDragged:case NSEventTypeMouseEntered:case NSEventTypeMouseExited:type=GV_DIRECT_MOTION;break;
    case NSEventTypeScrollWheel:type=GV_DIRECT_WHEEL;break;
    default:return NO;
    }
    if((type==GV_DIRECT_BUTTON_DOWN||type==GV_DIRECT_BUTTON_UP)&&!button)return NO;
    if(drawable_shapes.count)refresh_shape_input();
    NSPoint point=pointer_screen_point(event);NSRect root=screen_root();
    if(!isfinite(point.x)||!isfinite(point.y)||fabs(point.x)>(1<<24)||fabs(point.y)>(1<<24))return NO;
    if(confine_pointer_point(native_pointer_confinement,&point)&&!move_native_pointer(point)){lose_pointer_capture();return NO;}
    DirectWindow *hit=pointer_window_at(point);
    struct gv_direct_event input={.type=type,.window=hit ? hit.guestID:native_pointer_root,
        .time=native_event_time(event.timestamp),.modifiers=pointer_modifiers(event.modifierFlags),
        .x=floor(point.x-NSMinX(root)),.y=floor(NSMaxY(root)-point.y),.detail=button,.width=GV_DIRECT_POINTER_ROOT};
    if(type==GV_DIRECT_WHEEL) {
        double step=event.hasPreciseScrollingDeltas ? 10.0:1.0;
        if(event.phase==NSEventPhaseBegan)captured_vertical_scroll=captured_horizontal_scroll=0;
        captured_vertical_scroll+=event.scrollingDeltaY/step;captured_horizontal_scroll+=event.scrollingDeltaX/step;
        for(unsigned axis=0;axis<2;++axis) {
            double *remainder=axis ? &captured_horizontal_scroll:&captured_vertical_scroll;
            int count=(int)fmin(16,fabs(*remainder));input.detail=(axis ? 6:4)+(*remainder<0);
            *remainder-=copysign(count,*remainder);
            for(int i=0;i<count;++i)if(!send_native_event(input))return YES;
        }
    } else {
        send_native_event(input);
        if(type==GV_DIRECT_BUTTON_UP)for(DirectWindow *window in windows.allValues)[window clearHeldButton:button];
    }
    refresh_native_cursor();return YES;
}
static CGEventRef capture_pointer_tap(CGEventTapProxy proxy,CGEventType type,CGEventRef event,void *context)
{
    (void)proxy;(void)context;
    if(type==kCGEventTapDisabledByTimeout||type==kCGEventTapDisabledByUserInput){lose_pointer_capture();return event;}
    if(!cursor_grab||!native_pointer_exclusive||event_socket<0)return event;
    @autoreleasepool {
        NSEvent *native=[NSEvent eventWithCGEvent:event];
        if(native&&capture_native_pointer(native)&&event_socket>=0)return NULL;
    }
    return event;
}
static bool ensure_pointer_tap(bool probe)
{
    if(pointer_tap)return CFMachPortIsValid(pointer_tap);
    if(!probe&&!CGPreflightPostEventAccess())return false;
    CGEventMask mask=CGEventMaskBit(kCGEventMouseMoved)|CGEventMaskBit(kCGEventLeftMouseDown)|CGEventMaskBit(kCGEventLeftMouseUp)|
        CGEventMaskBit(kCGEventRightMouseDown)|CGEventMaskBit(kCGEventRightMouseUp)|CGEventMaskBit(kCGEventOtherMouseDown)|
        CGEventMaskBit(kCGEventOtherMouseUp)|CGEventMaskBit(kCGEventLeftMouseDragged)|CGEventMaskBit(kCGEventRightMouseDragged)|
        CGEventMaskBit(kCGEventOtherMouseDragged)|CGEventMaskBit(kCGEventScrollWheel);
    CFMachPortRef tap=CGEventTapCreate(kCGSessionEventTap,kCGHeadInsertEventTap,kCGEventTapOptionDefault,mask,capture_pointer_tap,NULL);
    if(!tap)return false;
    CGEventTapEnable(tap,false);
    CFRunLoopSourceRef source=CFMachPortCreateRunLoopSource(kCFAllocatorDefault,tap,0);
    if(!source){CFMachPortInvalidate(tap);CFRelease(tap);return false;}
    pointer_tap=tap;pointer_tap_source=source;CFRunLoopAddSource(CFRunLoopGetMain(),source,kCFRunLoopCommonModes);return true;
}
static unsigned pointer_capabilities(void)
{ return GV_POINTER_LOCAL|(ensure_pointer_tap(true) ? GV_POINTER_EXCLUSIVE|GV_POINTER_CONFINEMENT:0); }
static bool update_pointer_capture(bool wanted,bool require_exclusive)
{
    bool exclusive=wanted&&ensure_pointer_tap(require_exclusive);
    if(wanted&&require_exclusive&&!exclusive)return false;
    if(wanted&&!exclusive&&!global_pointer_monitor) {
        global_pointer_monitor=[NSEvent addGlobalMonitorForEventsMatchingMask:pointer_event_mask()
            handler:^(NSEvent *event){capture_native_pointer(event);}];
        if(!global_pointer_monitor)return false;
    } else if((!wanted||exclusive)&&global_pointer_monitor) {
        [NSEvent removeMonitor:global_pointer_monitor];global_pointer_monitor=nil;
        captured_vertical_scroll=captured_horizontal_scroll=0;
    }
    if(pointer_tap)CGEventTapEnable(pointer_tap,exclusive);
    native_pointer_exclusive=exclusive;
    return true;
}
static void reset_pointer_capture(void)
{
    update_pointer_capture(false,false);cursor_grab=cursor_override=cursor_fallback=0;native_pointer_confinement=nil;
    if(pointer_tap_source){CFRunLoopRemoveSource(CFRunLoopGetMain(),pointer_tap_source,kCFRunLoopCommonModes);CFRelease(pointer_tap_source);pointer_tap_source=NULL;}
    if(pointer_tap){CFMachPortInvalidate(pointer_tap);CFRelease(pointer_tap);pointer_tap=NULL;}
}
static void lose_pointer_capture(void)
{
    uint32_t generation=native_capture_generation,root=native_pointer_root;bool grabbed=cursor_grab!=0;
    reset_pointer_capture();refresh_native_cursor();
    if(grabbed)send_native_event((struct gv_direct_event){.type=GV_DIRECT_CAPTURE_LOST,.window=root,.detail=generation,
        .time=native_server_time()});
}
static bool warp_native_pointer(struct gv_direct_request request,struct gv_direct_reply *reply)
{
    if(!request.window||request.calls||request.data_bytes)return false;
    NSRect root=screen_root();
    if(NSWidth(root)<1||NSHeight(root)<1)return false;
    double x=fmax(0,fmin(floor(NSWidth(root))-1,request.x));
    double y=fmax(0,fmin(floor(NSHeight(root))-1,request.y));
    /* Aim at a logical pixel centre; the upper/right boundary is outside the
     * adjacent Cocoa content rectangle. Query/input use the inverse floor. */
    NSPoint point=NSMakePoint(NSMinX(root)+x+.5,NSMaxY(root)-y-.5);
    confine_pointer_point(native_pointer_confinement,&point);
    if(!move_native_pointer(point))return false;
    if(drawable_shapes.count)refresh_shape_input();
    pointer_snapshot(reply);refresh_native_cursor();
    return send_native_event((struct gv_direct_event){.type=GV_DIRECT_MOTION,
        .window=reply->numbers[2] ? (uint32_t)reply->numbers[2]:request.window,
        .time=(uint32_t)reply->numbers[3],.modifiers=reply->value&255,
        .x=(int32_t)reply->numbers[0],.y=(int32_t)reply->numbers[1],.width=GV_DIRECT_POINTER_ROOT});
}
