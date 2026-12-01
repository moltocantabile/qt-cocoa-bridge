/************************************************************

Copyright 1989, 1998  The Open Group

Permission to use, copy, modify, distribute, and sell this software and its
documentation for any purpose is hereby granted without fee, provided that
the above copyright notice appear in all copies and that both that
copyright notice and this permission notice appear in supporting
documentation.

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
OPEN GROUP BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

Except as contained in this notice, the name of The Open Group shall not be
used in advertising or otherwise to promote the sale, use or other dealings
in this Software without prior written authorization from The Open Group.

Author:  Bob Scheifler, MIT X Consortium

********************************************************/


/* Adapted from Xorg mi/mifillarc.c/.h. Integer recurrence and edge
 * arithmetic is widened for the full CARD16 range. Geometry emits bounded
 * local spans; the caller owns clipping and pixel publication. */
#ifndef GV_RASTER_ARC_SPANS_H
#define GV_RASTER_ARC_SPANS_H
#include <X11/Xlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#define GV_FILL_FULLCIRCLE (360*64)
#define GV_FILL_QUADRANT (90*64)
#define GV_FILL_HALFCIRCLE (180*64)
#define GV_FILL_QUADRANT3 (270*64)
#define GV_FILL_SIN(angle) sin((double)(angle)*(3.14159265358979323846/11520.0))
#define GV_FILL_COS(angle) cos((double)(angle)*(3.14159265358979323846/11520.0))
struct gv_fill_arc_info {
    int64_t xorg,yorg,y,dx,dy,e,ym,yk,xm,xk;
};
struct gv_fill_arc_edge {
    int64_t x,stepx,deltax,e,dy,dx;
};
struct gv_fill_arc_slice {
    struct gv_fill_arc_edge edge1,edge2;
    int64_t min_top_y,max_top_y,min_bot_y,max_bot_y;
    bool edge1_top,edge2_top,flip_top,flip_bot;
};
typedef bool (*gv_fill_arc_emit)(void *,int64_t,int64_t,uint32_t);
struct gv_fill_arc_output {
    gv_fill_arc_emit emit;
    void *context;
    const XArc *arc;
    unsigned remaining;
};
static bool gv_fill_arc_empty(const XArc *arc)
{
    return !arc->angle2||!arc->width||!arc->height||(arc->width==1&&(arc->height&1));
}
static void
gv_fill_arc_setup(XArc * arc, struct gv_fill_arc_info * info)
{
    info->y = arc->height >> 1;
    info->dy = arc->height & 1;
    info->yorg = arc->y + info->y;
    info->dx = arc->width & 1;
    info->xorg = arc->x + (arc->width >> 1) + info->dx;
    info->dx = 1 - info->dx;
    if (arc->width == arc->height) {
        /* (2x - 2xorg)^2 = d^2 - (2y - 2yorg)^2 */
        /* even: xorg = yorg = 0   odd:  xorg = .5, yorg = -.5 */
        info->ym = 8;
        info->xm = 8;
        info->yk = info->y << 3;
        if (!info->dx) {
            info->xk = 0;
            info->e = -1;
        }
        else {
            info->y++;
            info->yk += 4;
            info->xk = -4;
            info->e = -(info->y << 3);
        }
    }
    else {
        /* h^2 * (2x - 2xorg)^2 = w^2 * h^2 - w^2 * (2y - 2yorg)^2 */
        /* even: xorg = yorg = 0   odd:  xorg = .5, yorg = -.5 */
        info->ym = (int64_t)arc->width * arc->width * 8;
        info->xm = (int64_t)arc->height * arc->height * 8;
        info->yk = info->y * info->ym;
        if (!info->dy)
            info->yk -= info->ym >> 1;
        if (!info->dx) {
            info->xk = 0;
            info->e = -(info->xm >> 3);
        }
        else {
            info->y++;
            info->yk += info->ym;
            info->xk = -(info->xm >> 1);
            info->e = info->xk - info->yk;
        }
    }
}

