#include "layout-gl-host.h"
#include "background-patches.h"

@interface DirectLayoutStage : NSObject
@property(nonatomic) struct gv_direct_layout_entry entry;
@property(nonatomic,strong) NSArray *metadata;
@property(nonatomic,strong) NSData *shape;
@property(nonatomic) const void *repaint;
@property(nonatomic,strong) DirectRasterView *oldRaster,*oldShape,*raster;
@property(nonatomic,strong) NSBitmapImageRep *oldBitmap,*oldShapeBitmap,*bitmap,*shapeBitmap,*tile;
@property(nonatomic,strong) NSOpenGLView *gl;
@property(nonatomic,strong) DirectLayoutGL *buffers;
@property(nonatomic) bool unchangedStorage;
@end
@implementation DirectLayoutStage
@end

static NSArray *layout_metadata(NSNumber *key)
{
    NSMutableDictionary *tables[]={drawable_windows,drawable_hidden,drawable_frames,drawable_clip_rects,
        drawable_ranks,drawable_borders,drawable_border_pixels,drawable_shapes,border_tiles};
    NSMutableArray *values=[NSMutableArray arrayWithCapacity:9];
    for(unsigned i=0;i<9;++i)[values addObject:tables[i][key] ?: NSNull.null];
    return values;
}
static void restore_layout_metadata(NSNumber *key,NSArray *values)
{
    NSMutableDictionary *tables[]={drawable_windows,drawable_hidden,drawable_frames,drawable_clip_rects,
        drawable_ranks,drawable_borders,drawable_border_pixels,drawable_shapes,border_tiles};
    for(unsigned i=0;i<9;++i) {
        if(values[i]==NSNull.null)[tables[i] removeObjectForKey:key];else tables[i][key]=values[i];
    }
}
static bool native_layout_matches(DirectWindow *window,struct gv_direct_request frame)
{
    NSRect content=[window contentRectForFrameRect:window.frame],root=screen_root();
    return lround(NSMinX(content)-NSMinX(root))==frame.x && lround(NSMaxY(root)-NSMaxY(content))==frame.y &&
        MAX(1,lround(NSWidth(content))-2*window.xBorderWidth)==frame.width &&
        MAX(1,lround(NSHeight(content))-2*window.xBorderWidth)==frame.height;
}

/* Ranking/solid-border metadata can change without touching drawable storage.
 * Require both recorded geometry and the actual view attachment to agree;
 * shape, visibility, frame, parent and pixel changes still take full backups. */
static bool layout_storage_unchanged(struct gv_direct_layout header,struct gv_direct_layout_entry entry)
{
    struct gv_direct_request r=entry.geometry;NSNumber *key=@(r.drawable);
    NSOpenGLView *view=drawables[key];DirectClipView *clip=drawable_clips[key];
    NSView *container=windows[@(r.window)].contentView;
    if(!view||entry.image_bytes||entry.repaint_bytes||entry.shape_bytes||drawable_shapes[key]||header.frame.window||
       header.lifecycle.window==r.window||!container||!clip||!drawable_frames[key]||!drawable_clip_rects[key])return false;
    return [drawable_windows[key] unsignedIntValue]==r.window&&
        clip.superview==container&&view.superview==clip.documentView&&
        [drawable_borders[key] unsignedIntValue]==r.border_width&&
        [drawable_hidden[key] boolValue]==((r.window_flags&GV_DIRECT_DRAWABLE_HIDDEN)!=0)&&
        NSEqualRects(drawable_frames[key].rectValue,NSMakeRect(r.x,r.y,r.width,r.height))&&
        NSEqualRects(drawable_clip_rects[key].rectValue,NSMakeRect(r.clip_x,r.clip_y,r.clip_width,r.clip_height))&&
        clip.hidden==((r.window_flags&GV_DIRECT_DRAWABLE_HIDDEN)!=0||!r.clip_width||!r.clip_height)&&
        NSEqualRects(clip.frame,NSMakeRect((double)r.x+r.clip_x,NSHeight(container.bounds)-r.y-r.clip_y-r.clip_height,r.clip_width,r.clip_height))&&
        NSEqualPoints(clip.bounds.origin,NSMakePoint(r.clip_x+r.border_width,(double)r.height+r.border_width-r.clip_y-r.clip_height))&&
        NSEqualSizes(clip.documentView.frame.size,NSMakeSize(r.width+2*r.border_width,r.height+2*r.border_width))&&
        NSEqualRects(view.frame,NSMakeRect(r.border_width,r.border_width,r.width,r.height));
}

