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

/* Derived from:
 * "Algorithm for drawing ellipses or hyperbolae with a digital plotter"
 * by M. L. V. Pitteway
 * The Computer Journal, November 1967, Volume 10, Number 3, pp. 282-289
 */

#ifndef GV_RASTER_ARC_POINTS_H
#define GV_RASTER_ARC_POINTS_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <math.h>
#include <X11/Xlib.h>
/* Adapted from Xorg mi/mizerarc.c and mizerarc.h (upstream copies and URLs in
 * build/reference/xserver-arcs). Recurrences use64-bit arithmetic and points
 * use32-bit coordinates, covering the complete CARD16 dimension range without
 * Xorg's800-pixel arithmetic fallback. Every output store is capacity checked.
 * This module computes points only; the native scene owns clipping and pixels. */
struct gv_arc_point { int32_t x,y; };
typedef struct gv_arc_point *gv_arc_point_ptr;
struct gv_arc_point_mask { int x,y,mask; };
struct gv_zero_arc_info {
    int64_t x,y,k1,k3,a,b,d,dx,dy,alpha,beta;
    int xorg,yorg,xorgo,yorgo,w,h,initialMask;
    struct gv_arc_point_mask start,altstart,end,altend;
    int firstx,firsty,startAngle,endAngle;
};
struct gv_arc_dash { const unsigned char *dash; unsigned numInDashList; };
#define GV_ARC_SETUP() \
    x = info.x; \
    y = info.y; \
    k1 = info.k1; \
    k3 = info.k3; \
    a = info.a; \
    b = info.b; \
    d = info.d; \
    dx = info.dx; \
    dy = info.dy

#define GV_ARC_OCTANT_SHIFT(clause) \
    if (a < 0) \
    { \
	if (y == info.h) \
	{ \
	    d = -1; \
	    a = b = k1 = 0; \
	} \
	else \
	{ \
	    dx = (k1 * 2) - k3; \
	    k1 = dx - k1; \
	    k3 = -k3; \
	    b = b + a - (k1 >> 1); \
	    d = b + ((-a) >> 1) - d + (k3 >> 3); \
	    if (dx < 0) \
		a = -((-dx) >> 1) - a; \
	    else \
		a = (dx >> 1) - a; \
	    dx = 0; \
	    dy = 1; \
	    clause \
	} \
    }

#define GV_ARC_STEP(move1,move2) \
    b -= k1; \
    if (d < 0) \
    { \
	x += dx; \
	y += dy; \
	a += k1; \
	d += b; \
	move1 \
    } \
    else \
    { \
	x++; \
	y++; \
	a += k3; \
	d -= a; \
	move2 \
    }

#define GV_ARC_CIRCLE_STEP(clause) \
    b -= k1; \
    x++; \
    if (d < 0) \
    { \
	a += k1; \
	d += b; \
    } \
    else \
    { \
	y++; \
	a += k3; \
	d -= a; \
	clause \
    }

#define GV_ARC_FULLCIRCLE (360 * 64)
#define GV_ARC_OCTANT (45 * 64)
#define GV_ARC_QUADRANT (90 * 64)
#define GV_ARC_HALFCIRCLE (180 * 64)
#define GV_ARC_QUADRANT3 (270 * 64)

#ifndef M_PI
#define M_PI	3.14159265358979323846
#endif

#define GV_ARC_SIN(d)	((d) == 0 ? 0.0 : ((d) == GV_ARC_QUADRANT ? 1.0 : \
		 ((d) == GV_ARC_HALFCIRCLE ? 0.0 : \
		 ((d) == GV_ARC_QUADRANT3 ? -1.0 : sin((double)d*(M_PI/11520.0))))))

#define GV_ARC_COS(d)	((d) == 0 ? 1.0 : ((d) == GV_ARC_QUADRANT ? 0.0 : \
		 ((d) == GV_ARC_HALFCIRCLE ? -1.0 : \
		 ((d) == GV_ARC_QUADRANT3 ? 0.0 : cos((double)d*(M_PI/11520.0))))))

