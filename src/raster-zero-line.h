/* Zero-width solid paths use integer pixel coverage, independently of Cairo's
 * wide-line cap rules. The octant tie convention follows Xorg mi/miline.h's
 * default bias. Clipping selects steps on the original line, never new ends. */
static void zero_line_point(unsigned char *mask,size_t stride,unsigned width,unsigned height,
                            int64_t x,int64_t y,bool rectangle,unsigned bounds[4])
{
    if(x<0||y<0||x>=width||y>=height)return;
    unsigned char *value=mask+(size_t)y*stride+(size_t)x;
    *value=rectangle ? 1:*value==1 ? 2:1;
    if((unsigned)x<bounds[0])bounds[0]=x;
    if((unsigned)y<bounds[1])bounds[1]=y;
    if((unsigned)x>=bounds[2])bounds[2]=x+1;
    if((unsigned)y>=bounds[3])bounds[3]=y+1;
}

static void zero_line_segment(unsigned char *mask,size_t stride,unsigned width,unsigned height,
                              int64_t x1,int64_t y1,int64_t x2,int64_t y2,bool rectangle,unsigned bounds[4])
{
    int sx=x2<x1 ? -1:1,sy=y2<y1 ? -1:1;
    int64_t dx=llabs(x2-x1),dy=llabs(y2-y1);
    bool y_major=dy>=dx;
    int64_t major=y_major ? dy:dx,minor=y_major ? dx:dy;
    if(!major)return;
    int sign=y_major ? sy:sx;
    int64_t origin=y_major ? y1:x1,limit=y_major ? height:width;
    int64_t first=sign>0 ? -origin:origin-limit+1;
    int64_t last=sign>0 ? limit-origin-1:origin;
    if(first<0)first=0;
    if(last>=major)last=major-1; /* Intermediate endpoints belong to the next segment. */
    for(int64_t step=first;step<=last;++step) {
        /* Each delta is at most65535 (INT16 points/CARD16 rectangles).
         * Absolute CoordModePrevious positions remain in int64_t. */
        int64_t offset=(2*step*minor+major-(sign<0))/(2*major);
        int64_t x=x1+sx*(y_major ? offset:step);
        int64_t y=y1+sy*(y_major ? step:offset);
        zero_line_point(mask,stride,width,height,x,y,rectangle,bounds);
    }
}

static void zero_line_coverage(const struct raster_path *path,const struct local_gc *gc,
                               unsigned char *mask,size_t stride,unsigned width,unsigned height,unsigned bounds[4])
{
    bool rectangle=path->shape==SHAPE_RECTANGLE;
    int count=rectangle ? 5:path->count;
    if(count<2)return;
    int64_t first_x=rectangle ? (int16_t)path->x:path->points[0].x;
    int64_t first_y=rectangle ? (int16_t)path->y:path->points[0].y;
    int64_t x=first_x,y=first_y;
    bool nonzero=false;
    for(int i=1;i<count;++i) {
        int64_t next_x,next_y;
        if(rectangle) {
            next_x=first_x+((i==1||i==2) ? (uint16_t)path->width:0);
            next_y=first_y+((i==2||i==3) ? (uint16_t)path->height:0);
        } else if(path->mode==CoordModePrevious) {
            next_x=x+path->points[i].x;next_y=y+path->points[i].y;
        } else {next_x=path->points[i].x;next_y=path->points[i].y;}
        nonzero=nonzero||x!=next_x||y!=next_y;
        zero_line_segment(mask,stride,width,height,x,y,next_x,next_y,rectangle,bounds);
        x=next_x;y=next_y;
    }
    if(gc->values.cap_style!=CapNotLast&&
       (!nonzero||x!=first_x||y!=first_y))
        zero_line_point(mask,stride,width,height,x,y,rectangle,bounds);
}
