#include "background-patches.h"

/* The last acknowledged bounding region describes storage already discarded
 * by the native host. Restore only those old holes that enter the new bounds.
 * This is independent of event subscriptions and uses the current background. */
static bool prepare_background_patches(struct layout_window *saved,size_t *cache_bytes)
{
    struct local_window *w=saved->window;
    if(w->attributes.class!=InputOutput||!w->shape_published_size||!window_background_defined(w))return true;
    struct gv_direct_request old=w->drawable_state;
    if(!w->drawable_state_valid){old.width=w->attributes.width;old.height=w->attributes.height;}
    bool resized=old.width!=(unsigned)w->attributes.width||old.height!=(unsigned)w->attributes.height;
    if(resized&&w->attributes.bit_gravity==ForgetGravity)return true;
    const struct gv_direct_shape *shape=w->shape_published;
    const struct gv_direct_box *old_boxes=(const void *)(shape+1);
    if(shape->bounding==1&&old_boxes->x1<=0&&old_boxes->y1<=0&&
       old_boxes->x2>=(int64_t)old.width&&old_boxes->y2>=(int64_t)old.height)return true;
    if(!resized&&saved->shape) {
        const struct gv_direct_shape *current=saved->shape;
        if(current->bounding==shape->bounding&&
           !memcmp(current+1,shape+1,(size_t)shape->bounding*sizeof(*old_boxes)))return true;
    }
    struct gv_region *whole=gv_region_rect(0,0,old.width,old.height),*bounds=NULL,*lost=NULL,*next=NULL,*restore=NULL;
    bool success=false;unsigned char *payload=NULL;
    bounds=gv_region_boxes((const struct gv_box *)(shape+1),shape->bounding);
    if(!whole||!bounds)goto done;
    lost=gv_region_combine(whole,bounds,ShapeSubtract);if(!lost)goto done;
    if(resized) {
        const XWindowAttributes *previous=&saved->previous;int dx,dy;
        gravity_shift(w->attributes.bit_gravity,w->attributes.width-(int)old.width,w->attributes.height-(int)old.height,
            w->attributes.x+w->attributes.border_width-previous->x-previous->border_width,
            w->attributes.y+w->attributes.border_width-previous->y-previous->border_width,&dx,&dy);
        if(!gv_region_translate(lost,dx,dy))goto done;
    }
    next=effective_shape(w,ShapeBounding);if(!next)goto done;
    restore=gv_region_combine(lost,next,ShapeIntersect);if(!restore)goto done;
    gv_region_free(whole);whole=gv_region_rect(0,0,w->attributes.width,w->attributes.height);
    if(!whole||!intersect_region(&restore,whole))goto done;
    unsigned count;const struct gv_box *boxes=gv_region_rectangles(restore,&count);
    if(!count){success=true;goto done;}
    size_t bytes=sizeof(uint32_t)+(size_t)count*sizeof(struct gv_direct_box);
    for(unsigned i=0;i<count;++i) {
        uint64_t size=(uint64_t)(boxes[i].x2-boxes[i].x1)*(boxes[i].y2-boxes[i].y1)*4;
        if(size>GV_DIRECT_TRANSFER_LIMIT-bytes)goto done;bytes+=size;
    }
    payload=malloc(bytes);if(!payload)goto done;uint32_t n=count;memcpy(payload,&n,sizeof(n));
    memcpy(payload+sizeof(n),boxes,count*sizeof(*boxes));size_t offset=sizeof(n)+count*sizeof(*boxes);
    for(unsigned i=0;i<count;++i) {
        struct gv_box b=boxes[i];unsigned width=b.x2-b.x1,height=b.y2-b.y1;
        if(!fill_window_background_at(w,payload+offset,width,height,b.x1,b.y1))goto done;
        offset+=(size_t)width*height*4;
    }
    size_t scratch=0;if(!background_patches_valid(payload,bytes,w->attributes.width,w->attributes.height,&scratch))goto done;
    if(!saved->pixels&&w->rgba) {
        size_t size=(size_t)w->pixel_width*w->pixel_height*4;
        if(w->pixel_width!=(unsigned)w->attributes.width||w->pixel_height!=(unsigned)w->attributes.height||
           size>GV_DIRECT_TRANSFER_LIMIT-*cache_bytes)goto done;
        saved->pixels=malloc(size);if(!saved->pixels)goto done;
        memcpy(saved->pixels,w->rgba,size);*cache_bytes+=size;
    }
    if(saved->pixels)background_patches_apply(saved->pixels,(size_t)w->attributes.width*4,payload);
    /* A resize/map image already carries the patched pixels. Otherwise keep
     * patches separate, so native GL back contents are never replaced by front. */
    if(!saved->entry.image_bytes){saved->repaint=payload;payload=NULL;saved->entry.repaint_bytes=bytes;}
    success=true;
done:
    free(payload);gv_region_free(whole);gv_region_free(bounds);gv_region_free(lost);gv_region_free(next);gv_region_free(restore);
    return success;
}
