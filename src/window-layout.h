/* Configure is staged under the display gate and window registry lock. No
 * public geometry event or local pixel/cache replacement precedes native ack. */
struct layout_window {
    struct local_window *window,*next;
    XWindowAttributes previous;
    Window parent;
    uint32_t rank,end;
    bool client_mapped,native_drawable,included;
    unsigned destroy_depth;
    struct gv_direct_layout_entry entry;
    void *shape;
    unsigned char *pixels,*tile,*repaint;
};
#include "window-background.h"

static unsigned char *layout_copy_pixels(Drawable id,unsigned *width,unsigned *height)
{
    unsigned depth=0;unsigned char *pixels=drawable_pixels_locked(id,width,height,&depth);
    size_t bytes=pixels ? (size_t)(*width)*(*height)*4:0;
    unsigned char *copy=bytes ? malloc(bytes):NULL;
    if(copy)memcpy(copy,pixels,bytes);return copy;
}

static struct gv_direct_request layout_frame(struct local_window *window,const XWindowAttributes *a)
{
    return (struct gv_direct_request){.operation=GV_DIRECT_CONFIGURE,.window=window->id,
        .x=a->x,.y=a->y,.width=a->width,.height=a->height,.border_width=a->border_width};
}

static void reject_native_layout(struct local_window *window,const XWindowAttributes *attempted)
{
    struct gv_direct_layout header={.flags=GV_LAYOUT_NATIVE|GV_LAYOUT_ABORT,
        .frame=layout_frame(window,attempted),.previous_frame=layout_frame(window,&window->attributes)};
    struct gv_direct_reply reply;
    if(!gv_direct_exchange_layout(&header,sizeof(header),&reply))
        fprintf(stderr,"gv-direct: native resize rollback refused for window %#lx\n",window->id);
}

static void layout_restack(struct local_window *window,struct local_window *sibling,int mode,
                           struct gv_direct_request *request)
{
    bool above=true,obscured=false,obscures=false;
    for(struct local_window *w=windows;w;w=w->next) {
        if(w==window){above=false;continue;}
        if(w->parent!=window->parent||(sibling&&w!=sibling)||!windows_overlap(window,w))continue;
        if(above)obscured=true;else obscures=true;
    }
    bool below=mode==Below;
    if(mode==TopIf){if(!obscured)return;sibling=NULL;}
    else if(mode==BottomIf){if(!obscures)return;below=true;sibling=NULL;}
    else if(mode==Opposite){if(!obscured&&!obscures)return;below=!obscured;sibling=NULL;}
    if(window->parent==window->attributes.root&&viewable(window))
        *request=(struct gv_direct_request){.operation=GV_DIRECT_STACK,.window=window->id,
            .shared=sibling ? sibling->id:0,.x=below};
    move_stack(window,sibling,below);
}