static void
gv_fill_arc_edge_setup(XArc * arc, struct gv_fill_arc_edge * edge, int64_t k, bool top, bool left)
{
    int64_t xady, y;

    y = arc->height >> 1;
    if (!(arc->width & 1))
        y++;
    if (!top) {
        y = -y;
        if (arc->height & 1)
            y--;
    }
    xady = k + y * edge->dx;
    if (xady <= 0)
        edge->x = -((-xady) / edge->dy + 1);
    else
        edge->x = (xady - 1) / edge->dy;
    edge->e = xady - edge->x * edge->dy;
    if ((top && (edge->dx < 0)) || (!top && (edge->dx > 0)))
        edge->e = edge->dy - edge->e + 1;
    if (left)
        edge->x++;
    edge->x += arc->x + (arc->width >> 1);
    if (edge->dx > 0) {
        edge->deltax = 1;
        edge->stepx = edge->dx / edge->dy;
        edge->dx = edge->dx % edge->dy;
    }
    else {
        edge->deltax = -1;
        edge->stepx = -((-edge->dx) / edge->dy);
        edge->dx = (-edge->dx) % edge->dy;
    }
    if (!top) {
        edge->deltax = -edge->deltax;
        edge->stepx = -edge->stepx;
    }
}

static void
gv_fill_arc_slope(int64_t angle, int64_t width, int64_t height, int64_t *dxp, int64_t *dyp,
                      double *d_dxp, double *d_dyp)
{
    int64_t dx, dy;
    double d_dx, d_dy, scale;
    bool negative_dx, negative_dy;

    switch (angle) {
    case 0:
        *dxp = -1;
        *dyp = 0;
        if (d_dxp) {
            *d_dxp = width / 2.0;
            *d_dyp = 0;
        }
        break;
    case GV_FILL_QUADRANT:
        *dxp = 0;
        *dyp = 1;
        if (d_dxp) {
            *d_dxp = 0;
            *d_dyp = -height / 2.0;
        }
        break;
    case GV_FILL_HALFCIRCLE:
        *dxp = 1;
        *dyp = 0;
        if (d_dxp) {
            *d_dxp = -width / 2.0;
            *d_dyp = 0;
        }
        break;
    case GV_FILL_QUADRANT3:
        *dxp = 0;
        *dyp = -1;
        if (d_dxp) {
            *d_dxp = 0;
            *d_dyp = height / 2.0;
        }
        break;
    default:
        d_dx = GV_FILL_COS(angle) * width;
        d_dy = GV_FILL_SIN(angle) * height;
        if (d_dxp) {
            *d_dxp = d_dx / 2.0;
            *d_dyp = -d_dy / 2.0;
        }
        negative_dx = false;
        if (d_dx < 0.0) {
            d_dx = -d_dx;
            negative_dx = true;
        }
        negative_dy = false;
        if (d_dy < 0.0) {
            d_dy = -d_dy;
            negative_dy = true;
        }
        scale = d_dx;
        if (d_dy > d_dx)
            scale = d_dy;
        dx = floor((d_dx * 32768) / scale + 0.5);
        if (negative_dx)
            dx = -dx;
        *dxp = dx;
        dy = floor((d_dy * 32768) / scale + 0.5);
        if (negative_dy)
            dy = -dy;
        *dyp = dy;
        break;
    }
}

