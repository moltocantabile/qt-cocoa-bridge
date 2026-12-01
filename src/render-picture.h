/* XRender pictures share the core raster scene and native publication path.
 * Included by raster.c; mutable resources hold the recursive display gate. */
#include "assets/Xrender.h"
#include <pixman.h>
#include <limits.h>
#include <X11/Xregion.h>
#define RENDER_REQUEST(d,minor,reply) GV_XREQUEST(d,GV_RENDER_OPCODE,reply);gv_direct_request_minor(&gv_request_scope,minor)
#define RENDER_FUNCTIONS(X) X(image_create_bits) X(image_create_solid_fill) X(image_unref) \
 X(image_set_repeat) X(image_set_component_alpha) X(image_set_alpha_map) \
 X(image_set_clip_region32) X(image_set_has_client_clip) X(image_set_source_clipping) \
 X(image_composite32) X(region32_init_rects) X(region32_fini) X(rasterize_trapezoid) X(add_triangles)
static struct {
#define FIELD(n) __typeof__(pixman_##n) *n;
    RENDER_FUNCTIONS(FIELD)
#undef FIELD
} render_api;
static pthread_once_t render_once=PTHREAD_ONCE_INIT;
static bool render_ready;
static void load_render(void)
{
    void *library=dlopen("libpixman-1.so.0",RTLD_NOW|RTLD_LOCAL);if(!library)return;
#define LOAD(n) render_api.n=dlsym(library,"pixman_" #n);if(!render_api.n)return;
    RENDER_FUNCTIONS(LOAD)
#undef LOAD
    render_ready=true;
}
static XRenderPictFormat render_formats[PictStandardNUM]={
    {.id=0x600000,.type=PictTypeDirect,.depth=32,.direct={16,255,8,255,0,255,24,255}},
    {.id=0x600001,.type=PictTypeDirect,.depth=24,.direct={16,255,8,255,0,255,0,0}},
    {.id=0x600002,.type=PictTypeDirect,.depth=8,.direct={0,0,0,0,0,0,0,255}},
    {.id=0x600003,.type=PictTypeDirect,.depth=4,.direct={0,0,0,0,0,0,0,15}},
    {.id=0x600004,.type=PictTypeDirect,.depth=1,.direct={0,0,0,0,0,0,0,1}}
};
static const pixman_format_code_t render_pixel_formats[PictStandardNUM]={
    PIXMAN_a8r8g8b8,PIXMAN_x8r8g8b8,PIXMAN_a8,PIXMAN_a4,PIXMAN_a1
};
static int render_format(PictFormat id)
{
    for(int i=0;i<PictStandardNUM;++i)if(render_formats[i].id==id)return i;
    return -1;
}
bool gv_direct_render_available(void)
{
    pthread_once(&render_once,load_render);return render_ready;
}
Status XRenderQueryVersion(Display *display,int *major,int *minor)
{
    RENDER_REQUEST(display,X_RenderQueryVersion,true);
    if(!gv_direct_render_available())return 0;
    if(major)*major=0;if(minor)*minor=5;return 1;
}
Status XRenderQueryFormats(Display *display)
{
    RENDER_REQUEST(display,X_RenderQueryPictFormats,true);
    return gv_direct_render_available();
}
/* Render 0.5 provides no physical subpixel order. Match libXrender's local
 * client override without pretending that a Cocoa window has a fixed LCD grid. */