static bool publish_layout(struct local_window *window,bool all,struct layout_window *saved,size_t count,
                           struct gv_direct_layout header,unsigned char **resized_pixels,size_t image_bytes,bool *stale)
{
    struct cursor_publication cursor={0};unsigned char *message=NULL;bool success=false;
    bool previous_settle=input_settle_needed;
    if(!prepare_cursor_publication(&cursor))goto done;
    header.cursor=cursor.request;
    size_t bytes=sizeof(header)+header.cursor.data_bytes,cache_bytes=0;
    for(size_t i=0;i<count;++i) {
        struct layout_window *s=&saved[i];struct local_window *w=s->window,*ancestor=w;
        if(s->destroy_depth) {
            s->included=true;
            s->entry.geometry=(struct gv_direct_request){.operation=GV_DIRECT_DROP_DRAWABLE,
                .drawable=w->id,.window=top_window(w)->id};
            if(sizeof(s->entry)>GV_DIRECT_TRANSFER_LIMIT-bytes)goto done;
            bytes+=sizeof(s->entry);++header.count;continue;
        }
        while(ancestor&&ancestor!=window)ancestor=find_window(ancestor->parent);
        if((!all&&window&&!ancestor)||(!w->native_drawable&&!w->drawable_state_valid&&!w->shape_native&&!has_shape(w)&&!viewable(w)))continue;
        bool border=w->border_dirty&&(w->attributes.border_width||has_shape(w));
        s->included=true;s->entry.geometry.operation=GV_DIRECT_DRAWABLE_UPDATE;
        drawable_geometry(w,&s->entry.geometry);
        size_t shape_bytes=0;if(!prepare_shape(w,&s->shape,&shape_bytes))goto done;
        s->entry.shape_bytes=shape_bytes;
        if(w->drawable_state_valid&&!memcmp(&w->drawable_state,&s->entry.geometry,sizeof(w->drawable_state))&&
           shape_bytes==w->shape_published_size&&(!shape_bytes||!memcmp(s->shape,w->shape_published,shape_bytes))&&
           !(w==window&&image_bytes)&&!border) {
            free(s->shape);s->shape=NULL;s->included=false;continue;
        }
        if(w==window&&image_bytes){s->pixels=*resized_pixels;*resized_pixels=NULL;s->entry.image_bytes=image_bytes;}
        if(s->pixels) {
            size_t size=(size_t)w->attributes.width*w->attributes.height*4;
            if(size>GV_DIRECT_TRANSFER_LIMIT-cache_bytes)goto done;cache_bytes+=size;
        }
        if(!prepare_background_patches(s,&cache_bytes))goto done;
        if(border) {
            s->entry.flags=GV_LAYOUT_BORDER;
            if(w->border_pixmap) {
                unsigned width=0,height=0;
                s->tile=layout_copy_pixels(w->border_pixmap,&width,&height);
                if(!s->tile||width>16384||height>16384)goto done;
                s->entry.tile_width=width;s->entry.tile_height=height;
            }
        }
        size_t size=sizeof(s->entry)+shape_bytes+s->entry.image_bytes+
            (size_t)s->entry.tile_width*s->entry.tile_height*4+s->entry.repaint_bytes;
        if(size>GV_DIRECT_TRANSFER_LIMIT-bytes)goto done;
        bytes+=size;++header.count;
    }
    if(header.count||header.frame.window||header.stack.window||header.cursor.data_bytes||header.lifecycle.window) {
        message=malloc(bytes);if(!message)goto done;
        memcpy(message,&header,sizeof(header));size_t offset=sizeof(header);
        for(size_t i=0;i<count;++i)if(saved[i].included) {
            struct layout_window *s=&saved[i];memcpy(message+offset,&s->entry,sizeof(s->entry));offset+=sizeof(s->entry);
            size_t sizes[]={s->entry.shape_bytes,s->entry.image_bytes,(size_t)s->entry.tile_width*s->entry.tile_height*4,s->entry.repaint_bytes};
            const void *parts[]={s->shape,s->pixels,s->tile,s->repaint};
            for(unsigned k=0;k<4;++k){if(sizes[k])memcpy(message+offset,parts[k],sizes[k]);offset+=sizes[k];}
        }
        if(header.cursor.data_bytes)memcpy(message+offset,cursor.payload,header.cursor.data_bytes);
        struct gv_direct_reply reply;
        if(!gv_direct_exchange_layout(message,bytes,&reply))goto done;
        if(reply.value){*stale=true;success=true;goto done;}
    }
    commit_cursor_publication(&cursor);
    for(size_t i=0;i<count;++i) {
        struct layout_window *s=&saved[i];struct local_window *w=s->window;
        if(s->included&&!s->destroy_depth) {
            w->drawable_state=s->entry.geometry;w->drawable_state_valid=true;
            free(w->shape_published);w->shape_published=s->shape;s->shape=NULL;
            w->shape_published_size=s->entry.shape_bytes;w->shape_native=s->entry.shape_bytes!=0;
            if(s->entry.flags&GV_LAYOUT_BORDER){w->border_dirty=false;w->border_native_tile=s->entry.tile_width!=0;}
        }
        if(s->pixels){free(w->rgba);w->rgba=s->pixels;s->pixels=NULL;w->pixel_width=w->attributes.width;w->pixel_height=w->attributes.height;}
    }
    success=true;
done:
    if(!success||*stale)input_settle_needed=previous_settle;
    free(message);free_cursor_publication(&cursor);return success;
}

