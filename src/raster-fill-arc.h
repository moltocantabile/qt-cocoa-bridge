#include "raster-arc-spans.h"
struct fill_arc_coverage {
    unsigned char *mask;
    size_t stride;
    unsigned width,height,*bounds;
};
static bool fill_arc_span(void *context,int64_t x,int64_t y,uint32_t width)
{
    struct fill_arc_coverage *coverage=context;
    if(y<0||y>=coverage->height)return true;
    int64_t right=x+width;
    if(x<0)x=0;if(right>coverage->width)right=coverage->width;
    if(x>=right)return true;
    memset(coverage->mask+(size_t)y*coverage->stride+x,255,right-x);
    unsigned *bounds=coverage->bounds;
    if((unsigned)x<bounds[0])bounds[0]=x;
    if((unsigned)y<bounds[1])bounds[1]=y;
    if((unsigned)right>bounds[2])bounds[2]=right;
    if((unsigned)y>=bounds[3])bounds[3]=y+1;
    return true;
}
static bool fill_arc_coverage(const struct raster_path *path,const struct local_gc *gc,unsigned char *mask,
                               size_t stride,unsigned width,unsigned height,unsigned bounds[4])
{
    XArc arc={.x=path->x,.y=path->y,.width=path->width,.height=path->height,
              .angle1=path->angle1,.angle2=path->angle2};
    if(arc.x>=(int)width||arc.y>=(int)height||(int)arc.x+arc.width<=0||(int)arc.y+arc.height<=0)return true;
    struct fill_arc_coverage coverage={mask,stride,width,height,bounds};
    return gv_fill_arc_spans(&arc,gc->values.arc_mode,fill_arc_span,&coverage);
}
