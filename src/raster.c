/* Client-side Xlib drawing state for Qt's raster path. */
#define XLIB_ILLEGAL_ACCESS
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "guest.h"

struct local_gc {
    struct _XGC public;
    XGCValues values;
    XRectangle *rectangles;
    int rectangle_count;
    bool rectangle_clip;
    unsigned char *dashes;
    int dash_count;
    unsigned depth;
    struct local_gc *next;
};
static struct local_gc *contexts;
/* Public GC operations run under the recursive display request gate. */
static struct local_gc *find_gc(GC context)
{
    for (struct local_gc *gc=contexts;gc;gc=gc->next) if (&gc->public == context) return gc;
    return NULL;
}

static struct local_gc *drawing_gc(Display *display, Drawable drawable, GC context)
{
    unsigned depth=0;
    int error=gv_direct_drawable_depth(display,drawable,&depth);
    if (error) { gv_direct_xerror(display,error,drawable);return NULL; }
    struct local_gc *gc=find_gc(context);
    if (!gc) { gv_direct_xerror(display,BadGC,(XID)context);return NULL; }
    if (gc->depth != depth) { gv_direct_xerror(display,BadMatch,drawable);return NULL; }
    return gc;
}


int XChangeGC(Display *display, GC context, unsigned long mask, XGCValues *values)
{
    GV_XREQUEST(display,X_ChangeGC,false);
    (void) display;
    struct local_gc *gc = find_gc(context);
    if (!gc || (mask && !values))
        return gv_direct_xerror(display,gc ? BadValue:BadGC,(XID)context);
    if (mask & ~((1UL << (GCLastBit+1))-1)) return gv_direct_xerror(display,BadValue,mask);
    if (((mask & GCFunction) && (values->function < GXclear || values->function > GXset)) ||
        ((mask & GCFillStyle) && (values->fill_style < FillSolid || values->fill_style > FillOpaqueStippled)) ||
        ((mask & GCFillRule) && (values->fill_rule < EvenOddRule || values->fill_rule > WindingRule)) ||
        ((mask & GCLineStyle) && (values->line_style < LineSolid || values->line_style > LineDoubleDash)) ||
        ((mask & GCLineWidth) && values->line_width < 0) ||
        ((mask & GCCapStyle) && (values->cap_style < CapNotLast || values->cap_style > CapProjecting)) ||
        ((mask & GCJoinStyle) && (values->join_style < JoinMiter || values->join_style > JoinBevel)) ||
        ((mask & GCArcMode) && (values->arc_mode < ArcChord || values->arc_mode > ArcPieSlice)) ||
        ((mask & GCSubwindowMode) && (values->subwindow_mode < ClipByChildren || values->subwindow_mode > IncludeInferiors)) ||
        ((mask & GCGraphicsExposures) && values->graphics_exposures != False && values->graphics_exposures != True) ||
        ((mask & GCDashList) && !values->dashes) || ((mask & GCDashOffset) && values->dash_offset < 0))
        return gv_direct_xerror(display,BadValue,0);
    const unsigned long resources[] = {GCTile, GCStipple, GCClipMask};
    Pixmap previous[] = {gc->values.tile, gc->values.stipple, gc->values.clip_mask};
    Pixmap next[] = {values ? values->tile : 0, values ? values->stipple : 0, values ? values->clip_mask : 0};
    bool retained[3] = {false};
    for (unsigned i = 0; i < 3; ++i) {
        if (!(mask & resources[i]) || (i == 2 && !next[i])) continue;
        unsigned depth=0;
        int error=gv_direct_pixmap_depth(next[i],&depth);
        if (!error && depth != (i ? 1:gc->depth)) error=BadMatch;
        if (!error && next[i] != previous[i] && !gv_direct_retain_pixmap(next[i])) error=BadAlloc;
        if (error) {
            for (unsigned j = 0; j < i; ++j) if (retained[j]) gv_direct_release_pixmap(next[j]);
            return gv_direct_xerror(display,error,next[i]);
        }
        retained[i] = next[i] != previous[i];
    }
    if ((mask & GCFont) && values->font != gc->values.font && !gv_direct_retain_font(values->font)) {
        for (unsigned i = 0; i < 3; ++i) if (retained[i]) gv_direct_release_pixmap(next[i]);
        return gv_direct_xerror(display,BadFont,values->font);
    }
    for (unsigned i = 0; i < 3; ++i)
        if ((mask & resources[i]) && next[i] != previous[i]) gv_direct_release_pixmap(previous[i]);
#define COPY(field, flag) if (mask & (flag)) gc->values.field = values->field
    COPY(function, GCFunction);
    COPY(plane_mask, GCPlaneMask);
    COPY(foreground, GCForeground);
    COPY(background, GCBackground);
    COPY(line_width, GCLineWidth);
    COPY(line_style, GCLineStyle);
    COPY(cap_style, GCCapStyle);
    COPY(join_style, GCJoinStyle);
    COPY(fill_style, GCFillStyle);
    COPY(fill_rule, GCFillRule);
    COPY(arc_mode, GCArcMode);
    COPY(tile, GCTile);
    COPY(stipple, GCStipple);
    COPY(ts_x_origin, GCTileStipXOrigin);
    COPY(ts_y_origin, GCTileStipYOrigin);
    if ((mask & GCFont) && values->font != gc->values.font) {
        gv_direct_release_font(gc->values.font);
        gc->values.font = values->font;
    }
    COPY(subwindow_mode, GCSubwindowMode);
    COPY(graphics_exposures, GCGraphicsExposures);
    COPY(clip_x_origin, GCClipXOrigin);
    COPY(clip_y_origin, GCClipYOrigin);
    COPY(clip_mask, GCClipMask);
    COPY(dash_offset, GCDashOffset);
    COPY(dashes, GCDashList);
#undef COPY
    if (mask & GCDashList) { free(gc->dashes); gc->dashes = NULL; gc->dash_count = 0; }
    if (mask & GCClipMask) {
        free(gc->rectangles);
        gc->rectangles = NULL;
        gc->rectangle_count = 0;
        gc->rectangle_clip = false;
    }
    return 1;
}

GC XCreateGC(Display *display, Drawable drawable, unsigned long mask, XGCValues *values)
{
    GV_XREQUEST(display,X_CreateGC,false);
    unsigned depth=0;int error=gv_direct_drawable_depth(display,drawable,&depth);
    if (error) { gv_direct_xerror(display,error,drawable);return NULL; }
    struct local_gc *gc = calloc(1, sizeof(*gc));
    if (!gc) {
        gv_direct_xerror(display,BadAlloc,drawable);
        return NULL;
    }
    gc->public.gid=gv_direct_alloc_id(display);
    if(!gc->public.gid){free(gc);gv_direct_xerror(display,BadAlloc,drawable);return NULL;}
    gc->values.function = GXcopy;
    gc->values.plane_mask = AllPlanes;
    gc->values.background = 1;
    gc->values.graphics_exposures = True;
    gc->values.cap_style = CapButt;
    gc->values.arc_mode = ArcPieSlice;
    gc->values.dashes = 4;
    gc->depth=depth;gc->next=contexts;contexts=gc;
    if (!XChangeGC(display, &gc->public, mask, values)) {
        contexts=gc->next;
        free(gc);
        return NULL;
    }
    return &gc->public;
}

int XFreeGC(Display *display, GC context)
{
    GV_XREQUEST(display,X_FreeGC,false);
    (void) display;
    if (!context) return gv_direct_xerror(display,BadGC,0);
    {
        struct local_gc *gc = find_gc(context);
        if (!gc) return gv_direct_xerror(display,BadGC,(XID)context);
        struct local_gc **link=&contexts;while(*link != gc)link=&(*link)->next;*link=gc->next;
        gv_direct_release_font(gc->values.font);
        gv_direct_release_pixmap(gc->values.tile);
        gv_direct_release_pixmap(gc->values.stipple);
        gv_direct_release_pixmap(gc->values.clip_mask);
        free(gc->rectangles);
        free(gc->dashes);
    }
    free(context);
    return 1;
}

GContext XGContextFromGC(GC context)
{
    return context->gid;
}
Font gv_direct_gc_font(Display *display,XID id,bool *found)
{
    struct local_gc *gc=contexts;while(gc&&gc->public.gid!=id)gc=gc->next;
    *found=gc!=NULL;if(!gc)return None;
    if(!gc->values.font){
        Font font=XLoadFont(display,"fixed");
        if(!font)return None;
        bool set=XSetFont(display,&gc->public,font);XUnloadFont(display,font);
        if(!set)return None;
    }
    return gc->values.font;
}

int XSetForeground(Display *display, GC context, unsigned long pixel)
{
    XGCValues values = {.foreground = pixel};
    return XChangeGC(display, context, GCForeground, &values);
}

int XSetBackground(Display *display, GC context, unsigned long pixel)
{
    XGCValues values = {.background = pixel};
    return XChangeGC(display, context, GCBackground, &values);
}

int XSetGraphicsExposures(Display *display, GC context, Bool enabled)
{
    XGCValues values = {.graphics_exposures = enabled};
    return XChangeGC(display, context, GCGraphicsExposures, &values);
}

int XSetClipRectangles(Display *display, GC context, int x, int y, XRectangle *rectangles,
                       int length, int order)
{
    GV_XREQUEST(display,X_SetClipRectangles,false);
    (void) display;
    struct local_gc *gc=find_gc(context);
    if (!gc) return gv_direct_xerror(display,BadGC,(XID)context);
    if (length < 0 || (length && !rectangles) || order < Unsorted || order > YXBanded)
        return gv_direct_xerror(display,BadValue,order);
    if ((size_t)length > GV_DIRECT_TRANSFER_LIMIT/sizeof(XRectangle))
        return gv_direct_xerror(display,BadAlloc,0);
    XRectangle *copy = length ? malloc((size_t) length * sizeof(*copy)) : NULL;
    if (length && !copy)
        return gv_direct_xerror(display,BadAlloc,0);
    if (length)
        memcpy(copy, rectangles, (size_t) length * sizeof(*copy));
    free(gc->rectangles);
    gc->rectangles = copy;
    gc->rectangle_count = length;
    gc->rectangle_clip = true;
    gv_direct_release_pixmap(gc->values.clip_mask);
    gc->values.clip_mask = None;
    gc->values.clip_x_origin = (int16_t)x;
    gc->values.clip_y_origin = (int16_t)y;
    return 1;
}