static bool publish_appearance(struct local_window *ancestor,bool clear_pixels)
{
    bool include_root=(!ancestor||ancestor==&root_window)&&root_window.native_drawable;
    size_t count=include_root;for(struct local_window *w=windows;w;w=w->next)++count;
    if(count>GV_DIRECT_SCENE_LIMIT)return false;
    struct layout_window *saved=count ? calloc(count,sizeof(*saved)):NULL;
    if(count&&!saved)return false;
    bool success=false,stale=false;size_t i=0,bytes=0;unsigned char *unused=NULL;
    for(struct local_window *w=include_root ? &root_window:windows;w;w=w==&root_window ? windows:w->next) {
        struct layout_window *s=&saved[i++];s->window=w;
        struct local_window *parent=w;while(parent&&parent!=ancestor)parent=find_window(parent->parent);
        if((ancestor&&!parent)||w==&root_window||!clear_pixels||!w->rgba||!has_shape(w))continue;
        size_t size=(size_t)w->pixel_width*w->pixel_height*4;
        if(size>GV_DIRECT_TRANSFER_LIMIT-bytes)goto done;bytes+=size;
        struct gv_region *bounds=effective_shape(w,ShapeBounding);if(!bounds)goto done;
        s->pixels=malloc(size);if(!s->pixels){gv_region_free(bounds);goto done;}
        memcpy(s->pixels,w->rgba,size);
        for(unsigned y=0;y<w->pixel_height;++y)for(unsigned x=0;x<w->pixel_width;++x)
            if(!gv_region_contains(bounds,x,y))memset(s->pixels+((size_t)y*w->pixel_width+x)*4,0,4);
        gv_region_free(bounds);
    }
    success=publish_layout(ancestor,false,saved,count,(struct gv_direct_layout){0},&unused,0,&stale);
done:
    for(i=0;i<count;++i){free(saved[i].shape);free(saved[i].pixels);free(saved[i].tile);free(saved[i].repaint);}
    free(saved);return success;
}

