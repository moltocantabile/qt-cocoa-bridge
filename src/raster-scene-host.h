/* One main-queue operation owns preparation, GL writes/rollback and CPU commit.
 * Pixel buffers and rollback readbacks precede the first framebuffer mutation. */
@interface DirectRasterStage : NSObject
@property(nonatomic) struct gv_direct_request request;
@property(nonatomic,strong) DirectRasterView *view;
@property(nonatomic,strong) NSBitmapImageRep *bitmap;
@property(nonatomic,strong) NSBitmapImageRep *shapeBitmap;
@property(nonatomic,strong) NSOpenGLView *gl;
@property(nonatomic,strong) NSMutableData *backup;
@end
@implementation DirectRasterStage
@end

static void flipped_raster(void *destination,const void *source,unsigned width,unsigned height)
{
    size_t row=(size_t)width*4;
    for (unsigned y=0;y<height;++y)
        memcpy((unsigned char *)destination+(size_t)(height-y-1)*row,(const unsigned char *)source+(size_t)y*row,row);
}

static bool put_raster_scene(struct gv_direct_request envelope,const unsigned char *payload)
{
    if (!payload || envelope.calls || envelope.data_bytes<sizeof(struct gv_direct_raster_scene) ||
        envelope.data_bytes>GV_DIRECT_TRANSFER_LIMIT) return false;
    struct gv_direct_raster_scene header;memcpy(&header,payload,sizeof(header));
    if (!header.count || header.count>GV_DIRECT_SCENE_LIMIT || header.reserved) return false;
    NSMutableArray<DirectRasterStage *> *stages=[NSMutableArray arrayWithCapacity:header.count];
    NSMutableSet<NSNumber *> *ids=[NSMutableSet setWithCapacity:header.count];
    if (!stages || !ids) return false;
    size_t offset=sizeof(header),scratch_bytes=0;
    /* Validate the complete packet first, including its last entry and exact
     * framing. Repeated IDs would invalidate a rollback snapshot. */
    for (unsigned i=0;i<header.count;++i) {
        if (envelope.data_bytes-offset<sizeof(struct gv_direct_request)) return false;
        struct gv_direct_request r;memcpy(&r,payload+offset,sizeof(r));offset+=sizeof(r);
        if (r.operation!=GV_DIRECT_RASTER || r.calls || r.data_bytes || !r.window || !r.drawable ||
            !valid_drawable_geometry(r) || (r.window_flags&~GV_DIRECT_DRAWABLE_HIDDEN) ||
            r.pixel_x || r.pixel_y || r.pixel_width!=r.width || r.pixel_height!=r.height) return false;
        size_t size=(size_t)r.width*r.height*4;
        if (size>envelope.data_bytes-offset || [ids containsObject:@(r.drawable)]) return false;
        [ids addObject:@(r.drawable)];
        NSOpenGLView *gl=drawables[@(r.drawable)];
        if (gl && (NSWidth(gl.bounds)!=r.width || NSHeight(gl.bounds)!=r.height)) return false;
        DirectRasterStage *stage=[DirectRasterStage new];if (!stage) return false;
        stage.request=r;stage.gl=gl;[stages addObject:stage];
        if (gl) scratch_bytes=MAX(scratch_bytes,size);
        offset+=size;
    }
    if (offset!=envelope.data_bytes) return false;
    NSMutableData *scratch=scratch_bytes ? [NSMutableData dataWithLength:scratch_bytes]:nil;
    if (scratch_bytes && !scratch) return false;
    offset=sizeof(header);
    for (DirectRasterStage *stage in stages) {
        struct gv_direct_request r=stage.request;NSNumber *key=@(r.drawable);
        size_t size=(size_t)r.width*r.height*4;offset+=sizeof(r);
        DirectRasterView *staging=[DirectRasterView new];
        if (!staging || !resize_raster(staging,r.width,r.height)) return false;
        stage.view=rasters[key] ?: staging;stage.bitmap=staging.bitmap;
        memcpy(stage.bitmap.bitmapData,payload+offset,size);offset+=size;
        if (shaped_gl[key]) {
            DirectRasterView *shape=[DirectRasterView new];
            if (!shape || !resize_raster(shape,r.width,r.height)) return false;
            stage.shapeBitmap=shape.bitmap;memcpy(shape.bitmap.bitmapData,stage.bitmap.bitmapData,size);
            for (size_t i=0;i<size;i+=4) shape.bitmap.bitmapData[i+3]=255;
        }
        if (stage.gl) {
            stage.backup=[NSMutableData dataWithLength:size];if (!stage.backup) return false;
            struct gv_direct_request read={.drawable=r.drawable,.width=r.width,.height=r.height};
            struct gv_direct_reply reply={0};
            if (!get_drawable_image(read,scratch.mutableBytes,&reply) || !reply.value) return false;
            flipped_raster(stage.backup.mutableBytes,scratch.bytes,r.width,r.height);
        }
    }
    for (NSUInteger i=0;i<stages.count;++i) {
        DirectRasterStage *stage=stages[i];if (!stage.gl) continue;
        struct gv_direct_request r=stage.request;
        flipped_raster(scratch.mutableBytes,stage.bitmap.bitmapData,r.width,r.height);
        if (!prepared_raster_to_gl(stage.gl,r,scratch.bytes)) {
            /* Ordinary GL command errors leave a defined framebuffer. Restore
             * every attempted write before refusing; undefined driver/OOM or a
             * failed restore ends the display through its actual I/O handler. */
            for (NSUInteger j=0;j<=i;++j) {
                DirectRasterStage *previous=stages[j];
                if (previous.gl && !prepared_raster_to_gl(previous.gl,previous.request,previous.backup.bytes)) _exit(71);
            }
            return false;
        }
    }
    for (DirectRasterStage *stage in stages) {
        struct gv_direct_request r=stage.request;NSNumber *key=@(r.drawable);
        stage.view.bitmap=stage.bitmap;rasters[key]=stage.view;
        if (stage.shapeBitmap) { shaped_gl[key].bitmap=stage.shapeBitmap;shaped_gl[key].needsDisplay=YES; }
        record_drawable(r);attach_drawable(key);
        if (stage.shapeBitmap) discard_shape_storage(key,drawable_shapes[key]);
        stage.view.needsDisplay=YES;
    }
    for(DirectRasterStage *stage in stages)present_root_surface(windows[@(stage.request.window)]);
    if (getenv("GVN_DIRECT_TRACE_RASTER"))
        printf("gv-direct: raster scene drawables=%u bytes=%u committed\n",header.count,envelope.data_bytes);
    return true;
}
