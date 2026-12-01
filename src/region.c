/* Bounded 32-bit regions; Xlib Region remains a short-coordinate client ABI. */
#include "region.h"
#include <pixman.h>
#include <dlfcn.h>
#include <pthread.h>
#include <limits.h>
#include <stdlib.h>
#define REGION_FUNCTIONS(X) X(init) X(fini) X(init_rects) X(copy) X(intersect) X(union) X(subtract) X(translate) X(contains_point) X(rectangles) X(extents)
static struct {
#define FIELD(name) __typeof__(pixman_region32_##name) *fn_##name;
    REGION_FUNCTIONS(FIELD)
#undef FIELD
} region_api;
static pthread_once_t once=PTHREAD_ONCE_INIT;
static bool ready;
static void load_regions(void) {
    void *library=dlopen("libpixman-1.so.0",RTLD_NOW|RTLD_LOCAL);if(!library)return;
#define LOAD(name) region_api.fn_##name=dlsym(library,"pixman_region32_" #name);if(!region_api.fn_##name)return;
    REGION_FUNCTIONS(LOAD)
#undef LOAD
    ready=true;
}
bool gv_region_available(void) {pthread_once(&once,load_regions);return ready;}
struct gv_region {pixman_region32_t value;};
_Static_assert(sizeof(struct gv_box)==sizeof(pixman_box32_t),"region box layout");
struct gv_region *gv_region_boxes(const struct gv_box *boxes,unsigned count) {
    if(count>GV_REGION_LIMIT||!gv_region_available())return NULL;
    bool banded=true;
    for(unsigned i=0;i<count;++i) {
        if(boxes[i].x1>boxes[i].x2||boxes[i].y1>boxes[i].y2)return NULL;
        if(i && (boxes[i].y1==boxes[i-1].y1 ?
            boxes[i].y2!=boxes[i-1].y2||boxes[i].x1<boxes[i-1].x2:boxes[i].y1<boxes[i-1].y2))banded=false;
    }
    /* Unsorted intersecting rectangles can grow quadratically during union. */
    if(!banded && count>2048)return NULL;
    struct gv_region *region=malloc(sizeof(*region));if(!region)return NULL;
    if(!region_api.fn_init_rects(&region->value,(const pixman_box32_t *)boxes,count)){region_api.fn_fini(&region->value);free(region);return NULL;}
    unsigned n;gv_region_rectangles(region,&n);if(n>GV_REGION_LIMIT){gv_region_free(region);return NULL;}
    return region;
}
struct gv_region *gv_region_rect(int x,int y,unsigned width,unsigned height) {
    if((int64_t)x+width>INT_MAX||(int64_t)y+height>INT_MAX)return NULL;
    struct gv_box box={x,y,x+(int64_t)width,y+(int64_t)height};return gv_region_boxes(&box,width&&height ? 1:0);
}
struct gv_region *gv_region_clone(const struct gv_region *source) {
    if(!source)return NULL;struct gv_region *r=gv_region_boxes(NULL,0);if(!r)return NULL;
    if(!region_api.fn_copy(&r->value,(pixman_region32_t *)&source->value)){gv_region_free(r);return NULL;}return r;
}
struct gv_region *gv_region_combine(const struct gv_region *a,const struct gv_region *b,int operation) {
    if(!a||!b||operation<0||operation>4)return NULL;
    if(!operation)return gv_region_clone(b);
    unsigned an,bn;gv_region_rectangles(a,&an);gv_region_rectangles(b,&bn);
    if((uint64_t)(an+1)*(bn+1)>1048576)return NULL;
    struct gv_region *r=gv_region_boxes(NULL,0);if(!r)return NULL;
    bool ok=operation==1 ? region_api.fn_union(&r->value,(pixman_region32_t *)&a->value,(pixman_region32_t *)&b->value):
        operation==2 ? region_api.fn_intersect(&r->value,(pixman_region32_t *)&a->value,(pixman_region32_t *)&b->value):
        operation==3 ? region_api.fn_subtract(&r->value,(pixman_region32_t *)&a->value,(pixman_region32_t *)&b->value):region_api.fn_subtract(&r->value,(pixman_region32_t *)&b->value,(pixman_region32_t *)&a->value);
    unsigned n;gv_region_rectangles(r,&n);if(!ok||n>GV_REGION_LIMIT){gv_region_free(r);return NULL;}return r;
}
bool gv_region_translate(struct gv_region *r,int dx,int dy) {
    if(!r)return false;struct gv_box e=gv_region_extents(r);
    if((int64_t)e.x1+dx<INT_MIN||(int64_t)e.x2+dx>INT_MAX||(int64_t)e.y1+dy<INT_MIN||(int64_t)e.y2+dy>INT_MAX)return false;
    region_api.fn_translate(&r->value,dx,dy);return true;
}
bool gv_region_contains(const struct gv_region *r,int x,int y) {return r&&region_api.fn_contains_point((pixman_region32_t *)&r->value,x,y,NULL);}
const struct gv_box *gv_region_rectangles(const struct gv_region *r,unsigned *count) {
    int n=0;const pixman_box32_t *boxes=r ? region_api.fn_rectangles((pixman_region32_t *)&r->value,&n):NULL;
    *count=n;return (const struct gv_box *)boxes;
}
struct gv_box gv_region_extents(const struct gv_region *r) {
    if(!r)return (struct gv_box){0};pixman_box32_t *b=region_api.fn_extents((pixman_region32_t *)&r->value);
    return (struct gv_box){b->x1,b->y1,b->x2,b->y2};
}
void gv_region_free(struct gv_region *r) {if(r){region_api.fn_fini(&r->value);free(r);}}