static bool configure_layout(Display *display,struct local_window *window,XWindowAttributes next,
                             struct local_window *sibling,bool restack,int mode,bool native)
{
    XWindowAttributes previous=window->attributes;
    if(native&&previous.map_state==IsUnmapped)return true;
    if(!native&&window->parent==next.root&&next.map_state!=IsUnmapped&&
       !next.override_redirect&&next.class==InputOutput) {
        struct gv_direct_wm hints=window_wm_state(window);
        gv_constrain_size(&hints,&next.width,&next.height);
    }
    bool resized=previous.width!=next.width||previous.height!=next.height;
    bool geometry=resized||previous.x!=next.x||previous.y!=next.y||previous.border_width!=next.border_width;
    if(!geometry&&!restack)return true;
    if(!next.width||!next.height||(uint64_t)next.width*next.height>GV_DIRECT_TRANSFER_LIMIT/4)return false;
    size_t count=0;
    for(struct local_window *w=windows;w;w=w->next)++count;
    if(count>GV_DIRECT_SCENE_LIMIT)return false;
    struct layout_window *saved=calloc(count,sizeof(*saved));
    struct local_window **ordered=malloc(count*sizeof(*ordered));
    if(!saved||!ordered){free(saved);free(ordered);return false;}
    size_t i=0;struct local_window *old_head=windows;
    for(struct local_window *w=windows;w;w=w->next) {
        saved[i++]=(struct layout_window){.window=w,.next=w->next,.previous=w->attributes,
            .rank=w->stack_rank,.end=w->stack_end,.client_mapped=w->client_mapped,.native_drawable=w->native_drawable};
    }
    bool success=false,applied=false,stale=false;unsigned char *source=NULL,*resized_pixels=NULL;
    struct gv_event_batch events={0};struct window_exposures exposures={0};
    struct pointer_layout pointer_layout=begin_pointer_layout(display);
    struct focus_layout focus_layout=begin_focus_layout();
    struct grab_layout grabs=begin_grab_layout();
    size_t image_bytes=resized&&(window->rgba||window->native_drawable)&&next.class==InputOutput ?
        (size_t)next.width*next.height*4:0;
    if(!begin_window_exposures(window,window->parent,&next,&exposures))goto done;
    if(resized&&!gravity_window_exposures(&exposures,window,&previous,&next))goto done;
    /* Read the actual native front before changing local geometry. GL drawing
     * does not continuously mirror into the guest's raster cache. */
    if(image_bytes&&next.bit_gravity!=ForgetGravity) {
        unsigned width=0,height=0;
        source=layout_copy_pixels(window->id,&width,&height);
        if(!source||width!=(unsigned)previous.width||height!=(unsigned)previous.height)goto done;
        if(window->native_drawable) {
            struct gv_direct_request read={.operation=GV_DIRECT_GET_IMAGE,.drawable=window->id,
                .width=width,.height=height,.data_bytes=(size_t)width*height*4};
            unsigned char *actual=malloc(read.data_bytes);struct gv_direct_reply reply;
            if(!actual)goto done;
            if(!gv_direct_read_pixels(read,actual,&reply)){free(actual);goto done;}
            if(reply.value){free(source);source=actual;}else free(actual);
        }
    }
    window->attributes=next;applied=true;
    if(image_bytes) {
        resized_pixels=malloc(image_bytes);if(!resized_pixels)goto done;
        if(!fill_window_background(window,resized_pixels,next.width,next.height))goto done;
        if(source) {
            int dx,dy;gravity_shift(next.bit_gravity,next.width-previous.width,next.height-previous.height,
                next.x+next.border_width-previous.x-previous.border_width,
                next.y+next.border_width-previous.y-previous.border_width,&dx,&dy);
            int left=dx>0 ? dx:0,top=dy>0 ? dy:0;
            int right=dx+previous.width,bottom=dy+previous.height;
            if(right>next.width)right=next.width;if(bottom>next.height)bottom=next.height;
            if(right>left)for(int y=top;y<bottom;++y)
                memcpy(resized_pixels+((size_t)y*next.width+left)*4,
                    source+((size_t)(y-dy)*previous.width+left-dx)*4,(size_t)(right-left)*4);
        }
    }
    if(resized)for(i=0;i<count;++i) {
        struct local_window *w=saved[i].window;if(w->parent!=window->id)continue;
        XWindowAttributes *a=&w->attributes;
        if(a->win_gravity==UnmapGravity){a->map_state=IsUnmapped;w->client_mapped=false;}
        else {
            int dx,dy;gravity_shift(a->win_gravity,next.width-previous.width,next.height-previous.height,
                next.x+next.border_width-previous.x-previous.border_width,
                next.y+next.border_width-previous.y-previous.border_width,&dx,&dy);
            a->x+=dx;a->y+=dy;
        }
    }
    struct gv_direct_layout header={.flags=native ? GV_LAYOUT_NATIVE:0};
    if(geometry&&window->parent==next.root&&next.map_state!=IsUnmapped) {
        header.frame=layout_frame(window,&next);header.previous_frame=layout_frame(window,&previous);
    }
    if(restack) {
        layout_restack(window,sibling,mode,&header.stack);
        i=0;for(struct local_window *w=windows;w;w=w->next)ordered[i++]=w;
        uint32_t rank=0;
        for(i=count;i;--i)if(ordered[i-1]->parent==ordered[i-1]->attributes.root)
            assign_stack(ordered[i-1],ordered,count,&rank);
    }
    if(next.border_width)window->native_drawable=true;
    if(!gv_direct_event_batch_begin(&events))goto done;
    post_configure(display,window);
    for(i=0;i<count;++i) {
        struct layout_window *s=&saved[i];struct local_window *w=s->window;
        if(w->parent!=window->id)continue;
        if(s->previous.map_state!=IsUnmapped&&w->attributes.map_state==IsUnmapped) {
            XEvent event={.xunmap={.type=UnmapNotify,.display=display,.window=w->id,.from_configure=True}};
            post_structure(display,w,&event);
        } else if(s->previous.x!=w->attributes.x||s->previous.y!=w->attributes.y) {
            XEvent event={.xgravity={.type=GravityNotify,.display=display,.window=w->id,
                .x=w->attributes.x,.y=w->attributes.y}};post_structure(display,w,&event);
        }
    }
    if(!prepare_grab_layout(display,&grabs))goto done;
    prepare_focus_layout(display,&focus_layout);
    prepare_pointer_layout(display,&pointer_layout,focus_layout.focus);
    if(!prepare_window_exposures(display,&exposures))goto done;
    if(!gv_direct_event_batch_seal(&events))goto done;
    if(!publish_layout(window,restack,saved,count,header,&resized_pixels,image_bytes,&stale)||stale)goto done;
    commit_focus_layout(&focus_layout);
    commit_pointer_layout(&pointer_layout);
    commit_grab_layout(&grabs);
    gv_direct_event_batch_commit(&events);
    success=true;
done:
    free_window_exposures(&exposures);
    gv_direct_event_batch_discard(&events);
    if(!success&&applied) {
        rollback_grab_layout(&grabs);
        windows=old_head;
        for(i=0;i<count;++i) {
            struct layout_window *s=&saved[i];struct local_window *w=s->window;
            w->attributes=s->previous;w->next=s->next;w->stack_rank=s->rank;w->stack_end=s->end;
            w->client_mapped=s->client_mapped;w->native_drawable=s->native_drawable;
        }
    }
    for(i=0;i<count;++i){free(saved[i].shape);free(saved[i].pixels);free(saved[i].tile);free(saved[i].repaint);}
    free(resized_pixels);free(source);free(saved);free(ordered);return success||stale;
}
