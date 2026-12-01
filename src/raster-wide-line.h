/*

Copyright 1988, 1998  The Open Group

Permission to use, copy, modify, distribute, and sell this software and its
documentation for any purpose is hereby granted without fee, provided that
the above copyright notice appear in all copies and that both that
copyright notice and this permission notice appear in supporting
documentation.

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE OPEN GROUP BE LIABLE FOR ANY CLAIM, DAMAGES OR
OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
OTHER DEALINGS IN THE SOFTWARE.

Except as contained in this notice, the name of The Open Group shall
not be used in advertising or otherwise to promote the sale, use or
other dealings in this Software without prior written authorization
from The Open Group.

Copyright 1989 by Digital Equipment Corporation, Maynard, Massachusetts.

                        All Rights Reserved

Permission to use, copy, modify, and distribute this software and its
documentation for any purpose and without fee is hereby granted,
provided that the above copyright notice appear in all copies and that
both that copyright notice and this permission notice appear in
supporting documentation, and that the name of Digital not be
used in advertising or publicity pertaining to distribution of the
software without specific, written prior permission.

DIGITAL DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE, INCLUDING
ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS, IN NO EVENT SHALL
DIGITAL BE LIABLE FOR ANY SPECIAL, INDIRECT OR CONSEQUENTIAL DAMAGES OR
ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION,
ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS
SOFTWARE.
*/


/* Adapted from Xorg mi/miwideline.c/.h. The geometry below writes a unique
 * source mask; the caller applies patterns, clipping, planes and its ROP
 * once after successful preparation. Coordinates/recurrences are signed64-bit.
 * Polygon spans crop and skip invisible rows before producing pixels. */
#ifndef GV_RASTER_WIDE_LINE_H
#define GV_RASTER_WIDE_LINE_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

enum { GV_WIDE_SOLID=0,GV_WIDE_NOT_LAST=0,GV_WIDE_BUTT=1,
       GV_WIDE_ROUND=2,GV_WIDE_PROJECTING=3,GV_WIDE_JOIN_MITER=0,
       GV_WIDE_JOIN_ROUND=1,GV_WIDE_JOIN_BEVEL=2,GV_WIDE_RELATIVE=1,
       GV_WIDE_ON_OFF=1,GV_WIDE_DOUBLE=2,GV_WIDE_TILED=1,GV_WIDE_OPAQUE_STIPPLED=3,
       GV_WIDE_TOP=0,GV_WIDE_RIGHT=1,GV_WIDE_BOTTOM=2,GV_WIDE_LEFT=3 };
#define GV_WIDE_INFINITY (INT64_MAX/4)
#define GV_WIDE_SQSECANT 108.856472512142
#define GV_WIDE_AROUND(v,incr,max) (((v)+(incr)<0)?((max)-1):((v)+(incr)==(max))?0:((v)+(incr)))
typedef struct {int64_t x,y;} gv_wide_point;
typedef gv_wide_point *gv_wide_point_ptr;
typedef struct {int64_t height,x,stepx,signdx,e,dy,dx;} gv_wide_edge;
typedef gv_wide_edge *gv_wide_edge_ptr;
typedef struct {double x,y;} gv_wide_vertex;
typedef gv_wide_vertex *gv_wide_vertex_ptr;
typedef struct {int64_t dx,dy;double k;} gv_wide_slope;
typedef gv_wide_slope *gv_wide_slope_ptr;
typedef struct {double xa,ya;int64_t dx,dy,x,y;double k;} gv_wide_face;
typedef gv_wide_face *gv_wide_face_ptr;
typedef void *gv_wide_span_data;
typedef struct {int64_t count,capacity;gv_wide_point *points;int64_t *widths;} gv_wide_spans;
typedef struct {
    int64_t lineWidth,lineStyle,capStyle,joinStyle,fillStyle,dashOffset,numInDashList;
    const unsigned char *dash;const uint32_t *dashPrefix;
    unsigned long fgPixel,bgPixel;bool miTranslate;
} gv_wide_gc;
typedef const gv_wide_gc *gv_wide_gc_ptr;
typedef struct {
    unsigned char *mask;size_t stride;unsigned width,height,*bounds;
    int64_t x,y;bool failed,ordered;unsigned char foreground,background;
} gv_wide_target;
typedef gv_wide_target *gv_wide_target_ptr;
typedef gv_wide_point (*gv_wide_input)(const void *,int64_t);
static void gv_wide_step_dash(gv_wide_gc_ptr,int64_t,int64_t *,int64_t *);

static int64_t gv_wide_ceil(double x){return (int64_t)ceil(x);}
static void gv_wide_span(gv_wide_target_ptr target,unsigned long pixel,int64_t x,int64_t y,int64_t width)
{
    if(target->failed||width<=0||y<0||y>=target->height)return;
    int64_t right=x+width;
    if(x<0)x=0;if(right>target->width)right=target->width;
    if(x>=right)return;
    /* The most recently appended source removes opposite-source overlap,
     * matching Xorg's span groups. Same-source coverage is applied only once. */
    unsigned char value=target->ordered ? (pixel ? target->foreground:target->background):255;
    memset(target->mask+(size_t)y*target->stride+x,value,(size_t)(right-x));
    if((unsigned)x<target->bounds[0])target->bounds[0]=(unsigned)x;
    if((unsigned)y<target->bounds[1])target->bounds[1]=(unsigned)y;
    if((unsigned)right>target->bounds[2])target->bounds[2]=(unsigned)right;
    if((unsigned)(y+1)>target->bounds[3])target->bounds[3]=(unsigned)y+1;
}
static bool gv_wide_init_spans(gv_wide_target_ptr target,gv_wide_spans *spans,int64_t rows)
{
    *spans=(gv_wide_spans){0};
    if(rows<1||rows>65535){target->failed=true;return false;}
    /* A disk of diameter rows covers at most rows+1 integral scanlines. */
    spans->capacity=rows+2;
    spans->points=malloc((size_t)spans->capacity*sizeof(*spans->points));
    spans->widths=malloc((size_t)spans->capacity*sizeof(*spans->widths));
    if(!spans->points||!spans->widths){
        free(spans->points);free(spans->widths);*spans=(gv_wide_spans){0};target->failed=true;return false;
    }
    return true;
}
static void gv_wide_fill_spans(gv_wide_target_ptr target,gv_wide_gc_ptr gc,unsigned long pixel,
                               gv_wide_spans *spans,gv_wide_span_data group)
{
    (void)gc;(void)group;
    if(spans->count<0||spans->count>spans->capacity)target->failed=true;
    if(!target->failed)
        for(int64_t i=0;i<spans->count;++i)gv_wide_span(target,pixel,spans->points[i].x,spans->points[i].y,spans->widths[i]);
    free(spans->points);free(spans->widths);
}
static void gv_wide_step(int64_t *x,int64_t *e,int64_t stepx,int64_t signdx,
                         int64_t dx,int64_t dy,int64_t rows)
{
    *x+=rows*stepx;*e+=rows*dx;
    if(*e>0){int64_t n=(*e+dy-1)/dy;*x+=n*signdx;*e-=n*dy;}
}
static void gv_wide_FillPolyHelper(gv_wide_target_ptr target,gv_wide_gc_ptr gc,unsigned long pixel,
                                  gv_wide_span_data group,int64_t y,int64_t overall_height,
                                  gv_wide_edge_ptr left,gv_wide_edge_ptr right,
                                  int64_t left_count,int64_t right_count)
{
    (void)gc;(void)group;
    if(target->failed||overall_height<=0||y>=target->height||y+overall_height<=0)return;
    int64_t lx=0,le=0,ls=0,lsg=0,ldy=1,ldx=0;
    int64_t rx=0,re=0,rs=0,rsg=0,rdy=1,rdx=0,lh=0,rh=0;
    while((left_count||lh)&&(right_count||rh)) {
        if(!lh&&left_count){lh=left->height;lx=left->x;ls=left->stepx;lsg=left->signdx;
            le=left->e;ldy=left->dy;ldx=left->dx;--left_count;++left;}
        if(!rh&&right_count){rh=right->height;rx=right->x;rs=right->stepx;rsg=right->signdx;
            re=right->e;rdy=right->dy;rdx=right->dx;--right_count;++right;}
        if(lh<0||rh<0||ldy<=0||rdy<=0){target->failed=true;return;}
        int64_t rows=lh<rh ? lh:rh;lh-=rows;rh-=rows;
        if(y<0){int64_t skip=rows<-y ? rows:-y;
            gv_wide_step(&lx,&le,ls,lsg,ldx,ldy,skip);gv_wide_step(&rx,&re,rs,rsg,rdx,rdy,skip);y+=skip;rows-=skip;}
        while(rows--&&y<target->height){
            if(rx>=lx)gv_wide_span(target,pixel,lx,y,rx-lx+1);
            ++y;gv_wide_step(&lx,&le,ls,lsg,ldx,ldy,1);gv_wide_step(&rx,&re,rs,rsg,rdx,rdy,1);
        }
        if(y>=target->height)return;
    }
}
static void gv_wide_FillRectPolyHelper(gv_wide_target_ptr target,gv_wide_gc_ptr gc,unsigned long pixel,
                                      gv_wide_span_data group,int64_t x,int64_t y,int64_t w,int64_t h)
{
    (void)gc;(void)group;
    if(target->failed||w<=0||h<=0)return;
    int64_t bottom=y+h;if(bottom>target->height)bottom=target->height;if(y<0)y=0;
    for(;y<bottom;++y)gv_wide_span(target,pixel,x,y,w);
}
static void gv_wide_LineOnePoint(gv_wide_target_ptr target,gv_wide_gc_ptr gc,unsigned long pixel,
                                gv_wide_span_data group,int64_t x,int64_t y)
{(void)gc;(void)group;gv_wide_span(target,pixel,x,y,1);}

