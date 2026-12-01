/* Resize can discard every default-framebuffer attachment, not just its front
 * color. Keep private, bottom-up copies until the whole layout is acknowledged. */
@interface DirectLayoutGL : NSObject
@property(nonatomic) unsigned width,height;
@property(nonatomic,strong) NSMutableData *front,*back,*depth,*stencil;
@end
@implementation DirectLayoutGL
@end

static bool layout_gl_transfer_patches(NSOpenGLView *view,DirectLayoutGL *saved,bool restore,const void *patches,void *scratch)
{
    NSOpenGLContext *previous=NSOpenGLContext.currentContext,*context=view.openGLContext;
    if(!context)return false;
    NSView *previous_view=context.view;
    [context setView:view];[context update];[context makeCurrentContext];
    bool success=private_gl_status("layout context");
    GLint framebuffer=0;glGetIntegerv(GL_FRAMEBUFFER_BINDING_EXT,&framebuffer);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT,0);
    glPushAttrib(GL_ALL_ATTRIB_BITS);glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    const GLenum disabled[]={GL_ALPHA_TEST,GL_BLEND,GL_DEPTH_TEST,GL_STENCIL_TEST,GL_SCISSOR_TEST,
        GL_COLOR_LOGIC_OP,GL_DITHER,GL_FOG,GL_TEXTURE_1D,GL_TEXTURE_2D,GL_TEXTURE_3D,GL_TEXTURE_CUBE_MAP};
    for(unsigned i=0;i<sizeof(disabled)/sizeof(*disabled);++i)glDisable(disabled[i]);
    const GLenum stores[]={GL_PACK_ROW_LENGTH,GL_PACK_SKIP_ROWS,GL_PACK_SKIP_PIXELS,GL_PACK_SWAP_BYTES,
        GL_UNPACK_ROW_LENGTH,GL_UNPACK_SKIP_ROWS,GL_UNPACK_SKIP_PIXELS,GL_UNPACK_SWAP_BYTES};
    for(unsigned i=0;i<sizeof(stores)/sizeof(*stores);++i)glPixelStorei(stores[i],0);
    glPixelStorei(GL_PACK_ALIGNMENT,1);glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glPixelTransferi(GL_MAP_COLOR,GL_FALSE);glPixelTransferi(GL_MAP_STENCIL,GL_FALSE);
    glPixelTransferi(GL_INDEX_SHIFT,0);glPixelTransferi(GL_INDEX_OFFSET,0);
    const GLenum scales[]={GL_RED_SCALE,GL_GREEN_SCALE,GL_BLUE_SCALE,GL_ALPHA_SCALE,GL_DEPTH_SCALE};
    const GLenum biases[]={GL_RED_BIAS,GL_GREEN_BIAS,GL_BLUE_BIAS,GL_ALPHA_BIAS,GL_DEPTH_BIAS};
    for(unsigned i=0;i<5;++i){glPixelTransferf(scales[i],1);glPixelTransferf(biases[i],0);}
    glPixelZoom(1,1);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    success=private_gl_status("layout transfer setup")&&success;
    if(success&&!restore) {
        glReadBuffer(GL_FRONT);glReadPixels(0,0,saved.width,saved.height,GL_RGBA,GL_UNSIGNED_BYTE,saved.front.mutableBytes);
        if(saved.back){glReadBuffer(GL_BACK);glReadPixels(0,0,saved.width,saved.height,GL_RGBA,GL_UNSIGNED_BYTE,saved.back.mutableBytes);}
        if(saved.depth)glReadPixels(0,0,saved.width,saved.height,GL_DEPTH_COMPONENT,GL_FLOAT,saved.depth.mutableBytes);
        if(saved.stencil)glReadPixels(0,0,saved.width,saved.height,GL_STENCIL_INDEX,GL_UNSIGNED_BYTE,saved.stencil.mutableBytes);
    } else if(success) {
        glWindowPos2i(0,0);glDrawBuffer(GL_FRONT);glDrawPixels(saved.width,saved.height,GL_RGBA,GL_UNSIGNED_BYTE,saved.front.bytes);
        if(saved.back){glDrawBuffer(GL_BACK);glDrawPixels(saved.width,saved.height,GL_RGBA,GL_UNSIGNED_BYTE,saved.back.bytes);}
        if(patches) {
            uint32_t count;memcpy(&count,patches,sizeof(count));
            const struct gv_direct_box *boxes=(const void *)((const unsigned char *)patches+sizeof(count));
            const unsigned char *source=(const void *)(boxes+count);
            glDrawBuffer(saved.back ? GL_FRONT_AND_BACK:GL_FRONT);
            for(unsigned i=0;i<count;++i) {
                struct gv_direct_box b=boxes[i];unsigned width=b.x2-b.x1,height=b.y2-b.y1;
                flipped_raster(scratch,source,width,height);
                glWindowPos2i(b.x1,saved.height-b.y2);glDrawPixels(width,height,GL_RGBA,GL_UNSIGNED_BYTE,scratch);
                source+=(size_t)width*height*4;
            }
            glWindowPos2i(0,0);
        }
        glColorMask(GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE);
        if(saved.depth){glEnable(GL_DEPTH_TEST);glDepthFunc(GL_ALWAYS);glDepthMask(GL_TRUE);
            glDrawPixels(saved.width,saved.height,GL_DEPTH_COMPONENT,GL_FLOAT,saved.depth.bytes);glDisable(GL_DEPTH_TEST);}
        if(saved.stencil){glStencilMask(~0u);glDrawPixels(saved.width,saved.height,GL_STENCIL_INDEX,GL_UNSIGNED_BYTE,saved.stencil.bytes);}
    }
    success=private_gl_status(restore ? "layout framebuffer restore":"layout framebuffer snapshot")&&success;
    glPopClientAttrib();glPopAttrib();glBindFramebufferEXT(GL_FRAMEBUFFER_EXT,framebuffer);glFlush();
    if(!private_gl_status("layout state restore"))_exit(71);
    if(previous_view!=view){[context setView:previous_view];[context update];}
    if(previous)[previous makeCurrentContext];else [NSOpenGLContext clearCurrentContext];
    return success;
}
static bool layout_gl_transfer(NSOpenGLView *view,DirectLayoutGL *saved,bool restore)
{ return layout_gl_transfer_patches(view,saved,restore,NULL,NULL); }