int XSetClipMask(Display *display, GC context, Pixmap mask)
{
    XGCValues values = {.clip_mask = mask};
    return XChangeGC(display, context, GCClipMask, &values);
}

int XSetClipOrigin(Display *display, GC context, int x, int y)
{
    XGCValues values = {.clip_x_origin = x, .clip_y_origin = y};
    return XChangeGC(display, context, GCClipXOrigin | GCClipYOrigin, &values);
}

XImage *XCreateImage(Display *display, Visual *visual, unsigned depth, int format,
                    int offset, char *data, unsigned width, unsigned height,
                    int padding, int bytes_per_line)
{
    if (width > 16384 || height > 16384 || depth > 32 || depth == 0 || offset < 0 ||
        offset > 16384 || (padding != 8 && padding != 16 && padding != 32) ||
        bytes_per_line < 0 || (format != ZPixmap && format != XYPixmap && format != XYBitmap))
        return NULL;
    XImage *image = calloc(1, sizeof(*image));
    if (!image)
        return NULL;
    *image = (XImage){.width = (int) width, .height = (int) height, .xoffset = offset,
                       .format = format, .data = data, .byte_order = ImageByteOrder(display),
                       .bitmap_unit = BitmapUnit(display), .bitmap_bit_order = BitmapBitOrder(display),
                       .bitmap_pad = padding, .depth = (int) depth, .bytes_per_line = bytes_per_line,
                       .bits_per_pixel = format != ZPixmap ? 1 : depth == 1 ? 1 :
                                         depth <= 8 ? 8 : depth <= 16 ? 16 : 32,
                       .red_mask = visual ? visual->red_mask : 0,
                       .green_mask = visual ? visual->green_mask : 0,
                       .blue_mask = visual ? visual->blue_mask : 0};
    if (!XInitImage(image)) {
        free(image);
        return NULL;
    }
    return image;
}

static int destroy_shm_image(XImage *image)
{
    /* The caller owns both the shared storage and XShmSegmentInfo. */
    free(image);return 1;
}
XImage *XShmCreateImage(Display *display,Visual *visual,unsigned depth,int format,char *data,
                        XShmSegmentInfo *segment,unsigned width,unsigned height)
{
    /* This is a client image constructor, available even when MIT-SHM is not
     * negotiated. Match its format metadata while bounding image arithmetic. */
    int padding=0;
    for(int i=0;i<display->nformats;++i)if(display->pixmap_format[i].depth==(int)depth)
        padding=display->pixmap_format[i].scanline_pad;
    if(!padding)return NULL;
    XImage *image=XCreateImage(display,visual,depth,format,0,data,width,height,padding,0);
    if(image){image->obdata=(char *)segment;image->f.destroy_image=destroy_shm_image;}
    return image;
}

static bool publish_pixels(Drawable drawable, struct gv_direct_request request, const unsigned char *pixels)
{
    return gv_direct_publish_pixels(drawable,&request,pixels);
}

static bool put_image(Display *display, Drawable drawable, const struct local_gc *gc,
                      XImage *image, int64_t source_x, int64_t source_y, int64_t x, int64_t y,
                      unsigned width, unsigned height)
{
    struct gv_direct_request request = {.operation = GV_DIRECT_RASTER};
    if (!gv_direct_gl_drawable(display, drawable, &request))
        return false;
    int64_t left = x, top = y, right = left + width, bottom = top + height;
    if (left < 0)
        left = 0;
    if (top < 0)
        top = 0;
    if (right > request.width)
        right = request.width;
    if (bottom > request.height)
        bottom = request.height;
    if (right <= left || bottom <= top)
        return 1;
    int64_t start_x = source_x + (left - x), start_y = source_y + (top - y);
    if (start_x < 0 || start_y < 0 || start_x + right - left > image->width ||
        start_y + bottom - top > image->height)
        return false;
    request.pixel_x = (int32_t) left;
    request.pixel_y = (int32_t) top;
    request.pixel_width = (uint32_t) (right - left);
    request.pixel_height = (uint32_t) (bottom - top);
    size_t count = (size_t) request.pixel_width * request.pixel_height;
    if (count > GV_DIRECT_TRANSFER_LIMIT / 4)
        return false;
    size_t row_bytes = (size_t) request.pixel_width * 4;
    bool bgrx = request.window && image->format == ZPixmap && image->bits_per_pixel == 32 &&
        image->byte_order == LSBFirst && image->xoffset == 0 &&
        image->red_mask == 0xff0000 && image->green_mask == 0xff00 && image->blue_mask == 0xff &&
        image->bytes_per_line > 0 && (size_t) image->bytes_per_line >= (size_t) image->width * 4;
    const unsigned char *source = NULL;
    if (bgrx) {
        request.window_flags |= GV_DIRECT_RASTER_BGRX;
        source = (const unsigned char *) image->data +
            (size_t) start_y * (size_t) image->bytes_per_line + (size_t) start_x * 4;
        if (request.pixel_height == 1 || row_bytes == (size_t) image->bytes_per_line)
            return publish_pixels(drawable, request, source);
    }
    unsigned char *pixels = malloc(count * 4);
    if (!pixels)
        return 0;
    if (bgrx) {
        for (unsigned row = 0; row < request.pixel_height; ++row)
            memcpy(pixels + (size_t) row * row_bytes,
                   source + (size_t) row * (size_t) image->bytes_per_line, row_bytes);
    } else {
        for (unsigned row = 0; row < request.pixel_height; ++row) {
            for (unsigned col = 0; col < request.pixel_width; ++col) {
                unsigned long pixel = XGetPixel(image, (int) start_x + (int) col,
                                                (int) start_y + (int) row);
                if (image->depth == 1 && image->format == XYBitmap)
                    pixel = pixel ? gc->values.foreground : gc->values.background;
                size_t index = (size_t) row * row_bytes + (size_t) col * 4;
                pixels[index] = (unsigned char) (pixel >> 16);
                pixels[index + 1] = (unsigned char) (pixel >> 8);
                pixels[index + 2] = (unsigned char) pixel;
                pixels[index + 3] = gc->depth == 32 ? pixel >> 24 : 255;
            }
        }
    }
    bool success = publish_pixels(drawable, request, pixels);
    free(pixels);
    return success;
}

static int put_image_composite(Display *, Drawable, const struct local_gc *, XImage *,
                               int, int, int, int, unsigned, unsigned);

int XPutImage(Display *display, Drawable drawable, GC context, XImage *image, int source_x,
              int source_y, int x, int y, unsigned width, unsigned height)
{
    GV_XREQUEST(display,X_PutImage,false);
    struct local_gc *gc = drawing_gc(display,drawable,context);
    if (!gc) return 0;
    if (!image || !image->data || width > 16384 || height > 16384)
        return gv_direct_xerror(display,BadValue,0);
    if ((image->format == XYBitmap && image->depth != 1) ||
        (image->format != XYBitmap && image->depth != (int)gc->depth))
        return gv_direct_xerror(display,BadMatch,drawable);
    if (image->format != XYBitmap && image->format != XYPixmap && image->format != ZPixmap)
        return gv_direct_xerror(display,BadValue,image->format);
    if (source_x < 0 || source_y < 0 || (int64_t)source_x+width > image->width ||
        (int64_t)source_y+height > image->height) return gv_direct_xerror(display,BadValue,0);
    if(width&&height) {
        size_t planes=image->format==XYPixmap ? (unsigned)image->depth:1;
        if(image->height<0||image->bytes_per_line<=0||
           (size_t)image->height>SIZE_MAX/(size_t)image->bytes_per_line)
            return gv_direct_xerror(display,BadValue,0);
        size_t bytes=(size_t)image->height*(size_t)image->bytes_per_line;
        if(!planes||bytes>SIZE_MAX/planes||(uintptr_t)image->data>UINTPTR_MAX-bytes*planes)
            return gv_direct_xerror(display,BadValue,0);
    }
    if ((size_t)width * height > GV_DIRECT_TRANSFER_LIMIT / 4)
        return gv_direct_xerror(display,BadAlloc,drawable);
    if (gc->values.function != GXcopy || gc->values.clip_mask != None || gc->values.plane_mask != AllPlanes ||
        gv_direct_has_children(drawable)||gv_direct_shaped(drawable)||
        (gc->rectangle_clip && gc->rectangle_count>1))
        return put_image_composite(display, drawable, gc, image, source_x, source_y, x, y, width, height) ?
               1:gv_direct_xerror(display,BadAlloc,drawable);
    if (!gc->rectangle_clip)
        return put_image(display, drawable, gc, image, source_x, source_y, x, y, width, height) ?
               1:gv_direct_xerror(display,BadAlloc,drawable);
    for (int i = 0; i < gc->rectangle_count; ++i) {
        XRectangle rectangle = gc->rectangles[i];
        int64_t left = (int64_t) gc->values.clip_x_origin + rectangle.x;
        int64_t top = (int64_t) gc->values.clip_y_origin + rectangle.y;
        int64_t right = left + rectangle.width;
        int64_t bottom = top + rectangle.height;
        left = left > x ? left : x;
        top = top > y ? top : y;
        right = right < (int64_t) x + width ? right : (int64_t) x + width;
        bottom = bottom < (int64_t) y + height ? bottom : (int64_t) y + height;
        if (right > left && bottom > top &&
            !put_image(display, drawable, gc, image, source_x + (left - x),
                       source_y + (top - y), left, top, (unsigned) (right - left),
                       (unsigned) (bottom - top)))
            return gv_direct_xerror(display,BadAlloc,drawable);
    }
    return 1;
}