static int64_t
gv_wide_PolyBuildEdge(double x0, double y0, double k, /* x0 * dy - y0 * dx */
                int64_t dx, int64_t dy, int64_t xi, int64_t yi, int64_t left, gv_wide_edge_ptr edge)
{
    (void)x0;
    int64_t x, y, e;
    int64_t xady;

    if (dy < 0) {
        dy = -dy;
        dx = -dx;
        k = -k;
    }

    y = gv_wide_ceil(y0);
    xady = gv_wide_ceil(k) + y * dx;

    if (xady <= 0)
        x = -(-xady / dy) - 1;
    else
        x = (xady - 1) / dy;

    e = xady - x * dy;

    if (dx >= 0) {
        edge->signdx = 1;
        edge->stepx = dx / dy;
        edge->dx = dx % dy;
    }
    else {
        edge->signdx = -1;
        edge->stepx = -(-dx / dy);
        edge->dx = -dx % dy;
        e = dy - e + 1;
    }
    edge->dy = dy;
    edge->x = x + left + xi;
    edge->e = e - dy;           /* bias to compare against 0 instead of dy */
    return y + yi;
}

static int64_t
gv_wide_PolyBuildPoly(gv_wide_vertex_ptr vertices,
                gv_wide_slope_ptr slopes,
                int64_t count,
                int64_t xi,
                int64_t yi,
                gv_wide_edge_ptr left,
                gv_wide_edge_ptr right, int64_t *pnleft, int64_t *pnright, int64_t *h)
{
    int64_t top, bottom;
    double miny, maxy;
    int64_t i;
    int64_t j;
    int64_t clockwise;
    int64_t slopeoff;
    int64_t s;
    int64_t nright, nleft;
    int64_t y, lasty = 0, bottomy, topy = 0;

    /* find the top of the polygon */
    maxy = miny = vertices[0].y;
    bottom = top = 0;
    for (i = 1; i < count; i++) {
        if (vertices[i].y < miny) {
            top = i;
            miny = vertices[i].y;
        }
        if (vertices[i].y >= maxy) {
            bottom = i;
            maxy = vertices[i].y;
        }
    }
    clockwise = 1;
    slopeoff = 0;

    i = top;
    j = GV_WIDE_AROUND(top, -1, count);

    if ((int64_t) slopes[j].dy * slopes[i].dx >
        (int64_t) slopes[i].dy * slopes[j].dx) {
        clockwise = -1;
        slopeoff = -1;
    }

    bottomy = gv_wide_ceil(maxy) + yi;

    nright = 0;

    s = GV_WIDE_AROUND(top, slopeoff, count);
    i = top;
    while (i != bottom) {
        if (slopes[s].dy != 0) {
            y = gv_wide_PolyBuildEdge(vertices[i].x, vertices[i].y,
                                slopes[s].k,
                                slopes[s].dx, slopes[s].dy,
                                xi, yi, 0, &right[nright]);
            if (nright != 0)
                right[nright - 1].height = y - lasty;
            else
                topy = y;
            nright++;
            lasty = y;
        }

        i = GV_WIDE_AROUND(i, clockwise, count);
        s = GV_WIDE_AROUND(s, clockwise, count);
    }
    if (nright != 0)
        right[nright - 1].height = bottomy - lasty;

    if (slopeoff == 0)
        slopeoff = -1;
    else
        slopeoff = 0;

    nleft = 0;
    s = GV_WIDE_AROUND(top, slopeoff, count);
    i = top;
    while (i != bottom) {
        if (slopes[s].dy != 0) {
            y = gv_wide_PolyBuildEdge(vertices[i].x, vertices[i].y,
                                slopes[s].k,
                                slopes[s].dx, slopes[s].dy, xi, yi, 1,
                                &left[nleft]);

            if (nleft != 0)
                left[nleft - 1].height = y - lasty;
            nleft++;
            lasty = y;
        }
        i = GV_WIDE_AROUND(i, -clockwise, count);
        s = GV_WIDE_AROUND(s, -clockwise, count);
    }
    if (nleft != 0)
        left[nleft - 1].height = bottomy - lasty;
    *pnleft = nleft;
    *pnright = nright;
    *h = bottomy - topy;
    return topy;
}

static int64_t
gv_wide_LineArcI(gv_wide_target_ptr pDraw,
           gv_wide_gc_ptr pGC, int64_t xorg, int64_t yorg, gv_wide_point_ptr points, int64_t *widths)
{
    gv_wide_point_ptr tpts, bpts;
    int64_t *twids, *bwids;
    int64_t x, y, e, ex, slw;

    tpts = points;
    twids = widths;
    if (pGC->miTranslate) {
        xorg += pDraw->x;
        yorg += pDraw->y;
    }
    slw = pGC->lineWidth;
    if (slw == 1) {
        tpts->x = xorg;
        tpts->y = yorg;
        *twids = 1;
        return 1;
    }
    bpts = tpts + slw;
    bwids = twids + slw;
    y = (slw >> 1) + 1;
    if (slw & 1)
        e = -((y * 4) + 3);
    else
        e = -(y * 8);
    ex = -4;
    x = 0;
    while (y) {
        e += (y * 8) - 4;
        while (e >= 0) {
            x++;
            e += (ex = -((x * 8) + 4));
        }
        y--;
        slw = (x * 2) + 1;
        if ((e == ex) && (slw > 1))
            slw--;
        tpts->x = xorg - x;
        tpts->y = yorg - y;
        tpts++;
        *twids++ = slw;
        if ((y != 0) && ((slw > 1) || (e != ex))) {
            bpts--;
            bpts->x = xorg - x;
            bpts->y = yorg + y;
            *--bwids = slw;
        }
    }
    return pGC->lineWidth;
}

#define GV_WIDE_CLIP_STEP(edgey,edge,edgeleft) \
    if (ybase == edgey) \
    { \
	if (edgeleft) \
	{ \
	    if (edge->x > xcl) \
		xcl = edge->x; \
	} \
	else \
	{ \
	    if (edge->x < xcr) \
		xcr = edge->x; \
	} \
	edgey++; \
	edge->x += edge->stepx; \
	edge->e += edge->dx; \
	if (edge->e > 0) \
	{ \
	    edge->x += edge->signdx; \
	    edge->e -= edge->dy; \
	} \
    }

