#ifndef GV_DIRECT_REGION_H
#define GV_DIRECT_REGION_H
#include <stdbool.h>
#include <stdint.h>
struct gv_box { int32_t x1,y1,x2,y2; };
struct gv_region;
enum { GV_REGION_LIMIT=65536 };
bool gv_region_available(void);
struct gv_region *gv_region_boxes(const struct gv_box *, unsigned count);
struct gv_region *gv_region_rect(int x,int y,unsigned width,unsigned height);
struct gv_region *gv_region_clone(const struct gv_region *);
struct gv_region *gv_region_combine(const struct gv_region *,const struct gv_region *,int operation);
bool gv_region_translate(struct gv_region *,int dx,int dy);
bool gv_region_contains(const struct gv_region *,int x,int y);
const struct gv_box *gv_region_rectangles(const struct gv_region *,unsigned *count);
struct gv_box gv_region_extents(const struct gv_region *);
void gv_region_free(struct gv_region *);
#endif