static DirectLayoutGL *layout_gl_snapshot(NSOpenGLView *view)
{
    unsigned width=NSWidth(view.bounds),height=NSHeight(view.bounds);
    if(!width||!height||(uint64_t)width*height>GV_DIRECT_TRANSFER_LIMIT/4)return nil;
    DirectLayoutGL *saved=[DirectLayoutGL new];if(!saved)return nil;
    saved.width=width;saved.height=height;size_t size=(size_t)width*height;
    NSOpenGLContext *context=view.openGLContext;if(!context)return nil;
    GLint back=0,depth=0,stencil=0;
    [context.pixelFormat getValues:&back forAttribute:NSOpenGLPFADoubleBuffer forVirtualScreen:context.currentVirtualScreen];
    [context.pixelFormat getValues:&depth forAttribute:NSOpenGLPFADepthSize forVirtualScreen:context.currentVirtualScreen];
    [context.pixelFormat getValues:&stencil forAttribute:NSOpenGLPFAStencilSize forVirtualScreen:context.currentVirtualScreen];
    saved.front=[NSMutableData dataWithLength:size*4];
    if(back)saved.back=[NSMutableData dataWithLength:size*4];
    if(depth)saved.depth=[NSMutableData dataWithLength:size*sizeof(float)];
    if(stencil)saved.stencil=[NSMutableData dataWithLength:size];
    if(!saved.front||(back&&!saved.back)||(depth&&!saved.depth)||(stencil&&!saved.stencil)||
       !layout_gl_transfer(view,saved,false))return nil;
    return saved;
}