static int64_t
gv_wide_LineArcD(gv_wide_target_ptr pDraw,
           gv_wide_gc_ptr pGC,
           double xorg,
           double yorg,
           gv_wide_point_ptr points,
           int64_t *widths,
           gv_wide_edge_ptr edge1,
           int64_t edgey1,
           bool edgeleft1, gv_wide_edge_ptr edge2, int64_t edgey2, bool edgeleft2)
{
    gv_wide_point_ptr pts;
    int64_t *wids;
    double radius, x0, y0, el, er, yk, xlk, xrk, k;
    int64_t xbase, ybase, y, boty, xl, xr, xcl, xcr;
    int64_t ymin, ymax;
    bool edge1IsMin, edge2IsMin;
    int64_t ymin1, ymin2;

    pts = points;
    wids = widths;
    xbase = floor(xorg);
    x0 = xorg - xbase;
    ybase = gv_wide_ceil(yorg);
    y0 = yorg - ybase;
    if (pGC->miTranslate) {
        xbase += pDraw->x;
        ybase += pDraw->y;
        edge1->x += pDraw->x;
        edge2->x += pDraw->x;
        edgey1 += pDraw->y;
        edgey2 += pDraw->y;
    }
    xlk = x0 + x0 + 1.0;
    xrk = x0 + x0 - 1.0;
    yk = y0 + y0 - 1.0;
    radius = ((double) pGC->lineWidth) / 2.0;
    y = floor(radius - y0 + 1.0);
    ybase -= y;
    ymin = ybase;
    ymax = GV_WIDE_INFINITY;
    edge1IsMin = false;
    ymin1 = edgey1;
    if (edge1->dy >= 0) {
        if (!edge1->dy) {
            if (edgeleft1)
                edge1IsMin = true;
            else
                ymax = edgey1;
            edgey1 = GV_WIDE_INFINITY;
        }
        else {
            if ((edge1->signdx < 0) == edgeleft1)
                edge1IsMin = true;
        }
    }
    edge2IsMin = false;
    ymin2 = edgey2;
    if (edge2->dy >= 0) {
        if (!edge2->dy) {
            if (edgeleft2)
                edge2IsMin = true;
            else
                ymax = edgey2;
            edgey2 = GV_WIDE_INFINITY;
        }
        else {
            if ((edge2->signdx < 0) == edgeleft2)
                edge2IsMin = true;
        }
    }
    if (edge1IsMin) {
        ymin = ymin1;
        if (edge2IsMin && ymin1 > ymin2)
            ymin = ymin2;
    }
    else if (edge2IsMin)
        ymin = ymin2;
    el = radius * radius - ((y + y0) * (y + y0)) - (x0 * x0);
    er = el + xrk;
    xl = 1;
    xr = 0;
    if (x0 < 0.5) {
        xl = 0;
        el -= xlk;
    }
    boty = (y0 < -0.5) ? 1 : 0;
    if (ybase + y - boty > ymax)
        boty = ymax - ybase - y;
    while (y > boty) {
        k = (y * 2) + yk;
        er += k;
        while (er > 0.0) {
            xr++;
            er += xrk - (xr * 2);
        }
        el += k;
        while (el >= 0.0) {
            xl--;
            el += (xl * 2) - xlk;
        }
        y--;
        ybase++;
        if (ybase < ymin)
            continue;
        xcl = xl + xbase;
        xcr = xr + xbase;
        GV_WIDE_CLIP_STEP(edgey1, edge1, edgeleft1);
        GV_WIDE_CLIP_STEP(edgey2, edge2, edgeleft2);
        if (xcr >= xcl) {
            pts->x = xcl;
            pts->y = ybase;
            pts++;
            *wids++ = xcr - xcl + 1;
        }
    }
    er = xrk - (xr * 2) - er;
    el = (xl * 2) - xlk - el;
    boty = floor(-y0 - radius + 1.0);
    if (ybase + y - boty > ymax)
        boty = ymax - ybase - y;
    while (y > boty) {
        k = (y * 2) + yk;
        er -= k;
        while ((er >= 0.0) && (xr >= 0)) {
            xr--;
            er += xrk - (xr * 2);
        }
        el -= k;
        while ((el > 0.0) && (xl <= 0)) {
            xl++;
            el += (xl * 2) - xlk;
        }
        y--;
        ybase++;
        if (ybase < ymin)
            continue;
        xcl = xl + xbase;
        xcr = xr + xbase;
        GV_WIDE_CLIP_STEP(edgey1, edge1, edgeleft1);
        GV_WIDE_CLIP_STEP(edgey2, edge2, edgeleft2);
        if (xcr >= xcl) {
            pts->x = xcl;
            pts->y = ybase;
            pts++;
            *wids++ = xcr - xcl + 1;
        }
    }
    return pts - points;
}

static int64_t
gv_wide_RoundJoinFace(gv_wide_face_ptr face, gv_wide_edge_ptr edge, bool *leftEdge)
{
    int64_t y;
    int64_t dx, dy;
    double xa, ya;
    bool left;

    dx = -face->dy;
    dy = face->dx;
    xa = face->xa;
    ya = face->ya;
    left = 1;
    if (ya > 0) {
        ya = 0.0;
        xa = 0.0;
    }
    if (dy < 0 || (dy == 0 && dx > 0)) {
        dx = -dx;
        dy = -dy;
        left = !left;
    }
    if (dx == 0 && dy == 0)
        dy = 1;
    if (dy == 0) {
        y = gv_wide_ceil(face->ya) + face->y;
        edge->x = -GV_WIDE_INFINITY;
        edge->stepx = 0;
        edge->signdx = 0;
        edge->e = -1;
        edge->dy = 0;
        edge->dx = 0;
        edge->height = 0;
    }
    else {
        y = gv_wide_PolyBuildEdge(xa, ya, 0.0, dx, dy, face->x, face->y, !left, edge);
        edge->height = GV_WIDE_INFINITY;
    }
    *leftEdge = !left;
    return y;
}

static void
gv_wide_RoundJoinClip(gv_wide_face_ptr pLeft, gv_wide_face_ptr pRight,
                gv_wide_edge_ptr edge1, gv_wide_edge_ptr edge2,
                int64_t *y1, int64_t *y2, bool *left1, bool *left2)
{
    double denom;

    denom = -pLeft->dx * (double) pRight->dy + pRight->dx * (double) pLeft->dy;

    if (denom >= 0) {
        pLeft->xa = -pLeft->xa;
        pLeft->ya = -pLeft->ya;
    }
    else {
        pRight->xa = -pRight->xa;
        pRight->ya = -pRight->ya;
    }
    *y1 = gv_wide_RoundJoinFace(pLeft, edge1, left1);
    *y2 = gv_wide_RoundJoinFace(pRight, edge2, left2);
}

static int64_t
gv_wide_RoundCapClip(gv_wide_face_ptr face, bool isInt, gv_wide_edge_ptr edge, bool *leftEdge)
{
    int64_t y;
    int64_t dx, dy;
    double xa, ya, k;
    bool left;

    dx = -face->dy;
    dy = face->dx;
    xa = face->xa;
    ya = face->ya;
    k = 0.0;
    if (!isInt)
        k = face->k;
    left = 1;
    if (dy < 0 || (dy == 0 && dx > 0)) {
        dx = -dx;
        dy = -dy;
        xa = -xa;
        ya = -ya;
        left = !left;
    }
    if (dx == 0 && dy == 0)
        dy = 1;
    if (dy == 0) {
        y = gv_wide_ceil(face->ya) + face->y;
        edge->x = -GV_WIDE_INFINITY;
        edge->stepx = 0;
        edge->signdx = 0;
        edge->e = -1;
        edge->dy = 0;
        edge->dx = 0;
        edge->height = 0;
    }
    else {
        y = gv_wide_PolyBuildEdge(xa, ya, k, dx, dy, face->x, face->y, !left, edge);
        edge->height = GV_WIDE_INFINITY;
    }
    *leftEdge = !left;
    return y;
}

static void
gv_wide_LineArc(gv_wide_target_ptr pDraw,
          gv_wide_gc_ptr pGC,
          unsigned long pixel,
          gv_wide_span_data spanData,
          gv_wide_face_ptr leftFace,
          gv_wide_face_ptr rightFace, double xorg, double yorg, bool isInt)
{
    int64_t xorgi = 0, yorgi = 0;
    gv_wide_spans spanRec;
    int64_t n;
    gv_wide_edge edge1 = { 0 }, edge2 = { 0 };
    int64_t edgey1, edgey2;
    bool edgeleft1, edgeleft2;

    double cx=isInt ? (leftFace ? leftFace->x:rightFace->x):xorg;
    double cy=isInt ? (leftFace ? leftFace->y:rightFace->y):yorg;
    double radius=(double)pGC->lineWidth/2.0;
    if(pDraw->failed||cx+radius+1<0||cy+radius+1<0||cx-radius-1>pDraw->width||cy-radius-1>pDraw->height)return;
    if (isInt) {
        xorgi = leftFace ? leftFace->x : rightFace->x;
        yorgi = leftFace ? leftFace->y : rightFace->y;
    }
    edgey1 = GV_WIDE_INFINITY;
    edgey2 = GV_WIDE_INFINITY;
    edge1.x = 0;                /* not used, keep memory checkers happy */
    edge1.dy = -1;
    edge2.x = 0;                /* not used, keep memory checkers happy */
    edge2.dy = -1;
    edgeleft1 = false;
    edgeleft2 = false;
    if ((pGC->lineStyle != GV_WIDE_SOLID || pGC->lineWidth > 2) &&
        ((pGC->capStyle == GV_WIDE_ROUND && pGC->joinStyle != GV_WIDE_JOIN_ROUND) ||
         (pGC->joinStyle == GV_WIDE_JOIN_ROUND && pGC->capStyle == GV_WIDE_BUTT))) {
        if (isInt) {
            xorg = (double) xorgi;
            yorg = (double) yorgi;
        }
        if (leftFace && rightFace) {
            gv_wide_RoundJoinClip(leftFace, rightFace, &edge1, &edge2,
                            &edgey1, &edgey2, &edgeleft1, &edgeleft2);
        }
        else if (leftFace) {
            edgey1 = gv_wide_RoundCapClip(leftFace, isInt, &edge1, &edgeleft1);
        }
        else if (rightFace) {
            edgey2 = gv_wide_RoundCapClip(rightFace, isInt, &edge2, &edgeleft2);
        }
        isInt = false;
    }
    if (!gv_wide_init_spans(pDraw, &spanRec, pGC->lineWidth))
        return;
    if (isInt)
        n = gv_wide_LineArcI(pDraw, pGC, xorgi, yorgi, spanRec.points,
                       spanRec.widths);
    else
        n = gv_wide_LineArcD(pDraw, pGC, xorg, yorg, spanRec.points, spanRec.widths,
                       &edge1, edgey1, edgeleft1, &edge2, edgey2, edgeleft2);
    spanRec.count = n;
    gv_wide_fill_spans(pDraw, pGC, pixel, &spanRec, spanData);
}