static void
gv_fill_arc_pie_edge(XArc * arc, int64_t angle, struct gv_fill_arc_edge * edge, bool top, bool left)
{
    int64_t k;
    int64_t dx, dy;

    gv_fill_arc_slope(angle, arc->width, arc->height, &dx, &dy, 0, 0);

    if (dy == 0) {
        edge->x = left ? -65536 : 65536;
        edge->stepx = 0;
        edge->e = 0;
        edge->dx = -1;
        return;
    }
    if (dx == 0) {
        edge->x = arc->x + (arc->width >> 1);
        if (left && (arc->width & 1))
            edge->x++;
        else if (!left && !(arc->width & 1))
            edge->x--;
        edge->stepx = 0;
        edge->e = 0;
        edge->dx = -1;
        return;
    }
    if (dy < 0) {
        dx = -dx;
        dy = -dy;
    }
    k = (arc->height & 1) ? dx : 0;
    if (arc->width & 1)
        k += dy;
    edge->dx = dx * 2;
    edge->dy = dy * 2;
    gv_fill_arc_edge_setup(arc, edge, k, top, left);
}

static void
gv_fill_arc_slice_setup(XArc * arc, struct gv_fill_arc_slice * slice, int64_t arc_mode)
{
    int64_t angle1, angle2;

    angle1 = arc->angle1;
    if (arc->angle2 < 0) {
        angle2 = angle1;
        angle1 += arc->angle2;
    }
    else
        angle2 = angle1 + arc->angle2;
    while (angle1 < 0)
        angle1 += GV_FILL_FULLCIRCLE;
    while (angle1 >= GV_FILL_FULLCIRCLE)
        angle1 -= GV_FILL_FULLCIRCLE;
    while (angle2 < 0)
        angle2 += GV_FILL_FULLCIRCLE;
    while (angle2 >= GV_FILL_FULLCIRCLE)
        angle2 -= GV_FILL_FULLCIRCLE;
    slice->min_top_y = 0;
    slice->max_top_y = arc->height >> 1;
    slice->min_bot_y = 1 - (arc->height & 1);
    slice->max_bot_y = slice->max_top_y - 1;
    slice->flip_top = false;
    slice->flip_bot = false;
    if (arc_mode == ArcPieSlice) {
        slice->edge1_top = (angle1 < GV_FILL_HALFCIRCLE);
        slice->edge2_top = (angle2 <= GV_FILL_HALFCIRCLE);
        if ((angle2 == 0) || (angle1 == GV_FILL_HALFCIRCLE)) {
            if (angle2 ? slice->edge2_top : slice->edge1_top)
                slice->min_top_y = slice->min_bot_y;
            else
                slice->min_top_y = arc->height;
            slice->min_bot_y = 0;
        }
        else if ((angle1 == 0) || (angle2 == GV_FILL_HALFCIRCLE)) {
            slice->min_top_y = slice->min_bot_y;
            if (angle1 ? slice->edge1_top : slice->edge2_top)
                slice->min_bot_y = arc->height;
            else
                slice->min_bot_y = 0;
        }
        else if (slice->edge1_top == slice->edge2_top) {
            if (angle2 < angle1) {
                slice->flip_top = slice->edge1_top;
                slice->flip_bot = !slice->edge1_top;
            }
            else if (slice->edge1_top) {
                slice->min_top_y = 1;
                slice->min_bot_y = arc->height;
            }
            else {
                slice->min_bot_y = 0;
                slice->min_top_y = arc->height;
            }
        }
        gv_fill_arc_pie_edge(arc, angle1, &slice->edge1,
                     slice->edge1_top, !slice->edge1_top);
        gv_fill_arc_pie_edge(arc, angle2, &slice->edge2,
                     slice->edge2_top, slice->edge2_top);
    }
    else {
        double w2, h2, x1, y1, x2, y2, dx, dy, scale;
        int64_t signdx, signdy, y, k;
        bool isInt1 = true, isInt2 = true;

        w2 = (double) arc->width / 2.0;
        h2 = (double) arc->height / 2.0;
        if ((angle1 == 0) || (angle1 == GV_FILL_HALFCIRCLE)) {
            x1 = angle1 ? -w2 : w2;
            y1 = 0.0;
        }
        else if ((angle1 == GV_FILL_QUADRANT) || (angle1 == GV_FILL_QUADRANT3)) {
            x1 = 0.0;
            y1 = (angle1 == GV_FILL_QUADRANT) ? h2 : -h2;
        }
        else {
            isInt1 = false;
            x1 = GV_FILL_COS(angle1) * w2;
            y1 = GV_FILL_SIN(angle1) * h2;
        }
        if ((angle2 == 0) || (angle2 == GV_FILL_HALFCIRCLE)) {
            x2 = angle2 ? -w2 : w2;
            y2 = 0.0;
        }
        else if ((angle2 == GV_FILL_QUADRANT) || (angle2 == GV_FILL_QUADRANT3)) {
            x2 = 0.0;
            y2 = (angle2 == GV_FILL_QUADRANT) ? h2 : -h2;
        }
        else {
            isInt2 = false;
            x2 = GV_FILL_COS(angle2) * w2;
            y2 = GV_FILL_SIN(angle2) * h2;
        }
        dx = x2 - x1;
        dy = y2 - y1;
        if (arc->height & 1) {
            y1 -= 0.5;
            y2 -= 0.5;
        }
        if (arc->width & 1) {
            x1 += 0.5;
            x2 += 0.5;
        }
        if (dy < 0.0) {
            dy = -dy;
            signdy = -1;
        }
        else
            signdy = 1;
        if (dx < 0.0) {
            dx = -dx;
            signdx = -1;
        }
        else
            signdx = 1;
        if (isInt1 && isInt2) {
            slice->edge1.dx = dx * 2;
            slice->edge1.dy = dy * 2;
        }
        else {
            scale = (dx > dy) ? dx : dy;
            slice->edge1.dx = floor((dx * 32768) / scale + .5);
            slice->edge1.dy = floor((dy * 32768) / scale + .5);
        }
        if (!slice->edge1.dy) {
            if (signdx < 0) {
                y = floor(y1 + 1.0);
                if (y >= 0) {
                    slice->min_top_y = y;
                    slice->min_bot_y = arc->height;
                }
                else {
                    slice->max_bot_y = -y - (arc->height & 1);
                }
            }
            else {
                y = floor(y1);
                if (y >= 0)
                    slice->max_top_y = y;
                else {
                    slice->min_top_y = arc->height;
                    slice->min_bot_y = -y - (arc->height & 1);
                }
            }
            slice->edge1_top = true;
            slice->edge1.x = 65536;
            slice->edge1.stepx = 0;
            slice->edge1.e = 0;
            slice->edge1.dx = -1;
            slice->edge2 = slice->edge1;
            slice->edge2_top = false;
        }
        else if (!slice->edge1.dx) {
            if (signdy < 0)
                x1 -= 1.0;
            slice->edge1.x = ceil(x1);
            slice->edge1_top = signdy < 0;
            slice->edge1.x += arc->x + (arc->width >> 1);
            slice->edge1.stepx = 0;
            slice->edge1.e = 0;
            slice->edge1.dx = -1;
            slice->edge2_top = !slice->edge1_top;
            slice->edge2 = slice->edge1;
        }
        else {
            if (signdx < 0)
                slice->edge1.dx = -slice->edge1.dx;
            if (signdy < 0)
                slice->edge1.dx = -slice->edge1.dx;
            k = ceil(((x1 + x2) * slice->edge1.dy -
                      (y1 + y2) * slice->edge1.dx) / 2.0);
            slice->edge2.dx = slice->edge1.dx;
            slice->edge2.dy = slice->edge1.dy;
            slice->edge1_top = signdy < 0;
            slice->edge2_top = !slice->edge1_top;
            gv_fill_arc_edge_setup(arc, &slice->edge1, k,
                         slice->edge1_top, !slice->edge1_top);
            gv_fill_arc_edge_setup(arc, &slice->edge2, k,
                         slice->edge2_top, slice->edge2_top);
        }
    }
}