#define GC_SETTER(name, field, mask) \
int name(Display *display, GC context, int value) { \
    XGCValues values = {.field = value}; return XChangeGC(display, context, mask, &values); \
}
GC_SETTER(XSetFunction, function, GCFunction)
GC_SETTER(XSetFillStyle, fill_style, GCFillStyle)
GC_SETTER(XSetFillRule, fill_rule, GCFillRule)
GC_SETTER(XSetSubwindowMode, subwindow_mode, GCSubwindowMode)
GC_SETTER(XSetArcMode, arc_mode, GCArcMode)
#undef GC_SETTER

int XSetPlaneMask(Display *display, GC context, unsigned long planes)
{
    XGCValues values={.plane_mask=planes};return XChangeGC(display,context,GCPlaneMask,&values);
}
int XSetLineAttributes(Display *display, GC context, unsigned width, int style, int cap, int join)
{
    XGCValues values={.line_width=width,.line_style=style,.cap_style=cap,.join_style=join};
    return XChangeGC(display,context,GCLineWidth|GCLineStyle|GCCapStyle|GCJoinStyle,&values);
}
int XSetState(Display *display, GC context, unsigned long foreground, unsigned long background,
               int function, unsigned long planes)
{
    XGCValues values={.foreground=foreground,.background=background,.function=function,.plane_mask=planes};
    return XChangeGC(display,context,GCForeground|GCBackground|GCFunction|GCPlaneMask,&values);
}
Status XGetGCValues(Display *display, GC context, unsigned long mask, XGCValues *values)
{
    /* This is an Xlib client-side query, with no protocol request or error. */
    XLockDisplay(display);struct local_gc *gc=find_gc(context);
    bool valid=gc && values && !(mask & ~(((1UL<<(GCLastBit+1))-1) & ~(GCClipMask|GCDashList)));
    if(valid) {
        XGCValues result=gc->values;
        if(!result.tile)result.tile=~0UL;
        if(!result.stipple)result.stipple=~0UL;
        if(!result.font)result.font=~0UL;
#define GET(flag,field) if(mask & (flag))values->field=result.field
        GET(GCFunction,function);GET(GCPlaneMask,plane_mask);GET(GCForeground,foreground);GET(GCBackground,background);
        GET(GCLineWidth,line_width);GET(GCLineStyle,line_style);GET(GCCapStyle,cap_style);GET(GCJoinStyle,join_style);
        GET(GCFillStyle,fill_style);GET(GCFillRule,fill_rule);GET(GCArcMode,arc_mode);GET(GCTile,tile);GET(GCStipple,stipple);
        GET(GCTileStipXOrigin,ts_x_origin);GET(GCTileStipYOrigin,ts_y_origin);GET(GCFont,font);
        GET(GCSubwindowMode,subwindow_mode);GET(GCGraphicsExposures,graphics_exposures);
        GET(GCClipXOrigin,clip_x_origin);GET(GCClipYOrigin,clip_y_origin);GET(GCDashOffset,dash_offset);
#undef GET
    }
    XUnlockDisplay(display);return valid;
}

int XSetFont(Display *display, GC context, Font font)
{
    XGCValues values = {.font = font}; return XChangeGC(display, context, GCFont, &values);
}
int XSetTile(Display *display, GC context, Pixmap tile)
{
    XGCValues values = {.tile = tile}; return XChangeGC(display, context, GCTile, &values);
}
int XSetStipple(Display *display, GC context, Pixmap stipple)
{
    XGCValues values = {.stipple = stipple}; return XChangeGC(display, context, GCStipple, &values);
}
int XSetTSOrigin(Display *display, GC context, int x, int y)
{
    XGCValues values = {.ts_x_origin = x, .ts_y_origin = y};
    return XChangeGC(display, context, GCTileStipXOrigin | GCTileStipYOrigin, &values);
}
int XSetDashes(Display *display, GC context, int offset, const char *dashes, int count)
{
    GV_XREQUEST(display,X_SetDashes,false);
    (void)display;
    struct local_gc *gc = find_gc(context);
    if (!gc) return gv_direct_xerror(display,BadGC,(XID)context);
    if (!dashes || count <= 0 || count > 65535 || offset < 0)
        return gv_direct_xerror(display,BadValue,0);
    for (int i = 0; i < count; ++i)
        if (!dashes[i]) return gv_direct_xerror(display,BadValue,0);
    unsigned char *copy = malloc(count);
    if (!copy) return gv_direct_xerror(display,BadAlloc,0);
    memcpy(copy, dashes, count);
    free(gc->dashes); gc->dashes = copy; gc->dash_count = count;
    gc->values.dash_offset = offset;
    return 1;
}

/* Legacy drawing builds a monochrome coverage mask, then applies X's integer
 * raster operation, plane mask, clip and tile/stipple rules to real pixels. */
#include <math.h>
#include "raster-cairo.h"
static pthread_mutex_t raster_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t rgba_pixel(const unsigned char *p)
{
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}
static void pixel_rgba(unsigned char *p, uint32_t pixel, unsigned depth)
{
    p[0] = pixel >> 16; p[1] = pixel >> 8; p[2] = pixel;
    p[3] = depth == 32 ? pixel >> 24 : 255;
}
static uint32_t raster_function(int function, uint32_t source, uint32_t dest)
{
    switch (function) {
    case GXclear: return 0; case GXand: return source & dest;
    case GXandReverse: return source & ~dest; case GXcopy: return source;
    case GXandInverted: return ~source & dest; case GXnoop: return dest;
    case GXxor: return source ^ dest; case GXor: return source | dest;
    case GXnor: return ~(source | dest); case GXequiv: return ~(source ^ dest);
    case GXinvert: return ~dest; case GXorReverse: return source | ~dest;
    case GXcopyInverted: return ~source; case GXorInverted: return ~source | dest;
    case GXnand: return ~(source & dest); case GXset: return UINT32_MAX;
    default: return dest;
    }
}
static bool rectangle_contains(const struct local_gc *gc, int x, int y)
{
    if (!gc->rectangle_clip) return true;
    for (int i = 0; i < gc->rectangle_count; ++i) {
        const XRectangle *r = &gc->rectangles[i];
        int64_t left = (int64_t)r->x + gc->values.clip_x_origin;
        int64_t top = (int64_t)r->y + gc->values.clip_y_origin;
        if (x >= left && y >= top && x < left + r->width && y < top + r->height)
            return true;
    }
    return false;
}
static unsigned tiled_coordinate(int value, int origin, unsigned size)
{
    int64_t position = ((int64_t)value - origin) % size;
    return (unsigned)(position < 0 ? position + size : position);
}

static bool commit_raster(Display *display, Drawable drawable, unsigned width, unsigned height,
                           const unsigned char *pixels)
{
    struct gv_direct_request request = {.operation = GV_DIRECT_RASTER};
    if (!gv_direct_gl_drawable(display, drawable, &request) || request.width != width || request.height != height)
        return false;
    request.pixel_width = width;request.pixel_height = height;
    return publish_pixels(drawable,request,pixels);
}

static unsigned char *read_surface(Display *display, Drawable drawable,
                                   unsigned *width, unsigned *height, unsigned *depth)
{
    unsigned char *pixels=gv_direct_copy_drawable(drawable,width,height,depth);
    if (!pixels) return NULL;
    struct gv_direct_request request={0};
    if (!gv_direct_gl_drawable(display,drawable,&request)) { free(pixels); return NULL; }
    if (request.window) {
        request.operation=GV_DIRECT_GET_IMAGE;
        request.x=request.y=0; request.width=*width; request.height=*height;
        request.data_bytes=(size_t)*width * *height * 4;
        unsigned char *native=malloc(request.data_bytes);
        struct gv_direct_reply reply;
        if (!native || !gv_direct_read_pixels(request,native,&reply)) {
            free(pixels); free(native); return NULL;
        }
        if (reply.value) { free(pixels); pixels=native; } else free(native);
    }
    return pixels;
}

/* The same scene snapshot drives readback and IncludeInferiors drawing. Each
 * pixel has exactly one visible owner, so overlapping children never receive
 * the operation twice (especially important for XOR and plane masks). */
struct raster_scene {
    struct gv_drawable_layer *layers;
    size_t count;
    unsigned width, height, depth;
    unsigned char *pixels;
    uint32_t *owners;
    bool *dirty;
    int mode;
};
enum { SCENE_BORDER=1u<<31 };

static void close_scene(struct raster_scene *scene)
{
    for(size_t i=0;i<scene->count;++i){gv_region_free(scene->layers[i].bounding);gv_region_free(scene->layers[i].interior);}
    free(scene->layers); free(scene->pixels); free(scene->owners); free(scene->dirty);
    memset(scene,0,sizeof(*scene));
}