static bool put_layout(struct gv_direct_request envelope,const unsigned char *payload,struct gv_direct_reply *reply)
{
    double started=trace_timing ? NSProcessInfo.processInfo.systemUptime:0;
    if(!payload||envelope.calls||envelope.data_bytes<sizeof(struct gv_direct_layout)||
       envelope.data_bytes>GV_DIRECT_TRANSFER_LIMIT)return false;
    struct gv_direct_layout header;memcpy(&header,payload,sizeof(header));
    if(header.count>GV_DIRECT_SCENE_LIMIT||(header.flags&~(GV_LAYOUT_NATIVE|GV_LAYOUT_ABORT|GV_LAYOUT_NATIVE_STATE)))return false;
    DirectWindow *window=header.frame.window ? windows[@(header.frame.window)]:nil;
    if(header.frame.window&&(!window||header.frame.operation!=GV_DIRECT_CONFIGURE||
       (!(header.flags&GV_LAYOUT_ABORT)&&!valid_surface_size(header.frame.width,header.frame.height,header.frame.border_width))))return false;
    if((header.flags&GV_LAYOUT_NATIVE)&&(!window||header.previous_frame.window!=header.frame.window||
       !valid_surface_size(header.previous_frame.width,header.previous_frame.height,header.previous_frame.border_width)))return false;
    if(header.stack.window&&(!windows[@(header.stack.window)]||header.stack.operation!=GV_DIRECT_STACK||
       (header.stack.x!=0&&header.stack.x!=1)||header.stack.shared==header.stack.window))return false;
    struct gv_direct_request life=header.lifecycle;
    bool native_state=(header.flags&GV_LAYOUT_NATIVE_STATE)!=0;
    if(native_state) {
        struct gv_direct_request expected={.operation=GV_DIRECT_WM,.window=life.window,.shared=life.shared,.context=life.context};
        if(!life.window||header.frame.window||header.stack.window||(header.flags&GV_LAYOUT_NATIVE)||
           memcmp(&life,&expected,sizeof(life)))return false;
        DirectWindow *state_window=windows[@(life.window)];
        if(trace_wm)fprintf(stderr,"gv-direct: wm acknowledge window=%u observed=%u previous=%u current=%u abort=%d\n",
            life.window,life.shared,life.context,state_window.wmHints.state,(header.flags&GV_LAYOUT_ABORT)!=0);
        if(!state_window||state_window.wmHints.state!=life.shared){reply->value=1;return true;}
        if(header.flags&GV_LAYOUT_ABORT) {
            if(header.count||header.cursor.data_bytes||envelope.data_bytes!=sizeof(header)||header.wm.state!=life.context)return false;
            NSData *wm=[NSData dataWithBytes:&header.wm length:sizeof(header.wm)];if(!wm)return false;
            window_wm[@(life.window)]=wm;apply_wm(state_window,header.wm);return true;
        }
        if(header.wm.state!=life.shared)return false;
    } else if(life.window&&(header.flags||header.frame.window||life.calls||life.data_bytes||
       (life.operation!=GV_DIRECT_MAP&&life.operation!=GV_DIRECT_UNMAP&&life.operation!=GV_DIRECT_RETIRE_WINDOW&&life.operation!=GV_DIRECT_DESTROY)))return false;
    if(!life.window&&life.operation)return false;
    if(life.operation==GV_DIRECT_MAP&&(!valid_surface_size(life.width,life.height,life.border_width)||
       (life.window_flags&~(GV_DIRECT_WINDOW_UNMANAGED|GV_DIRECT_WINDOW_INPUT_ONLY|GV_DIRECT_WINDOW_TOOLTIP))))return false;
    /* A newer physical resize is already queued. Never move its Cocoa frame
     * backwards to satisfy an older event. */
    if((header.flags&GV_LAYOUT_NATIVE)&&!native_layout_matches(window,header.frame)){reply->value=1;return true;}
    if(header.flags&GV_LAYOUT_ABORT) {
        if(header.flags!=(GV_LAYOUT_NATIVE|GV_LAYOUT_ABORT)||header.count||header.stack.window||header.cursor.data_bytes||life.window||envelope.data_bytes!=sizeof(header))return false;
        set_window_frame_display(window,header.previous_frame,false);return true;
    }
    NSMutableArray<DirectLayoutStage *> *stages=[NSMutableArray arrayWithCapacity:header.count];
    NSMutableDictionary *owners=[NSMutableDictionary dictionaryWithCapacity:header.count];
    bool success=false,mutated=false;size_t offset=sizeof(header),scratch_bytes=0,storage_bytes=0;
    double snapshot_time=0,prepared=0,attached=0,written=0;unsigned snapshots=0,reused=0;
    NSRect oldFrame=window.frame;unsigned oldBorder=window.xBorderWidth;
    NSSize oldMin=window.contentMinSize,oldMax=window.contentMaxSize;
    NSMutableData *scratch=nil;DirectCursorScene *cursor=nil;
    DirectWindow *oldShell=life.window ? windows[@(life.window)]:nil,*shell=oldShell;
    NSRect shellFrame=oldShell.frame;unsigned shellBorder=oldShell.xBorderWidth;
    NSSize shellMin=oldShell.contentMinSize,shellMax=oldShell.contentMaxSize;
    NSData *wm=(life.operation==GV_DIRECT_MAP||native_state) ? [NSData dataWithBytes:&header.wm length:sizeof(header.wm)]:nil;
    if((life.operation==GV_DIRECT_MAP||native_state)&&!wm)goto done;
    if(!stages||!owners)goto done;
    for(unsigned i=0;i<header.count;++i) {
        if(envelope.data_bytes-offset<sizeof(struct gv_direct_layout_entry))goto done;
        struct gv_direct_layout_entry entry;memcpy(&entry,payload+offset,sizeof(entry));offset+=sizeof(entry);
        struct gv_direct_request r=entry.geometry;NSNumber *key=@(r.drawable);
        if(r.operation==GV_DIRECT_DROP_DRAWABLE) {
            struct gv_direct_layout_entry expected={.geometry={.operation=GV_DIRECT_DROP_DRAWABLE,.drawable=r.drawable,.window=r.window}};
            if(!r.drawable||!r.window||memcmp(&entry,&expected,sizeof(entry))||owners[key]||
               (drawable_windows[key]&&[drawable_windows[key] unsignedIntValue]!=r.window))goto done;
            owners[key]=@0;DirectLayoutStage *s=[DirectLayoutStage new];if(!s)goto done;
            s.entry=entry;[stages addObject:s];continue;
        }
        if(r.operation!=GV_DIRECT_DRAWABLE_UPDATE||!r.drawable||!r.window||r.calls||r.data_bytes||
           !valid_drawable_geometry(r)||(r.window_flags&~GV_DIRECT_DRAWABLE_HIDDEN)||
           (entry.flags&~GV_LAYOUT_BORDER)||owners[key])goto done;
        if(entry.image_bytes&&entry.image_bytes!=(uint64_t)r.width*r.height*4)goto done;
        if(entry.tile_width>16384||entry.tile_height>16384||(!entry.tile_width!=!entry.tile_height)||
           (!(entry.flags&GV_LAYOUT_BORDER)&&(entry.tile_width||entry.tile_height)))goto done;
        size_t tile_bytes=(size_t)entry.tile_width*entry.tile_height*4;
        if(tile_bytes>GV_DIRECT_TRANSFER_LIMIT||entry.shape_bytes>envelope.data_bytes-offset)goto done;
        const unsigned char *shape=payload+offset;offset+=entry.shape_bytes;
        if(entry.image_bytes>envelope.data_bytes-offset)goto done;
        const unsigned char *image=payload+offset;offset+=entry.image_bytes;
        if(tile_bytes>envelope.data_bytes-offset)goto done;
        const unsigned char *tile=payload+offset;offset+=tile_bytes;
        if(entry.repaint_bytes>envelope.data_bytes-offset)goto done;
        const unsigned char *repaint=payload+offset;offset+=entry.repaint_bytes;
        if(entry.repaint_bytes&&(!background_patches_valid(repaint,entry.repaint_bytes,r.width,r.height,&scratch_bytes)||entry.image_bytes))goto done;
        owners[key]=@(r.window);DirectLayoutStage *s=[DirectLayoutStage new];if(!s)goto done;
        s.entry=entry;s.metadata=layout_metadata(key);if(!s.metadata)goto done;
        if(entry.repaint_bytes)s.repaint=repaint;
        r.data_bytes=entry.shape_bytes;NSData *shape_data=nil;
        if(!validate_shape(r,shape,&shape_data))goto done;s.shape=shape_data;
        s.oldRaster=rasters[key];s.oldBitmap=s.oldRaster.bitmap;
        s.oldShape=shaped_gl[key];s.oldShapeBitmap=s.oldShape.bitmap;s.gl=drawables[key];
        s.unchangedStorage=layout_storage_unchanged(header,entry);
        size_t surface=(size_t)r.width*r.height*4;
        bool copy_raster=entry.image_bytes||(s.oldBitmap&&(s.repaint||s.shape||drawable_shapes[key]));
        uint64_t reserve=tile_bytes+(copy_raster ? surface:0)+(s.gl&&s.shape ? surface:0);
        if(s.gl&&!s.unchangedStorage)reserve+=(uint64_t)NSWidth(s.gl.bounds)*NSHeight(s.gl.bounds)*13;
        if(reserve>4ull*GV_DIRECT_TRANSFER_LIMIT-storage_bytes)goto done;storage_bytes+=reserve;
        if(s.oldBitmap||entry.image_bytes) {
            if(!entry.image_bytes&&(s.oldBitmap.pixelsWide!=r.width||s.oldBitmap.pixelsHigh!=r.height))goto done;
            if(copy_raster) {
                DirectRasterView *staging=[DirectRasterView new];if(!staging||!resize_raster(staging,r.width,r.height))goto done;
                s.raster=s.oldRaster ?: staging;s.bitmap=staging.bitmap;
                memcpy(s.bitmap.bitmapData,entry.image_bytes ? image:s.oldBitmap.bitmapData,(size_t)r.width*r.height*4);
                if(s.repaint)background_patches_apply(s.bitmap.bitmapData,s.bitmap.bytesPerRow,s.repaint);
            } else {s.raster=s.oldRaster;s.bitmap=s.oldBitmap;}
        }
        if(tile_bytes) {
            DirectRasterView *staging=[DirectRasterView new];
            if(!staging||!resize_raster(staging,entry.tile_width,entry.tile_height))goto done;
            s.tile=staging.bitmap;memcpy(s.tile.bitmapData,tile,tile_bytes);
        }
        if(s.gl) {
            unsigned width=NSWidth(s.gl.bounds),height=NSHeight(s.gl.bounds);
            if(!entry.image_bytes&&(width!=r.width||height!=r.height))goto done;
            if(!s.unchangedStorage) {
                double before=trace_timing ? NSProcessInfo.processInfo.systemUptime:0;
                s.buffers=layout_gl_snapshot(s.gl);
                if(trace_timing)snapshot_time+=NSProcessInfo.processInfo.systemUptime-before;
                ++snapshots;if(!s.buffers)goto done;
            } else ++reused;
            if(entry.image_bytes)scratch_bytes=MAX(scratch_bytes,(size_t)r.width*r.height*4);
            if(s.shape) {
                DirectRasterView *staging=[DirectRasterView new];if(!staging||!resize_raster(staging,r.width,r.height))goto done;
                s.shapeBitmap=staging.bitmap;
                if(entry.image_bytes)memcpy(s.shapeBitmap.bitmapData,image,entry.image_bytes);
                else flipped_raster(s.shapeBitmap.bitmapData,s.buffers.front.bytes,r.width,r.height);
                if(s.repaint)background_patches_apply(s.shapeBitmap.bitmapData,s.shapeBitmap.bytesPerRow,s.repaint);
                for(size_t j=0;j<(size_t)r.width*r.height*4;j+=4)s.shapeBitmap.bitmapData[j+3]=255;
            }
        }
        [stages addObject:s];
    }
    if(header.cursor.data_bytes>envelope.data_bytes-offset||offset+header.cursor.data_bytes!=envelope.data_bytes)goto done;
    if(header.cursor.data_bytes) {
        cursor=prepare_native_cursor_scene(header.cursor,payload+offset);if(!cursor)goto done;
    } else if(header.cursor.operation)goto done;
    if(life.operation==GV_DIRECT_RETIRE_WINDOW||life.operation==GV_DIRECT_DESTROY) {
        /* Refuse a shell removal if any recorded drawable would still belong
         * to it after this command. Validate the final topology before writes. */
        for(NSNumber *key in drawable_windows)if([drawable_windows[key] isEqual:@(life.window)]) {
            if(!owners[key]||[owners[key] unsignedIntValue]==life.window)goto done;
        }
        for(DirectLayoutStage *s in stages)
            if(s.entry.geometry.operation!=GV_DIRECT_DROP_DRAWABLE&&s.entry.geometry.window==life.window)goto done;
    }
    if(scratch_bytes>4ull*GV_DIRECT_TRANSFER_LIMIT-storage_bytes)goto done;
    if(scratch_bytes){scratch=[NSMutableData dataWithLength:scratch_bytes];if(!scratch)goto done;}
    mutated=true;
    if(trace_timing)prepared=NSProcessInfo.processInfo.systemUptime;
    if(life.operation==GV_DIRECT_MAP){shell=prepare_mapped_window(life);if(!shell)goto done;}
    if(window&&!(header.flags&GV_LAYOUT_NATIVE))set_window_frame_display(window,header.frame,false);
    for(DirectLayoutStage *s in stages) {
        if(s.entry.geometry.operation==GV_DIRECT_DROP_DRAWABLE)continue;
        struct gv_direct_request r=s.entry.geometry;NSNumber *key=@(r.drawable);
        record_drawable(r);
        if(s.shape)drawable_shapes[key]=s.shape;else [drawable_shapes removeObjectForKey:key];
        if(s.entry.flags&GV_LAYOUT_BORDER){if(s.tile)border_tiles[key]=s.tile;else [border_tiles removeObjectForKey:key];}
        if(s.raster){s.raster.bitmap=s.bitmap;rasters[key]=s.raster;}
    }
    for(DirectLayoutStage *s in stages)if(s.entry.geometry.operation!=GV_DIRECT_DROP_DRAWABLE)attach_drawable(@(s.entry.geometry.drawable));
    if(trace_timing)attached=NSProcessInfo.processInfo.systemUptime;
    for(DirectLayoutStage *s in stages) {
        if(s.entry.geometry.operation==GV_DIRECT_DROP_DRAWABLE)continue;
        struct gv_direct_request r=s.entry.geometry;NSNumber *key=@(r.drawable);
        if(s.gl) {
            if(s.buffers&&s.buffers.width==r.width&&s.buffers.height==r.height&&
               !layout_gl_transfer_patches(s.gl,s.buffers,true,s.repaint,scratch.mutableBytes))goto done;
            if(s.entry.image_bytes) {
                [s.gl.openGLContext update];
                r.pixel_width=r.width;r.pixel_height=r.height;r.pixel_x=r.pixel_y=0;
                flipped_raster(scratch.mutableBytes,s.bitmap.bitmapData,r.width,r.height);
                if(!prepared_raster_to_gl(s.gl,r,scratch.bytes))goto done;
            }
            if(shaped_gl[key]){shaped_gl[key].bitmap=s.shapeBitmap;shaped_gl[key].needsDisplay=YES;}
        }
        if(!discard_shape_storage_checked(key,s.shape))goto done;
        s.raster.needsDisplay=YES;
    }
    if(trace_timing)written=NSProcessInfo.processInfo.systemUptime;
    if(cursor&&!commit_native_cursor_scene(cursor))goto done;
    /* No recoverable refusal follows this commit point. In particular a
     * retired shell is kept alive until all of its GL/raster views have moved. */
    for(DirectLayoutStage *s in stages)if(s.entry.geometry.operation==GV_DIRECT_DROP_DRAWABLE)drop_drawable(@(s.entry.geometry.drawable));
    if(life.operation==GV_DIRECT_MAP)commit_mapped_window(shell,life,wm);
    else if(native_state){window_wm[@(life.window)]=wm;shell.wmHints=header.wm;shell.appliedState=header.wm.state;}
    else if(life.operation==GV_DIRECT_UNMAP) {
        shell.guestMapped=NO;if(shell.isMiniaturized)[shell deminiaturize:nil];[shell orderOut:nil];
    } else if(life.operation==GV_DIRECT_RETIRE_WINDOW||life.operation==GV_DIRECT_DESTROY) {
        forget_window(@(life.window));
        if(life.operation==GV_DIRECT_DESTROY)[window_wm removeObjectForKey:@(life.window)];
    }
    if(header.stack.window) {
        DirectWindow *target=windows[@(header.stack.window)],*sibling=windows[@(header.stack.shared)];
        if(target.isVisible) {
            if(sibling.isVisible)[target orderWindow:header.stack.x ? NSWindowBelow:NSWindowAbove relativeTo:sibling.windowNumber];
            else if(!header.stack.x)[target orderFront:nil];
            else for(NSWindow *other in NSApp.orderedWindows.reverseObjectEnumerator)
                if([other isKindOfClass:DirectWindow.class]&&other!=target){[target orderWindow:NSWindowBelow relativeTo:other.windowNumber];break;}
        }
    }
    for(DirectLayoutStage *s in stages)if(s.entry.geometry.operation!=GV_DIRECT_DROP_DRAWABLE)update_window_shape(windows[@(s.entry.geometry.drawable)]);
    refresh_native_cursor();
    /* AppKit can constrain an acknowledged programmatic frame, including a
     * previously hidden shell. Publish that observed difference after commit. */
    [window sendGeometry];
    success=true;
done:
    if(!success) {
        if(mutated)for(DirectLayoutStage *s in stages) {
            if(s.entry.geometry.operation==GV_DIRECT_DROP_DRAWABLE)continue;
            NSNumber *key=@(s.entry.geometry.drawable);restore_layout_metadata(key,s.metadata);
            if(s.oldRaster){s.oldRaster.bitmap=s.oldBitmap;rasters[key]=s.oldRaster;}else {[rasters[key] removeFromSuperview];[rasters removeObjectForKey:key];}
            if(s.oldShape){s.oldShape.bitmap=s.oldShapeBitmap;shaped_gl[key]=s.oldShape;}else {[shaped_gl[key] removeFromSuperview];[shaped_gl removeObjectForKey:key];}
        }
        if(window&&(mutated||(header.flags&GV_LAYOUT_NATIVE))) {
            if(header.flags&GV_LAYOUT_NATIVE)set_window_frame_display(window,header.previous_frame,false);
            else {window.applyingGuestFrame=YES;window.xBorderWidth=oldBorder;window.contentMinSize=oldMin;window.contentMaxSize=oldMax;
                [window setFrame:oldFrame display:NO];[window rememberGeometry];window.applyingGuestFrame=NO;}
        }
        if(mutated) {
            if(life.operation==GV_DIRECT_MAP) {
                if(oldShell) {
                    oldShell.applyingGuestFrame=YES;oldShell.xBorderWidth=shellBorder;
                    oldShell.contentMinSize=shellMin;oldShell.contentMaxSize=shellMax;
                    [oldShell setFrame:shellFrame display:NO];[oldShell rememberGeometry];oldShell.applyingGuestFrame=NO;
                } else {
                    [windows removeObjectForKey:@(life.window)];
                    for(DirectLayoutStage *s in stages)
                        if([drawable_windows[@(s.entry.geometry.drawable)] isEqual:@(life.window)])
                            [drawable_clips[@(s.entry.geometry.drawable)] removeFromSuperview];
                    [shell close];
                }
            }
            for(DirectLayoutStage *s in stages)if(s.entry.geometry.operation!=GV_DIRECT_DROP_DRAWABLE)attach_drawable(@(s.entry.geometry.drawable));
            for(DirectLayoutStage *s in stages) {
                if(s.buffers&&!layout_gl_transfer(s.gl,s.buffers,true))_exit(71);
                s.oldRaster.needsDisplay=YES;s.oldShape.needsDisplay=YES;
            }
        }
    }
    if(getenv("GVN_DIRECT_TRACE_RASTER"))printf("gv-direct: layout entries=%u bytes=%u success=%d mutated=%d\n",header.count,envelope.data_bytes,success,mutated);
    if(trace_timing)printf("gv-direct: layout-timing entries=%u bytes=%u life=%u gl=%u reused=%u success=%d total=%.6f prepare=%.6f snapshot=%.6f attach=%.6f write=%.6f commit=%.6f\n",
        header.count,envelope.data_bytes,life.operation,snapshots,reused,success,NSProcessInfo.processInfo.systemUptime-started,
        prepared ? prepared-started:0,snapshot_time,attached ? attached-prepared:0,written ? written-attached:0,
        written ? NSProcessInfo.processInfo.systemUptime-written:0);
    return success;
}
