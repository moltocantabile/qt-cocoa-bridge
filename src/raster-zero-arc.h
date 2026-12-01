/* One arc is a single coverage set, including collapsed axes and quadrant
 * coincidences. Clip only after endpoint/dash point generation. */
#include "raster-arc-points.h"
static void zero_arc_plot(struct gv_arc_point point,unsigned char value,unsigned char *mask,size_t stride,
                          unsigned width,unsigned height,unsigned bounds[4])
{
    if(point.x<0||point.y<0||(unsigned)point.x>=width||(unsigned)point.y>=height)return;
    mask[(size_t)point.y*stride+point.x]=value;
    if((unsigned)point.x<bounds[0])bounds[0]=point.x;
    if((unsigned)point.y<bounds[1])bounds[1]=point.y;
    if((unsigned)point.x>=bounds[2])bounds[2]=point.x+1;
    if((unsigned)point.y>=bounds[3])bounds[3]=point.y+1;
}
static bool zero_arc_coverage(const struct raster_path *path,const struct local_gc *gc,unsigned char *mask,size_t stride,
                              unsigned width,unsigned height,unsigned bounds[4])
{
    XArc arc={.x=path->x,.y=path->y,.width=path->width,.height=path->height,
              .angle1=path->angle1,.angle2=path->angle2};
    if((!arc.width&&!arc.height)||arc.x>=(int)width||arc.y>=(int)height||
       (int)arc.x+arc.width<0||(int)arc.y+arc.height<0)return true;
    unsigned maximum=arc.width>arc.height ? arc.width+(arc.height>>1):arc.height+(arc.width>>1);
    maximum+=8;
    bool dashed=gc->values.line_style!=LineSolid;
    size_t count=(size_t)maximum*(dashed ? 8:4)+16;
    if(count>GV_DIRECT_TRANSFER_LIMIT/sizeof(struct gv_arc_point))return false;
    struct gv_arc_point *storage=malloc(count*sizeof(*storage));if(!storage)return false;
    /* Guard elements keep upstream traversal sentinels within the allocation. */
    struct gv_arc_point *points=storage+8,*end=points;
    unsigned char foreground=raster_function(gc->values.function,0xcc,0xaa);
    unsigned char background=raster_function(gc->values.function,0xf0,0xaa);
    bool success=true;
    if(!dashed) {
        end=gv_zero_arc_points(&arc,points,storage+count);
        success=end!=NULL;
        if(success)for(struct gv_arc_point *point=points;point<end;++point)
            zero_arc_plot(*point,foreground,mask,stride,width,height,bounds);
    } else {
        unsigned char implicit[2]={(unsigned char)gc->values.dashes,(unsigned char)gc->values.dashes};
        struct gv_arc_dash dash={.dash=gc->dash_count ? gc->dashes:implicit,
                                 .numInDashList=gc->dash_count ? (unsigned)gc->dash_count:2};
        unsigned char *repeated=NULL;
        if(dash.numInDashList%2) {
            repeated=malloc((size_t)dash.numInDashList*2);
            if(!repeated)success=false;
            else {
                memcpy(repeated,dash.dash,dash.numInDashList);
                memcpy(repeated+dash.numInDashList,dash.dash,dash.numInDashList);
                dash.dash=repeated;dash.numInDashList*=2;
            }
        }
        if(success) {
            uint32_t period=0;
            for(unsigned i=0;i<dash.numInDashList;++i)period+=dash.dash[i];
            unsigned offset=(uint16_t)gc->values.dash_offset%period,index=0;
            while(offset>=dash.dash[index])offset-=dash.dash[index++];
            gv_arc_dash_info info={.dashIndexInit=(int)index,.dashOffsetInit=(int)offset};
            struct gv_arc_point *odd=points+maximum*4-1,*odd_end=odd+1;
            success=gv_zero_arc_dash_points(&dash,&arc,&info,odd+1,maximum,&end,&odd);
            if(success) {
                for(struct gv_arc_point *point=points;point<end;++point)
                    zero_arc_plot(*point,foreground,mask,stride,width,height,bounds);
                if(gc->values.line_style==LineDoubleDash)
                    for(struct gv_arc_point *point=odd+1;point<odd_end;++point)
                        zero_arc_plot(*point,background,mask,stride,width,height,bounds);
            }
        }
        free(repeated);
    }
    free(storage);return success;
}