static void
gv_wide_LineJoin(gv_wide_target_ptr pDrawable,
           gv_wide_gc_ptr pGC,
           unsigned long pixel,
           gv_wide_span_data spanData, gv_wide_face_ptr pLeft, gv_wide_face_ptr pRight)
{
    double mx = 0, my = 0;
    double denom = 0.0;
    gv_wide_vertex vertices[4];
    gv_wide_slope slopes[4];
    int64_t edgecount;
    gv_wide_edge left[4], right[4];
    int64_t nleft, nright;
    int64_t y, height;
    int64_t swapslopes;
    int64_t joinStyle = pGC->joinStyle;
    int64_t lw = pGC->lineWidth;

    if (lw == 1 && !spanData) {
        /* See if one of the lines will draw the joining pixel */
        if (pLeft->dx > 0 || (pLeft->dx == 0 && pLeft->dy > 0))
            return;
        if (pRight->dx > 0 || (pRight->dx == 0 && pRight->dy > 0))
            return;
        if (joinStyle != GV_WIDE_JOIN_ROUND) {
            denom =
                -pLeft->dx * (double) pRight->dy +
                pRight->dx * (double) pLeft->dy;
            if (denom == 0)
                return;         /* no join to draw */
        }
        if (joinStyle != GV_WIDE_JOIN_MITER) {
            gv_wide_LineOnePoint(pDrawable, pGC, pixel, spanData, pLeft->x, pLeft->y);
            return;
        }
    }
    else {
        if (joinStyle == GV_WIDE_JOIN_ROUND) {
            gv_wide_LineArc(pDrawable, pGC, pixel, spanData,
                      pLeft, pRight, (double) 0.0, (double) 0.0, true);
            return;
        }
        denom =
            -pLeft->dx * (double) pRight->dy + pRight->dx * (double) pLeft->dy;
        if (denom == 0.0)
            return;             /* no join to draw */
    }

    swapslopes = 0;
    if (denom > 0) {
        pLeft->xa = -pLeft->xa;
        pLeft->ya = -pLeft->ya;
        pLeft->dx = -pLeft->dx;
        pLeft->dy = -pLeft->dy;
    }
    else {
        swapslopes = 1;
        pRight->xa = -pRight->xa;
        pRight->ya = -pRight->ya;
        pRight->dx = -pRight->dx;
        pRight->dy = -pRight->dy;
    }

    vertices[0].x = pRight->xa;
    vertices[0].y = pRight->ya;
    slopes[0].dx = -pRight->dy;
    slopes[0].dy = pRight->dx;
    slopes[0].k = 0;

    vertices[1].x = 0;
    vertices[1].y = 0;
    slopes[1].dx = pLeft->dy;
    slopes[1].dy = -pLeft->dx;
    slopes[1].k = 0;

    vertices[2].x = pLeft->xa;
    vertices[2].y = pLeft->ya;

    if (joinStyle == GV_WIDE_JOIN_MITER) {
        my = (pLeft->dy * (pRight->xa * pRight->dy - pRight->ya * pRight->dx) -
              pRight->dy * (pLeft->xa * pLeft->dy - pLeft->ya * pLeft->dx)) /
            denom;
        if (pLeft->dy != 0) {
            mx = pLeft->xa + (my - pLeft->ya) *
                (double) pLeft->dx / (double) pLeft->dy;
        }
        else {
            mx = pRight->xa + (my - pRight->ya) *
                (double) pRight->dx / (double) pRight->dy;
        }
        /* check miter limit */
        if ((mx * mx + my * my) * 4 > GV_WIDE_SQSECANT * lw * lw)
            joinStyle = GV_WIDE_JOIN_BEVEL;
    }

    if (joinStyle == GV_WIDE_JOIN_MITER) {
        slopes[2].dx = pLeft->dx;
        slopes[2].dy = pLeft->dy;
        slopes[2].k = pLeft->k;
        if (swapslopes) {
            slopes[2].dx = -slopes[2].dx;
            slopes[2].dy = -slopes[2].dy;
            slopes[2].k = -slopes[2].k;
        }
        vertices[3].x = mx;
        vertices[3].y = my;
        slopes[3].dx = pRight->dx;
        slopes[3].dy = pRight->dy;
        slopes[3].k = pRight->k;
        if (swapslopes) {
            slopes[3].dx = -slopes[3].dx;
            slopes[3].dy = -slopes[3].dy;
            slopes[3].k = -slopes[3].k;
        }
        edgecount = 4;
    }
    else {
        double scale, dx, dy, adx, ady;

        adx = dx = pRight->xa - pLeft->xa;
        ady = dy = pRight->ya - pLeft->ya;
        if (adx < 0)
            adx = -adx;
        if (ady < 0)
            ady = -ady;
        scale = ady;
        if (adx > ady)
            scale = adx;
        slopes[2].dx = (dx * 65536) / scale;
        slopes[2].dy = (dy * 65536) / scale;
        slopes[2].k = ((pLeft->xa + pRight->xa) * slopes[2].dy -
                       (pLeft->ya + pRight->ya) * slopes[2].dx) / 2.0;
        edgecount = 3;
    }

    y = gv_wide_PolyBuildPoly(vertices, slopes, edgecount, pLeft->x, pLeft->y,
                        left, right, &nleft, &nright, &height);
    gv_wide_FillPolyHelper(pDrawable, pGC, pixel, spanData, y, height, left, right,
                     nleft, nright);
}