static int render_subpixel_order=SubPixelUnknown;
int XRenderQuerySubpixelOrder(Display *display,int screen)
{
    XLockDisplay(display);int order=screen==0&&gv_direct_render_available() ? render_subpixel_order:SubPixelUnknown;
    XUnlockDisplay(display);return order;
}
Bool XRenderSetSubpixelOrder(Display *display,int screen,int order)
{
    XLockDisplay(display);bool ok=screen==0&&gv_direct_render_available();
    if(ok)render_subpixel_order=order;XUnlockDisplay(display);return ok;
}
XRenderPictFormat *XRenderFindFormat(Display *display,unsigned long mask,const XRenderPictFormat *pattern,int count)
{
    (void)display;if(!gv_direct_render_available()||(mask&&!pattern)||count<0)return NULL;
    for(int i=0;i<PictStandardNUM;++i){XRenderPictFormat *f=&render_formats[i];
#define MATCH(flag,field) if((mask&(flag))&&pattern->field!=f->field)continue;
        MATCH(PictFormatID,id) MATCH(PictFormatType,type) MATCH(PictFormatDepth,depth)
        MATCH(PictFormatRed,direct.red) MATCH(PictFormatRedMask,direct.redMask)
        MATCH(PictFormatGreen,direct.green) MATCH(PictFormatGreenMask,direct.greenMask)
        MATCH(PictFormatBlue,direct.blue) MATCH(PictFormatBlueMask,direct.blueMask)
        MATCH(PictFormatAlpha,direct.alpha) MATCH(PictFormatAlphaMask,direct.alphaMask)
        MATCH(PictFormatColormap,colormap)
#undef MATCH
        if(!count--)return f;
    }
    return NULL;
}
XRenderPictFormat *XRenderFindStandardFormat(Display *display,int format)
{
    (void)display;pthread_once(&render_once,load_render);
    return render_ready&&format>=0&&format<PictStandardNUM ? &render_formats[format]:NULL;
}
XRenderPictFormat *XRenderFindVisualFormat(Display *display,const Visual *visual)
{
    if(!visual)return NULL;
    /* Match an actual advertised visual, not just a caller-supplied mask. */
    for(int s=0;s<ScreenCount(display);++s)for(int d=0;d<ScreenOfDisplay(display,s)->ndepths;++d) {
        Depth *depth=&ScreenOfDisplay(display,s)->depths[d];
        for(int v=0;v<depth->nvisuals;++v)if(depth->visuals[v].visualid==visual->visualid&&depth->depth==24)
            return XRenderFindStandardFormat(display,PictStandardRGB24);
    }
    return NULL;
}
struct render_picture {
    Picture id;Drawable drawable;unsigned references;int format;
    bool pixmap,deleted,destroyed;
    XRenderPictureAttributes attributes;
    struct gv_region *clip;
    struct render_picture *alpha,*next;
};
static struct render_picture *render_pictures;
static unsigned picture_count;
static struct render_picture *find_picture(Picture id)
{
    for(struct render_picture *p=render_pictures;p;p=p->next)
        if(p->id==id&&!p->deleted&&!p->destroyed)return p;
    return NULL;
}
static void release_picture(struct render_picture *picture)
{
    /* A sequence of attribute updates can create a long acyclic ownership
     * chain even though rendering only consults one external alpha map. */
    while(picture&&!--picture->references){
        struct render_picture **link=&render_pictures;while(*link!=picture)link=&(*link)->next;
        *link=picture->next;--picture_count;
        if(picture->pixmap)gv_direct_release_pixmap(picture->drawable);
        struct render_picture *alpha=picture->alpha;
        gv_region_free(picture->clip);free(picture);picture=alpha;
    }
}
void gv_direct_render_destroy(Window window)
{
    for(struct render_picture *p=render_pictures;p;p=p->next)
        if(!p->pixmap&&p->drawable==window)p->destroyed=true;
}
void gv_direct_render_prune(void)
{
    for(;;){struct render_picture *p=render_pictures;while(p&&!p->destroyed)p=p->next;
        if(!p)break;release_picture(p);}
}
/* Convert a one-bit clip once, just as an X server stores a region at ChangePicture.
 * Later drawing into/freeing the client pixmap cannot mutate the picture clip. */
