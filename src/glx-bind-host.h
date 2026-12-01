/* Layout changes have their own framebuffer transaction. Binding an existing
 * drawable only changes context ownership; it must not resize or reparent it. */
static bool binding_geometry_matches(NSNumber *key,struct gv_direct_request r)
{
    return drawable_frames[key]&&drawable_clip_rects[key]&&
        [drawable_windows[key] unsignedIntValue]==r.window&&
        [drawable_hidden[key] boolValue]==((r.window_flags&GV_DIRECT_DRAWABLE_HIDDEN)!=0)&&
        [drawable_borders[key] unsignedIntValue]==r.border_width&&
        NSEqualRects(drawable_frames[key].rectValue,NSMakeRect(r.x,r.y,r.width,r.height))&&
        NSEqualRects(drawable_clip_rects[key].rectValue,NSMakeRect(r.clip_x,r.clip_y,r.clip_width,r.clip_height));
}

/* Pixmap upload only touches front color. Retain exactly that attachment;
 * unlike resize/reparenting it cannot discard back/depth/stencil storage. */
static DirectLayoutGL *binding_pixmap_snapshot(NSOpenGLView *view)
{
    unsigned width=NSWidth(view.bounds),height=NSHeight(view.bounds);
    if(!width||!height||(uint64_t)width*height>GV_DIRECT_TRANSFER_LIMIT/4)return nil;
    DirectLayoutGL *saved=[DirectLayoutGL new];if(!saved)return nil;
    saved.width=width;saved.height=height;saved.front=[NSMutableData dataWithLength:(size_t)width*height*4];
    return saved.front&&layout_gl_transfer(view,saved,false) ? saved:nil;
}