static void
gv_wide_WideSegment(gv_wide_target_ptr pDrawable,
              gv_wide_gc_ptr pGC,
              unsigned long pixel,
              gv_wide_span_data spanData,
              int64_t x1,
              int64_t y1,
              int64_t x2,
              int64_t y2,
              bool projectLeft,
              bool projectRight, gv_wide_face_ptr leftFace, gv_wide_face_ptr rightFace)
{
    double l, L, r;
    double xa, ya;
    double projectXoff = 0.0, projectYoff = 0.0;
    double k;
    double maxy;
    int64_t x, y;
    int64_t dx, dy;
    int64_t finaly;
    gv_wide_edge_ptr left, right;
    gv_wide_edge_ptr top, bottom;
    int64_t lefty, righty, topy, bottomy;
    int64_t signdx;
    gv_wide_edge lefts[4], rights[4];
    gv_wide_face_ptr tface;
    int64_t lw = pGC->lineWidth;

    /* draw top-to-bottom always */
    if (y2 < y1 || (y2 == y1 && x2 < x1)) {
        x = x1;
        x1 = x2;
        x2 = x;

        y = y1;
        y1 = y2;
        y2 = y;

        x = projectLeft;
        projectLeft = projectRight;
        projectRight = x;

        tface = leftFace;
        leftFace = rightFace;
        rightFace = tface;
    }

    dy = y2 - y1;
    signdx = 1;
    dx = x2 - x1;
    if (dx < 0)
        signdx = -1;

    leftFace->x = x1;
    leftFace->y = y1;
    leftFace->dx = dx;
    leftFace->dy = dy;

    rightFace->x = x2;
    rightFace->y = y2;
    rightFace->dx = -dx;
    rightFace->dy = -dy;

    if (dy == 0) {
        rightFace->xa = 0;
        rightFace->ya = (double) lw / 2.0;
        rightFace->k = -(double) (lw * dx) / 2.0;
        leftFace->xa = 0;
        leftFace->ya = -rightFace->ya;
        leftFace->k = rightFace->k;
        x = x1;
        if (projectLeft)
            x -= (lw >> 1);
        y = y1 - (lw >> 1);
        dx = x2 - x;
        if (projectRight)
            dx += ((lw + 1) >> 1);
        dy = lw;
        gv_wide_FillRectPolyHelper(pDrawable, pGC, pixel, spanData, x, y, dx, dy);
    }
    else if (dx == 0) {
        leftFace->xa = (double) lw / 2.0;
        leftFace->ya = 0;
        leftFace->k = (double) (lw * dy) / 2.0;
        rightFace->xa = -leftFace->xa;
        rightFace->ya = 0;
        rightFace->k = leftFace->k;
        y = y1;
        if (projectLeft)
            y -= lw >> 1;
        x = x1 - (lw >> 1);
        dy = y2 - y;
        if (projectRight)
            dy += ((lw + 1) >> 1);
        dx = lw;
        gv_wide_FillRectPolyHelper(pDrawable, pGC, pixel, spanData, x, y, dx, dy);
    }
    else {
        l = ((double) lw) / 2.0;
        L = hypot((double) dx, (double) dy);

        if (dx < 0) {
            right = &rights[1];
            left = &lefts[0];
            top = &rights[0];
            bottom = &lefts[1];
        }
        else {
            right = &rights[0];
            left = &lefts[1];
            top = &lefts[0];
            bottom = &rights[1];
        }
        r = l / L;

        /* coord of upper bound at integral y */
        ya = -r * dx;
        xa = r * dy;

        if (projectLeft | projectRight) {
            projectXoff = -ya;
            projectYoff = xa;
        }

        /* xa * dy - ya * dx */
        k = l * L;

        leftFace->xa = xa;
        leftFace->ya = ya;
        leftFace->k = k;
        rightFace->xa = -xa;
        rightFace->ya = -ya;
        rightFace->k = k;

        if (projectLeft)
            righty = gv_wide_PolyBuildEdge(xa - projectXoff, ya - projectYoff,
                                     k, dx, dy, x1, y1, 0, right);
        else
            righty = gv_wide_PolyBuildEdge(xa, ya, k, dx, dy, x1, y1, 0, right);

        /* coord of lower bound at integral y */
        ya = -ya;
        xa = -xa;

        /* xa * dy - ya * dx */
        k = -k;

        if (projectLeft)
            lefty = gv_wide_PolyBuildEdge(xa - projectXoff, ya - projectYoff,
                                    k, dx, dy, x1, y1, 1, left);
        else
            lefty = gv_wide_PolyBuildEdge(xa, ya, k, dx, dy, x1, y1, 1, left);

        /* coord of top face at integral y */

        if (signdx > 0) {
            ya = -ya;
            xa = -xa;
        }

        if (projectLeft) {
            double xap = xa - projectXoff;
            double yap = ya - projectYoff;

            topy = gv_wide_PolyBuildEdge(xap, yap, xap * dx + yap * dy,
                                   -dy, dx, x1, y1, dx > 0, top);
        }
        else
            topy = gv_wide_PolyBuildEdge(xa, ya, 0.0, -dy, dx, x1, y1, dx > 0, top);

        /* coord of bottom face at integral y */

        if (projectRight) {
            double xap = xa + projectXoff;
            double yap = ya + projectYoff;

            bottomy = gv_wide_PolyBuildEdge(xap, yap, xap * dx + yap * dy,
                                      -dy, dx, x2, y2, dx < 0, bottom);
            maxy = -ya + projectYoff;
        }
        else {
            bottomy = gv_wide_PolyBuildEdge(xa, ya,
                                      0.0, -dy, dx, x2, y2, dx < 0, bottom);
            maxy = -ya;
        }

        finaly = gv_wide_ceil(maxy) + y2;

        if (dx < 0) {
            left->height = bottomy - lefty;
            right->height = finaly - righty;
            top->height = righty - topy;
        }
        else {
            right->height = bottomy - righty;
            left->height = finaly - lefty;
            top->height = lefty - topy;
        }
        bottom->height = finaly - bottomy;
        gv_wide_FillPolyHelper(pDrawable, pGC, pixel, spanData, topy,
                         bottom->height + bottomy - topy, lefts, rights, 2, 2);
    }
}

static void
gv_wide_LineProjectingCap(gv_wide_target_ptr pDrawable, gv_wide_gc_ptr pGC, unsigned long pixel,
                    gv_wide_span_data spanData, gv_wide_face_ptr face, bool isLeft,
                    double xorg, double yorg, bool isInt)
{
    (void)xorg;(void)yorg;
    int64_t xorgi = 0, yorgi = 0;
    int64_t lw;
    gv_wide_edge lefts[4], rights[4];
    int64_t lefty, righty, topy, bottomy;
    gv_wide_edge_ptr left, right;
    gv_wide_edge_ptr top, bottom;
    double xa, ya;
    double k;
    double xap, yap;
    int64_t dx, dy;
    double projectXoff, projectYoff;
    double maxy;
    int64_t finaly;

    if (isInt) {
        xorgi = face->x;
        yorgi = face->y;
    }
    lw = pGC->lineWidth;
    dx = face->dx;
    dy = face->dy;
    k = face->k;
    if (dy == 0) {
        lefts[0].height = lw;
        lefts[0].x = xorgi;
        if (isLeft)
            lefts[0].x -= (lw >> 1);
        lefts[0].stepx = 0;
        lefts[0].signdx = 1;
        lefts[0].e = -lw;
        lefts[0].dx = 0;
        lefts[0].dy = lw;
        rights[0].height = lw;
        rights[0].x = xorgi;
        if (!isLeft)
            rights[0].x += ((lw + 1) >> 1);
        rights[0].stepx = 0;
        rights[0].signdx = 1;
        rights[0].e = -lw;
        rights[0].dx = 0;
        rights[0].dy = lw;
        gv_wide_FillPolyHelper(pDrawable, pGC, pixel, spanData, yorgi - (lw >> 1), lw,
                         lefts, rights, 1, 1);
    }
    else if (dx == 0) {
        if (dy < 0) {
            dy = -dy;
            isLeft = !isLeft;
        }
        topy = yorgi;
        bottomy = yorgi + dy;
        if (isLeft)
            topy -= (lw >> 1);
        else
            bottomy += (lw >> 1);
        lefts[0].height = bottomy - topy;
        lefts[0].x = xorgi - (lw >> 1);
        lefts[0].stepx = 0;
        lefts[0].signdx = 1;
        lefts[0].e = -dy;
        lefts[0].dx = dx;
        lefts[0].dy = dy;

        rights[0].height = bottomy - topy;
        rights[0].x = lefts[0].x + (lw - 1);
        rights[0].stepx = 0;
        rights[0].signdx = 1;
        rights[0].e = -dy;
        rights[0].dx = dx;
        rights[0].dy = dy;
        gv_wide_FillPolyHelper(pDrawable, pGC, pixel, spanData, topy, bottomy - topy,
                         lefts, rights, 1, 1);
    }
    else {
        xa = face->xa;
        ya = face->ya;
        projectXoff = -ya;
        projectYoff = xa;
        if (dx < 0) {
            right = &rights[1];
            left = &lefts[0];
            top = &rights[0];
            bottom = &lefts[1];
        }
        else {
            right = &rights[0];
            left = &lefts[1];
            top = &lefts[0];
            bottom = &rights[1];
        }
        if (isLeft) {
            righty = gv_wide_PolyBuildEdge(xa, ya, k, dx, dy, xorgi, yorgi, 0, right);

            xa = -xa;
            ya = -ya;
            k = -k;
            lefty = gv_wide_PolyBuildEdge(xa - projectXoff, ya - projectYoff,
                                    k, dx, dy, xorgi, yorgi, 1, left);
            if (dx > 0) {
                ya = -ya;
                xa = -xa;
            }
            xap = xa - projectXoff;
            yap = ya - projectYoff;
            topy = gv_wide_PolyBuildEdge(xap, yap, xap * dx + yap * dy,
                                   -dy, dx, xorgi, yorgi, dx > 0, top);
            bottomy = gv_wide_PolyBuildEdge(xa, ya,
                                      0.0, -dy, dx, xorgi, yorgi, dx < 0,
                                      bottom);
            maxy = -ya;
        }
        else {
            righty = gv_wide_PolyBuildEdge(xa - projectXoff, ya - projectYoff,
                                     k, dx, dy, xorgi, yorgi, 0, right);

            xa = -xa;
            ya = -ya;
            k = -k;
            lefty = gv_wide_PolyBuildEdge(xa, ya, k, dx, dy, xorgi, yorgi, 1, left);
            if (dx > 0) {
                ya = -ya;
                xa = -xa;
            }
            xap = xa - projectXoff;
            yap = ya - projectYoff;
            topy =
                gv_wide_PolyBuildEdge(xa, ya, 0.0, -dy, dx, xorgi, xorgi, dx > 0,
                                top);
            bottomy =
                gv_wide_PolyBuildEdge(xap, yap, xap * dx + yap * dy, -dy, dx, xorgi,
                                xorgi, dx < 0, bottom);
            maxy = -ya + projectYoff;
        }
        finaly = gv_wide_ceil(maxy) + yorgi;
        if (dx < 0) {
            left->height = bottomy - lefty;
            right->height = finaly - righty;
            top->height = righty - topy;
        }
        else {
            right->height = bottomy - righty;
            left->height = finaly - lefty;
            top->height = lefty - topy;
        }
        bottom->height = finaly - bottomy;
        gv_wide_FillPolyHelper(pDrawable, pGC, pixel, spanData, topy,
                         bottom->height + bottomy - topy, lefts, rights, 2, 2);
    }
}