static bool open_scene(Display *display, Drawable drawable, int mode, struct raster_scene *scene)
{
    memset(scene,0,sizeof(*scene)); scene->mode=mode;
    scene->layers=gv_direct_drawable_layers(drawable,&scene->count);
    if (!scene->layers) return false;
    scene->pixels=read_surface(display,drawable,&scene->width,&scene->height,&scene->depth);
    scene->dirty=calloc(scene->count,sizeof(*scene->dirty));
    size_t size=(size_t)scene->width*scene->height;
    if (!scene->pixels || !scene->dirty) goto failure;
    if(scene->layers[0].bounding) {
        unsigned long border_pixel=0;unsigned char *tile=NULL;unsigned tw=0,th=0;
        if(!gv_direct_border(drawable,&border_pixel,&tile,&tw,&th))goto failure;
        for(unsigned y=0;y<scene->height;++y)for(unsigned x=0;x<scene->width;++x) {
            unsigned char *pixel=scene->pixels+((size_t)y*scene->width+x)*4;
            if(!gv_region_contains(scene->layers[0].bounding,x,y))memset(pixel,0,4);
            else if(!gv_region_contains(scene->layers[0].interior,x,y)) {
                if(tile)memcpy(pixel,tile+((size_t)(y%th)*tw+x%tw)*4,4);else pixel_rgba(pixel,border_pixel,scene->depth);
            }
        }
        free(tile);
    }
    if (scene->count == 1) return true;
    /* Account for both retained image and ownership map before allocating. */
    if (size > GV_DIRECT_TRANSFER_LIMIT/8 || scene->count>=SCENE_BORDER) goto failure;
    scene->owners=calloc(size,sizeof(*scene->owners));
    if (!scene->owners) goto failure;
    for (size_t i=1;i<scene->count;++i) {
        const struct gv_drawable_layer *layer=&scene->layers[i];
        unsigned w=0,h=0,d=0;
        unsigned char *pixels=mode == IncludeInferiors ? read_surface(display,layer->id,&w,&h,&d) : NULL;
        if (mode == IncludeInferiors && (!pixels || w != layer->width || h != layer->height)) { free(pixels); goto failure; }
        unsigned long border_pixel=0;unsigned char *tile=NULL;unsigned tw=0,th=0;
        if (mode == IncludeInferiors && (layer->border_width||layer->bounding) && !gv_direct_border(layer->id,&border_pixel,&tile,&tw,&th)) {
            free(pixels);goto failure;
        }
        for (int y=layer->top;y<layer->bottom;++y) for (int x=layer->left;x<layer->right;++x) {
            size_t at=(size_t)y*scene->width+x;
            int px=x-layer->x,py=y-layer->y;
            if(layer->bounding&&!gv_region_contains(layer->bounding,px,py))continue;
            bool border=layer->interior ? !gv_region_contains(layer->interior,px,py):
                px<0 || py<0 || px>=(int)layer->width || py>=(int)layer->height;
            scene->owners[at]=i | (border ? SCENE_BORDER:0);
            if (pixels && d == scene->depth) {
                if (!border) memcpy(scene->pixels+at*4,pixels+((size_t)py*w+px)*4,4);
                else if (tile) {
                    int tx=px%(int)tw,ty=py%(int)th;if (tx<0)tx+=tw;if(ty<0)ty+=th;
                    memcpy(scene->pixels+at*4,tile+((size_t)ty*tw+tx)*4,4);
                } else pixel_rgba(scene->pixels+at*4,border_pixel,d);
            }
        }
        free(pixels);free(tile);
    }
    return true;
failure:
    close_scene(scene); return false;
}

static bool touch_scene(struct raster_scene *scene, unsigned x, unsigned y)
{
    if(scene->layers[0].interior&&!gv_region_contains(scene->layers[0].interior,x,y))return false;
    size_t owner=scene->owners ? scene->owners[(size_t)y*scene->width+x] : 0;
    if (owner & SCENE_BORDER) return false;
    if ((owner && scene->mode == ClipByChildren) || scene->layers[owner].depth != scene->depth) return false;
    scene->dirty[owner]=true;
    return true;
}

static bool commit_scene(Display *display, struct raster_scene *scene)
{
    if (scene->count==1)
        return !scene->dirty[0] || commit_raster(display,scene->layers[0].id,scene->width,scene->height,scene->pixels);
    size_t count=0;
    for (size_t i=0;i<scene->count;++i) count+=scene->dirty[i];
    if (!count) return true;
    if (count>GV_DIRECT_SCENE_LIMIT) return false;
    struct gv_raster_update *updates=calloc(count,sizeof(*updates));
    if (!updates) return false;
    bool ok=false;size_t next=0,bytes=0;
    for (size_t i=0;i<scene->count;++i) {
        if (!scene->dirty[i]) continue;
        const struct gv_drawable_layer *layer=&scene->layers[i];
        size_t size=(size_t)layer->width*layer->height*4;
        if (size>GV_DIRECT_TRANSFER_LIMIT-bytes) goto done;
        bytes+=size;
        unsigned w=0,h=0,d=0;
        unsigned char *pixels=read_surface(display,layer->id,&w,&h,&d);
        if (!pixels || w != layer->width || h != layer->height) { free(pixels); goto done; }
        struct gv_raster_update *update=&updates[next++];
        update->id=layer->id;update->pixels=pixels;update->request.operation=GV_DIRECT_RASTER;
        if (!gv_direct_gl_drawable(display,layer->id,&update->request) ||
            update->request.width!=w || update->request.height!=h) goto done;
        update->request.pixel_width=w;update->request.pixel_height=h;
        /* Preserve the parent's own pixels under children. The composed scene
         * is a visible snapshot, not the parent's backing store. */
        for (int y=layer->top;y<layer->bottom;++y) for (int x=layer->left;x<layer->right;++x) {
            size_t at=(size_t)y*scene->width+x;
            if (scene->owners[at] == i)
                memcpy(pixels+((size_t)(y-layer->y)*w+x-layer->x)*4,scene->pixels+at*4,4);
        }
    }
    ok=gv_direct_publish_scene(updates,count);
done:
    for (size_t i=0;i<next;++i) free(updates[i].pixels);
    free(updates);return ok;
}

enum raster_coverage { RASTER_MASK,RASTER_COUNTED,RASTER_ORDERED };
static uint32_t ordered_raster_result(unsigned table,uint32_t foreground,uint32_t background,uint32_t original)
{
    uint32_t result=0;
    for(unsigned i=0;i<8;++i)if(table&(1u<<i))
        result|=(i&1 ? original:~original)&(i&2 ? foreground:~foreground)&(i&4 ? background:~background);
    return result;
}
static bool apply_counted_coverage(struct raster_scene *scene, const struct local_gc *gc,
                            const unsigned char *mask, size_t mask_stride, bool background, enum raster_coverage mode,
                            const unsigned bounds[4])
{
    unsigned width=scene->width, height=scene->height, depth=scene->depth;
    unsigned char *pixels=scene->pixels;
    unsigned clip_width = 0, clip_height = 0, clip_depth;
    unsigned tile_width = 0, tile_height = 0, tile_depth;
    unsigned char *clip = gc->values.clip_mask ?
        gv_direct_copy_drawable(gc->values.clip_mask, &clip_width, &clip_height, &clip_depth) : NULL;
    Pixmap tile_id = gc->values.fill_style == FillTiled ? gc->values.tile : gc->values.stipple;
    unsigned char *tile = tile_id && gc->values.fill_style != FillSolid ?
        gv_direct_copy_drawable(tile_id, &tile_width, &tile_height, &tile_depth) : NULL;
    if ((gc->values.clip_mask && !clip) || (tile_id && gc->values.fill_style != FillSolid && !tile)) {
        free(clip); free(tile); return false;
    }
    uint32_t planes = gc->values.plane_mask & (depth == 32 ? UINT32_MAX : (1u << depth) - 1);
    unsigned left=bounds ? bounds[0]:0,top=bounds ? bounds[1]:0;
    unsigned right=bounds ? bounds[2]:width,bottom=bounds ? bounds[3]:height;
    for (unsigned y = top; y < bottom; ++y) for (unsigned x = left; x < right; ++x) {
        unsigned coverage=mask[y * mask_stride + x];
        if ((mode==RASTER_ORDERED ? coverage==0xaa:!coverage) || !rectangle_contains(gc, x, y)) continue;
        if (clip) {
            int64_t cx = (int64_t)x - gc->values.clip_x_origin, cy = (int64_t)y - gc->values.clip_y_origin;
            if (cx < 0 || cy < 0 || cx >= clip_width || cy >= clip_height ||
                !(clip[((size_t)cy * clip_width + cx) * 4 + 2] & 1)) continue;
        }
        uint32_t source = background && (gc->values.fill_style==FillSolid || gc->values.fill_style==FillStippled) ? gc->values.background :
            gc->values.fill_style == FillTiled && !tile_id ? 0 : gc->values.foreground;
        if (tile) {
            unsigned tx = tiled_coordinate(x, gc->values.ts_x_origin, tile_width);
            unsigned ty = tiled_coordinate(y, gc->values.ts_y_origin, tile_height);
            uint32_t value = rgba_pixel(tile + ((size_t)ty * tile_width + tx) * 4);
            if (gc->values.fill_style == FillTiled) source = value;
            else if (!(value & 1)) {
                if (gc->values.fill_style == FillStippled) continue;
                source = gc->values.background;
            }
        }
        unsigned char *out = pixels + ((size_t)y * width + x) * 4;
        if (!touch_scene(scene,x,y)) continue;
        uint32_t original = rgba_pixel(out);
        uint32_t changed = raster_function(gc->values.function, source, original);
        /* With a fixed source, a Boolean pixel function is constant, identity
         * or inversion. Positive even/odd visit counts therefore suffice. */
        if (mode==RASTER_COUNTED && coverage == 2)
            changed = raster_function(gc->values.function, source, changed);
        if(mode==RASTER_ORDERED) {
            uint32_t odd_source=gc->values.fill_style==FillSolid||gc->values.fill_style==FillStippled ?
                gc->values.background:source;
            changed=ordered_raster_result(coverage,source,odd_source,original);
        }
        pixel_rgba(out, (original & ~planes) | (changed & planes), depth);
    }
    free(clip); free(tile);
    return true;
}
static bool apply_coverage(struct raster_scene *scene, const struct local_gc *gc,
                          const unsigned char *mask, size_t stride, bool background)
{ return apply_counted_coverage(scene,gc,mask,stride,background,RASTER_MASK,NULL); }

