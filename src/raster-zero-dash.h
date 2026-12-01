/* Thin dashes advance along the original integer line's major axis. Prefix
 * search skips clipped distance without walking it or losing odd-list phase. */
struct zero_dashes {
    uint32_t *prefix,count,sum,period;
};
static void zero_dash_position(const struct zero_dashes *dashes,uint64_t phase,
                               unsigned *index,unsigned *remaining,bool *odd)
{
    phase%=dashes->period;
    bool second=phase>=dashes->sum;phase%=dashes->sum;
    unsigned left=0,right=dashes->count;
    while(left<right) {
        unsigned middle=left+(right-left)/2;
        if(dashes->prefix[middle+1]<=phase)left=middle+1;else right=middle;
    }
    *index=left;*remaining=dashes->prefix[left+1]-phase;*odd=(left&1)^second;
}
static void zero_dash_point(const struct local_gc *gc,unsigned char *mask,size_t stride,
                            unsigned width,unsigned height,int64_t x,int64_t y,bool odd,unsigned bounds[4])
{
    if(x<0||y<0||x>=width||y>=height||(odd&&gc->values.line_style==LineOnOffDash))return;
    unsigned char *value=mask+(size_t)y*stride+(size_t)x;
    /* Truth-table bits index (background,foreground,original), one bit each.
     * Composing in path order preserves mixed foreground/background crossings
     * for all16 Boolean operations, with one byte of staging per pixel. */
    *value=raster_function(gc->values.function,odd ? 0xf0:0xcc,*value);
    if((unsigned)x<bounds[0])bounds[0]=x;
    if((unsigned)y<bounds[1])bounds[1]=y;
    if((unsigned)x>=bounds[2])bounds[2]=x+1;
    if((unsigned)y>=bounds[3])bounds[3]=y+1;
}
static uint64_t zero_dash_segment(const struct zero_dashes *dashes,uint64_t phase,const struct local_gc *gc,
                                  unsigned char *mask,size_t stride,unsigned width,unsigned height,
                                  int64_t x1,int64_t y1,int64_t x2,int64_t y2,unsigned bounds[4])
{
    int sx=x2<x1 ? -1:1,sy=y2<y1 ? -1:1;
    int64_t dx=llabs(x2-x1),dy=llabs(y2-y1);
    bool y_major=dy>=dx;int64_t major=y_major ? dy:dx,minor=y_major ? dx:dy;
    if(!major)return phase;
    int sign=y_major ? sy:sx;
    int64_t origin=y_major ? y1:x1,limit=y_major ? height:width;
    int64_t first=sign>0 ? -origin:origin-limit+1;
    int64_t last=sign>0 ? limit-origin-1:origin;
    if(first<0)first=0;
    if(last>=major)last=major-1;
    if(first<=last) {
        unsigned index,remaining;bool odd;
        zero_dash_position(dashes,phase+first,&index,&remaining,&odd);
        for(int64_t step=first;step<=last;++step) {
            int64_t offset=(2*step*minor+major-(sign<0))/(2*major);
            zero_dash_point(gc,mask,stride,width,height,x1+sx*(y_major ? offset:step),
                            y1+sy*(y_major ? step:offset),odd,bounds);
            if(!--remaining) {
                index=(index+1)%dashes->count;
                remaining=dashes->prefix[index+1]-dashes->prefix[index];odd=!odd;
            }
        }
    }
    return (phase+major)%dashes->period;
}
static bool zero_dash_coverage(const struct raster_path *path,const struct local_gc *gc,
                               unsigned char *mask,size_t stride,unsigned width,unsigned height,unsigned bounds[4])
{
    bool rectangle=path->shape==SHAPE_RECTANGLE;
    int vertices=rectangle ? 5:path->count;
    if(vertices<2)return true;
    unsigned count=gc->dash_count ? gc->dash_count:1;
    struct zero_dashes dashes={.count=count,.prefix=malloc((size_t)(count+1)*sizeof(uint32_t))};
    if(!dashes.prefix)return false;
    dashes.prefix[0]=0;
    for(unsigned i=0;i<count;++i)dashes.prefix[i+1]=dashes.prefix[i]+
        (gc->dash_count ? gc->dashes[i]:(unsigned char)gc->values.dashes);
    dashes.sum=dashes.prefix[count];dashes.period=dashes.sum*(count%2 ? 2:1);
    uint64_t phase=(uint16_t)gc->values.dash_offset%dashes.period;
    int64_t x=rectangle ? path->x:path->points[0].x;
    int64_t y=rectangle ? path->y:path->points[0].y,first_x=x,first_y=y;
    if(rectangle&&(!path->width||!path->height)) {
        /* Resolve the closed path's outward/return sources before applying
         * one Boolean write. On/off gaps leave an earlier even dash intact;
         * double dashes retain the last source encountered at that pixel. */
        bool horizontal=path->width!=0;
        int64_t length=horizontal ? path->width:path->height;
        int64_t origin=horizontal ? x:y,limit=horizontal ? width:height;
        int64_t first=origin<0 ? -origin:0,last=limit-origin-1;
        if(last>length)last=length;
        if(length||gc->values.cap_style!=CapNotLast)for(int64_t step=first;step<=last;++step) {
            unsigned index,remaining;bool odd;
            zero_dash_position(&dashes,phase+step,&index,&remaining,&odd);
            if(step&&step<length) {
                bool returning;zero_dash_position(&dashes,phase+2*length-step,&index,&remaining,&returning);
                odd=gc->values.line_style==LineDoubleDash ? returning:odd&&returning;
            }
            zero_dash_point(gc,mask,stride,width,height,x+(horizontal ? step:0),
                            y+(horizontal ? 0:step),odd,bounds);
        }
        free(dashes.prefix);return true;
    }
    bool nonzero=false;
    for(int i=1;i<vertices;++i) {
        int64_t nx=rectangle ? first_x+((i==1||i==2) ? path->width:0):
                   path->points[i].x+(path->mode==CoordModePrevious ? x:0);
        int64_t ny=rectangle ? first_y+((i==2||i==3) ? path->height:0):
                   path->points[i].y+(path->mode==CoordModePrevious ? y:0);
        nonzero=nonzero||x!=nx||y!=ny;
        phase=zero_dash_segment(&dashes,phase,gc,mask,stride,width,height,x,y,nx,ny,bounds);x=nx;y=ny;
    }
    if(gc->values.cap_style!=CapNotLast&&(!nonzero||x!=first_x||y!=first_y)) {
        unsigned index,remaining;bool odd;zero_dash_position(&dashes,phase,&index,&remaining,&odd);
        zero_dash_point(gc,mask,stride,width,height,x,y,odd,bounds);
    }
    free(dashes.prefix);return true;
}
