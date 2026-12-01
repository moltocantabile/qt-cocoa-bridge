/* Cursor hit testing stays entirely in Cocoa after a bounded scene update. */
static NSMutableDictionary<NSNumber *,NSCursor *> *native_cursors;
static NSData *cursor_windows;
static NSDictionary<NSNumber *,NSValue *> *cursor_nodes;
static uint32_t cursor_grab,cursor_override,cursor_fallback;
static uint32_t native_pointer_root;
static uint32_t native_capture_generation;
static NSData *native_pointer_confinement;
static bool native_pointer_exclusive;
static size_t native_cursor_bytes;
static BOOL native_cursor_owned;

static NSCursor *cursor_at(uint32_t window,NSPoint point)
{
    const struct gv_cursor_window *entries=cursor_windows.bytes,*hit=NULL;
    size_t count=cursor_windows.length/sizeof(*entries);
    for(size_t i=0;i<count;++i) {
        const struct gv_cursor_window *entry=&entries[i];
        if(entry->root==window&&point.x>=entry->left&&point.y>=entry->upper&&point.x<entry->right&&point.y<entry->lower&&
           shape_input_at(entry->id,floor(point.x-entry->x),floor(point.y-entry->y))&&(!hit||entry->rank>hit->rank))hit=entry;
    }
    uint32_t selected=hit ? hit->cursor:0;
    if(cursor_grab) {
        if(cursor_override)selected=cursor_override;
        else {
            const struct gv_cursor_window *ancestor=hit;unsigned depth=0;
            while(ancestor&&ancestor->id!=cursor_grab&&depth++<256)ancestor=[cursor_nodes[@(ancestor->parent)] pointerValue];
            if(!ancestor||ancestor->id!=cursor_grab)selected=cursor_fallback;
        }
    }
    return selected ? native_cursors[@(selected)]:NSCursor.arrowCursor;
}
static void cursor_apply(DirectWindow *window,NSPoint location)
{
    if((!NSApp.active&&!native_pointer_exclusive)||!window.guestMapped||window.ignoresMouseEvents)return;
    NSRect bounds=window.contentView.bounds;
    NSPoint point=NSMakePoint(location.x-NSMinX(bounds),NSMaxY(bounds)-location.y);
    NSCursor *cursor=cursor_at(window.guestID,point) ?: NSCursor.arrowCursor;
    if(NSCursor.currentCursor!=cursor)[cursor set];native_cursor_owned=YES;
}
static void refresh_native_cursor(void)
{
    NSPoint screen=NSEvent.mouseLocation;
    NSInteger number=[NSWindow windowNumberAtPoint:screen belowWindowWithWindowNumber:0];
    NSWindow *window=[NSApp windowWithWindowNumber:number];
    if((NSApp.active||native_pointer_exclusive)&&[window isKindOfClass:DirectWindow.class]&&!window.ignoresMouseEvents) {
        NSPoint point=[window.contentView convertPoint:[window convertPointFromScreen:screen] fromView:nil];
        if(NSPointInRect(point,window.contentView.bounds)){cursor_apply((DirectWindow *)window,point);return;}
    }
    if(native_pointer_exclusive&&cursor_grab){[cursor_at(0,NSZeroPoint) set];native_cursor_owned=YES;return;}
    if(native_cursor_owned){[NSCursor.arrowCursor set];native_cursor_owned=NO;}
}
@interface DirectCursorView:NSView
@end
@implementation DirectCursorView {
    NSTrackingArea *cursorTracking;
}
- (void)updateTrackingAreas
{
    if(cursorTracking)[self removeTrackingArea:cursorTracking];
    cursorTracking=[[NSTrackingArea alloc] initWithRect:NSZeroRect options:NSTrackingMouseMoved|NSTrackingMouseEnteredAndExited|
        NSTrackingCursorUpdate|NSTrackingActiveInActiveApp|NSTrackingInVisibleRect owner:self userInfo:nil];
    [self addTrackingArea:cursorTracking];[super updateTrackingAreas];
}
- (void)cursorUpdate:(NSEvent *)event { (void)event;refresh_native_cursor(); }
- (void)mouseEntered:(NSEvent *)event { [self.window sendEvent:event];refresh_native_cursor(); }
- (void)mouseExited:(NSEvent *)event { [self.window sendEvent:event];refresh_native_cursor(); }
@end

