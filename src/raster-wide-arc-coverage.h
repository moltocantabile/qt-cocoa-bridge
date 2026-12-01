/* Native single wide-arc adapter; patterns and Boolean writes stay in raster.c. */
#ifndef GV_RASTER_WIDE_ARC_COVERAGE_H
#define GV_RASTER_WIDE_ARC_COVERAGE_H
#include "raster-wide-arc.h"
static bool wide_arc_coverage(const struct raster_path *path,const struct local_gc *gc,
    unsigned char *mask,size_t stride,unsigned width,unsigned height,unsigned bounds[4])
{
    gv_wide_gc options={.lineWidth=(uint16_t)gc->values.line_width,.lineStyle=gc->values.line_style,
        .fillStyle=gc->values.fill_style,.capStyle=gc->values.cap_style,.joinStyle=gc->values.join_style,
        .fgPixel=1,.bgPixel=0,.dashOffset=(uint16_t)gc->values.dash_offset};
    int64_t grow=options.lineWidth;
    if((int64_t)path->x+path->width+grow<0||(int64_t)path->y+path->height+grow<0||
       (int64_t)path->x-grow>width||(int64_t)path->y-grow>height)return true;
    gv_wide_target target={.mask=mask,.stride=stride,.width=width,.height=height,.bounds=bounds,
        .ordered=options.lineStyle!=GV_WIDE_SOLID,
        .foreground=raster_function(gc->values.function,0xcc,0xaa),
        .background=raster_function(gc->values.function,0xf0,0xaa)};
    unsigned char *dashes=NULL;uint32_t *prefix=NULL;
    if(options.lineStyle!=GV_WIDE_SOLID){
        unsigned count=gc->dash_count ? gc->dash_count:1;
        options.numInDashList=count*(count%2 ? 2:1);
        dashes=malloc((size_t)options.numInDashList);
        prefix=malloc((size_t)(options.numInDashList+1)*sizeof(*prefix));
        if(!dashes||!prefix){free(dashes);free(prefix);return false;}
        prefix[0]=0;
        for(int64_t i=0;i<options.numInDashList;++i){
            dashes[i]=gc->dash_count ? gc->dashes[i%count]:(unsigned char)gc->values.dashes;
            prefix[i+1]=prefix[i]+dashes[i];
        }
        options.dash=dashes;options.dashPrefix=prefix;
    }
    gv_warc_arc arc={path->x,path->y,path->width,path->height,path->angle1,path->angle2};
    bool result=gv_warc_single(&target,&options,arc);free(dashes);free(prefix);return result;
}
#endif