static void
gv_wide_WideDashSegment(gv_wide_target_ptr pDrawable,
                  gv_wide_gc_ptr pGC,
                  gv_wide_span_data spanData,
                  int64_t *pDashOffset,
                  int64_t *pDashIndex,
                  int64_t x1,
                  int64_t y1,
                  int64_t x2,
                  int64_t y2,
                  bool projectLeft,
                  bool projectRight,
                  gv_wide_face_ptr leftFace, gv_wide_face_ptr rightFace)
{
    int64_t dashIndex, dashRemain;
    const unsigned char *pDash;
    double L, l;
    double k;
    gv_wide_vertex vertices[4];
    gv_wide_vertex saveRight, saveBottom;
    gv_wide_slope slopes[4];
    gv_wide_edge left[4], right[4];
    gv_wide_face lcapFace, rcapFace;
    int64_t nleft, nright;
    int64_t h;
    int64_t y;
    int64_t dy, dx;
    unsigned long pixel;
    double LRemain;
    double r;
    double rdx, rdy;
    double dashDx, dashDy;
    double saveK = 0.0;
    bool first = true;
    double lcenterx, lcentery, rcenterx = 0.0, rcentery = 0.0;
    unsigned long fgPixel, bgPixel;

    dx = x2 - x1;
    dy = y2 - y1;
    dashIndex = *pDashIndex;
    pDash = pGC->dash;
    dashRemain = pDash[dashIndex] - *pDashOffset;
    fgPixel = pGC->fgPixel;
    bgPixel = pGC->bgPixel;
    if (pGC->fillStyle == GV_WIDE_OPAQUE_STIPPLED || pGC->fillStyle == GV_WIDE_TILED) {
        bgPixel = fgPixel;
    }

    l = ((double) pGC->lineWidth) / 2.0;
    if (dx == 0) {
        L = dy;
        rdx = 0;
        rdy = l;
        if (dy < 0) {
            L = -dy;
            rdy = -l;
        }
    }
    else if (dy == 0) {
        L = dx;
        rdx = l;
        rdy = 0;
        if (dx < 0) {
            L = -dx;
            rdx = -l;
        }
    }
    else {
        L = hypot((double) dx, (double) dy);
        r = l / L;

        rdx = r * dx;
        rdy = r * dy;
    }
    k = l * L;
    LRemain = L;
    /* Discard an entirely invisible segment before walking its dashes. The
     * original integer residual advances by ceil(Euclidean length). Its end
     * faces are still required by joins/caps at neighbouring segments. */
#ifndef GV_WIDE_DIAGNOSTIC_NO_CULL
    if(fmax((double)x1,(double)x2)+l+1<0||fmax((double)y1,(double)y2)+l+1<0||
       fmin((double)x1,(double)x2)-l-1>pDrawable->width||
       fmin((double)y1,(double)y2)-l-1>pDrawable->height){
        gv_wide_step_dash(pGC,gv_wide_ceil(L),pDashIndex,pDashOffset);
        dashIndex=*pDashIndex;dashRemain=pDash[dashIndex]-*pDashOffset;
        goto finish_faces;
    }
#endif

    /* All position comments are relative to a line with dx and dy > 0,
     * but the code does not depend on this */
    /* top */
    slopes[GV_WIDE_TOP].dx = dx;
    slopes[GV_WIDE_TOP].dy = dy;
    slopes[GV_WIDE_TOP].k = k;
    /* right */
    slopes[GV_WIDE_RIGHT].dx = -dy;
    slopes[GV_WIDE_RIGHT].dy = dx;
    slopes[GV_WIDE_RIGHT].k = 0;
    /* bottom */
    slopes[GV_WIDE_BOTTOM].dx = -dx;
    slopes[GV_WIDE_BOTTOM].dy = -dy;
    slopes[GV_WIDE_BOTTOM].k = k;
    /* left */
    slopes[GV_WIDE_LEFT].dx = dy;
    slopes[GV_WIDE_LEFT].dy = -dx;
    slopes[GV_WIDE_LEFT].k = 0;

    /* preload the start coordinates */
    vertices[GV_WIDE_RIGHT].x = vertices[GV_WIDE_TOP].x = rdy;
    vertices[GV_WIDE_RIGHT].y = vertices[GV_WIDE_TOP].y = -rdx;

    vertices[GV_WIDE_BOTTOM].x = vertices[GV_WIDE_LEFT].x = -rdy;
    vertices[GV_WIDE_BOTTOM].y = vertices[GV_WIDE_LEFT].y = rdx;

    if (projectLeft) {
        vertices[GV_WIDE_TOP].x -= rdx;
        vertices[GV_WIDE_TOP].y -= rdy;

        vertices[GV_WIDE_LEFT].x -= rdx;
        vertices[GV_WIDE_LEFT].y -= rdy;

        slopes[GV_WIDE_LEFT].k = rdx * dx + rdy * dy;
    }

    lcenterx = x1;
    lcentery = y1;

    if (pGC->capStyle == GV_WIDE_ROUND) {
        lcapFace.dx = dx;
        lcapFace.dy = dy;
        lcapFace.x = x1;
        lcapFace.y = y1;

        rcapFace.dx = -dx;
        rcapFace.dy = -dy;
        rcapFace.x = x1;
        rcapFace.y = y1;
    }
    while (LRemain > dashRemain && !pDrawable->failed) {
        dashDx = (dashRemain * dx) / L;
        dashDy = (dashRemain * dy) / L;

        rcenterx = lcenterx + dashDx;
        rcentery = lcentery + dashDy;

        vertices[GV_WIDE_RIGHT].x += dashDx;
        vertices[GV_WIDE_RIGHT].y += dashDy;

        vertices[GV_WIDE_BOTTOM].x += dashDx;
        vertices[GV_WIDE_BOTTOM].y += dashDy;

        slopes[GV_WIDE_RIGHT].k = vertices[GV_WIDE_RIGHT].x * dx + vertices[GV_WIDE_RIGHT].y * dy;

        if (pGC->lineStyle == GV_WIDE_DOUBLE || !(dashIndex & 1)) {
            if (pGC->lineStyle == GV_WIDE_ON_OFF &&
                pGC->capStyle == GV_WIDE_PROJECTING) {
                saveRight = vertices[GV_WIDE_RIGHT];
                saveBottom = vertices[GV_WIDE_BOTTOM];
                saveK = slopes[GV_WIDE_RIGHT].k;

                if (!first) {
                    vertices[GV_WIDE_TOP].x -= rdx;
                    vertices[GV_WIDE_TOP].y -= rdy;

                    vertices[GV_WIDE_LEFT].x -= rdx;
                    vertices[GV_WIDE_LEFT].y -= rdy;

                    slopes[GV_WIDE_LEFT].k = vertices[GV_WIDE_LEFT].x *
                        slopes[GV_WIDE_LEFT].dy -
                        vertices[GV_WIDE_LEFT].y * slopes[GV_WIDE_LEFT].dx;
                }

                vertices[GV_WIDE_RIGHT].x += rdx;
                vertices[GV_WIDE_RIGHT].y += rdy;

                vertices[GV_WIDE_BOTTOM].x += rdx;
                vertices[GV_WIDE_BOTTOM].y += rdy;

                slopes[GV_WIDE_RIGHT].k = vertices[GV_WIDE_RIGHT].x *
                    slopes[GV_WIDE_RIGHT].dy -
                    vertices[GV_WIDE_RIGHT].y * slopes[GV_WIDE_RIGHT].dx;
            }
            y = gv_wide_PolyBuildPoly(vertices, slopes, 4, x1, y1,
                                left, right, &nleft, &nright, &h);
            pixel = (dashIndex & 1) ? bgPixel : fgPixel;
            gv_wide_FillPolyHelper(pDrawable, pGC, pixel, spanData, y, h, left, right,
                             nleft, nright);

            if (pGC->lineStyle == GV_WIDE_ON_OFF) {
                switch (pGC->capStyle) {
                case GV_WIDE_PROJECTING:
                    vertices[GV_WIDE_BOTTOM] = saveBottom;
                    vertices[GV_WIDE_RIGHT] = saveRight;
                    slopes[GV_WIDE_RIGHT].k = saveK;
                    break;
                case GV_WIDE_ROUND:
                    if (!first) {
                        if (dx < 0) {
                            lcapFace.xa = -vertices[GV_WIDE_LEFT].x;
                            lcapFace.ya = -vertices[GV_WIDE_LEFT].y;
                            lcapFace.k = slopes[GV_WIDE_LEFT].k;
                        }
                        else {
                            lcapFace.xa = vertices[GV_WIDE_TOP].x;
                            lcapFace.ya = vertices[GV_WIDE_TOP].y;
                            lcapFace.k = -slopes[GV_WIDE_LEFT].k;
                        }
                        gv_wide_LineArc(pDrawable, pGC, pixel, spanData,
                                  &lcapFace, (gv_wide_face_ptr) NULL,
                                  lcenterx, lcentery, false);
                    }
                    if (dx < 0) {
                        rcapFace.xa = vertices[GV_WIDE_BOTTOM].x;
                        rcapFace.ya = vertices[GV_WIDE_BOTTOM].y;
                        rcapFace.k = slopes[GV_WIDE_RIGHT].k;
                    }
                    else {
                        rcapFace.xa = -vertices[GV_WIDE_RIGHT].x;
                        rcapFace.ya = -vertices[GV_WIDE_RIGHT].y;
                        rcapFace.k = -slopes[GV_WIDE_RIGHT].k;
                    }
                    gv_wide_LineArc(pDrawable, pGC, pixel, spanData,
                              (gv_wide_face_ptr) NULL, &rcapFace,
                              rcenterx, rcentery, false);
                    break;
                }
            }
        }
        LRemain -= dashRemain;
        ++dashIndex;
        if (dashIndex == pGC->numInDashList)
            dashIndex = 0;
        dashRemain = pDash[dashIndex];

        lcenterx = rcenterx;
        lcentery = rcentery;

        vertices[GV_WIDE_TOP] = vertices[GV_WIDE_RIGHT];
        vertices[GV_WIDE_LEFT] = vertices[GV_WIDE_BOTTOM];
        slopes[GV_WIDE_LEFT].k = -slopes[GV_WIDE_RIGHT].k;
        first = false;
    }

    if (pGC->lineStyle == GV_WIDE_DOUBLE || !(dashIndex & 1)) {
        vertices[GV_WIDE_TOP].x -= dx;
        vertices[GV_WIDE_TOP].y -= dy;

        vertices[GV_WIDE_LEFT].x -= dx;
        vertices[GV_WIDE_LEFT].y -= dy;

        vertices[GV_WIDE_RIGHT].x = rdy;
        vertices[GV_WIDE_RIGHT].y = -rdx;

        vertices[GV_WIDE_BOTTOM].x = -rdy;
        vertices[GV_WIDE_BOTTOM].y = rdx;

        if (projectRight) {
            vertices[GV_WIDE_RIGHT].x += rdx;
            vertices[GV_WIDE_RIGHT].y += rdy;

            vertices[GV_WIDE_BOTTOM].x += rdx;
            vertices[GV_WIDE_BOTTOM].y += rdy;
            slopes[GV_WIDE_RIGHT].k = vertices[GV_WIDE_RIGHT].x *
                slopes[GV_WIDE_RIGHT].dy - vertices[GV_WIDE_RIGHT].y * slopes[GV_WIDE_RIGHT].dx;
        }
        else
            slopes[GV_WIDE_RIGHT].k = 0;

        if (!first && pGC->lineStyle == GV_WIDE_ON_OFF &&
            pGC->capStyle == GV_WIDE_PROJECTING) {
            vertices[GV_WIDE_TOP].x -= rdx;
            vertices[GV_WIDE_TOP].y -= rdy;

            vertices[GV_WIDE_LEFT].x -= rdx;
            vertices[GV_WIDE_LEFT].y -= rdy;
            slopes[GV_WIDE_LEFT].k = vertices[GV_WIDE_LEFT].x *
                slopes[GV_WIDE_LEFT].dy - vertices[GV_WIDE_LEFT].y * slopes[GV_WIDE_LEFT].dx;
        }
        else
            slopes[GV_WIDE_LEFT].k += dx * dx + dy * dy;

        y = gv_wide_PolyBuildPoly(vertices, slopes, 4, x2, y2,
                            left, right, &nleft, &nright, &h);

        pixel = (dashIndex & 1) ? pGC->bgPixel : pGC->fgPixel;
        gv_wide_FillPolyHelper(pDrawable, pGC, pixel, spanData, y, h, left, right,
                         nleft, nright);
        if (!first && pGC->lineStyle == GV_WIDE_ON_OFF &&
            pGC->capStyle == GV_WIDE_ROUND) {
            lcapFace.x = x2;
            lcapFace.y = y2;
            if (dx < 0) {
                lcapFace.xa = -vertices[GV_WIDE_LEFT].x;
                lcapFace.ya = -vertices[GV_WIDE_LEFT].y;
                lcapFace.k = slopes[GV_WIDE_LEFT].k;
            }
            else {
                lcapFace.xa = vertices[GV_WIDE_TOP].x;
                lcapFace.ya = vertices[GV_WIDE_TOP].y;
                lcapFace.k = -slopes[GV_WIDE_LEFT].k;
            }
            gv_wide_LineArc(pDrawable, pGC, pixel, spanData,
                      &lcapFace, (gv_wide_face_ptr) NULL, rcenterx, rcentery, false);
        }
    }
    dashRemain = ((double) dashRemain) - LRemain;
    if (dashRemain == 0) {
        dashIndex++;
        if (dashIndex == pGC->numInDashList)
            dashIndex = 0;
        dashRemain = pDash[dashIndex];
    }

finish_faces:
    leftFace->x = x1;
    leftFace->y = y1;
    leftFace->dx = dx;
    leftFace->dy = dy;
    leftFace->xa = rdy;
    leftFace->ya = -rdx;
    leftFace->k = k;

    rightFace->x = x2;
    rightFace->y = y2;
    rightFace->dx = -dx;
    rightFace->dy = -dy;
    rightFace->xa = -rdy;
    rightFace->ya = rdx;
    rightFace->k = k;

    *pDashIndex = dashIndex;
    *pDashOffset = pDash[dashIndex] - dashRemain;
}