enum raster_shape { SHAPE_LINE, SHAPE_RECTANGLE, SHAPE_ARC, SHAPE_POLYGON };
struct raster_path {
    enum raster_shape shape;
    bool fill;
    int x, y, mode, angle1, angle2;
    unsigned width, height;
    const XPoint *points;
    int count;
};
#include "raster-zero-line.h"
#include "raster-zero-dash.h"
#include "raster-zero-arc.h"
#include "raster-fill-arc.h"
#include "raster-wide-coverage.h"
#include "raster-wide-arc-coverage.h"
static void cairo_collapsed_arc(cairo_t *cr,const struct raster_path *path)
{
    const struct gv_cairo_api *c=&raster_cairo;
    int extent=path->angle2;
    if(extent>360*64)extent=360*64;else if(extent< -360*64)extent=-360*64;
    double start=path->angle1/(90.0*64),end=start+extent/(90.0*64);
    double cx=path->x+path->width*.5+.5,cy=path->y+path->height*.5+.5;
    c->move_to(cr,cx+path->width*.5*cos(start*M_PI*.5),cy-path->height*.5*sin(start*M_PI*.5));
    /* Quarter-turn extrema split each monotone piece without a singular CTM.
     * Collapsed internal turns stay inside the axial extent; only the actual
     * arc endpoints receive the requested cap. */
    c->set_line_join(cr,CAIRO_LINE_JOIN_BEVEL);
    int step=extent<0 ? -1:1;
    double quarter=step>0 ? floor(start)+1:ceil(start)-1;
    for(;step>0 ? quarter<end:quarter>end;quarter+=step)
        c->line_to(cr,cx+path->width*.5*cos(quarter*M_PI*.5),cy-path->height*.5*sin(quarter*M_PI*.5));
    c->line_to(cr,cx+path->width*.5*cos(end*M_PI*.5),cy-path->height*.5*sin(end*M_PI*.5));
    if(abs(extent)==360*64)c->close_path(cr);
}
static void cairo_path(cairo_t *cr, const struct raster_path *path, const struct local_gc *gc)
{
    const struct gv_cairo_api *c = &raster_cairo;
    if (path->shape == SHAPE_RECTANGLE) {
        double offset = path->fill ? 0 : .5;
        c->rectangle(cr, path->x + offset, path->y + offset, path->width, path->height);
    } else if (path->shape == SHAPE_ARC) {
        if(!path->width||!path->height){cairo_collapsed_arc(cr,path);return;}
        double start = -path->angle1 * (M_PI / (180.0 * 64));
        int angle = path->angle2 > 360 * 64 ? 360 * 64 : path->angle2 < -360 * 64 ? -360 * 64 : path->angle2;
        c->save(cr); c->translate(cr, path->x + path->width * .5, path->y + path->height * .5);
        c->scale(cr, path->width * .5, path->height * .5);
        if (path->fill && gc->values.arc_mode == ArcPieSlice) c->move_to(cr, 0, 0);
        if (angle >= 0) c->arc_negative(cr, 0, 0, 1, start, start - angle * (M_PI / (180.0 * 64)));
        else c->arc(cr, 0, 0, 1, start, start - angle * (M_PI / (180.0 * 64)));
        if (path->fill) c->close_path(cr);
        c->restore(cr);
    } else if (path->count) {
        double x = path->points[0].x, y = path->points[0].y, offset = path->fill ? 0 : .5;
        c->move_to(cr, x + offset, y + offset);
        for (int i = 1; i < path->count; ++i) {
            if (path->mode == CoordModePrevious) { x += path->points[i].x; y += path->points[i].y; }
            else { x = path->points[i].x; y = path->points[i].y; }
            c->line_to(cr, x + offset, y + offset);
        }
        if (path->fill) c->close_path(cr);
    }
}

static bool raster_path_empty(const struct raster_path *path,const struct local_gc *gc)
{
    return (path->fill&&(path->shape==SHAPE_ARC||path->shape==SHAPE_RECTANGLE)&&(!path->width||!path->height))||
           (path->shape==SHAPE_ARC&&!path->width&&!path->height&&!(uint16_t)gc->values.line_width)||
           (path->shape==SHAPE_LINE&&path->count<2);
}
/* All paths in one request modify a private scene before its single commit. */
static bool rasterize_path(struct raster_scene *scene,const struct local_gc *gc,const struct raster_path *path)
{
    if(raster_path_empty(path,gc))return true;
    /* XGetGCValues exposes the client's cached value; drawing uses CARD16. */
    unsigned line_width=(uint16_t)gc->values.line_width;
    bool wide_line=!path->fill&&line_width&&
                   (path->shape==SHAPE_LINE||path->shape==SHAPE_RECTANGLE);
    bool wide_arc=!path->fill&&line_width&&path->shape==SHAPE_ARC;
    bool zero_line = !path->fill && !line_width && gc->values.line_style == LineSolid &&
                     (path->shape == SHAPE_LINE || path->shape == SHAPE_RECTANGLE);
    bool zero_dash = !path->fill && !line_width && gc->values.line_style != LineSolid &&
                     (path->shape == SHAPE_LINE || path->shape == SHAPE_RECTANGLE);
    bool zero_arc=!path->fill&&!line_width&&path->shape==SHAPE_ARC;
    bool ordered=zero_dash||zero_arc||((wide_line||wide_arc)&&gc->values.line_style!=LineSolid);
    bool fill_rectangle=path->fill&&path->shape==SHAPE_RECTANGLE;
    bool fill_arc=path->fill&&path->shape==SHAPE_ARC;
    if (!zero_line&&!ordered&&!fill_rectangle&&!fill_arc&&!wide_line&&!wide_arc) {
        pthread_once(&cairo_once, load_cairo);
        if (!cairo_ready) return false;
    }
    unsigned width=scene->width, height=scene->height;
    size_t stride = ((size_t)width + 3) & ~(size_t)3;
    unsigned char *mask = ordered ? malloc((size_t)height*stride):calloc(height, stride);
    if (!mask) return false;
    if(ordered)memset(mask,0xaa,(size_t)height*stride);
    if (zero_line||ordered||fill_rectangle||fill_arc||wide_line||wide_arc) {
        unsigned bounds[4]={width,height,0,0};
        bool prepared=true;
        if(fill_rectangle) {
            int64_t left=path->x,top=path->y,right=left+path->width,bottom=top+path->height;
            if(left<0)left=0;if(top<0)top=0;
            if(right>width)right=width;if(bottom>height)bottom=height;
            if(right>left&&bottom>top) {
                bounds[0]=left;bounds[1]=top;bounds[2]=right;bounds[3]=bottom;
                for(int64_t y=top;y<bottom;++y)memset(mask+(size_t)y*stride+left,255,right-left);
            }
        } else if(wide_line) {
            prepared=wide_line_coverage(path,gc,mask,stride,width,height,bounds);
        } else if(wide_arc) {
            prepared=wide_arc_coverage(path,gc,mask,stride,width,height,bounds);
        } else if(fill_arc) {
            prepared=fill_arc_coverage(path,gc,mask,stride,width,height,bounds);
        } else if(ordered) {
            prepared=zero_arc ? zero_arc_coverage(path,gc,mask,stride,width,height,bounds):
                               zero_dash_coverage(path,gc,mask,stride,width,height,bounds);
        } else zero_line_coverage(path,gc,mask,stride,width,height,bounds);
        bool empty=bounds[0]>=bounds[2];
        bool success=prepared&&(empty||apply_counted_coverage(scene,gc,mask,stride,false,
                                      ordered ? RASTER_ORDERED:fill_rectangle||fill_arc||wide_line||wide_arc ? RASTER_MASK:RASTER_COUNTED,bounds));
        free(mask);return success;
    }
    const struct gv_cairo_api *c = &raster_cairo;
    cairo_surface_t *surface = c->image_surface_create_for_data(mask, CAIRO_FORMAT_A8, width, height, stride);
    cairo_t *cr = c->create(surface);
    c->set_antialias(cr, CAIRO_ANTIALIAS_NONE); c->set_source_rgba(cr, 1, 1, 1, 1);
    c->set_line_width(cr, line_width ? line_width : 1);
    c->set_line_cap(cr, gc->values.cap_style == CapRound ? CAIRO_LINE_CAP_ROUND :
                       gc->values.cap_style == CapProjecting ? CAIRO_LINE_CAP_SQUARE : CAIRO_LINE_CAP_BUTT);
    c->set_line_join(cr, gc->values.join_style == JoinRound ? CAIRO_LINE_JOIN_ROUND :
                        gc->values.join_style == JoinBevel ? CAIRO_LINE_JOIN_BEVEL : CAIRO_LINE_JOIN_MITER);
    c->set_fill_rule(cr, gc->values.fill_rule == WindingRule ? CAIRO_FILL_RULE_WINDING : CAIRO_FILL_RULE_EVEN_ODD);
    double *dashes = NULL;
    bool dashed = !path->fill && gc->values.line_style != LineSolid;
    if (dashed) {
        int count = gc->dash_count ? gc->dash_count : 1;
        dashes = malloc((size_t)count * sizeof(*dashes));
        if (dashes) {
            for (int i = 0; i < count; ++i) dashes[i] = gc->dash_count ? gc->dashes[i] : (unsigned char)gc->values.dashes;
            c->set_dash(cr, dashes, count, gc->values.dash_offset);
        }
    }
    cairo_path(cr, path, gc);
    if (path->fill) c->fill(cr); else c->stroke(cr);
    c->surface_flush(surface);
    bool success = (!dashed || dashes) && c->status(cr) == CAIRO_STATUS_SUCCESS &&
                   c->surface_status(surface) == CAIRO_STATUS_SUCCESS;
    if (success && dashed && gc->values.line_style == LineDoubleDash) {
        unsigned char *foreground = malloc(stride * height);
        if (!foreground) success = false;
        else {
            memcpy(foreground, mask, stride * height); memset(mask, 0, stride * height);
            c->surface_mark_dirty(surface);
            c->set_dash(cr, NULL, 0, 0); cairo_path(cr, path, gc); c->stroke(cr); c->surface_flush(surface);
            for (size_t i = 0; i < stride * height; ++i) mask[i] = mask[i] && !foreground[i] ? 255 : 0;
            success = apply_coverage(scene, gc, mask, stride, true);
            memcpy(mask, foreground, stride * height); free(foreground);
        }
    }
    if (success) success = apply_coverage(scene, gc, mask, stride, false);
    free(dashes); c->destroy(cr); c->surface_destroy(surface); free(mask);
    return success;
}
static int draw_path(Display *display,Drawable drawable,GC context,const struct raster_path *path)
{
    struct local_gc *gc=drawing_gc(display,drawable,context);if(!gc)return 0;
    if(raster_path_empty(path,gc))return 1;
    pthread_mutex_lock(&raster_lock);struct raster_scene scene;
    bool success=open_scene(display,drawable,gc->values.subwindow_mode,&scene)&&
                 rasterize_path(&scene,gc,path)&&commit_scene(display,&scene);
    close_scene(&scene);pthread_mutex_unlock(&raster_lock);
    return success ? 1:gv_direct_xerror(display,BadAlloc,0);
}
static int draw_rectangles(Display *display,Drawable drawable,GC context,const XRectangle *rectangles,int count,bool fill)
{
    struct local_gc *gc=drawing_gc(display,drawable,context);if(!gc)return 0;
    if(!count)return 1;
    pthread_mutex_lock(&raster_lock);struct raster_scene scene;
    bool success=open_scene(display,drawable,gc->values.subwindow_mode,&scene);
    for(int i=0;i<count&&success;++i) {
        struct raster_path path={.shape=SHAPE_RECTANGLE,.fill=fill,.x=rectangles[i].x,.y=rectangles[i].y,
                                 .width=rectangles[i].width,.height=rectangles[i].height};
        success=rasterize_path(&scene,gc,&path);
    }
    if(success)success=commit_scene(display,&scene);
    close_scene(&scene);
    pthread_mutex_unlock(&raster_lock);
    return success ? 1:gv_direct_xerror(display,BadAlloc,0);
}