#define GV_ARC_EPSILON45 64

typedef struct {
    int skipStart;
    int haveStart;
    struct gv_arc_point startPt;
    int haveLast;
    int skipLast;
    struct gv_arc_point endPt;
    int dashIndex;
    int dashOffset;
    int dashIndexInit;
    int dashOffsetInit;
} gv_arc_dash_info;

static const struct gv_arc_point_mask gv_arc_outside = { 65536, 65536, 0 };

/*
 * (x - l)^2 / (W/2)^2  + (y + H/2)^2 / (H/2)^2 = 1
 *
 * where l is either 0 or .5
 *
 * alpha = 4(W^2)
 * beta = 4(H^2)
 * gamma = 0
 * u = 2(W^2)H
 * v = 4(H^2)l
 * k = -4(H^2)(l^2)
 *
 */

static bool
gv_zero_arc_setup(XArc * arc, struct gv_zero_arc_info * info, bool ok360)
{
    int l;
    int angle1, angle2;
    int startseg, endseg;
    int startAngle, endAngle;
    int i, overlap;
    struct gv_arc_point_mask start, end;

    l = arc->width & 1;
    if (arc->width == arc->height) {
        info->alpha = 4;
        info->beta = 4;
        info->k1 = -8;
        info->k3 = -16;
        info->b = 12;
        info->a = (arc->width << 2) - 12;
        info->d = 17 - (arc->width << 1);
        if (l) {
            info->b -= 4;
            info->a += 4;
            info->d -= 7;
        }
    }
    else if (!arc->width || !arc->height) {
        info->alpha = 0;
        info->beta = 0;
        info->k1 = 0;
        info->k3 = 0;
        info->a = -(int) arc->height;
        info->b = 0;
        info->d = -1;
    }
    else {
        /* initial conditions */
        info->alpha = (int64_t)arc->width * arc->width * 4;
        info->beta = (int64_t)arc->height * arc->height * 4;
        info->k1 = info->beta * 2;
        info->k3 = info->k1 + (info->alpha * 2);
        info->b = l ? 0 : -info->beta;
        info->a = info->alpha * arc->height;
        info->d = info->b - (info->a >> 1) - (info->alpha >> 2);
        if (l)
            info->d -= info->beta >> 2;
        info->a -= info->b;
        /* take first step, d < 0 always */
        info->b -= info->k1;
        info->a += info->k1;
        info->d += info->b;
        /* octant change, b < 0 always */
        info->k1 = -info->k1;
        info->k3 = -info->k3;
        info->b = -info->b;
        info->d = info->b - info->a - info->d;
        info->a = info->a - (info->b * 2);
    }
    info->dx = 1;
    info->dy = 0;
    info->w = (arc->width + 1) >> 1;
    info->h = arc->height >> 1;
    info->xorg = arc->x + (arc->width >> 1);
    info->yorg = arc->y;
    info->xorgo = info->xorg + l;
    info->yorgo = info->yorg + arc->height;
    if (!arc->width) {
        if (!arc->height) {
            info->x = 0;
            info->y = 0;
            info->initialMask = 0;
            info->startAngle = 0;
            info->endAngle = 0;
            info->start = gv_arc_outside;
            info->end = gv_arc_outside;
            return false;
        }
        info->x = 0;
        info->y = 1;
    }
    else {
        info->x = 1;
        info->y = 0;
    }
    angle1 = arc->angle1;
    angle2 = arc->angle2;
    if ((angle1 == 0) && (angle2 >= GV_ARC_FULLCIRCLE)) {
        startAngle = 0;
        endAngle = 0;
    }
    else {
        if (angle2 > GV_ARC_FULLCIRCLE)
            angle2 = GV_ARC_FULLCIRCLE;
        else if (angle2 < -GV_ARC_FULLCIRCLE)
            angle2 = -GV_ARC_FULLCIRCLE;
        if (angle2 < 0) {
            startAngle = angle1 + angle2;
            endAngle = angle1;
        }
        else {
            startAngle = angle1;
            endAngle = angle1 + angle2;
        }
        if (startAngle < 0)
            startAngle = GV_ARC_FULLCIRCLE - (-startAngle) % GV_ARC_FULLCIRCLE;
        if (startAngle >= GV_ARC_FULLCIRCLE)
            startAngle = startAngle % GV_ARC_FULLCIRCLE;
        if (endAngle < 0)
            endAngle = GV_ARC_FULLCIRCLE - (-endAngle) % GV_ARC_FULLCIRCLE;
        if (endAngle >= GV_ARC_FULLCIRCLE)
            endAngle = endAngle % GV_ARC_FULLCIRCLE;
    }
    info->startAngle = startAngle;
    info->endAngle = endAngle;
    if (ok360 && (startAngle == endAngle) && arc->angle2 &&
        arc->width && arc->height) {
        info->initialMask = 0xf;
        info->start = gv_arc_outside;
        info->end = gv_arc_outside;
        return true;
    }
    startseg = startAngle / GV_ARC_OCTANT;
    if (!arc->height || (((startseg + 1) & 2) && arc->width)) {
        start.x = GV_ARC_COS(startAngle) * ((arc->width + 1) / 2.0);
        if (start.x < 0)
            start.x = -start.x;
        start.y = -1;
    }
    else {
        start.y = GV_ARC_SIN(startAngle) * (arc->height / 2.0);
        if (start.y < 0)
            start.y = -start.y;
        start.y = info->h - start.y;
        start.x = 65536;
    }
    endseg = endAngle / GV_ARC_OCTANT;
    if (!arc->height || (((endseg + 1) & 2) && arc->width)) {
        end.x = GV_ARC_COS(endAngle) * ((arc->width + 1) / 2.0);
        if (end.x < 0)
            end.x = -end.x;
        end.y = -1;
    }
    else {
        end.y = GV_ARC_SIN(endAngle) * (arc->height / 2.0);
        if (end.y < 0)
            end.y = -end.y;
        end.y = info->h - end.y;
        end.x = 65536;
    }
    info->firstx = start.x;
    info->firsty = start.y;
    info->initialMask = 0;
    overlap = arc->angle2 && (endAngle <= startAngle);
    for (i = 0; i < 4; i++) {
        if (overlap ?
            ((i * GV_ARC_QUADRANT <= endAngle) || ((i + 1) * GV_ARC_QUADRANT > startAngle)) :
            ((i * GV_ARC_QUADRANT <= endAngle) && ((i + 1) * GV_ARC_QUADRANT > startAngle)))
            info->initialMask |= (1 << i);
    }
    start.mask = info->initialMask;
    end.mask = info->initialMask;
    startseg >>= 1;
    endseg >>= 1;
    overlap = overlap && (endseg == startseg);
    if (start.x != end.x || start.y != end.y || !overlap) {
        if (startseg & 1) {
            if (!overlap)
                info->initialMask &= ~(1 << startseg);
            if (start.x > end.x || start.y > end.y)
                end.mask &= ~(1 << startseg);
        }
        else {
            start.mask &= ~(1 << startseg);
            if (((start.x < end.x || start.y < end.y) ||
                 (start.x == end.x && start.y == end.y && (endseg & 1))) &&
                !overlap)
                end.mask &= ~(1 << startseg);
        }
        if (endseg & 1) {
            end.mask &= ~(1 << endseg);
            if (((start.x > end.x || start.y > end.y) ||
                 (start.x == end.x && start.y == end.y && !(startseg & 1))) &&
                !overlap)
                start.mask &= ~(1 << endseg);
        }
        else {
            if (!overlap)
                info->initialMask &= ~(1 << endseg);
            if (start.x < end.x || start.y < end.y)
                start.mask &= ~(1 << endseg);
        }
    }
    /* take care of case when start and stop are both near 45 */
    /* handle here rather than adding extra code to pixelization loops */
    if (startAngle &&
        ((start.y < 0 && end.y >= 0) || (start.y >= 0 && end.y < 0))) {
        i = (startAngle + GV_ARC_OCTANT) % GV_ARC_OCTANT;
        if (i < GV_ARC_EPSILON45 || i > GV_ARC_OCTANT - GV_ARC_EPSILON45) {
            i = (endAngle + GV_ARC_OCTANT) % GV_ARC_OCTANT;
            if (i < GV_ARC_EPSILON45 || i > GV_ARC_OCTANT - GV_ARC_EPSILON45) {
                if (start.y < 0) {
                    i = GV_ARC_SIN(startAngle) * (arc->height / 2.0);
                    if (i < 0)
                        i = -i;
                    if (info->h - i == end.y)
                        start.mask = end.mask;
                }
                else {
                    i = GV_ARC_SIN(endAngle) * (arc->height / 2.0);
                    if (i < 0)
                        i = -i;
                    if (info->h - i == start.y)
                        end.mask = start.mask;
                }
            }
        }
    }
    if (startseg & 1) {
        info->start = start;
        info->end = gv_arc_outside;
    }
    else {
        info->end = start;
        info->start = gv_arc_outside;
    }
    if (endseg & 1) {
        info->altend = end;
        if (info->altend.x < info->end.x || info->altend.y < info->end.y) {
            struct gv_arc_point_mask tmp;

            tmp = info->altend;
            info->altend = info->end;
            info->end = tmp;
        }
        info->altstart = gv_arc_outside;
    }
    else {
        info->altstart = end;
        if (info->altstart.x < info->start.x ||
            info->altstart.y < info->start.y) {
            struct gv_arc_point_mask tmp;

            tmp = info->altstart;
            info->altstart = info->start;
            info->start = tmp;
        }
        info->altend = gv_arc_outside;
    }
    if (!info->start.x || !info->start.y) {
        info->initialMask = info->start.mask;
        info->start = info->altstart;
    }
    if (!arc->width && (arc->height == 1)) {
        /* kludge! */
        info->initialMask |= info->end.mask;
        info->initialMask |= info->initialMask << 1;
        info->end.x = 0;
        info->end.mask = 0;
    }
    return false;
}

