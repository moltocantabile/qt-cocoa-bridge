/* A mapped shell is prepared hidden. Its drawables are staged by put_layout;
 * visibility, transient relations and input ownership change only at commit. */
static DirectWindow *prepare_mapped_window(struct gv_direct_request request)
{
        DirectWindow *window=windows[@(request.window)];
        NSNumber *key=@(request.window);
        if (!window) {
            BOOL root=(request.window_flags&GV_DIRECT_WINDOW_ROOT)!=0;
            BOOL unmanaged = (request.window_flags & (GV_DIRECT_WINDOW_UNMANAGED|GV_DIRECT_WINDOW_INPUT_ONLY|GV_DIRECT_WINDOW_ROOT)) != 0;
            NSWindowStyleMask style = unmanaged ? NSWindowStyleMaskBorderless :
                NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable;
            DirectWindow *created = [[DirectWindow alloc] initWithContentRect:content_rect(request)
                                                                   styleMask:style
                                                                     backing:NSBackingStoreBuffered defer:NO];
            if(!created)return nil;
            created.guestID = request.window;
            created.rootSurface=root;
            created.contentView=[[DirectCursorView alloc] initWithFrame:created.contentView.bounds];
            created.xBorderWidth = request.border_width;
            created.inputOnly=(request.window_flags & GV_DIRECT_WINDOW_INPUT_ONLY) != 0;
            if (created.inputOnly) { created.opaque=NO;created.hasShadow=NO; }
            created.unmanaged = unmanaged;
            created.excludedFromWindowsMenu = unmanaged;
            created.acceptsMouseMovedEvents = YES;
            created.delegate = created;
            if (unmanaged) {
                created.level = root ? NSNormalWindowLevel-1:NSPopUpMenuWindowLevel;
                created.hidesOnDeactivate = !root;
                if(root){created.hasShadow=NO;created.backgroundColor=NSColor.blackColor;
                    created.collectionBehavior=NSWindowCollectionBehaviorStationary|NSWindowCollectionBehaviorIgnoresCycle;}
                created.tooltip = (request.window_flags & GV_DIRECT_WINDOW_TOOLTIP) != 0;
                created.ignoresMouseEvents=created.tooltip;
            }
            window = created;
            window.releasedWhenClosed = NO;
            window.title = @"Linux Application";
            windows[key] = window;

        } else if (!NSEqualRects([window contentRectForFrameRect:window.frame],content_rect(request))) {
            set_window_frame_display(window, request, false);
        }
    [window expectGeometry:content_rect(request)];
    return window;
}

static void commit_mapped_window(DirectWindow *window,struct gv_direct_request request,NSData *wm)
{
    NSNumber *key=@(request.window);bool was_visible=window.isVisible;
    if(wm)window_wm[key]=wm;
    if(!window.unmanaged&&!application_delegate.primaryWindow)application_delegate.primaryWindow=window;
        for(DirectInputView *client in text_clients.allValues)
            if(client.guestWindow==request.window)attach_input_client(client,window);
        set_window_title(window, request.title, sizeof(request.title));
        window.normalBackground = [NSColor colorWithSRGBRed:((request.background >> 16) & 255) / 255.0
                                                     green:((request.background >> 8) & 255) / 255.0
                                                      blue:(request.background & 255) / 255.0 alpha:1];
        update_window_shape(window);

        window.guestMapped = YES;
        if (window_wm[key]) { struct gv_direct_wm hints; [window_wm[key] getBytes:&hints length:sizeof(hints)]; apply_wm(window,hints); }
        if (window.unmanaged)
            [window orderFront:nil];
        else
            [window makeKeyAndOrderFront:nil];
        if (window_wm[key]) {
            struct gv_direct_wm hints; [window_wm[key] getBytes:&hints length:sizeof(hints)];
            if (!window.everMapped && (hints.wm_flags & 2) && hints.initial_state == 3) hints.state |= GV_DIRECT_WM_HIDDEN;
            apply_wm(window,hints);
        }
        window.everMapped=YES;
        for (DirectWindow *child in windows.allValues)
            if (child != window && child.wmHints.transient == request.window) apply_wm(child,child.wmHints);
        if (!was_visible && !window.isMiniaturized && !window.inputOnly)
            [NSApp activateIgnoringOtherApps:YES];
    if(!was_visible)printf("gv-direct: mapped Cocoa window id=%u drawable=%u size=%ux%u\n",
        (unsigned)window.windowNumber,request.window,request.width,request.height);
    trace_window_surface(window,"mapped");
    [window sendGeometry];
}