static bool gv_wide_polyline(gv_wide_target_ptr target,gv_wide_gc_ptr gc,int mode,int64_t count,
                             gv_wide_input read_point,const void *data)
{
    if(count<=0)return true;
    if(!read_point||gc->lineWidth<1||gc->lineWidth>65535||target->stride<target->width)return false;
    gv_wide_point p=read_point(data,0);int64_t x2=p.x,y2=p.y,x1=x2,y1=y2;
    bool selfJoin=false,first=true,somethingDrawn=false,projectRight=false;
    gv_wide_face leftFace={0},rightFace={0},prevRightFace={0},firstFace={0};
    if(count>1){
        if(mode==GV_WIDE_RELATIVE){
            for(int64_t i=1;i<count;++i){p=read_point(data,i);x1+=p.x;y1+=p.y;}
        }else{p=read_point(data,count-1);x1=p.x;y1=p.y;}
        selfJoin=x2==x1&&y2==y1;
    }
    bool projectLeft=gc->capStyle==GV_WIDE_PROJECTING&&!selfJoin;
    for(int64_t i=1;i<count&&!target->failed;++i){
        x1=x2;y1=y2;p=read_point(data,i);x2=p.x;y2=p.y;
        if(mode==GV_WIDE_RELATIVE){x2+=x1;y2+=y1;}
        if(x1!=x2||y1!=y2){
            somethingDrawn=true;
            if(i==count-1&&gc->capStyle==GV_WIDE_PROJECTING&&!selfJoin)projectRight=true;
            gv_wide_WideSegment(target,gc,1,NULL,x1,y1,x2,y2,projectLeft,projectRight,&leftFace,&rightFace);
            if(first){
                if(selfJoin)firstFace=leftFace;
                else if(gc->capStyle==GV_WIDE_ROUND){
                    if(gc->lineWidth==1)gv_wide_LineOnePoint(target,gc,1,NULL,x1,y1);
                    else gv_wide_LineArc(target,gc,1,NULL,&leftFace,NULL,0,0,true);
                }
            }else gv_wide_LineJoin(target,gc,1,NULL,&leftFace,&prevRightFace);
            prevRightFace=rightFace;first=false;projectLeft=false;
        }
        if(i==count-1&&somethingDrawn){
            if(selfJoin)gv_wide_LineJoin(target,gc,1,NULL,&firstFace,&rightFace);
            else if(gc->capStyle==GV_WIDE_ROUND){
                if(gc->lineWidth==1)gv_wide_LineOnePoint(target,gc,1,NULL,x2,y2);
                else gv_wide_LineArc(target,gc,1,NULL,NULL,&rightFace,0,0,true);
            }
        }
    }
    if(!somethingDrawn&&!target->failed){
        projectLeft=gc->capStyle==GV_WIDE_PROJECTING;
        gv_wide_WideSegment(target,gc,1,NULL,x2,y2,x2,y2,projectLeft,projectLeft,&leftFace,&rightFace);
        if(gc->capStyle==GV_WIDE_ROUND){
            gv_wide_LineArc(target,gc,1,NULL,&leftFace,NULL,0,0,true);rightFace.dx=-1;
            gv_wide_LineArc(target,gc,1,NULL,NULL,&rightFace,0,0,true);
        }
    }
    return !target->failed;
}

