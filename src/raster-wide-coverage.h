/* Bridge solid/dashed wide-line geometry to the staged raster scene. */
#ifndef GV_RASTER_WIDE_COVERAGE_H
#define GV_RASTER_WIDE_COVERAGE_H
#include "raster-wide-line.h"
static gv_wide_point wide_path_point(const void *data,int64_t index)
{
    const struct raster_path *path=data;
    if(path->shape==SHAPE_RECTANGLE){
        return (gv_wide_point){(int64_t)path->x+((index==1||index==2) ? path->width:0),
                               (int64_t)path->y+((index==2||index==3) ? path->height:0)};
    }
    return (gv_wide_point){path->points[index].x,path->points[index].y};
}
static bool wide_line_coverage(const struct raster_path *path,const struct local_gc *gc,
                               unsigned char *mask,size_t stride,unsigned width,unsigned height,unsigned bounds[4])
{
    gv_wide_gc options={.lineWidth=(uint16_t)gc->values.line_width,.lineStyle=gc->values.line_style,
        .fillStyle=gc->values.fill_style,.fgPixel=1,.bgPixel=0,.dashOffset=(uint16_t)gc->values.dash_offset,
        .capStyle=gc->values.cap_style==CapRound ? GV_WIDE_ROUND:
                  gc->values.cap_style==CapProjecting ? GV_WIDE_PROJECTING:
                  gc->values.cap_style==CapNotLast ? GV_WIDE_NOT_LAST:GV_WIDE_BUTT,
        .joinStyle=gc->values.join_style==JoinRound ? GV_WIDE_JOIN_ROUND:
                   gc->values.join_style==JoinBevel ? GV_WIDE_JOIN_BEVEL:GV_WIDE_JOIN_MITER};
    gv_wide_target target={.mask=mask,.stride=stride,.width=width,.height=height,.bounds=bounds};
    int mode=path->shape==SHAPE_RECTANGLE ? 0:path->mode;
    int64_t count=path->shape==SHAPE_RECTANGLE ? 5:path->count;
    if(options.lineStyle==GV_WIDE_SOLID)return gv_wide_polyline(&target,&options,mode,count,wide_path_point,path);
    unsigned dash_count=gc->dash_count ? gc->dash_count:1;
    options.numInDashList=dash_count*(dash_count%2 ? 2:1);
    unsigned char *dashes=malloc((size_t)options.numInDashList);
    uint32_t *prefix=malloc((size_t)(options.numInDashList+1)*sizeof(*prefix));
    if(!dashes||!prefix){free(dashes);free(prefix);return false;}
    prefix[0]=0;
    for(int64_t i=0;i<options.numInDashList;++i){
        dashes[i]=gc->dash_count ? gc->dashes[i%dash_count]:(unsigned char)gc->values.dashes;
        prefix[i+1]=prefix[i]+dashes[i];
    }
    options.dash=dashes;options.dashPrefix=prefix;
    target.ordered=true;
    target.foreground=raster_function(gc->values.function,0xcc,0xaa);
    target.background=raster_function(gc->values.function,0xf0,0xaa);
    bool result=gv_wide_dashed_polyline(&target,&options,mode,count,wide_path_point,path);
    free(dashes);free(prefix);return result;
}
#endif