@interface DirectCursorScene:NSObject
@property(nonatomic) struct gv_direct_request request;
@property(nonatomic) struct gv_cursor_scene header;
@property(nonatomic,strong) NSData *snapshot,*confinement;
@property(nonatomic,strong) NSDictionary *nodes;
@end
@implementation DirectCursorScene
@end
static DirectCursorScene *prepare_native_cursor_scene(struct gv_direct_request request,const void *payload)
{
    if(request.operation!=GV_DIRECT_CURSOR_SCENE||request.calls||!payload)return nil;
    if(!request.parent||request.data_bytes<sizeof(struct gv_cursor_scene)||
       (request.context&&!native_cursors[@(request.context)])||(request.shared&&!native_cursors[@(request.shared)]))return nil;
    struct gv_cursor_scene header;memcpy(&header,payload,sizeof(header));
    if(!header.generation||header.windows>GV_CURSOR_WINDOWS||header.boxes>GV_SHAPE_RECTANGLE_LIMIT||
       (!!header.confine!=!!header.boxes)||(header.confine&&!request.window)||
       request.data_bytes!=sizeof(header)+(size_t)header.windows*sizeof(struct gv_cursor_window)+
           (size_t)header.boxes*sizeof(struct gv_direct_box))return nil;
    const unsigned char *body=(const unsigned char *)payload+sizeof(header);
    NSData *snapshot=[NSData dataWithBytes:body length:(size_t)header.windows*sizeof(struct gv_cursor_window)];if(!snapshot)return nil;
    NSData *confinement=header.boxes ? [NSData dataWithBytes:body+snapshot.length length:(size_t)header.boxes*sizeof(struct gv_direct_box)]:nil;
    if(header.boxes&&(!confinement||!valid_pointer_confinement(confinement)))return nil;
    const struct gv_cursor_window *entries=snapshot.bytes;size_t count=snapshot.length/sizeof(*entries);
    NSMutableDictionary *nodes=[NSMutableDictionary new];if(!nodes)return nil;
    for(size_t i=0;i<count;++i) {
        const struct gv_cursor_window *entry=&entries[i];
        const int bound=1<<24;
        if(!entry->id||!entry->root||!entry->rank||entry->parent==entry->id||nodes[@(entry->id)]||
           entry->x < -bound||entry->x > bound||entry->y < -bound||entry->y > bound||
           entry->left < -bound||entry->right > bound||entry->upper < -bound||entry->lower > bound||
           entry->right<=entry->left||entry->lower<=entry->upper||
           (entry->cursor&&!native_cursors[@(entry->cursor)]))return nil;
        nodes[@(entry->id)]=[NSValue valueWithPointer:entry];
    }
    for(size_t i=0;i<count;++i) {
        const struct gv_cursor_window *ancestor=&entries[i];unsigned depth=0;
        while(ancestor&&ancestor->id!=entries[i].root&&depth++<256) {
            ancestor=[nodes[@(ancestor->parent)] pointerValue];
            if(ancestor&&ancestor->root!=entries[i].root)return nil;
        }
        if(!ancestor||ancestor->id!=entries[i].root)return nil;
    }
    DirectCursorScene *scene=[DirectCursorScene new];if(!scene)return nil;
    scene.request=request;scene.header=header;scene.snapshot=snapshot;scene.confinement=confinement;scene.nodes=nodes;
    return scene;
}
static bool commit_native_cursor_scene(DirectCursorScene *scene)
{
    struct gv_direct_request request=scene.request;struct gv_cursor_scene header=scene.header;
    NSData *snapshot=scene.snapshot,*confinement=scene.confinement;NSDictionary *nodes=scene.nodes;
    bool previous_grab=cursor_grab!=0,previous_confine=native_pointer_confinement.length!=0;
    if(!update_pointer_capture(request.window!=0,header.confine!=0))return false;
    int moved=apply_pointer_confinement(confinement);
    if(moved<0){if(!update_pointer_capture(previous_grab,previous_confine))_exit(71);return false;}
    cursor_windows=snapshot;cursor_nodes=nodes;native_pointer_root=request.parent;
    cursor_grab=request.window;cursor_override=request.context;cursor_fallback=request.shared;
    native_pointer_confinement=confinement;native_capture_generation=header.generation;
    if(moved&&!send_pointer_motion())_exit(71);
    return true;
}

static bool cursor_request(struct gv_direct_request request,const void *payload)
{
    if(request.operation==GV_DIRECT_CURSOR_RELEASE) {
        uint32_t next=native_capture_generation+1;if(!next)next=1;
        if(request.calls||request.data_bytes||request.shared!=next||request.context!=native_capture_generation)return false;
        if(!update_pointer_capture(false,false))return false;
        cursor_grab=cursor_override=cursor_fallback=0;native_pointer_confinement=nil;
        native_capture_generation=request.shared;refresh_native_cursor();return true;
    }
    if(!native_cursors)native_cursors=[NSMutableDictionary new];
    if(request.operation==GV_DIRECT_CURSOR_IMAGE) {
        if(!request.context||!request.width||!request.height||request.width>GV_CURSOR_DIM||request.height>GV_CURSOR_DIM||
           request.x<0||request.y<0||(unsigned)request.x>=request.width||(unsigned)request.y>=request.height||
           request.data_bytes!=(size_t)request.width*request.height*4)return false;
        NSNumber *key=@(request.context);NSCursor *old=native_cursors[key];
        size_t previous=old ? (size_t)old.image.size.width*old.image.size.height*4:0;
        if((!old&&native_cursors.count>=GV_CURSOR_COUNT)||request.data_bytes>GV_CURSOR_BYTES-(native_cursor_bytes-previous))return false;
        NSBitmapImageRep *bitmap=[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:request.width pixelsHigh:request.height
            bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
            bitmapFormat:NSBitmapFormatAlphaNonpremultiplied bytesPerRow:request.width*4 bitsPerPixel:32];
        if(!bitmap)return false;
        memcpy(bitmap.bitmapData,payload,request.data_bytes);
        NSImage *image=[[NSImage alloc] initWithSize:NSMakeSize(request.width,request.height)];[image addRepresentation:bitmap];
        NSCursor *cursor=[[NSCursor alloc] initWithImage:image hotSpot:NSMakePoint(request.x,request.y)];if(!cursor)return false;
        native_cursors[key]=cursor;native_cursor_bytes=native_cursor_bytes-previous+request.data_bytes;
    } else if(request.operation==GV_DIRECT_CURSOR_FREE) {
        if(request.calls||request.data_bytes)return false;
        NSCursor *cursor=native_cursors[@(request.context)];if(!cursor)return false;
        native_cursor_bytes-=(size_t)cursor.image.size.width*cursor.image.size.height*4;
        [native_cursors removeObjectForKey:@(request.context)];
    } else if(request.operation==GV_DIRECT_CURSOR_SCENE) {
        DirectCursorScene *scene=prepare_native_cursor_scene(request,payload);
        if(!scene||!commit_native_cursor_scene(scene))return false;
    } else return false;
    refresh_native_cursor();return true;
}