/***********************************************************

Copyright 1987, 1998  The Open Group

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

Copyright 1987 by Digital Equipment Corporation, Maynard, Massachusetts.

                        All Rights Reserved

Permission to use, copy, modify, and distribute this software and its
documentation for any purpose and without fee is hereby granted,
provided that the above copyright notice appear in all copies and that
both that copyright notice and this permission notice appear in
supporting documentation, and that the name of Digital not be
used in advertising or publicity pertaining to distribution of the
software without specific, written prior permission.

DIGITAL DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE, INCLUDING
ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS, IN NO EVENT SHALL
DIGITAL BE LIABLE FOR ANY SPECIAL, INDIRECT OR CONSEQUENTIAL DAMAGES OR
ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION,
ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS
SOFTWARE.

******************************************************************/

/* Equivalent to miStepDash, with a shared prefix table for bounded lookup
 * rather than walking a long dash list again for every invisible segment. */
static void gv_wide_step_dash(gv_wide_gc_ptr gc,int64_t distance,int64_t *index,int64_t *offset)
{
    uint64_t phase=(gc->dashPrefix[*index]+(uint64_t)*offset+(uint64_t)distance)%gc->dashPrefix[gc->numInDashList];
    int64_t low=0,high=gc->numInDashList;
    while(low<high){int64_t middle=low+(high-low)/2;
        if(gc->dashPrefix[middle+1]<=phase)low=middle+1;else high=middle;}
    *index=low;*offset=phase-gc->dashPrefix[low];
}

static bool gv_wide_dashed_polyline(gv_wide_target_ptr pDrawable,gv_wide_gc_ptr pGC,
    int64_t mode,int64_t npt,gv_wide_input read_point,const void *data)
{
    int64_t x1, y1, x2, y2;
    unsigned long pixel;
    bool projectLeft, projectRight;
    gv_wide_face leftFace, rightFace, prevRightFace;
    gv_wide_face firstFace;
    int64_t first;
    int64_t dashIndex, dashOffset;
    int64_t prevDashIndex;
    gv_wide_point point;int64_t pointIndex=0;
    gv_wide_span_data spanData=NULL;
    bool somethingDrawn = false;
    bool selfJoin;
    bool endIsFg = false, startIsFg = false;
    bool firstIsFg = false, prevIsFg = false;

    if (pGC->lineStyle == GV_WIDE_DOUBLE &&
        (pGC->fillStyle == GV_WIDE_OPAQUE_STIPPLED || pGC->fillStyle == GV_WIDE_TILED)) {
        return gv_wide_polyline(pDrawable,pGC,mode,npt,read_point,data);
    }
    if(npt<=0)return true;
    if(!read_point||pGC->lineWidth<1||pGC->lineWidth>65535||pDrawable->stride<pDrawable->width||
       !pGC->dash||!pGC->dashPrefix||pGC->numInDashList<2||pGC->numInDashList>131070||
       !pGC->dashPrefix[pGC->numInDashList])return false;
    point=read_point(data,0);
    x2 = point.x;
    y2 = point.y;
    first = true;
    selfJoin = false;
    if (mode == GV_WIDE_RELATIVE) {
        int64_t nptTmp;

        x1 = x2;
        y1 = y2;
        nptTmp = npt;
        while (--nptTmp) {
            point=read_point(data,++pointIndex);x1+=point.x;y1+=point.y;
        }
        if (x2 == x1 && y2 == y1)
            selfJoin = true;
    }
    else if ((point=read_point(data,npt-1)),x2==point.x&&y2==point.y) {
        selfJoin = true;
    }
    pointIndex=0;
    projectLeft = pGC->capStyle == GV_WIDE_PROJECTING && !selfJoin;
    projectRight = false;
    dashIndex = 0;
    dashOffset = 0;
    gv_wide_step_dash(pGC,pGC->dashOffset,&dashIndex,&dashOffset);
    while (--npt && !pDrawable->failed) {
        x1 = x2;
        y1 = y2;
        point=read_point(data,++pointIndex);
        x2 = point.x;
        y2 = point.y;
        if (mode == GV_WIDE_RELATIVE) {
            x2 += x1;
            y2 += y1;
        }
        if (x1 != x2 || y1 != y2) {
            somethingDrawn = true;
            if (npt == 1 && pGC->capStyle == GV_WIDE_PROJECTING &&
                (!selfJoin || !firstIsFg))
                projectRight = true;
            prevDashIndex = dashIndex;
            gv_wide_WideDashSegment(pDrawable, pGC, spanData, &dashOffset, &dashIndex,
                              x1, y1, x2, y2,
                              projectLeft, projectRight, &leftFace, &rightFace);
            startIsFg = !(prevDashIndex & 1);
            endIsFg = (dashIndex & 1) ^ (dashOffset != 0);
            if (pGC->lineStyle == GV_WIDE_DOUBLE || startIsFg) {
                pixel = startIsFg ? pGC->fgPixel : pGC->bgPixel;
                if (first || (pGC->lineStyle == GV_WIDE_ON_OFF && !prevIsFg)) {
                    if (first && selfJoin) {
                        firstFace = leftFace;
                        firstIsFg = startIsFg;
                    }
                    else if (pGC->capStyle == GV_WIDE_ROUND)
                        gv_wide_LineArc(pDrawable, pGC, pixel, spanData,
                                  &leftFace, (gv_wide_face_ptr) NULL,
                                  (double) 0.0, (double) 0.0, true);
                }
                else {
                    gv_wide_LineJoin(pDrawable, pGC, pixel, spanData, &leftFace,
                               &prevRightFace);
                }
            }
            prevRightFace = rightFace;
            prevIsFg = endIsFg;
            first = false;
            projectLeft = false;
        }
        if (npt == 1 && somethingDrawn) {
            if (pGC->lineStyle == GV_WIDE_DOUBLE || endIsFg) {
                pixel = endIsFg ? pGC->fgPixel : pGC->bgPixel;
                if (selfJoin && (pGC->lineStyle == GV_WIDE_DOUBLE || firstIsFg)) {
                    gv_wide_LineJoin(pDrawable, pGC, pixel, spanData, &firstFace,
                               &rightFace);
                }
                else {
                    if (pGC->capStyle == GV_WIDE_ROUND)
                        gv_wide_LineArc(pDrawable, pGC, pixel, spanData,
                                  (gv_wide_face_ptr) NULL, &rightFace,
                                  (double) 0.0, (double) 0.0, true);
                }
            }
            else {
                /* glue a cap to the start of the line if
                 * we're OnOffDash and ended on odd dash
                 */
                if (selfJoin && firstIsFg) {
                    pixel = pGC->fgPixel;
                    if (pGC->capStyle == GV_WIDE_PROJECTING)
                        gv_wide_LineProjectingCap(pDrawable, pGC, pixel, spanData,
                                            &firstFace, true,
                                            (double) 0.0, (double) 0.0, true);
                    else if (pGC->capStyle == GV_WIDE_ROUND)
                        gv_wide_LineArc(pDrawable, pGC, pixel, spanData,
                                  &firstFace, (gv_wide_face_ptr) NULL,
                                  (double) 0.0, (double) 0.0, true);
                }
            }
        }
    }
    /* handle crock where all points are coincident */
    if (!somethingDrawn &&
        (pGC->lineStyle == GV_WIDE_DOUBLE || !(dashIndex & 1))) {
        /* not the same as endIsFg computation above */
        pixel = (dashIndex & 1) ? pGC->bgPixel : pGC->fgPixel;
        switch (pGC->capStyle) {
        case GV_WIDE_ROUND:
            gv_wide_LineArc(pDrawable, pGC, pixel, spanData,
                      (gv_wide_face_ptr) NULL, (gv_wide_face_ptr) NULL,
                      (double) x2, (double) y2, false);
            break;
        case GV_WIDE_PROJECTING:
            x1 = pGC->lineWidth;
            gv_wide_FillRectPolyHelper(pDrawable, pGC, pixel, spanData,
                                 x2 - (x1 >> 1), y2 - (x1 >> 1), x1, x1);
            break;
        }
    }
    return !pDrawable->failed;
}

#undef GV_WIDE_CLIP_STEP
#undef GV_WIDE_AROUND
#undef GV_WIDE_SQSECANT
#undef GV_WIDE_INFINITY
#endif