int XDrawLine(Display *display, Drawable drawable, GC gc, int x1, int y1, int x2, int y2)
{
    GV_XREQUEST(display,X_PolyLine,false);
    XPoint points[2] = {{x1,y1},{x2,y2}};
    return draw_path(display, drawable, gc, &(struct raster_path){.shape=SHAPE_LINE,.points=points,.count=2});
}
int XDrawLines(Display *display, Drawable drawable, GC gc, XPoint *points, int count, int mode)
{
    GV_XREQUEST(display,X_PolyLine,false);
    if(count<0||(mode!=CoordModeOrigin&&mode!=CoordModePrevious))return gv_direct_xerror(display,BadValue,mode);
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(*points))return gv_direct_xerror(display,BadAlloc,0);
    if(count&&(!points||(uintptr_t)points>UINTPTR_MAX-(size_t)count*sizeof(*points)))
        return gv_direct_xerror(display,BadValue,0);
    return count>=2 ? draw_path(display, drawable, gc, &(struct raster_path){.shape=SHAPE_LINE,.points=points,.count=count,.mode=mode}) :
                     drawing_gc(display,drawable,gc)!=NULL;
}
int XDrawSegments(Display *display,Drawable drawable,GC gc,XSegment *segments,int count)
{
    GV_XREQUEST(display,X_PolySegment,false);
    if(count<0)return gv_direct_xerror(display,BadValue,0);
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(*segments))return gv_direct_xerror(display,BadAlloc,0);
    if(count&&(!segments||(uintptr_t)segments>UINTPTR_MAX-(size_t)count*sizeof(*segments)))
        return gv_direct_xerror(display,BadValue,0);
    struct local_gc *local=drawing_gc(display,drawable,gc);if(!local)return 0;
    if(!count)return 1;
    pthread_mutex_lock(&raster_lock);struct raster_scene scene;
    bool success=open_scene(display,drawable,local->values.subwindow_mode,&scene);
    for(int i=0;i<count&&success;++i) {
        XPoint points[]={{segments[i].x1,segments[i].y1},{segments[i].x2,segments[i].y2}};
        success=rasterize_path(&scene,local,&(struct raster_path){.shape=SHAPE_LINE,.points=points,.count=2});
    }
    if(success)success=commit_scene(display,&scene);
    close_scene(&scene);pthread_mutex_unlock(&raster_lock);
    return success ? 1:gv_direct_xerror(display,BadAlloc,0);
}
int XDrawRectangle(Display *d, Drawable drawable, GC gc, int x, int y, unsigned w, unsigned h)
{
    GV_XREQUEST(d,X_PolyRectangle,false);
    return draw_path(d, drawable, gc, &(struct raster_path){.shape=SHAPE_RECTANGLE,
                     .x=(int16_t)x,.y=(int16_t)y,.width=(uint16_t)w,.height=(uint16_t)h});
}
int XFillRectangle(Display *d, Drawable drawable, GC gc, int x, int y, unsigned w, unsigned h)
{
    GV_XREQUEST(d,X_PolyFillRectangle,false);
    return draw_path(d, drawable, gc, &(struct raster_path){.shape=SHAPE_RECTANGLE,.fill=true,
                     .x=(int16_t)x,.y=(int16_t)y,.width=(uint16_t)w,.height=(uint16_t)h});
}
int XDrawRectangles(Display *d, Drawable drawable, GC gc, XRectangle *rectangles, int count)
{
    GV_XREQUEST(d,X_PolyRectangle,false);
    if(count<0)return gv_direct_xerror(d,BadValue,0);
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(*rectangles))return gv_direct_xerror(d,BadAlloc,0);
    if(count&&(!rectangles||(uintptr_t)rectangles>UINTPTR_MAX-(size_t)count*sizeof(*rectangles)))
        return gv_direct_xerror(d,BadValue,0);
    return draw_rectangles(d,drawable,gc,rectangles,count,false);
}
int XFillRectangles(Display *d, Drawable drawable, GC gc, XRectangle *rectangles, int count)
{
    GV_XREQUEST(d,X_PolyFillRectangle,false);
    if(count<0)return gv_direct_xerror(d,BadValue,0);
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(*rectangles))return gv_direct_xerror(d,BadAlloc,0);
    if(count&&(!rectangles||(uintptr_t)rectangles>UINTPTR_MAX-(size_t)count*sizeof(*rectangles)))
        return gv_direct_xerror(d,BadValue,0);
    return draw_rectangles(d,drawable,gc,rectangles,count,true);
}
int XDrawArc(Display *d, Drawable drawable, GC gc, int x, int y, unsigned w, unsigned h, int a1, int a2)
{
    GV_XREQUEST(d,X_PolyArc,false);
    return draw_path(d,drawable,gc,&(struct raster_path){.shape=SHAPE_ARC,.x=(int16_t)x,.y=(int16_t)y,
        .width=(uint16_t)w,.height=(uint16_t)h,.angle1=(int16_t)a1,.angle2=(int16_t)a2});
}
int XFillArc(Display *d, Drawable drawable, GC gc, int x, int y, unsigned w, unsigned h, int a1, int a2)
{
    GV_XREQUEST(d,X_PolyFillArc,false);
    return draw_path(d,drawable,gc,&(struct raster_path){.shape=SHAPE_ARC,.fill=true,.x=(int16_t)x,.y=(int16_t)y,
        .width=(uint16_t)w,.height=(uint16_t)h,.angle1=(int16_t)a1,.angle2=(int16_t)a2});
}
int XFillPolygon(Display *d, Drawable drawable, GC gc, XPoint *points, int count, int shape, int mode)
{
    GV_XREQUEST(d,X_FillPoly,false);
    if(shape<Complex||shape>Convex)return gv_direct_xerror(d,BadValue,shape);
    if(mode!=CoordModeOrigin&&mode!=CoordModePrevious)return gv_direct_xerror(d,BadValue,mode);
    if(count<0)return gv_direct_xerror(d,BadValue,0);
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(*points))return gv_direct_xerror(d,BadAlloc,0);
    if(count&&(!points||(uintptr_t)points>UINTPTR_MAX-(size_t)count*sizeof(*points)))
        return gv_direct_xerror(d,BadValue,0);
    if(!drawing_gc(d,drawable,gc))return 0;
    return count<3 ? 1:draw_path(d,drawable,gc,&(struct raster_path){.shape=SHAPE_POLYGON,.fill=true,.points=points,.count=count,.mode=mode});
}

XImage *XGetImage(Display *display, Drawable drawable, int x, int y, unsigned width,
                  unsigned height, unsigned long plane_mask, int format)
{
    GV_XREQUEST(display,X_GetImage,true);
    unsigned drawable_depth=0;
    int error=gv_direct_drawable_depth(display,drawable,&drawable_depth);
    if (error) { gv_direct_xerror(display,error,drawable);return NULL; }
    if (!width || !height || (format != ZPixmap && format != XYPixmap)) {
        gv_direct_xerror(display,BadValue,format);return NULL;
    }
    struct raster_scene scene;
    if (!open_scene(display,drawable,IncludeInferiors,&scene)) return NULL;
    unsigned source_width=scene.width, source_height=scene.height, depth=scene.depth;
    unsigned char *pixels=scene.pixels;
    int border=scene.layers[0].border_width;
    if (x < -border || y < -border || (int64_t)x+width > (int64_t)source_width+border ||
        (int64_t)y+height > (int64_t)source_height+border) {
          close_scene(&scene);gv_direct_xerror(display,BadMatch,drawable); return NULL;
    }
    unsigned long border_pixel=0;unsigned char *tile=NULL;unsigned tw=0,th=0;
    if ((x<0 || y<0 || (int64_t)x+width>source_width || (int64_t)y+height>source_height) &&
        !gv_direct_border(drawable,&border_pixel,&tile,&tw,&th)) { close_scene(&scene);return NULL; }
    uint32_t planes = plane_mask & (depth == 32 ? UINT32_MAX : (1u << depth) - 1);
    unsigned result_depth = format == XYPixmap ? (unsigned)__builtin_popcount(planes) : depth;
    XImage *image = result_depth ? XCreateImage(display, DefaultVisual(display, DefaultScreen(display)),
        result_depth, format, 0, NULL, width, height, 32, 0) : NULL;
    if (image) {
        size_t size = (size_t)image->bytes_per_line * height * (format == XYPixmap ? result_depth : 1);
        if (size > GV_DIRECT_TRANSFER_LIMIT || !(image->data = calloc(1, size))) {
            XDestroyImage(image); image = NULL;
        }
    }
    if (image) for (unsigned row = 0; row < height; ++row) for (unsigned col = 0; col < width; ++col) {
        int px=x+(int)col,py=y+(int)row;
        uint32_t pixel;
        if (scene.layers[0].bounding && !gv_region_contains(scene.layers[0].bounding,px,py))
            pixel=0;
        else if (px>=0 && py>=0 && px<(int)source_width && py<(int)source_height)
            pixel=rgba_pixel(pixels+((size_t)py*source_width+px)*4);
        else if (tile) {
            int tx=px%(int)tw,ty=py%(int)th;if(tx<0)tx+=tw;if(ty<0)ty+=th;
            pixel=rgba_pixel(tile+((size_t)ty*tw+tx)*4);
        } else pixel=border_pixel;
        pixel &= planes;
        if (format == XYPixmap) {
            uint32_t packed = 0; unsigned output = 0;
            for (unsigned bit = 0; bit < depth; ++bit)
                if (planes & (1u << bit)) { if (pixel & (1u << bit)) packed |= 1u << output; ++output; }
            pixel = packed;
        }
        XPutPixel(image, col, row, pixel);
    }
    close_scene(&scene);
    free(tile);
    return image;
}