static struct gv_region *picture_bitmap_clip(Pixmap id)
{
    unsigned w=0,h=0;unsigned char *pixels=gv_direct_copy_pixmap(id,&w,&h);
    if(!pixels)return NULL;
    struct gv_box *boxes=malloc(GV_REGION_LIMIT*sizeof(*boxes));unsigned count=0;
    if(!boxes){free(pixels);return NULL;}
    bool ok=true;
    for(unsigned y=0;y<h&&ok;++y)for(unsigned x=0;x<w;) {
        if(!(pixels[((size_t)y*w+x)*4+2]&1)){++x;continue;}
        unsigned start=x++;while(x<w&&(pixels[((size_t)y*w+x)*4+2]&1))++x;
        if(count==GV_REGION_LIMIT){ok=false;break;}
        boxes[count++]=(struct gv_box){start,y,x,y+1};
    }
    struct gv_region *result=ok ? gv_region_boxes(boxes,count):NULL;
    free(pixels);free(boxes);return result;
}
static int change_picture(Display *display,struct render_picture *picture,unsigned long mask,const XRenderPictureAttributes *values)
{
    mask=(uint32_t)mask;
    if(mask&~((1u<<(CPLastBit+1))-1)|| (mask&&!values))return gv_direct_xerror(display,BadValue,mask);
    if(!mask)return 1;
    XRenderPictureAttributes next=picture->attributes;
#define VALUE(field,flag,min,max) if(mask&(flag)){unsigned n=(uint32_t)values->field;if(n<(min)||n>(max))return gv_direct_xerror(display,BadValue,n);next.field=n;}
    VALUE(repeat,CPRepeat,RepeatNone,RepeatReflect)
    VALUE(graphics_exposures,CPGraphicsExposure,0,1)
    VALUE(subwindow_mode,CPSubwindowMode,ClipByChildren,IncludeInferiors)
    VALUE(poly_edge,CPPolyEdge,PolyEdgeSharp,PolyEdgeSmooth)
    VALUE(poly_mode,CPPolyMode,PolyModePrecise,PolyModeImprecise)
    VALUE(component_alpha,CPComponentAlpha,0,1)
#undef VALUE
#define ORIGIN(field,flag) if(mask&(flag))next.field=(int16_t)values->field
    ORIGIN(alpha_x_origin,CPAlphaXOrigin);ORIGIN(alpha_y_origin,CPAlphaYOrigin);
    ORIGIN(clip_x_origin,CPClipXOrigin);ORIGIN(clip_y_origin,CPClipYOrigin);
#undef ORIGIN
    if(mask&CPDither){if(values->dither&&!gv_direct_valid_atom(values->dither))return gv_direct_xerror(display,BadAtom,values->dither);next.dither=values->dither;}
    struct render_picture *alpha=picture->alpha;
    if(mask&CPAlphaMap){
        alpha=values->alpha_map ? find_picture(values->alpha_map):NULL;
        if(values->alpha_map&&!alpha)return gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,values->alpha_map);
        if(alpha&&!alpha->pixmap)return gv_direct_xerror(display,BadMatch,values->alpha_map);
        /* Nested alpha maps are undefined by Render. Reject cycles rather than
         * retaining a cycle or following it recursively without a bound. */
        unsigned chain=0;
        for(struct render_picture *p=alpha;p;p=p->alpha)
            if(p==picture||++chain>64)return gv_direct_xerror(display,BadMatch,values->alpha_map);
        if(alpha&&alpha->references==UINT_MAX)return gv_direct_xerror(display,BadAlloc,alpha->id);
        next.alpha_map=values->alpha_map;
    }
    struct gv_region *clip=NULL;
    if((mask&CPClipMask)&&values->clip_mask){
        unsigned depth=0;int error=gv_direct_pixmap_depth(values->clip_mask,&depth);
        if(!error&&depth!=1)error=BadMatch;
        if(error)return gv_direct_xerror(display,error,values->clip_mask);
        clip=picture_bitmap_clip(values->clip_mask);
        if(!clip)return gv_direct_xerror(display,BadAlloc,values->clip_mask);
    }
    if(mask&CPAlphaMap){if(alpha)++alpha->references;release_picture(picture->alpha);picture->alpha=alpha;}
    if(mask&CPClipMask){gv_region_free(picture->clip);picture->clip=clip;next.clip_mask=values->clip_mask;}
    picture->attributes=next;return 1;
}
Picture XRenderCreatePicture(Display *display,Drawable drawable,const XRenderPictFormat *format,unsigned long mask,const XRenderPictureAttributes *values)
{
    RENDER_REQUEST(display,X_RenderCreatePicture,false);
    unsigned depth=0;int error=gv_direct_drawable_depth(display,drawable,&depth);
    if(error)return gv_direct_xerror(display,error,drawable);
    int index=format ? render_format(format->id):-1;
    if(index<0)return gv_direct_xerror(display,GV_RENDER_ERROR+BadPictFormat,format ? format->id:0);
    if(depth!=(unsigned)render_formats[index].depth)return gv_direct_xerror(display,BadMatch,drawable);
    bool pixmap=gv_direct_pixmap_depth(drawable,&depth)==Success;
    if(!pixmap&&index!=PictStandardRGB24)return gv_direct_xerror(display,BadMatch,drawable);
    pthread_once(&render_once,load_render);
    if(!render_ready||picture_count>=65536)return gv_direct_xerror(display,BadAlloc,0);
    struct render_picture *picture=calloc(1,sizeof(*picture));
    if(!picture)return gv_direct_xerror(display,BadAlloc,0);
    Picture id=gv_direct_alloc_id(display);
    if(!id){free(picture);return gv_direct_xerror(display,BadAlloc,0);}
    if(pixmap&&!gv_direct_retain_pixmap(drawable)){free(picture);return gv_direct_xerror(display,BadAlloc,drawable);}
    *picture=(struct render_picture){.id=id,.drawable=drawable,.references=1,.format=index,.pixmap=pixmap,
        .attributes={.poly_edge=PolyEdgeSmooth,.poly_mode=PolyModePrecise},.next=render_pictures};
    render_pictures=picture;++picture_count;
    if(!change_picture(display,picture,mask,values)){release_picture(picture);return None;}
    return picture->id;
}
void XRenderChangePicture(Display *display,Picture id,unsigned long mask,const XRenderPictureAttributes *values)
{
    RENDER_REQUEST(display,X_RenderChangePicture,false);
    struct render_picture *picture=find_picture(id);
    if(!picture){gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,id);return;}
    change_picture(display,picture,mask,values);
}
void XRenderFreePicture(Display *display,Picture id)
{
    RENDER_REQUEST(display,X_RenderFreePicture,false);
    struct render_picture *picture=find_picture(id);
    if(!picture){gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,id);return;}
    picture->deleted=true;release_picture(picture);
}
void XRenderSetPictureClipRectangles(Display *display,Picture id,int x,int y,const XRectangle *rectangles,int count)
{
    RENDER_REQUEST(display,X_RenderSetPictureClipRectangles,false);
    struct render_picture *picture=find_picture(id);
    if(!picture){gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,id);return;}
    if(count<0||(count&&!rectangles)){gv_direct_xerror(display,BadValue,count);return;}
    if(count>GV_REGION_LIMIT){gv_direct_xerror(display,BadAlloc,0);return;}
    struct gv_box *boxes=count ? malloc((size_t)count*sizeof(*boxes)):NULL;
    if(count&&!boxes){gv_direct_xerror(display,BadAlloc,0);return;}
    for(int i=0;i<count;++i)boxes[i]=(struct gv_box){rectangles[i].x,rectangles[i].y,
        (int)rectangles[i].x+rectangles[i].width,(int)rectangles[i].y+rectangles[i].height};
    struct gv_region *clip=gv_region_boxes(boxes,count);free(boxes);
    if(!clip){gv_direct_xerror(display,BadAlloc,0);return;}
    gv_region_free(picture->clip);picture->clip=clip;picture->attributes.clip_mask=None;
    picture->attributes.clip_x_origin=(int16_t)x;picture->attributes.clip_y_origin=(int16_t)y;
}
void XRenderSetPictureClipRegion(Display *display,Picture id,Region region)
{
    RENDER_REQUEST(display,X_RenderSetPictureClipRectangles,false);
    struct render_picture *picture=find_picture(id);
    if(!picture){gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,id);return;}
    if(!region||region->numRects<0||(region->numRects&&!region->rects)){gv_direct_xerror(display,BadValue,0);return;}
    if(region->numRects>GV_REGION_LIMIT){gv_direct_xerror(display,BadAlloc,0);return;}
    unsigned count=region->numRects;struct gv_box *boxes=count ? malloc(count*sizeof(*boxes)):NULL;
    if(count&&!boxes){gv_direct_xerror(display,BadAlloc,0);return;}
    for(unsigned i=0;i<count;++i)boxes[i]=(struct gv_box){region->rects[i].x1,region->rects[i].y1,region->rects[i].x2,region->rects[i].y2};
    struct gv_region *clip=gv_region_boxes(boxes,count);free(boxes);
    if(!clip){gv_direct_xerror(display,BadAlloc,0);return;}
    gv_region_free(picture->clip);picture->clip=clip;picture->attributes.clip_mask=None;
    picture->attributes.clip_x_origin=0;picture->attributes.clip_y_origin=0;
}