#define GV_ARC_PIXEL(xval,yval) \
    { \
	if (pts >= limit) return NULL; \
	pts->x = xval; \
	pts->y = yval; \
	pts++; \
    }

#define GV_ARC_DO_PIXEL(idx,xval,yval) if (mask & (1 << idx)) GV_ARC_PIXEL(xval, yval);

static gv_arc_point_ptr
gv_zero_arc_points(XArc * arc, gv_arc_point_ptr  pts, gv_arc_point_ptr  limit)
{
    struct gv_zero_arc_info info = {0};
    int64_t x, y, a, b, d;
    int mask;
    int64_t k1, k3, dx, dy;
    bool do360;
    unsigned budget=(unsigned)arc->width+arc->height+16;

    do360 = gv_zero_arc_setup(arc, &info, true);
    GV_ARC_SETUP();
    mask = info.initialMask;
    if (!(arc->width & 1)) {
        GV_ARC_DO_PIXEL(1, info.xorgo, info.yorg);
        GV_ARC_DO_PIXEL(3, info.xorgo, info.yorgo);
    }
    if (!info.end.x || !info.end.y) {
        mask = info.end.mask;
        info.end = info.altend;
    }
    if (do360 && (arc->width == arc->height) && !(arc->width & 1)) {
        int yorgh = info.yorg + info.h;
        int xorghp = info.xorg + info.h;
        int xorghn = info.xorg - info.h;

        while (1) {
            if(!budget--)return NULL;
            GV_ARC_PIXEL(info.xorg + x, info.yorg + y);
            GV_ARC_PIXEL(info.xorg - x, info.yorg + y);
            GV_ARC_PIXEL(info.xorg - x, info.yorgo - y);
            GV_ARC_PIXEL(info.xorg + x, info.yorgo - y);
            if (a < 0)
                break;
            GV_ARC_PIXEL(xorghp - y, yorgh - x);
            GV_ARC_PIXEL(xorghn + y, yorgh - x);
            GV_ARC_PIXEL(xorghn + y, yorgh + x);
            GV_ARC_PIXEL(xorghp - y, yorgh + x);
            GV_ARC_CIRCLE_STEP(;
                );
        }
        if (x > 1 && pts[-1].x == pts[-5].x && pts[-1].y == pts[-5].y)
            pts -= 4;
        x = info.w;
        y = info.h;
    }
    else if (do360) {
        while (y < info.h || x < info.w) {
            if(!budget--)return NULL;
            GV_ARC_OCTANT_SHIFT(;
                );
            GV_ARC_PIXEL(info.xorg + x, info.yorg + y);
            GV_ARC_PIXEL(info.xorgo - x, info.yorg + y);
            GV_ARC_PIXEL(info.xorgo - x, info.yorgo - y);
            GV_ARC_PIXEL(info.xorg + x, info.yorgo - y);
            GV_ARC_STEP(;
                      ,;
                );
        }
    }
    else {
        while (y < info.h || x < info.w) {
            if(!budget--)return NULL;
            GV_ARC_OCTANT_SHIFT(;
                );
            if ((x == info.start.x) || (y == info.start.y)) {
                mask = info.start.mask;
                info.start = info.altstart;
            }
            GV_ARC_DO_PIXEL(0, info.xorg + x, info.yorg + y);
            GV_ARC_DO_PIXEL(1, info.xorgo - x, info.yorg + y);
            GV_ARC_DO_PIXEL(2, info.xorgo - x, info.yorgo - y);
            GV_ARC_DO_PIXEL(3, info.xorg + x, info.yorgo - y);
            if ((x == info.end.x) || (y == info.end.y)) {
                mask = info.end.mask;
                info.end = info.altend;
            }
            GV_ARC_STEP(;
                      ,;
                );
        }
    }
    if ((x == info.start.x) || (y == info.start.y))
        mask = info.start.mask;
    GV_ARC_DO_PIXEL(0, info.xorg + x, info.yorg + y);
    GV_ARC_DO_PIXEL(2, info.xorgo - x, info.yorgo - y);
    if (arc->height & 1) {
        GV_ARC_DO_PIXEL(1, info.xorgo - x, info.yorg + y);
        GV_ARC_DO_PIXEL(3, info.xorg + x, info.yorgo - y);
    }
    return pts;
}