static int put_image_composite(Display *display, Drawable drawable, const struct local_gc *gc,
                                XImage *image, int source_x, int source_y, int x, int y,
                                unsigned requested_width, unsigned requested_height)
{
    if (source_x < 0 || source_y < 0 || (uint64_t)source_x + requested_width > (unsigned)image->width ||
        (uint64_t)source_y + requested_height > (unsigned)image->height) return 0;
    pthread_mutex_lock(&raster_lock);
    struct raster_scene scene;
    bool opened=open_scene(display,drawable,gc->values.subwindow_mode,&scene);
    unsigned width=scene.width, height=scene.height, depth=scene.depth, cw=0, ch=0, cd;
    unsigned char *pixels=scene.pixels;
    unsigned char *clip = gc->values.clip_mask ? gv_direct_copy_drawable(gc->values.clip_mask, &cw, &ch, &cd) : NULL;
    if (!opened || (gc->values.clip_mask && !clip)) {
        close_scene(&scene); free(clip); pthread_mutex_unlock(&raster_lock); return 0;
    }
    uint32_t planes = gc->values.plane_mask & (depth == 32 ? UINT32_MAX : (1u << depth) - 1);
    int64_t left = x < 0 ? 0 : x, top = y < 0 ? 0 : y;
    int64_t right = (int64_t)x + requested_width, bottom = (int64_t)y + requested_height;
    if (right > width) right = width;
    if (bottom > height) bottom = height;
    for (int64_t py = top; py < bottom; ++py) for (int64_t px = left; px < right; ++px) {
        if (!rectangle_contains(gc, px, py)) continue;
        if (clip) {
            int64_t cx = px - gc->values.clip_x_origin, cy = py - gc->values.clip_y_origin;
            if (cx < 0 || cy < 0 || cx >= cw || cy >= ch || !(clip[((size_t)cy * cw + cx) * 4 + 2] & 1)) continue;
        }
        if (!touch_scene(&scene,px,py)) continue;
        uint32_t source = XGetPixel(image, source_x + px - x, source_y + py - y);
        if (image->format == XYBitmap) source = source ? gc->values.foreground : gc->values.background;
        unsigned char *out = pixels + ((size_t)py * width + px) * 4;
        uint32_t original = rgba_pixel(out), changed = raster_function(gc->values.function, source, original);
        pixel_rgba(out, (original & ~planes) | (changed & planes), depth);
    }
    bool result = commit_scene(display,&scene);
    close_scene(&scene); free(clip); pthread_mutex_unlock(&raster_lock);
    return result;
}

/* Horizontal bands are merged vertically before events are queued. This bounds
 * pathological clipped regions without partially committing a failed copy. */
struct exposure_region { XRectangle *rectangles; size_t count, capacity; };
static bool exposure_runs(struct exposure_region *region, const unsigned char *missing,
                           unsigned width, unsigned height)
{
    size_t slots=(size_t)width/2+1;
    size_t *bands=malloc(slots*2*sizeof(*bands));
    if(!bands)return false;
    size_t *previous=bands,*current=bands+slots,previous_count=0;
    bool success=true;
    for (unsigned y=0;y<height && success;++y) {
        size_t scan=0,count=0;
        for (unsigned x=0;x<width;) {
            if (!missing[(size_t)y*width+x]) { ++x;continue; }
            unsigned left=x;while(x<width && missing[(size_t)y*width+x]) ++x;
            while(scan<previous_count && region->rectangles[previous[scan]].x<(int)left) ++scan;
            if (scan<previous_count && region->rectangles[previous[scan]].x==(int)left &&
                region->rectangles[previous[scan]].width==x-left) {
                size_t index=previous[scan];++region->rectangles[index].height;current[count++]=index;
            } else {
                if (region->count==region->capacity) {
                    size_t capacity=region->capacity ? region->capacity*2:64;
                    if (capacity>65536) {success=false;break;}
                    XRectangle *next=realloc(region->rectangles,capacity*sizeof(*next));
                    if(!next){success=false;break;}region->rectangles=next;region->capacity=capacity;
                }
                current[count++]=region->count;
                region->rectangles[region->count++]=(XRectangle){left,y,x-left,1};
            }
        }
        size_t *swap=previous;previous=current;current=swap;previous_count=count;
    }
    free(bands);return success;
}

int XCopyArea(Display *display, Drawable source, Drawable destination, GC context,
               int source_x, int source_y, unsigned width, unsigned height, int dest_x, int dest_y)
{
    GV_XREQUEST(display,X_CopyArea,false);
    struct local_gc *gc = drawing_gc(display,destination,context);
    if (!gc) return 0;
    unsigned depth=0;int error=gv_direct_drawable_depth(display,source,&depth);
    if (error || depth != gc->depth) return gv_direct_xerror(display,error ? error:BadMatch,source);
    source_x=(int16_t)source_x;source_y=(int16_t)source_y;
    dest_x=(int16_t)dest_x;dest_y=(int16_t)dest_y;
    width=(uint16_t)width;height=(uint16_t)height;
    struct raster_scene src={0},dest={0};struct exposure_region exposed={0};
    struct gv_event_batch notifications={0};
    unsigned cw=0,ch=0,cd=0,tw=0,th=0,td=0;unsigned char *clip=NULL,*tile=NULL,*missing=NULL;
    Pixmap background_tile=None;unsigned long background=0;int origin_x=0,origin_y=0;
    pthread_mutex_lock(&raster_lock);
    bool result=open_scene(display,source,gc->values.subwindow_mode,&src) &&
        open_scene(display,destination,gc->values.subwindow_mode,&dest);
    if (!result) goto done;
    if (gc->values.clip_mask && !(clip=gv_direct_copy_drawable(gc->values.clip_mask,&cw,&ch,&cd))) {result=false;goto done;}
    bool has_background=gv_direct_window_background(destination,&background,&background_tile,&origin_x,&origin_y);
    if (background_tile && !(tile=gv_direct_copy_drawable(background_tile,&tw,&th,&td))) {result=false;goto done;}
    if(gc->values.graphics_exposures && !(missing=calloc(dest.width,dest.height))) {result=false;goto done;}
    uint32_t planes=gc->values.plane_mask & (depth==32 ? UINT32_MAX:(1u<<depth)-1);
    int64_t left=dest_x<0 ? 0:dest_x,top=dest_y<0 ? 0:dest_y;
    int64_t right=(int64_t)dest_x+width,bottom=(int64_t)dest_y+height;
    if(right>dest.width)right=dest.width;if(bottom>dest.height)bottom=dest.height;
    for(int64_t y=top;y<bottom;++y)for(int64_t x=left;x<right;++x) {
        if(!rectangle_contains(gc,x,y))continue;
        if(clip) {
            int64_t cx=x-gc->values.clip_x_origin,cy=y-gc->values.clip_y_origin;
            if(cx<0||cy<0||cx>=cw||cy>=ch||!(clip[((size_t)cy*cw+cx)*4+2]&1))continue;
        }
        if(!touch_scene(&dest,x,y))continue;
        int64_t sx=(int64_t)source_x+x-dest_x,sy=(int64_t)source_y+y-dest_y;
        bool available=sx>=0&&sy>=0&&sx<src.width&&sy<src.height;
        if(available&&src.layers[0].interior)available=gv_region_contains(src.layers[0].interior,sx,sy);
        if(available && src.owners && gc->values.subwindow_mode==ClipByChildren)
            available=src.owners[(size_t)sy*src.width+sx]==0;
        unsigned char *out=dest.pixels+((size_t)y*dest.width+x)*4;
        if(available) {
            uint32_t from=rgba_pixel(src.pixels+((size_t)sy*src.width+sx)*4),original=rgba_pixel(out);
            pixel_rgba(out,(original&~planes)|(raster_function(gc->values.function,from,original)&planes),depth);
        } else {
            if(missing)missing[(size_t)y*dest.width+x]=1;
            if(has_background) {
                uint32_t value=tile ? rgba_pixel(tile+((size_t)tiled_coordinate(y,origin_y,th)*tw+
                    tiled_coordinate(x,origin_x,tw))*4):background;
                pixel_rgba(out,value,depth);
            }
        }
    }
    if(missing && !exposure_runs(&exposed,missing,dest.width,dest.height)) {result=false;goto done;}
    if(gc->values.graphics_exposures) {
        if(!gv_direct_event_batch_begin(&notifications)){result=false;goto done;}
        bool prepared=true;
        if(!exposed.count) {
            XEvent event={.xnoexpose={.type=NoExpose,.display=display,.drawable=destination,.major_code=X_CopyArea}};
            prepared=gv_direct_post_event(display,&event);
        } else for(size_t i=0;i<exposed.count&&prepared;++i) {
            XRectangle r=exposed.rectangles[i];
            XEvent event={.xgraphicsexpose={.type=GraphicsExpose,.display=display,.drawable=destination,
                .x=r.x,.y=r.y,.width=r.width,.height=r.height,.count=exposed.count-i-1,.major_code=X_CopyArea}};
            prepared=gv_direct_post_event(display,&event);
        }
        bool sealed=gv_direct_event_batch_seal(&notifications);
        if(!prepared||!sealed){result=false;goto done;}
    }
    result=commit_scene(display,&dest);
done:
    close_scene(&src);close_scene(&dest);free(clip);free(tile);free(missing);
    gv_direct_release_pixmap(background_tile);pthread_mutex_unlock(&raster_lock);
    if(result)gv_direct_event_batch_commit(&notifications);else gv_direct_event_batch_discard(&notifications);
    free(exposed.rectangles);
    return result ? 1:gv_direct_xerror(display,BadAlloc,destination);
}