struct render_snapshot {
    struct render_picture *picture;
    struct raster_scene scene;
    pixman_image_t *image;
    unsigned char *bits;
    bool borrowed_bits;
    unsigned stride;
    struct render_snapshot *alpha;
};
static void close_picture_snapshot(struct render_snapshot *s)
{
    if(s->image)render_api.image_unref(s->image);
    if(s->alpha){close_picture_snapshot(s->alpha);free(s->alpha);}
    if(!s->borrowed_bits)free(s->bits);
    close_scene(&s->scene);memset(s,0,sizeof(*s));
}
static uint32_t snapshot_pixel(const struct render_snapshot *s,unsigned x,unsigned y)
{
    const unsigned char *row=s->bits+(size_t)y*s->stride;
    switch(s->picture->format){
    case PictStandardA1:return (row[x/8]>>(x%8))&1;
    case PictStandardA4:return (row[x/2]>>((x%2)*4))&15;
    case PictStandardA8:return row[x];
    default:return ((const uint32_t *)row)[x];
    }
}
static void snapshot_put_pixel(struct render_snapshot *s,unsigned x,unsigned y,uint32_t value)
{
    unsigned char *row=s->bits+(size_t)y*s->stride;
    switch(s->picture->format){
    case PictStandardA1:row[x/8]|=(value&1)<<(x%8);break;
    case PictStandardA4:row[x/2]|=(value&15)<<((x%2)*4);break;
    case PictStandardA8:row[x]=value;break;
    default:((uint32_t *)row)[x]=value;break;
    }
}
static bool scene_writable(const struct raster_scene *scene,unsigned x,unsigned y)
{
    if(scene->layers[0].interior&&!gv_region_contains(scene->layers[0].interior,x,y))return false;
    size_t owner=scene->owners ? scene->owners[(size_t)y*scene->width+x]:0;
    return !(owner&SCENE_BORDER)&&(!owner||scene->mode==IncludeInferiors)&&scene->layers[owner].depth==scene->depth;
}
static struct gv_region *picture_scene_clip(const struct raster_scene *scene)
{
    if(!scene->owners&&!scene->layers[0].interior)return gv_region_rect(0,0,scene->width,scene->height);
    struct gv_box *boxes=malloc(GV_REGION_LIMIT*sizeof(*boxes));if(!boxes)return NULL;
    unsigned count=0;bool ok=true;
    for(unsigned y=0;y<scene->height&&ok;++y)for(unsigned x=0;x<scene->width;) {
        if(!scene_writable(scene,x,y)){++x;continue;}
        unsigned start=x++;while(x<scene->width&&scene_writable(scene,x,y))++x;
        if(count==GV_REGION_LIMIT){ok=false;break;}boxes[count++]=(struct gv_box){start,y,x,y+1};
    }
    struct gv_region *clip=ok ? gv_region_boxes(boxes,count):NULL;free(boxes);return clip;
}
static bool snapshot_clip(struct render_snapshot *s,bool destination)
{
    struct render_picture *p=s->picture;
    struct gv_region *clip=p->clip ? gv_region_clone(p->clip):NULL;
    if(p->clip&&(!clip||!gv_region_translate(clip,p->attributes.clip_x_origin,p->attributes.clip_y_origin))){gv_region_free(clip);return false;}
    if(s->alpha){
        struct render_picture *a=s->alpha->picture;
        struct gv_region *bounds=gv_region_rect(0,0,s->alpha->scene.width,s->alpha->scene.height);
        if(a->clip){
            struct gv_region *ac=gv_region_clone(a->clip),*combined=NULL;
            if(ac&&gv_region_translate(ac,a->attributes.clip_x_origin,a->attributes.clip_y_origin))
                combined=gv_region_combine(bounds,ac,2);
            gv_region_free(ac);gv_region_free(bounds);bounds=combined;
        }
        if(!bounds||!gv_region_translate(bounds,p->attributes.alpha_x_origin,p->attributes.alpha_y_origin)){
            gv_region_free(bounds);gv_region_free(clip);return false;
        }
        if(clip){struct gv_region *combined=gv_region_combine(bounds,clip,2);gv_region_free(bounds);gv_region_free(clip);clip=combined;}
        else clip=bounds;
        if(!clip)return false;
    }
    if(destination){
        struct gv_region *geometry=picture_scene_clip(&s->scene);
        if(!geometry){gv_region_free(clip);return false;}
        if(clip){struct gv_region *combined=gv_region_combine(geometry,clip,2);gv_region_free(geometry);gv_region_free(clip);clip=combined;}
        else clip=geometry;
        if(!clip)return false;
    }
    bool ok=true;
    if(clip){
        unsigned count;const struct gv_box *boxes=gv_region_rectangles(clip,&count);
        pixman_region32_t region;
        ok=render_api.region32_init_rects(&region,(const pixman_box32_t *)boxes,count);
        if(ok)ok=render_api.image_set_clip_region32(s->image,&region);
        render_api.region32_fini(&region);gv_region_free(clip);
    }
    render_api.image_set_has_client_clip(s->image,p->clip!=NULL||s->alpha!=NULL);
    render_api.image_set_source_clipping(s->image,True);return ok;
}
static bool open_picture_snapshot(Display *display,struct render_picture *picture,struct render_snapshot *s,
                                  bool destination,bool alpha,size_t *budget)
{
    memset(s,0,sizeof(*s));s->picture=picture;
    /* Reserve an aggregate bound before allocating scene/readback/packed copies.
     * Scene descendants retain one temporary surface at a time. */
    unsigned w=0,h=0,d=0;struct gv_direct_request geometry={0};
    if(!gv_direct_gl_drawable(display,picture->drawable,&geometry))return false;
    w=geometry.width;h=geometry.height;
    size_t reservation=(size_t)w*h*20;
    if(!w||!h||reservation>GV_DIRECT_TRANSFER_LIMIT-*budget)return false;
    *budget+=reservation;
    if(!open_scene(display,picture->drawable,destination ? picture->attributes.subwindow_mode:IncludeInferiors,&s->scene))goto failure;
    d=s->scene.depth;
    s->stride=((w*(d>=24 ? 32:d)+31)/32)*4;
    s->bits=calloc(h,s->stride);if(!s->bits)goto failure;
    for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x)
        snapshot_put_pixel(s,x,y,rgba_pixel(s->scene.pixels+((size_t)y*w+x)*4));
    s->image=render_api.image_create_bits(render_pixel_formats[picture->format],w,h,(uint32_t *)s->bits,s->stride);
    if(!s->image)goto failure;
    render_api.image_set_repeat(s->image,(pixman_repeat_t)picture->attributes.repeat);
    render_api.image_set_component_alpha(s->image,picture->attributes.component_alpha);
    if(picture->alpha&&!alpha){
        s->alpha=calloc(1,sizeof(*s->alpha));
        if(!s->alpha||!open_picture_snapshot(display,picture->alpha,s->alpha,destination,true,budget))goto failure;
        if(picture->alpha->drawable==picture->drawable){
            /* Distinct picture IDs may refer to the same pixmap. Preserve
             * shared destination storage when it is also the alpha map. */
            render_api.image_unref(s->alpha->image);s->alpha->image=NULL;
            free(s->alpha->bits);s->alpha->bits=s->bits;s->alpha->borrowed_bits=true;
            s->alpha->image=render_api.image_create_bits(render_pixel_formats[picture->alpha->format],w,h,
                (uint32_t *)s->bits,s->stride);
            if(!s->alpha->image||!snapshot_clip(s->alpha,destination))goto failure;
            render_api.image_set_repeat(s->alpha->image,(pixman_repeat_t)picture->alpha->attributes.repeat);
            render_api.image_set_component_alpha(s->alpha->image,picture->alpha->attributes.component_alpha);
        }
        render_api.image_set_alpha_map(s->image,s->alpha->image,picture->attributes.alpha_x_origin,picture->attributes.alpha_y_origin);
    }
    if(!snapshot_clip(s,destination))goto failure;
    return true;