#undef GV_ARC_DO_PIXEL
#define GV_ARC_DO_PIXEL(idx,xval,yval) \
    if (mask & (1 << idx)) \
    { \
	if (arcPts[idx] >= points + ((idx) + 1) * maxPts) return false; \
	arcPts[idx]->x = xval; \
	arcPts[idx]->y = yval; \
	arcPts[idx]++; \
    }

static bool
gv_zero_arc_dash_points(const struct gv_arc_dash *pGC,
                 XArc * arc,
                 gv_arc_dash_info * dinfo,
                 gv_arc_point_ptr  points,
                 int maxPts, gv_arc_point_ptr  * evenPts, gv_arc_point_ptr  * oddPts)
{
    struct gv_zero_arc_info info = {0};
    int64_t x, y, a, b, d;
    int mask;
    int64_t k1, k3, dx, dy;
    int dashRemaining;
    unsigned budget=(unsigned)arc->width+arc->height+16;
    gv_arc_point_ptr  arcPts[4];
    gv_arc_point_ptr  startPts[5], endPts[5];
    int deltas[5];
    gv_arc_point_ptr  startPt, pt, lastPt, pts;
    int i, j, delta, ptsdelta, seg, startseg;

    for (i = 0; i < 4; i++)
        arcPts[i] = points + (i * maxPts);
    (void) gv_zero_arc_setup(arc, &info, false);
    GV_ARC_SETUP();
    mask = info.initialMask;
    startseg = info.startAngle / GV_ARC_QUADRANT;
    startPt = arcPts[startseg];
    if (!(arc->width & 1)) {
        GV_ARC_DO_PIXEL(1, info.xorgo, info.yorg);
        GV_ARC_DO_PIXEL(3, info.xorgo, info.yorgo);
    }
    if (!info.end.x || !info.end.y) {
        mask = info.end.mask;
        info.end = info.altend;
    }
    while (y < info.h || x < info.w) {
        if(!budget--)return false;
        GV_ARC_OCTANT_SHIFT(;
            );
        if ((x == info.firstx) || (y == info.firsty))
            startPt = arcPts[startseg];
        if ((x == info.start.x) || (y == info.start.y)) {
            mask = info.start.mask;
            info.start = info.altstart;
        }
        GV_ARC_DO_PIXEL(0, info.xorg + x, info.yorg + y);
        GV_ARC_DO_PIXEL(1, info.xorgo - x, info.yorg + y);
        GV_ARC_DO_PIXEL(2, info.xorgo - x, info.yorgo - y);
        GV_ARC_DO_PIXEL(3, info.xorg + x, info.yorgo - y);
        if ((x == info.end.x) || (y == info.end.y)) {
            mask = info.end.mask;
            info.end = info.altend;
        }
        GV_ARC_STEP(;
                  ,;
            );
    }
    if ((x == info.firstx) || (y == info.firsty))
        startPt = arcPts[startseg];
    if ((x == info.start.x) || (y == info.start.y))
        mask = info.start.mask;
    GV_ARC_DO_PIXEL(0, info.xorg + x, info.yorg + y);
    GV_ARC_DO_PIXEL(2, info.xorgo - x, info.yorgo - y);
    if (arc->height & 1) {
        GV_ARC_DO_PIXEL(1, info.xorgo - x, info.yorg + y);
        GV_ARC_DO_PIXEL(3, info.xorg + x, info.yorgo - y);
    }
    for (i = 0; i < 4; i++) {
        seg = (startseg + i) & 3;
        pt = points + (seg * maxPts);
        if (seg & 1) {
            startPts[i] = pt;
            endPts[i] = arcPts[seg];
            deltas[i] = 1;
        }
        else {
            startPts[i] = arcPts[seg] - 1;
            endPts[i] = pt - 1;
            deltas[i] = -1;
        }
    }
    startPts[4] = startPts[0];
    endPts[4] = startPt;
    startPts[0] = startPt;
    if (startseg & 1) {
        /* Split without dropping the point before the exclusive end. A
         * partial arc's boundary belongs at the start of its first range,
         * rather than after the other quadrants. This also keeps
         * a negative arc's dash phase from rotating when ranges reverse. */
        if(info.startAngle!=info.endAngle && startPts[4]<endPts[4]) {
            --startPts[0];
            --endPts[4];
        }
        deltas[4] = 1;
    }
    else {
        if (startPts[0] > startPts[4])
            startPts[0]--;
        if (startPts[4] < endPts[4])
            endPts[4]--;
        deltas[4] = -1;
    }
    if (arc->angle2 < 0) {
        gv_arc_point_ptr  tmps, tmpe;
        int tmpd;

        tmpd = deltas[0];
        tmps = startPts[0] - tmpd;
        tmpe = endPts[0] - tmpd;
        startPts[0] = endPts[4] - deltas[4];
        endPts[0] = startPts[4] - deltas[4];
        deltas[0] = -deltas[4];
        startPts[4] = tmpe;
        endPts[4] = tmps;
        deltas[4] = -tmpd;
        tmpd = deltas[1];
        tmps = startPts[1] - tmpd;
        tmpe = endPts[1] - tmpd;
        startPts[1] = endPts[3] - deltas[3];
        endPts[1] = startPts[3] - deltas[3];
        deltas[1] = -deltas[3];
        startPts[3] = tmpe;
        endPts[3] = tmps;
        deltas[3] = -tmpd;
        tmps = startPts[2] - deltas[2];
        startPts[2] = endPts[2] - deltas[2];
        endPts[2] = tmps;
        deltas[2] = -deltas[2];
    }
    for (i = 0; i < 5 && startPts[i] == endPts[i]; i++);
    if (i == 5)
        return true;
    pt = startPts[i];
    for (j = 4; startPts[j] == endPts[j]; j--);
    lastPt = endPts[j] - deltas[j];
    if(pt<points||pt>=points+4*maxPts||lastPt<points||lastPt>=points+4*maxPts)return false;
    if (dinfo->haveLast &&
        (pt->x == dinfo->endPt.x) && (pt->y == dinfo->endPt.y)) {
        startPts[i] += deltas[i];
    }
    else {
        dinfo->dashIndex = dinfo->dashIndexInit;
        dinfo->dashOffset = dinfo->dashOffsetInit;
    }
    if (!dinfo->skipStart && (info.startAngle != info.endAngle)) {
        dinfo->startPt = *pt;
        dinfo->haveStart = true;
    }
    else if (!dinfo->skipLast && dinfo->haveStart &&
             (lastPt->x == dinfo->startPt.x) &&
             (lastPt->y == dinfo->startPt.y) && (lastPt != startPts[i]))
        endPts[j] = lastPt;
    if (info.startAngle != info.endAngle) {
        dinfo->haveLast = true;
        dinfo->endPt = *lastPt;
    }
    dashRemaining = pGC->dash[dinfo->dashIndex] - dinfo->dashOffset;
    for (i = 0; i < 5; i++) {
        pt = startPts[i];
        lastPt = endPts[i];
        delta = deltas[i];
        while (pt != lastPt) {
            if (dinfo->dashIndex & 1) {
                pts = *oddPts;
                ptsdelta = -1;
            }
            else {
                pts = *evenPts;
                ptsdelta = 1;
            }
            while ((pt != lastPt) && --dashRemaining >= 0) {
                if ((ptsdelta > 0 && pts > *oddPts) || (ptsdelta < 0 && pts < *evenPts)) return false;
                if(pt<points||pt>=points+4*maxPts)return false;
                *pts = *pt;
                pts += ptsdelta;
                pt += delta;
            }
            if (dinfo->dashIndex & 1)
                *oddPts = pts;
            else
                *evenPts = pts;
            if (dashRemaining <= 0) {
                if ((unsigned)++(dinfo->dashIndex) == pGC->numInDashList)
                    dinfo->dashIndex = 0;
                dashRemaining = pGC->dash[dinfo->dashIndex];
            }
        }
    }
    dinfo->dashOffset = pGC->dash[dinfo->dashIndex] - dashRemaining;
    return true;
}

#undef GV_ARC_FULLCIRCLE
#undef GV_ARC_OCTANT
#undef GV_ARC_QUADRANT
#undef GV_ARC_HALFCIRCLE
#undef GV_ARC_QUADRANT3
#undef GV_ARC_EPSILON45
#undef GV_ARC_SIN
#undef GV_ARC_COS
#undef GV_ARC_SETUP
#undef GV_ARC_OCTANT_SHIFT
#undef GV_ARC_STEP
#undef GV_ARC_CIRCLE_STEP
#undef GV_ARC_PIXEL
#undef GV_ARC_DO_PIXEL
#endif