int XDrawPoints(Display *display, Drawable drawable, GC context, XPoint *points, int count, int mode)
{
    GV_XREQUEST(display,X_PolyPoint,false);
    struct local_gc *gc = drawing_gc(display,drawable,context);
    if (!gc) return 0;
    if (count < 0 || (mode != CoordModeOrigin && mode != CoordModePrevious))
        return gv_direct_xerror(display,BadValue,mode);
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(*points))return gv_direct_xerror(display,BadAlloc,0);
    if(count&&(!points||(uintptr_t)points>UINTPTR_MAX-(size_t)count*sizeof(*points)))
        return gv_direct_xerror(display,BadValue,0);
    if (!count) return 1;
    pthread_mutex_lock(&raster_lock);
    struct raster_scene scene;
    bool opened=open_scene(display,drawable,gc->values.subwindow_mode,&scene);
    unsigned width=scene.width, height=scene.height, depth=scene.depth, cw=0, ch=0, cd;
    unsigned char *pixels=scene.pixels;
    unsigned char *clip = gc->values.clip_mask ? gv_direct_copy_drawable(gc->values.clip_mask, &cw, &ch, &cd) : NULL;
    if (!opened || (gc->values.clip_mask && !clip)) {
        close_scene(&scene); free(clip); pthread_mutex_unlock(&raster_lock); return gv_direct_xerror(display,BadAlloc,0);
    }
    uint32_t planes = gc->values.plane_mask & (depth == 32 ? UINT32_MAX : (1u << depth) - 1);
    int64_t x = 0, y = 0;
    for (int i = 0; i < count; ++i) {
        if (mode == CoordModePrevious) { x += points[i].x; y += points[i].y; }
        else { x = points[i].x; y = points[i].y; }
        if (x < 0 || y < 0 || x >= width || y >= height || !rectangle_contains(gc, x, y)) continue;
        if (clip) {
            int64_t cx = x - gc->values.clip_x_origin, cy = y - gc->values.clip_y_origin;
            if (cx < 0 || cy < 0 || cx >= cw || cy >= ch || !(clip[((size_t)cy * cw + cx) * 4 + 2] & 1)) continue;
        }
        if (!touch_scene(&scene,x,y)) continue;
        unsigned char *out = pixels + ((size_t)y * width + x) * 4;
        uint32_t original = rgba_pixel(out), changed = raster_function(gc->values.function, gc->values.foreground, original);
        pixel_rgba(out, (original & ~planes) | (changed & planes), depth);
    }
    bool result = commit_scene(display,&scene);
    close_scene(&scene); free(clip); pthread_mutex_unlock(&raster_lock);
    return result ? 1:gv_direct_xerror(display,BadAlloc,0);
}
int XDrawPoint(Display *display, Drawable drawable, GC context, int x, int y)
{
    XPoint point = {x,y}; return XDrawPoints(display,drawable,context,&point,1,CoordModeOrigin);
}

int XDrawString16(Display *display, Drawable drawable, GC context, int x, int y,
                   const XChar2b *text, int count)
{
    GV_XREQUEST(display,X_PolyText16,false);
    struct local_gc *gc = drawing_gc(display,drawable,context);
    if (!gc) return 0;
    if (count < 0) return gv_direct_xerror(display,BadValue,count);
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(*text))return gv_direct_xerror(display,BadAlloc,0);
    if(count&&(!text||(uintptr_t)text>UINTPTR_MAX-(size_t)count*sizeof(*text)))
        return gv_direct_xerror(display,BadValue,0);
    if (!count) return 1;
    x=(int16_t)x;y=(int16_t)y;
    if (!gc->values.font) {
        Font font = XLoadFont(display, "fixed");
        if (!font || !XSetFont(display,context,font)) return 0;
        XUnloadFont(display,font);
    }
    pthread_mutex_lock(&raster_lock);
    struct raster_scene scene;
    bool opened=open_scene(display,drawable,gc->values.subwindow_mode,&scene);
    unsigned width=scene.width, height=scene.height;
    unsigned char *mask = opened ? calloc(width, height) : NULL;
    if (!mask) { close_scene(&scene); pthread_mutex_unlock(&raster_lock); return gv_direct_xerror(display,BadAlloc,drawable); }
    int64_t pen = x;
    bool result=true;
    for (int i = 0; i < count; ++i) {
        unsigned codepoint = ((unsigned)text[i].byte1 << 8) | text[i].byte2;
        struct gv_font_glyph glyph;
        enum gv_font_glyph_status status=gv_direct_font_glyph(gc->values.font,codepoint,&glyph);
        if(status==GV_GLYPH_MISSING)status=gv_direct_font_glyph(gc->values.font,'?',&glyph);
        if(status==GV_GLYPH_FAILED){result=false;break;}
        if(status==GV_GLYPH_MISSING)continue;
        for (unsigned row = 0; row < glyph.height; ++row) for (unsigned col = 0; col < glyph.width; ++col) {
            int64_t px = pen + glyph.left + col, py = (int64_t)y - glyph.top + row;
            if (px >= 0 && py >= 0 && px < width && py < height &&
                (glyph.bitmap[row * glyph.pitch + col / 8] & (0x80 >> (col % 8))))
                mask[(size_t)py * width + px] = 255;
        }
        pen += glyph.advance; free(glyph.bitmap);
    }
    result = result && apply_coverage(&scene,gc,mask,width,false) && commit_scene(display,&scene);
    close_scene(&scene); free(mask); pthread_mutex_unlock(&raster_lock);
    return result ? 1:gv_direct_xerror(display,BadAlloc,drawable);
}

int XClearArea(Display *display, Window window, int x, int y, unsigned width, unsigned height, Bool exposures)
{
    GV_XREQUEST(display,X_ClearArea,false);
    XWindowAttributes attributes;
    if (!XGetWindowAttributes(display,window,&attributes)) return 0;
    if (attributes.class != InputOutput) return gv_direct_xerror(display,BadMatch,window);
    if (!width) width = x < attributes.width ? attributes.width - x : 0;
    if (!height) height = y < attributes.height ? attributes.height - y : 0;
    unsigned long background = 0; Pixmap tile = None; int origin_x, origin_y;
    bool present = gv_direct_window_background(window,&background,&tile,&origin_x,&origin_y);
    if (present && width && height) {
        struct local_gc gc={.values={.function=GXcopy,.plane_mask=AllPlanes,
            .foreground=background,.fill_style=tile ? FillTiled : FillSolid,
            .tile=tile,.ts_x_origin=origin_x,.ts_y_origin=origin_y,.graphics_exposures=False}};
        /* Mapping/clearing a rectangular background needs no path renderer.
         * Keep Cairo lazy; Qt maps windows long before legacy plot drawing. */
        pthread_mutex_lock(&raster_lock);
        struct raster_scene scene;
        bool opened=open_scene(display,window,ClipByChildren,&scene);
        unsigned char *coverage=opened ? calloc(scene.width,scene.height) : NULL;
        int result=coverage != NULL;
        if (coverage) {
            int64_t left=x<0 ? 0:x, top=y<0 ? 0:y, right=(int64_t)x+width, bottom=(int64_t)y+height;
            if (right>scene.width) right=scene.width; if (bottom>scene.height) bottom=scene.height;
            if (right>left) for (int64_t row=top;row<bottom;++row)
                memset(coverage+(size_t)row*scene.width+left,255,right-left);
            result=apply_coverage(&scene,&gc,coverage,scene.width,false) && commit_scene(display,&scene);
        }
        free(coverage);close_scene(&scene);pthread_mutex_unlock(&raster_lock);
        gv_direct_release_pixmap(tile); tile=None;
        if (!result) return 0;
    }
    if (present) gv_direct_release_pixmap(tile);
    if (exposures && (attributes.all_event_masks & ExposureMask) && width && height) {
        int64_t left = x < 0 ? 0 : x, top = y < 0 ? 0 : y;
        int64_t right = (int64_t)x + width, bottom = (int64_t)y + height;
        if (right > attributes.width) right = attributes.width;
        if (bottom > attributes.height) bottom = attributes.height;
        if (right > left && bottom > top) {
            XEvent event = {.xexpose={.type=Expose,.display=display,.window=window,
                .x=left,.y=top,.width=right-left,.height=bottom-top}};
            gv_direct_post_window_event(window,ExposureMask,&event);
        }
    }
    return 1;
}
int XClearWindow(Display *display, Window window)
{
    return XClearArea(display,window,0,0,0,0,False);
}

#include "render-picture.h"

bool gv_direct_raster_resource(XID id)
{
    for(struct local_gc *gc=contexts;gc;gc=gc->next)if(gc->public.gid==id)return true;
    return find_picture(id)!=NULL||*glyph_name_link(id)!=NULL;
}
void gv_direct_drop_raster(Display *display,struct gv_resource_range range)
{
    for(;;){struct local_gc *gc=contexts;
        while(gc&&!gv_id_owned(gc->public.gid,range))gc=gc->next;
        if(!gc)break;XFreeGC(display,&gc->public);}
    for(;;){struct render_glyph_name *name=glyph_names;
        while(name&&!gv_id_owned(name->id,range))name=name->next;
        if(!name)break;XRenderFreeGlyphSet(display,name->id);}
    gv_direct_render_prune();
    for(;;){struct render_picture *picture=render_pictures;
        while(picture&&(picture->deleted||!gv_id_owned(picture->id,range)))picture=picture->next;
        if(!picture)break;XRenderFreePicture(display,picture->id);}
}