failure:close_picture_snapshot(s);return false;
}
static bool commit_picture_snapshot(Display *display,struct render_snapshot *s)
{
    struct raster_scene *scene=&s->scene;
    uint32_t mask=scene->depth==32 ? UINT32_MAX:(1u<<scene->depth)-1;
    for(unsigned y=0;y<scene->height;++y)for(unsigned x=0;x<scene->width;++x){
        unsigned char *pixel=scene->pixels+((size_t)y*scene->width+x)*4;
        uint32_t value=snapshot_pixel(s,x,y)&mask;
        if(value!=(rgba_pixel(pixel)&mask)&&touch_scene(scene,x,y))pixel_rgba(pixel,value,scene->depth);
    }
    if(!commit_scene(display,scene))return false;
    return !s->alpha||commit_picture_snapshot(display,s->alpha);
}
static bool valid_render_op(int op)
{
    return (op>=PictOpClear&&op<=PictOpSaturate)||(op>=PictOpDisjointClear&&op<=PictOpDisjointXor)||
        (op>=PictOpConjointClear&&op<=PictOpConjointXor)||(op>=PictOpMultiply&&op<=PictOpHSLLuminosity);
}
void XRenderComposite(Display *display,int operation,Picture source,Picture mask,Picture destination,
                      int sx,int sy,int mx,int my,int dx,int dy,unsigned width,unsigned height)
{
    RENDER_REQUEST(display,X_RenderComposite,false);
    unsigned op=(uint8_t)operation;
    if(!valid_render_op(op)){gv_direct_xerror(display,GV_RENDER_ERROR+BadPictOp,op);return;}
    struct render_picture *src=find_picture(source),*msk=mask ? find_picture(mask):NULL,*dst=find_picture(destination);
    if(!src||(mask&&!msk)||!dst){gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,!src ? source:mask&&!msk ? mask:destination);return;}
    width=(uint16_t)width;height=(uint16_t)height;if(!width||!height)return;
    size_t budget=0;struct render_snapshot s={0},m={0},d={0};
    bool ok=open_picture_snapshot(display,src,&s,false,false,&budget)&&
        (!msk||open_picture_snapshot(display,msk,&m,false,false,&budget))&&
        open_picture_snapshot(display,dst,&d,true,false,&budget);
    if(ok){render_api.image_composite32(op,s.image,m.image,d.image,(int16_t)sx,(int16_t)sy,
        (int16_t)mx,(int16_t)my,(int16_t)dx,(int16_t)dy,width,height);ok=commit_picture_snapshot(display,&d);}
    close_picture_snapshot(&d);close_picture_snapshot(&m);close_picture_snapshot(&s);
    if(!ok)gv_direct_xerror(display,BadAlloc,0);
}
void XRenderFillRectangles(Display *display,int operation,Picture destination,const XRenderColor *color,
                           const XRectangle *rectangles,int count)
{
    RENDER_REQUEST(display,X_RenderFillRectangles,false);
    unsigned op=(uint8_t)operation;
    if(!valid_render_op(op)){gv_direct_xerror(display,GV_RENDER_ERROR+BadPictOp,op);return;}
    struct render_picture *dst=find_picture(destination);
    if(!dst){gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,destination);return;}
    if(!color||count<0||(count&&!rectangles)){gv_direct_xerror(display,BadValue,0);return;}
    if(count>GV_REGION_LIMIT){gv_direct_xerror(display,BadAlloc,0);return;}if(!count)return;
    struct render_snapshot d={0};size_t budget=0;
    pixman_color_t value={color->red,color->green,color->blue,color->alpha};
    pixman_image_t *src=render_api.image_create_solid_fill(&value);
    bool ok=src&&open_picture_snapshot(display,dst,&d,true,false,&budget);
    if(ok){
        for(int i=0;i<count;++i)render_api.image_composite32(op,src,NULL,d.image,0,0,0,0,
            rectangles[i].x,rectangles[i].y,rectangles[i].width,rectangles[i].height);
        ok=commit_picture_snapshot(display,&d);
    }
    if(src)render_api.image_unref(src);close_picture_snapshot(&d);
    if(!ok)gv_direct_xerror(display,BadAlloc,0);
}
void XRenderFillRectangle(Display *display,int op,Picture dst,const XRenderColor *color,int x,int y,unsigned width,unsigned height)
{
    XRectangle rectangle={(int16_t)x,(int16_t)y,(uint16_t)width,(uint16_t)height};
    XRenderFillRectangles(display,op,dst,color,&rectangle,1);
}