static void gv_fill_arc_edge_step(struct gv_fill_arc_edge *edge)
{
    edge->x-=edge->stepx;edge->e-=edge->dx;
    if(edge->e<=0){edge->x-=edge->deltax;edge->e+=edge->dy;}
}
static bool gv_fill_arc_span(struct gv_fill_arc_output *output,int64_t left,int64_t right,int64_t y)
{
    if(right<left)return true;
    const XArc *arc=output->arc;
    if(!output->remaining--||left<arc->x||right>=(int64_t)arc->x+arc->width||
       y<arc->y||y>=(int64_t)arc->y+arc->height)return false;
    return output->emit(output->context,left,y,(uint32_t)(right-left+1));
}
static bool gv_fill_arc_slice_spans(struct gv_fill_arc_output *output,int64_t base,int64_t width,
                                     int64_t left,int64_t right,int64_t y,bool flip)
{
    if(!flip)return gv_fill_arc_span(output,left,right,y);
    return gv_fill_arc_span(output,base,right,y)&&gv_fill_arc_span(output,left,base+width-1,y);
}
static bool gv_fill_arc_spans(const XArc *input,int arc_mode,gv_fill_arc_emit emit,void *context)
{
    if(!input||!emit||(arc_mode!=ArcChord&&arc_mode!=ArcPieSlice))return false;
    XArc arc=*input;if(gv_fill_arc_empty(&arc))return true;
    struct gv_fill_arc_info info;gv_fill_arc_setup(&arc,&info);
    int64_t x=0,y=info.y,e=info.e,xk=info.xk,xm=info.xm,yk=info.yk,ym=info.ym;
    int64_t dx=info.dx,dy=info.dy,xorg=info.xorg,yorg=info.yorg;
    bool full=arc.angle2>=GV_FILL_FULLCIRCLE||arc.angle2<=-GV_FILL_FULLCIRCLE;
    struct gv_fill_arc_slice slice={0};
    if(!full)gv_fill_arc_slice_setup(&arc,&slice,arc_mode);
    struct gv_fill_arc_output output={emit,context,&arc,(unsigned)arc.height*2+8};
    unsigned budget=(unsigned)arc.width+arc.height+32;
    while(y>0) {
        if(!budget--)return false;
        e+=yk;
        while(e>=0) {
            if(!budget--)return false;
            ++x;xk-=xm;e+=xk;
        }
        --y;yk-=ym;
        int64_t width=2*x+dx;if(e==xk&&width>1)--width;
        int64_t base=xorg-x;
        if(full) {
            if(!gv_fill_arc_span(&output,base,base+width-1,yorg-y))return false;
            if(y+dy&&(width>1||e!=xk))
                if(!gv_fill_arc_span(&output,base,base+width-1,yorg+y+dy))return false;
        } else {
            gv_fill_arc_edge_step(&slice.edge1);gv_fill_arc_edge_step(&slice.edge2);
            if(y>=slice.min_top_y&&y<=slice.max_top_y) {
                int64_t left=base,right=base+width-1;
                if(slice.edge1_top&&slice.edge1.x<right)right=slice.edge1.x;
                if(slice.edge2_top&&slice.edge2.x>left)left=slice.edge2.x;
                if(!gv_fill_arc_slice_spans(&output,base,width,left,right,yorg-y,slice.flip_top))return false;
            }
            if(y>=slice.min_bot_y&&y<=slice.max_bot_y) {
                int64_t left=base,right=base+width-1;
                if(!slice.edge1_top&&slice.edge1.x>left)left=slice.edge1.x;
                if(!slice.edge2_top&&slice.edge2.x<right)right=slice.edge2.x;
                if(!gv_fill_arc_slice_spans(&output,base,width,left,right,yorg+y+dy,slice.flip_bot))return false;
            }
        }
    }
    return true;
}
#undef GV_FILL_SIN
#undef GV_FILL_COS
#endif