static bool bind_gl_context(struct gv_direct_request request,const void *pixels)
{
    if(request.data_bytes&&(!pixels||!request.context||request.window||request.window_flags!=GV_DIRECT_DRAWABLE_OFFSCREEN||
       request.pixel_width!=request.width||request.pixel_height!=request.height||request.pixel_x||request.pixel_y||
       (uint64_t)request.width*request.height>GV_DIRECT_TRANSFER_LIMIT/4||request.data_bytes!=(uint64_t)request.width*request.height*4))return false;
    if(!request.context){[NSOpenGLContext clearCurrentContext];return true;}
    NSOpenGLContext *context=contexts[@(request.context)],*previous=NSOpenGLContext.currentContext;
    DirectGLState *state=gl_states[@(request.context)];NSNumber *key=@(request.drawable);
    if(!context||!state||!request.drawable||!valid_drawable_geometry(request))return false;
    NSOpenGLView *oldView=drawables[key],*view=oldView;
    if(oldView&&!binding_geometry_matches(key,request))return false;
    DirectRasterView *raster=rasters[key];
    if(raster&&(raster.bitmap.pixelsWide!=request.width||raster.bitmap.pixelsHigh!=request.height))return false;
    NSView *oldContextView=context.view;
    DirectClipView *oldClip=drawable_clips[key];NSWindow *oldHidden=offscreen_windows[key],*preparedHidden=nil;
    DirectRasterView *oldComposite=shaped_gl[key];NSArray *metadata=nil;
    DirectLayoutGL *buffers=nil;
    GLint viewport[4]={0},scissor[4]={0};
    bool success=false,published=false,changedContextView=false,boxesSaved=false,uploaded=false;
    @try {
        if(oldView&&request.data_bytes){buffers=binding_pixmap_snapshot(oldView);if(!buffers)return false;}
        [context makeCurrentContext];
        if(!state.control->inside&&!outside_primitive(state))return false;
        if(state->bound&&!state.control->inside){glGetIntegerv(GL_VIEWPORT,viewport);glGetIntegerv(GL_SCISSOR_BOX,scissor);boxesSaved=true;}
        if(!view) {
            metadata=layout_metadata(key);if(metadata.count!=9)return false;
            view=[[NSOpenGLView alloc] initWithFrame:NSMakeRect(0,0,request.width,request.height) pixelFormat:context.pixelFormat];
            if(!view)return false;
            view.wantsBestResolutionOpenGLSurface=NO;
            /* Force lazy context creation before registering any surface. */
            if(!view.openGLContext)return false;
            NSView *container=windows[@(request.window)].contentView;
            DirectClipView *clip=oldClip;NSWindow *hidden=oldHidden;DirectRasterView *composite=oldComposite;
            if(container&&!clip) {
                clip=[[DirectClipView alloc] initWithFrame:NSZeroRect];if(!clip)return false;
                clip.drawsBackground=NO;clip.copiesOnScroll=NO;
                NSView *document=[[DirectSurfaceView alloc] initWithFrame:NSMakeRect(0,0,
                    request.width+2*request.border_width,request.height+2*request.border_width)];
                if(!document)return false;clip.documentView=document;
            }
            if((!container||shape_composite(key))&&!hidden) {
                hidden=[[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,request.width,request.height)
                    styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
                if(!hidden)return false;preparedHidden=hidden;
                hidden.releasedWhenClosed=NO;hidden.excludedFromWindowsMenu=YES;
            }
            if(container&&shape_composite(key)&&!composite){composite=[DirectRasterView new];if(!composite)return false;}
            published=true;
            drawables[key]=view;
            if(clip)drawable_clips[key]=clip;
            if(hidden)offscreen_windows[key]=hidden;
            if(composite)shaped_gl[key]=composite;
            record_drawable(request);
            attach_drawable(key);
        }
        /* The private context keeps framebuffer storage attached while guest
         * contexts migrate. No full-image backup is needed on ordinary binds. */
        NSOpenGLContext *surface=view.openGLContext;if(!surface)return false;
        if(surface.view!=view){[surface setView:view];[surface update];}
        if(context.view!=view){changedContextView=true;[context setView:view];}
        [context makeCurrentContext];[context update];
        if(boxesSaved){glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);glScissor(scissor[0],scissor[1],scissor[2],scissor[3]);}
        else if(!state->bound){glViewport(0,0,request.width,request.height);glScissor(0,0,request.width,request.height);}
        if(request.data_bytes) {
            struct gv_direct_request transfer=request;transfer.operation=GV_DIRECT_GL_PIXMAP_UPLOAD;
            uploaded=true;if(!gl_pixmap_transfer(transfer,(void *)pixels,context))return false;
        }
        state->bound=true;success=true;
    } @catch(NSException *exception) {
        if(![exception.name isEqualToString:NSMallocException])@throw;
    } @finally {
        if(!success) {
            @try {
                if(changedContextView){[context setView:oldContextView];[context update];}
                if(boxesSaved){[context makeCurrentContext];glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);glScissor(scissor[0],scissor[1],scissor[2],scissor[3]);}
                if(uploaded&&buffers&&!layout_gl_transfer(oldView,buffers,true))_exit(71);
                if(published) {
                    [view removeFromSuperview];[drawables removeObjectForKey:key];
                    if(drawable_clips[key]!=oldClip){[drawable_clips[key] removeFromSuperview];[drawable_clips removeObjectForKey:key];}
                    if(offscreen_windows[key]!=oldHidden){
                        if(offscreen_windows[key]!=preparedHidden)[offscreen_windows[key] close];
                        [offscreen_windows removeObjectForKey:key];
                    }
                    if(shaped_gl[key]!=oldComposite){[shaped_gl[key] removeFromSuperview];[shaped_gl removeObjectForKey:key];}
                    restore_layout_metadata(key,metadata);
                    if(oldClip||raster)attach_drawable(key);
                }
                /* AppKit retains a newly created window even if publication
                 * throws before it enters offscreen_windows. Close that local
                 * preparation explicitly, including pre-publication failures. */
                [preparedHidden close];
                if(previous)[previous makeCurrentContext];else [NSOpenGLContext clearCurrentContext];
            } @catch(NSException *exception) {
                /* A failed rollback cannot be acknowledged as preserved state. */
                (void)exception;_exit(71);
            }
        }
    }
    if(success) {
        printf("gv-direct: bound Cocoa OpenGL context=%u drawable=%u window=%u\n",request.context,request.drawable,request.window);
        if(getenv("GVN_DIRECT_TRACE_INPUT"))printf("gv-direct: GL frame=%d,%d,%u,%u hidden=%d\n",
            request.x,request.y,request.width,request.height,view.hidden);
    }
    return success;
}