#include "render-glyph.h"
#include "render-trap.h"
#include "render-triangle.h"

Cursor XRenderCreateCursor(Display *display,Picture source,unsigned x,unsigned y)
{
    RENDER_REQUEST(display,X_RenderCreateCursor,false);
    struct render_picture *src=find_picture((uint32_t)source);
    if(!src)return gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,(uint32_t)source);
    struct gv_direct_request geometry={0};
    if(!gv_direct_gl_drawable(display,src->drawable,&geometry))return gv_direct_xerror(display,BadDrawable,src->drawable);
    x=(uint16_t)x;y=(uint16_t)y;
    if(x>=geometry.width||y>=geometry.height)return gv_direct_xerror(display,BadMatch,0);
    if(!geometry.width||!geometry.height||geometry.width>GV_CURSOR_DIM||geometry.height>GV_CURSOR_DIM)
        return gv_direct_xerror(display,BadAlloc,0);
    size_t budget=(size_t)geometry.width*geometry.height*8;struct render_snapshot s={0};
    uint32_t *bits=calloc(geometry.height,(size_t)geometry.width*4);pixman_image_t *image=NULL;Cursor cursor=None;
    bool ok=bits&&open_picture_snapshot(display,src,&s,false,false,&budget);
    if(ok){image=render_api.image_create_bits(PIXMAN_a8r8g8b8,geometry.width,geometry.height,bits,geometry.width*4);ok=image!=NULL;}
    if(ok){
        render_api.image_composite32(PictOpSrc,s.image,NULL,image,0,0,0,0,0,0,geometry.width,geometry.height);
        cursor=gv_direct_create_argb_cursor(display,geometry.width,geometry.height,x,y,bits);
    } else gv_direct_xerror(display,BadAlloc,0);
    if(image)render_api.image_unref(image);free(bits);close_picture_snapshot(&s);return cursor;
}
