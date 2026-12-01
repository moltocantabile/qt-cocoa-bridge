/* Shared bounded wire validation and top-down cache updates. */
static bool background_patches_valid(const void *payload,size_t bytes,unsigned width,unsigned height,size_t *scratch)
{
    if(bytes<sizeof(uint32_t)||bytes>GV_DIRECT_TRANSFER_LIMIT)return false;
    uint32_t count;memcpy(&count,payload,sizeof(count));
    if(!count||count>GV_SHAPE_RECTANGLE_LIMIT)return false;
    size_t offset=sizeof(count)+(size_t)count*sizeof(struct gv_direct_box);if(offset>bytes)return false;
    const struct gv_direct_box *boxes=(const void *)((const unsigned char *)payload+sizeof(count));
    for(unsigned i=0;i<count;++i) {
        const struct gv_direct_box *b=boxes+i,*p=i ? b-1:b;
        if(b->x1<0||b->y1<0||b->x1>=b->x2||b->y1>=b->y2||b->x2>(int64_t)width||b->y2>(int64_t)height||
           (i&&(b->y1==p->y1 ? b->y2!=p->y2||b->x1<p->x2:b->y1<p->y2)))return false;
        uint64_t size=(uint64_t)(b->x2-b->x1)*(b->y2-b->y1)*4;
        if(size>bytes-offset)return false;offset+=size;if(size>*scratch)*scratch=size;
    }
    return offset==bytes;
}
static void background_patches_apply(unsigned char *pixels,size_t stride,const void *payload)
{
    uint32_t count;memcpy(&count,payload,sizeof(count));
    const struct gv_direct_box *boxes=(const void *)((const unsigned char *)payload+sizeof(count));
    const unsigned char *source=(const void *)(boxes+count);
    for(unsigned i=0;i<count;++i) {
        const struct gv_direct_box *b=boxes+i;size_t row=(size_t)(b->x2-b->x1)*4;
        for(int y=b->y1;y<b->y2;++y){memcpy(pixels+(size_t)y*stride+(size_t)b->x1*4,source,row);source+=row;}
    }
}
