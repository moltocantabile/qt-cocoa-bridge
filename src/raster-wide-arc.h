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

/* Private Xorg-derived single wide arc geometry. Explicit state owns every
 * output/failure; per-function FP contraction is disabled for raster rounding. */
#ifndef GV_RASTER_WIDE_ARC_H
#define GV_RASTER_WIDE_ARC_H
#include "raster-wide-line.h"
#include <limits.h>
#define GV_WARC_MIN(a,b) ((a)<(b)?(a):(b))
#define GV_WARC_MAX(a,b) ((a)>(b)?(a):(b))
#define GV_WARC_FULLCIRCLE (360*64)
typedef struct {int64_t x,y,width,height,angle1,angle2;} gv_warc_arc;
typedef struct {int64_t x,y,width,height;} gv_warc_rectangle;
typedef struct {gv_wide_target_ptr target;unsigned long pixel;} gv_warc_context;
static void *gv_warc_malloc(gv_warc_context *state,size_t size)
{
    if(state->target->failed)return NULL;
    if(size>64u*1024u*1024u){state->target->failed=true;return NULL;}
    void *p=malloc(size);if(!p)state->target->failed=true;return p;
}
static void *gv_warc_xallocarray(gv_warc_context *state,size_t count,size_t size)
{
    if(size&&count>SIZE_MAX/size){state->target->failed=true;return NULL;}
    return gv_warc_malloc(state,count*size);
}
static void *gv_warc_reallocarray(gv_warc_context *state,void *old,size_t count,size_t size)
{
    if(state->target->failed)return NULL;
    if((size&&count>SIZE_MAX/size)||count*size>64u*1024u*1024u){state->target->failed=true;return NULL;}
    void *p=realloc(old,count*size);if(!p)state->target->failed=true;return p;
}
static int64_t gv_warc_checked_ceil(gv_warc_context *state,double value)
{
    if(!isfinite(value)||value<-(double)(INT64_MAX/4)||value>(double)(INT64_MAX/4)){
        state->target->failed=true;return 0;
    }
    return (int64_t)ceil(value);
}
#define GV_WARC_MIWIDEARCSETUP(x,y,dy,slw,e,xk,xm,yk,ym) \
    x = 0; \
    y = slw >> 1; \
    yk = y << 3; \
    xm = 8; \
    ym = 8; \
    if (dy) \
    { \
	xk = 0; \
	if (slw & 1) \
	    e = -1; \
	else \
	    e = -(y * 4) - 2; \
    } \
    else \
    { \
	y++; \
	yk += 4; \
	xk = -4; \
	if (slw & 1) \
	    e = -(y * 4) - 3; \
	else \
	    e = - (y * 8); \
    }
#define GV_WARC_MIFILLARCSTEP(slw) \
    e += yk; \
    while (e >= 0) \
    { \
	x++; \
	xk -= xm; \
	e += xk; \
    } \
    y--; \
    yk -= ym; \
    slw = (x * 2) + dx; \
    if ((e == xk) && (slw > 1)) \
	slw--
#define GV_WARC_MIFILLINARCSTEP(slw) \
    ine += inyk; \
    while (ine >= 0) \
    { \
	inx++; \
	inxk -= inxm; \
	ine += inxk; \
    } \
    iny--; \
    inyk -= inym; \
    slw = (inx * 2) + dx; \
    if ((ine == inxk) && (slw > 1)) \
	slw--
#define GV_WARC_EPSILON	0.000001
#define GV_WARC_ISEQUAL(a,b) (fabs((a) - (b)) <= GV_WARC_EPSILON)
#define GV_WARC_UNEQUAL(a,b) (fabs((a) - (b)) > GV_WARC_EPSILON)
#define GV_WARC_PTISEQUAL(a,b) (GV_WARC_ISEQUAL(a.x,b.x) && GV_WARC_ISEQUAL(a.y,b.y))
#define GV_WARC_SQSECANT 108.856472512142   /* 1/sin^2(11/2) - for 11o miter cutoff */

/* Point with sub-pixel positioning. */
typedef struct gv_warc__SppPoint {
    double x, y;
} gv_warc_SppPointRec, *gv_warc_SppPointPtr;

typedef struct gv_warc__SppArc {
    double x, y, width, height;
    double angle1, angle2;
} gv_warc_SppArcRec, *gv_warc_SppArcPtr;

static double gv_warc_miDsin(gv_warc_context *state, double a);
static double gv_warc_miDcos(gv_warc_context *state, double a);
static double gv_warc_miDasin(gv_warc_context *state, double v);
static double gv_warc_miDatan2(gv_warc_context *state, double dy, double dx);

/*
 * some interesting semantic interpretation of the protocol:
 *
 * Self intersecting arcs (i.e. those spanning 360 degrees)
 *  never join with other arcs, and are drawn without caps
 *  (unless on/off dashed, in which case each dash segment
 *  is capped, except when the last segment meets the
 *  first segment, when no caps are drawn)
 *
 * double dash arcs are drawn in two parts, first the
 *  odd dashes (drawn in background) then the even dashes
 *  (drawn in foreground).  This means that overlapping
 *  sections of foreground/background are drawn twice,
 *  first in background then in foreground.  The double-draw
 *  occurs even when the function uses the destination values
 *  (e.g. xor mode).  This is the same way the wide-gv_warc_line
 *  code works and should be "fixed".
 *
 */

struct gv_warc_bound {
    double GV_WARC_MIN, GV_WARC_MAX;
};

struct gv_warc_ibound {
    int64_t GV_WARC_MIN, GV_WARC_MAX;
};

#define GV_WARC_boundedLe(value, bounds)\
	((bounds).GV_WARC_MIN <= (value) && (value) <= (bounds).GV_WARC_MAX)

struct gv_warc_line {
    double m, b;
    int64_t valid;
};

#define GV_WARC_intersectLine(y,gv_warc_line) (gv_warc_line.m * (y) + gv_warc_line.b)

/*
 * these are all y value bounds
 */

struct gv_warc_arc_bound {
    struct gv_warc_bound ellipse;
    struct gv_warc_bound inner;
    struct gv_warc_bound outer;
    struct gv_warc_bound right;
    struct gv_warc_bound left;
    struct gv_warc_ibound inneri;
    struct gv_warc_ibound outeri;
};

struct gv_warc_accelerators {
    double tail_y;
    double h2;
    double w2;
    double h4;
    double w4;
    double h2mw2;
    double h2l;
    double w2l;
    double fromIntX;
    double fromIntY;
    struct gv_warc_line left, right;
    int64_t yorgu;
    int64_t yorgl;
    int64_t xorg;
};

struct gv_warc_arc_def {
    double w, h, l;
    double a0, a1;
};

#define GV_WARC_todeg(xAngle)	(((double) (xAngle)) / 64.0)

#define GV_WARC_RIGHT_END	0
#define GV_WARC_LEFT_END	1

typedef struct gv_warc__miArcJoin {
    int64_t arcIndex0, arcIndex1;
    int64_t phase0, phase1;
    int64_t end0, end1;
} gv_warc_miArcJoinRec, *gv_warc_miArcJoinPtr;

typedef struct gv_warc__miArcCap {
    int64_t arcIndex;
    int64_t end;
} gv_warc_miArcCapRec, *gv_warc_miArcCapPtr;

typedef struct gv_warc__miArcFace {
    gv_warc_SppPointRec clock;
    gv_warc_SppPointRec center;
    gv_warc_SppPointRec counterClock;
} gv_warc_miArcFaceRec, *gv_warc_miArcFacePtr;

typedef struct gv_warc__miArcData {
    gv_warc_arc arc;
    int64_t render;                 /* non-zero means render after drawing */
    int64_t join;                   /* related join */
    int64_t cap;                    /* related cap */
    int64_t selfJoin;               /* final dash meets first dash */
    gv_warc_miArcFaceRec bounds[2];
    double x0, y0, x1, y1;
} gv_warc_miArcDataRec, *gv_warc_miArcDataPtr;

/*
 * This is an entire sequence of arcs, computed and categorized according
 * to operation.  miDashArcs generates either one or two of these.
 */

typedef struct gv_warc__miPolyArc {
    int64_t narcs;
    gv_warc_miArcDataPtr arcs;
    int64_t ncaps;
    gv_warc_miArcCapPtr caps;
    int64_t njoins;
    gv_warc_miArcJoinPtr joins;
} gv_warc_miPolyArcRec, *gv_warc_miPolyArcPtr;

typedef struct {
    int64_t lx, lw, rx, rw;
} gv_warc_miArcSpan;

typedef struct {
    gv_warc_miArcSpan *spans;
    int64_t count1, count2, k;
    char top, bot, hole;
} gv_warc_miArcSpanData;

static void gv_warc_newFinalSpan(gv_warc_context *state,int64_t y,int64_t xmin,int64_t xmax)
{
    gv_wide_span(state->target,state->pixel,xmin,y,xmax-xmin);
}
static gv_warc_miArcSpanData *gv_warc_drawArc(gv_warc_context *state, gv_warc_arc * tarc, int64_t l, int64_t a0, int64_t a1,
                              gv_warc_miArcFacePtr right, gv_warc_miArcFacePtr left,
                              gv_warc_miArcSpanData *spdata);
static void gv_warc_drawZeroArc(gv_warc_context *state, gv_wide_target_ptr pDraw, gv_wide_gc_ptr pGC, gv_warc_arc * tarc, int64_t lw,
                        gv_warc_miArcFacePtr left, gv_warc_miArcFacePtr right);
static void gv_warc_miArcCap(gv_warc_context *state, gv_wide_target_ptr pDraw, gv_wide_gc_ptr pGC, gv_warc_miArcFacePtr pFace,
                     int64_t end, int64_t xOrg, int64_t yOrg, double xFtrans,
                     double yFtrans);
static void gv_warc_miRoundCap(gv_warc_context *state, gv_wide_target_ptr pDraw, gv_wide_gc_ptr pGC, gv_warc_SppPointRec pCenter,
                       gv_warc_SppPointRec pEnd, gv_warc_SppPointRec pCorner,
                       gv_warc_SppPointRec pOtherCorner, int64_t fLineEnd,
                       int64_t xOrg, int64_t yOrg, double xFtrans, double yFtrans);
static void gv_warc_miFreeArcs(gv_warc_context *state, gv_warc_miPolyArcPtr arcs, gv_wide_gc_ptr pGC);
static gv_warc_miPolyArcPtr gv_warc_miComputeArcs(gv_warc_context *state, gv_warc_arc * parcs, int64_t narcs, gv_wide_gc_ptr pGC);
static int64_t gv_warc_miGetArcPts(gv_warc_context *state, gv_warc_SppArcPtr parc, int64_t cpt, gv_warc_SppPointPtr * ppPts);

#define GV_WARC_CUBED_ROOT_2	1.2599210498948732038115849718451499938964
#define GV_WARC_CUBED_ROOT_4	1.5874010519681993173435330390930175781250

/*
 * draw one segment of the arc using the arc spans generation routines
 */

static gv_warc_miArcSpanData *
gv_warc_miArcSegment(gv_warc_context *state, gv_wide_target_ptr pDraw, gv_wide_gc_ptr pGC, gv_warc_arc tarc, gv_warc_miArcFacePtr right,
             gv_warc_miArcFacePtr left, gv_warc_miArcSpanData *spdata)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t l = pGC->lineWidth;
    int64_t a0, a1, startAngle, endAngle;
    gv_warc_miArcFacePtr temp;

    if (!l)
        l = 1;

    if (tarc.width == 0 || tarc.height == 0) {
        gv_warc_drawZeroArc(state, pDraw, pGC, &tarc, l, left, right);
        return spdata;
    }

    if (pGC->miTranslate) {
        tarc.x += pDraw->x;
        tarc.y += pDraw->y;
    }

    a0 = tarc.angle1;
    a1 = tarc.angle2;
    if (a1 > GV_WARC_FULLCIRCLE)
        a1 = GV_WARC_FULLCIRCLE;
    else if (a1 < -GV_WARC_FULLCIRCLE)
        a1 = -GV_WARC_FULLCIRCLE;
    if (a1 < 0) {
        startAngle = a0 + a1;
        endAngle = a0;
        temp = right;
        right = left;
        left = temp;
    }
    else {
        startAngle = a0;
        endAngle = a0 + a1;
    }
    /*
     * bounds check the two angles
     */
    if (startAngle < 0)
        startAngle = GV_WARC_FULLCIRCLE - (-startAngle) % GV_WARC_FULLCIRCLE;
    if (startAngle >= GV_WARC_FULLCIRCLE)
        startAngle = startAngle % GV_WARC_FULLCIRCLE;
    if (endAngle < 0)
        endAngle = GV_WARC_FULLCIRCLE - (-endAngle) % GV_WARC_FULLCIRCLE;
    if (endAngle > GV_WARC_FULLCIRCLE)
        endAngle = (endAngle - 1) % GV_WARC_FULLCIRCLE + 1;
    if ((startAngle == endAngle) && a1) {
        startAngle = 0;
        endAngle = GV_WARC_FULLCIRCLE;
    }

    return gv_warc_drawArc(state, &tarc, l, startAngle, endAngle, right, left, spdata);
}

/*

Three equations combine to describe the boundaries of the arc

x^2/w^2 + y^2/h^2 = 1			ellipse itself
(X-x)^2 + (Y-y)^2 = r^2			circle at (x, y) on the ellipse
(Y-y) = (X-x)*w^2*y/(h^2*x)		normal at (x, y) on the ellipse

These lead to a quartic relating Y and y

y^4 - (2Y)y^3 + (Y^2 + (h^4 - w^2*r^2)/(w^2 - h^2))y^2
    - (2Y*h^4/(w^2 - h^2))y + (Y^2*h^4)/(w^2 - h^2) = 0

The reducible cubic obtained from this quartic is

z^3 - (3N)z^2 - 2V = 0

where

N = (Y^2 + (h^4 - w^2*r^2/(w^2 - h^2)))/6
V = w^2*r^2*Y^2*h^4/(4 *(w^2 - h^2)^2)

Let

t = z - N
p = -N^2
q = -N^3 - V

Then we get

t^3 + 3pt + 2q = 0

The discriminant of this cubic is

D = q^2 + p^3

When D > 0, a real root is obtained as

z = N + cbrt(-q+sqrt(D)) + cbrt(-q-sqrt(D))

When D < 0, a real root is obtained as

z = N - 2m*cos(acos(-q/m^3)/3)

where

m = sqrt(|p|) * sign(q)

Given a real root Z of the cubic, the roots of the quartic are the roots
of the two quadratics

y^2 + ((b+A)/2)y + (Z + (bZ - d)/A) = 0

where

A = +/- sqrt(8Z + b^2 - 4c)
b, c, d are the cubic, quadratic, and linear coefficients of the quartic

Some experimentation is then required to determine which solutions
correspond to the inner and outer boundaries.

*/

static void gv_warc_drawQuadrant(gv_warc_context *state, struct gv_warc_arc_def *def, struct gv_warc_accelerators *acc,
                         int64_t a0, int64_t a1, int64_t mask, gv_warc_miArcFacePtr right,
                         gv_warc_miArcFacePtr left, gv_warc_miArcSpanData * spdata);

static void
gv_warc_miComputeCircleSpans(gv_warc_context *state, int64_t lw, gv_warc_arc * parc, gv_warc_miArcSpanData * spdata)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    gv_warc_miArcSpan *span;
    int64_t doinner;
    int64_t x, y, e;
    int64_t xk, yk, xm, ym, dx, dy;
    int64_t slw, inslw;
    int64_t inx = 0, iny, ine = 0;
    int64_t inxk = 0, inyk = 0, inxm = 0, inym = 0;

    doinner = -lw;
    slw = parc->width - doinner;
    y = parc->height >> 1;
    dy = parc->height & 1;
    dx = 1 - dy;
    GV_WARC_MIWIDEARCSETUP(x, y, dy, slw, e, xk, xm, yk, ym);
    inslw = parc->width + doinner;
    if (inslw > 0) {
        spdata->hole = spdata->top;
        GV_WARC_MIWIDEARCSETUP(inx, iny, dy, inslw, ine, inxk, inxm, inyk, inym);
    }
    else {
        spdata->hole = false;
        doinner = -y;
    }
    spdata->count1 = -doinner - spdata->top;
    spdata->count2 = y + doinner;
    span = spdata->spans;
    while (y) {
        GV_WARC_MIFILLARCSTEP(slw);
        span->lx = dy - x;
        if (++doinner <= 0) {
            span->lw = slw;
            span->rx = 0;
            span->rw = span->lx + slw;
        }
        else {
            GV_WARC_MIFILLINARCSTEP(inslw);
            span->lw = x - inx;
            span->rx = dy - inx + inslw;
            span->rw = inx - x + slw - inslw;
        }
        span++;
    }
    if (spdata->bot) {
        if (spdata->count2)
            spdata->count2--;
        else {
            if (lw > (int64_t) parc->height)
                span[-1].rx = span[-1].rw = -((lw - (int64_t) parc->height) >> 1);
            else
                span[-1].rw = 0;
            spdata->count1--;
        }
    }
}

static void
gv_warc_miComputeEllipseSpans(gv_warc_context *state, int64_t lw, gv_warc_arc * parc, gv_warc_miArcSpanData * spdata)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    gv_warc_miArcSpan *span;
    double w, h, r, xorg;
    double Hs, Hf, WH, K, Vk, Nk, Fk, Vr, N, Nc, Z, rs;
    double A, T, b, d, x, y, t, inx, outx = 0.0, hepp, hepm;
    int64_t flip, solution;

    w = (double) parc->width / 2.0;
    h = (double) parc->height / 2.0;
    r = lw / 2.0;
    rs = r * r;
    Hs = h * h;
    WH = w * w - Hs;
    Nk = w * r;
    Vk = (Nk * Hs) / (WH + WH);
    Hf = Hs * Hs;
    Nk = (Hf - Nk * Nk) / WH;
    Fk = Hf / WH;
    hepp = h + GV_WARC_EPSILON;
    hepm = h - GV_WARC_EPSILON;
    K = h + ((lw - 1) >> 1);
    span = spdata->spans;
    if (parc->width & 1)
        xorg = .5;
    else
        xorg = 0.0;
    if (spdata->top) {
        span->lx = 0;
        span->lw = 1;
        span++;
    }
    spdata->count1 = 0;
    spdata->count2 = 0;
    spdata->hole = (spdata->top &&
                    (int64_t) parc->height * lw <= (int64_t) (parc->width * parc->width)
                    && lw < (int64_t) parc->height);
    for (; K > 0.0; K -= 1.0) {
        N = (K * K + Nk) / 6.0;
        Nc = N * N * N;
        Vr = Vk * K;
        t = Nc + Vr * Vr;
        d = Nc + t;
        if (d < 0.0) {
            d = Nc;
            b = N;
            if ((b < 0.0) == (t < 0.0)) {
                b = -b;
                d = -d;
            }
            Z = N - 2.0 * b * cos(acos(-t / d) / 3.0);
            if ((Z < 0.0) == (Vr < 0.0))
                flip = 2;
            else
                flip = 1;
        }
        else {
            d = Vr * sqrt(d);
            Z = N + cbrt(t + d) + cbrt(t - d);
            flip = 0;
        }
        A = sqrt((Z + Z) - Nk);
        T = (Fk - Z) * K / A;
        inx = 0.0;
        solution = false;
        b = -A + K;
        d = b * b - 4 * (Z + T);
        if (d >= 0) {
            d = sqrt(d);
            y = (b + d) / 2;
            if ((y >= 0.0) && (y < hepp)) {
                solution = true;
                if (y > hepm)
                    y = h;
                t = y / h;
                x = w * sqrt(1 - (t * t));
                t = K - y;
                if (rs - (t * t) >= 0)
                    t = sqrt(rs - (t * t));
                else
                    t = 0;
                if (flip == 2)
                    inx = x - t;
                else
                    outx = x + t;
            }
        }
        b = A + K;
        d = b * b - 4 * (Z - T);
        /* Because of the large magnitudes involved, we lose enough precision
         * that sometimes we end up with a negative value near the axis, when
         * it should be positive.  This is a workaround.
         */
        if (d < 0 && !solution)
            d = 0.0;
        if (d >= 0) {
            d = sqrt(d);
            y = (b + d) / 2;
            if (y < hepp) {
                if (y > hepm)
                    y = h;
                t = y / h;
                x = w * sqrt(1 - (t * t));
                t = K - y;
                if (rs - (t * t) >= 0)
                    inx = x - sqrt(rs - (t * t));
                else
                    inx = x;
            }
            y = (b - d) / 2;
            if (y >= 0.0) {
                if (y > hepm)
                    y = h;
                t = y / h;
                x = w * sqrt(1 - (t * t));
                t = K - y;
                if (rs - (t * t) >= 0)
                    t = sqrt(rs - (t * t));
                else
                    t = 0;
                if (flip == 1)
                    inx = x - t;
                else
                    outx = x + t;
            }
        }
        span->lx = gv_warc_checked_ceil(state, xorg - outx);
        if (inx <= 0.0) {
            spdata->count1++;
            span->lw = gv_warc_checked_ceil(state, xorg + outx) - span->lx;
            span->rx = gv_warc_checked_ceil(state, xorg + inx);
            span->rw = -gv_warc_checked_ceil(state, xorg - inx);
        }
        else {
            spdata->count2++;
            span->lw = gv_warc_checked_ceil(state, xorg - inx) - span->lx;
            span->rx = gv_warc_checked_ceil(state, xorg + inx);
            span->rw = gv_warc_checked_ceil(state, xorg + outx) - span->rx;
        }
        span++;
    }
    if (spdata->bot) {
        outx = w + r;
        if (r >= h && r <= w)
            inx = 0.0;
        else if (Nk < 0.0 && -Nk < Hs) {
            inx = w * sqrt(1 + Nk / Hs) - sqrt(rs + Nk);
            if (inx > w - r)
                inx = w - r;
        }
        else
            inx = w - r;
        span->lx = gv_warc_checked_ceil(state, xorg - outx);
        if (inx <= 0.0) {
            span->lw = gv_warc_checked_ceil(state, xorg + outx) - span->lx;
            span->rx = gv_warc_checked_ceil(state, xorg + inx);
            span->rw = -gv_warc_checked_ceil(state, xorg - inx);
        }
        else {
            span->lw = gv_warc_checked_ceil(state, xorg - inx) - span->lx;
            span->rx = gv_warc_checked_ceil(state, xorg + inx);
            span->rw = gv_warc_checked_ceil(state, xorg + outx) - span->rx;
        }
    }
    if (spdata->hole) {
        span = &spdata->spans[spdata->count1];
        span->lw = -span->lx;
        span->rx = 1;
        span->rw = span->lw;
        spdata->count1--;
        spdata->count2++;
    }
}

static double
gv_warc_tailX(gv_warc_context *state, double K,
      struct gv_warc_arc_def *def, struct gv_warc_arc_bound *bounds, struct gv_warc_accelerators *acc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double w, h, r;
    double Hs, Hf, WH, Vk, Nk, Fk, Vr, N, Nc, Z, rs;
    double A, T, b, d, x, y, t, hepp, hepm;
    int64_t flip, solution;
    double xs[2];
    double *xp;

    w = def->w;
    h = def->h;
    r = def->l;
    rs = r * r;
    Hs = acc->h2;
    WH = -acc->h2mw2;
    Nk = def->w * r;
    Vk = (Nk * Hs) / (WH + WH);
    Hf = acc->h4;
    Nk = (Hf - Nk * Nk) / WH;
    if (K == 0.0) {
        if (Nk < 0.0 && -Nk < Hs) {
            xs[0] = w * sqrt(1 + Nk / Hs) - sqrt(rs + Nk);
            xs[1] = w - r;
            if (acc->left.valid && GV_WARC_boundedLe(K, bounds->left) &&
                !GV_WARC_boundedLe(K, bounds->outer) && xs[0] >= 0.0 && xs[1] >= 0.0)
                return xs[1];
            if (acc->right.valid && GV_WARC_boundedLe(K, bounds->right) &&
                !GV_WARC_boundedLe(K, bounds->inner) && xs[0] <= 0.0 && xs[1] <= 0.0)
                return xs[1];
            return xs[0];
        }
        return w - r;
    }
    Fk = Hf / WH;
    hepp = h + GV_WARC_EPSILON;
    hepm = h - GV_WARC_EPSILON;
    N = (K * K + Nk) / 6.0;
    Nc = N * N * N;
    Vr = Vk * K;
    xp = xs;
    xs[0] = 0.0;
    t = Nc + Vr * Vr;
    d = Nc + t;
    if (d < 0.0) {
        d = Nc;
        b = N;
        if ((b < 0.0) == (t < 0.0)) {
            b = -b;
            d = -d;
        }
        Z = N - 2.0 * b * cos(acos(-t / d) / 3.0);
        if ((Z < 0.0) == (Vr < 0.0))
            flip = 2;
        else
            flip = 1;
    }
    else {
        d = Vr * sqrt(d);
        Z = N + cbrt(t + d) + cbrt(t - d);
        flip = 0;
    }
    A = sqrt((Z + Z) - Nk);
    T = (Fk - Z) * K / A;
    solution = false;
    b = -A + K;
    d = b * b - 4 * (Z + T);
    if (d >= 0 && flip == 2) {
        d = sqrt(d);
        y = (b + d) / 2;
        if ((y >= 0.0) && (y < hepp)) {
            solution = true;
            if (y > hepm)
                y = h;
            t = y / h;
            x = w * sqrt(1 - (t * t));
            t = K - y;
            if (rs - (t * t) >= 0)
                t = sqrt(rs - (t * t));
            else
                t = 0;
            *xp++ = x - t;
        }
    }
    b = A + K;
    d = b * b - 4 * (Z - T);
    /* Because of the large magnitudes involved, we lose enough precision
     * that sometimes we end up with a negative value near the axis, when
     * it should be positive.  This is a workaround.
     */
    if (d < 0 && !solution)
        d = 0.0;
    if (d >= 0) {
        d = sqrt(d);
        y = (b + d) / 2;
        if (y < hepp) {
            if (y > hepm)
                y = h;
            t = y / h;
            x = w * sqrt(1 - (t * t));
            t = K - y;
            if (rs - (t * t) >= 0)
                *xp++ = x - sqrt(rs - (t * t));
            else
                *xp++ = x;
        }
        y = (b - d) / 2;
        if (y >= 0.0 && flip == 1) {
            if (y > hepm)
                y = h;
            t = y / h;
            x = w * sqrt(1 - (t * t));
            t = K - y;
            if (rs - (t * t) >= 0)
                t = sqrt(rs - (t * t));
            else
                t = 0;
            *xp++ = x - t;
        }
    }
    if (xp > &xs[1]) {
        if (acc->left.valid && GV_WARC_boundedLe(K, bounds->left) &&
            !GV_WARC_boundedLe(K, bounds->outer) && xs[0] >= 0.0 && xs[1] >= 0.0)
            return xs[1];
        if (acc->right.valid && GV_WARC_boundedLe(K, bounds->right) &&
            !GV_WARC_boundedLe(K, bounds->inner) && xs[0] <= 0.0 && xs[1] <= 0.0)
            return xs[1];
    }
    return xs[0];
}

static gv_warc_miArcSpanData *
gv_warc_miComputeWideEllipse(gv_warc_context *state, int64_t lw, gv_warc_arc * parc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    gv_warc_miArcSpanData *spdata = NULL;
    int64_t k;

    if (!lw)
        lw = 1;
    k = (parc->height >> 1) + ((lw - 1) >> 1);
    spdata = gv_warc_malloc(state, sizeof(gv_warc_miArcSpanData) + sizeof(gv_warc_miArcSpan) * (k + 2));
    if (!spdata)
        return NULL;
    spdata->spans = (gv_warc_miArcSpan *) (spdata + 1);
    spdata->k = k;
    spdata->top = !(lw & 1) && !(parc->width & 1);
    spdata->bot = !(parc->height & 1);
    if (parc->width == parc->height)
        gv_warc_miComputeCircleSpans(state, lw, parc, spdata);
    else
        gv_warc_miComputeEllipseSpans(state, lw, parc, spdata);
    return spdata;
}

static void
gv_warc_miFillWideEllipse(gv_warc_context *state, gv_wide_target_ptr pDraw, gv_wide_gc_ptr pGC, gv_warc_arc * parc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    gv_wide_point_ptr points;
    gv_wide_point_ptr pts;
    int64_t *widths;
    int64_t *wids;
    gv_warc_miArcSpanData *spdata;
    gv_warc_miArcSpan *span;
    int64_t xorg, yorgu, yorgl;
    int64_t n;

    yorgu = parc->height + pGC->lineWidth;
    n = (sizeof(int64_t) * 2) * yorgu;
    widths = gv_warc_malloc(state, n + (sizeof(gv_wide_point) * 2) * yorgu);
    if (!widths)
        return;
    points = (gv_wide_point_ptr) ((char *) widths + n);
    spdata = gv_warc_miComputeWideEllipse(state, (int64_t) pGC->lineWidth, parc);
    if (!spdata) {
        free(widths);
        return;
    }
    pts = points;
    wids = widths;
    span = spdata->spans;
    xorg = parc->x + (parc->width >> 1);
    yorgu = parc->y + (parc->height >> 1);
    yorgl = yorgu + (parc->height & 1);
    if (pGC->miTranslate) {
        xorg += pDraw->x;
        yorgu += pDraw->y;
        yorgl += pDraw->y;
    }
    yorgu -= spdata->k;
    yorgl += spdata->k;
    if (spdata->top) {
        pts->x = xorg;
        pts->y = yorgu - 1;
        pts++;
        *wids++ = 1;
        span++;
    }
    for (n = spdata->count1; --n >= 0;) {
        pts[0].x = xorg + span->lx;
        pts[0].y = yorgu;
        wids[0] = span->lw;
        pts[1].x = pts[0].x;
        pts[1].y = yorgl;
        wids[1] = wids[0];
        yorgu++;
        yorgl--;
        pts += 2;
        wids += 2;
        span++;
    }
    if (spdata->hole) {
        pts[0].x = xorg;
        pts[0].y = yorgl;
        wids[0] = 1;
        pts++;
        wids++;
    }
    for (n = spdata->count2; --n >= 0;) {
        pts[0].x = xorg + span->lx;
        pts[0].y = yorgu;
        wids[0] = span->lw;
        pts[1].x = xorg + span->rx;
        pts[1].y = pts[0].y;
        wids[1] = span->rw;
        pts[2].x = pts[0].x;
        pts[2].y = yorgl;
        wids[2] = wids[0];
        pts[3].x = pts[1].x;
        pts[3].y = pts[2].y;
        wids[3] = wids[1];
        yorgu++;
        yorgl--;
        pts += 4;
        wids += 4;
        span++;
    }
    if (spdata->bot) {
        if (span->rw <= 0) {
            pts[0].x = xorg + span->lx;
            pts[0].y = yorgu;
            wids[0] = span->lw;
            pts++;
            wids++;
        }
        else {
            pts[0].x = xorg + span->lx;
            pts[0].y = yorgu;
            wids[0] = span->lw;
            pts[1].x = xorg + span->rx;
            pts[1].y = pts[0].y;
            wids[1] = span->rw;
            pts += 2;
            wids += 2;
        }
    }
    free(spdata);
    for(int64_t i=0;i<pts-points;++i)gv_wide_span(state->target,state->pixel,points[i].x,points[i].y,widths[i]);

    free(widths);
}

/*
 * miPolyArc strategy:
 *
 * If arc is zero width and solid, we don't have to worry about the rasterop
 * or join styles.  For wide solid circles, we use a fast integer algorithm.
 * For wide solid ellipses, we use special case floating point code.
 * Otherwise, we set up pDrawTo and pGCTo according to the rasterop, then
 * draw using pGCTo and pDrawTo.  If the raster-op was "tricky," that is,
 * if it involves the destination, then we use PushPixels to move the bits
 * from the scratch drawable to pDraw. (See the wide gv_warc_line code for a
 * fuller explanation of this.)
 */

static int64_t
gv_warc_GetFPolyYBounds(gv_warc_context *state, gv_warc_SppPointPtr pts, int64_t n, double yFtrans, int64_t *by, int64_t *ty)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    gv_warc_SppPointPtr ptMin;
    double ymin, ymax;
    gv_warc_SppPointPtr ptsStart = pts;

    ptMin = pts;
    ymin = ymax = (pts++)->y;

    while (--n > 0) {
        if (pts->y < ymin) {
            ptMin = pts;
            ymin = pts->y;
        }
        if (pts->y > ymax)
            ymax = pts->y;

        pts++;
    }

    *by = gv_warc_checked_ceil(state, ymin + yFtrans);
    *ty = gv_warc_checked_ceil(state, ymax + yFtrans - 1);
    return ptMin - ptsStart;
}

/*
 *	miFillSppPoly written by Todd Newman; April. 1987.
 *
 *	Fill a convex polygon.  If the given polygon
 *	is not convex, then the result is undefined.
 *	The algorithm is to order the edges from smallest
 *	y to largest by partitioning the array into a left
 *	edge list and a right edge list.  The algorithm used
 *	to traverse each edge is digital differencing analyzer
 *	gv_warc_line algorithm with y as the major axis. There's some funny linear
 *	interpolation involved because of the subpixel postioning.
 */
static void
gv_warc_miFillSppPoly(gv_warc_context *state, gv_wide_target_ptr dst, gv_wide_gc_ptr pgc, int64_t count,    /* number of points */
              gv_warc_SppPointPtr ptsIn,        /* the points */
              int64_t xTrans, int64_t yTrans,   /* Translate each point by this */
              double xFtrans, double yFtrans    /* translate before conversion
                                                   by this amount.  This provides
                                                   a mechanism to match rounding
                                                   errors with any shape that must
                                                   meet the polygon exactly.
                                                 */
    )
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double xl = 0.0, xr = 0.0,  /* x vals of left and right edges */
        ml = 0.0,               /* left edge slope */
        mr = 0.0,               /* right edge slope */
        dy,                     /* delta y */
        i;                      /* loop counter */
    int64_t y,                      /* current scanline */
     j, imin,                   /* index of vertex with smallest y */
     ymin,                      /* y-extents of polygon */
     ymax, *width, *FirstWidth, /* output buffer */
    *Marked;                    /* set if this vertex has been used */
    int64_t left, right,            /* indices to first endpoints */
     nextleft, nextright;       /* indices to second endpoints */
    gv_wide_point_ptr ptsOut, FirstPoint;     /* output buffer */

    if (pgc->miTranslate) {
        xTrans += dst->x;
        yTrans += dst->y;
    }

    imin = gv_warc_GetFPolyYBounds(state, ptsIn, count, yFtrans, &ymin, &ymax);

    y = ymax - ymin + 1;
    if ((count < 3) || (y <= 0))
        return;
    ptsOut = FirstPoint = gv_warc_xallocarray(state, y, sizeof(gv_wide_point));
    width = FirstWidth = gv_warc_xallocarray(state, y, sizeof(int64_t));
    Marked = gv_warc_xallocarray(state, count, sizeof(int64_t));

    if (!ptsOut || !width || !Marked) {
        free(Marked);
        free(width);
        free(ptsOut);
        return;
    }

    for (j = 0; j < count; j++)
        Marked[j] = 0;
    nextleft = nextright = imin;
    Marked[imin] = -1;
    y = gv_warc_checked_ceil(state, ptsIn[nextleft].y + yFtrans);

    /*
     *  loop through all edges of the polygon
     */
    do {
        /* add a left edge if we need to */
        if ((y > (ptsIn[nextleft].y + yFtrans) ||
             GV_WARC_ISEQUAL(y, ptsIn[nextleft].y + yFtrans)) &&
            Marked[nextleft] != 1) {
            Marked[nextleft]++;
            left = nextleft++;

            /* find the next edge, considering the end conditions */
            if (nextleft >= count)
                nextleft = 0;

            /* now compute the starting point and slope */
            dy = ptsIn[nextleft].y - ptsIn[left].y;
            if (dy != 0.0) {
                ml = (ptsIn[nextleft].x - ptsIn[left].x) / dy;
                dy = y - (ptsIn[left].y + yFtrans);
                xl = (ptsIn[left].x + xFtrans) + ml * GV_WARC_MAX(dy, 0);
            }
        }

        /* add a right edge if we need to */
        if ((y > ptsIn[nextright].y + yFtrans) ||
            (GV_WARC_ISEQUAL(y, ptsIn[nextright].y + yFtrans)
             && Marked[nextright] != 1)) {
            Marked[nextright]++;
            right = nextright--;

            /* find the next edge, considering the end conditions */
            if (nextright < 0)
                nextright = count - 1;

            /* now compute the starting point and slope */
            dy = ptsIn[nextright].y - ptsIn[right].y;
            if (dy != 0.0) {
                mr = (ptsIn[nextright].x - ptsIn[right].x) / dy;
                dy = y - (ptsIn[right].y + yFtrans);
                xr = (ptsIn[right].x + xFtrans) + mr * GV_WARC_MAX(dy, 0);
            }
        }

        /*
         *  generate scans to fill while we still have
         *  a right edge as well as a left edge.
         */
        i = (GV_WARC_MIN(ptsIn[nextleft].y, ptsIn[nextright].y) + yFtrans) - y;

        if (i < GV_WARC_EPSILON) {
            if (Marked[nextleft] && Marked[nextright]) {
                /* Arrgh, we're trapped! (no more points)
                 * Out, we've got to get out of here before this decadence saps
                 * our will completely! */
                break;
            }
            continue;
        }
        else {
            j = (int64_t) i;
            if (!j)
                j++;
        }
        while (j > 0) {
            int64_t cxl, cxr;

            ptsOut->y = (y) + yTrans;

            cxl = gv_warc_checked_ceil(state, xl);
            cxr = gv_warc_checked_ceil(state, xr);
            /* reverse the edges if necessary */
            if (xl < xr) {
                *(width++) = cxr - cxl;
                (ptsOut++)->x = cxl + xTrans;
            }
            else {
                *(width++) = cxl - cxr;
                (ptsOut++)->x = cxr + xTrans;
            }
            y++;

            /* increment down the edges */
            xl += ml;
            xr += mr;
            j--;
        }
    } while (y <= ymax);

    /* Finally, fill the spans we've collected */
    for(int64_t i=0;i<ptsOut-FirstPoint;++i)gv_wide_span(state->target,state->pixel,FirstPoint[i].x,FirstPoint[i].y,FirstWidth[i]);
    free(Marked);
    free(FirstWidth);
    free(FirstPoint);
}

 /*ARGSUSED*/ static void
gv_warc_miArcCap(gv_warc_context *state, gv_wide_target_ptr pDraw,
         gv_wide_gc_ptr pGC,
         gv_warc_miArcFacePtr pFace,
         int64_t end, int64_t xOrg, int64_t yOrg, double xFtrans, double yFtrans)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;(void)end;
    gv_warc_SppPointRec corner, otherCorner, center, endPoint, poly[5];

    corner = pFace->clock;
    otherCorner = pFace->counterClock;
    center = pFace->center;
    double cx=xOrg+xFtrans+center.x,cy=yOrg+yFtrans+center.y;
    double reach=pGC->capStyle==GV_WIDE_ROUND ? pGC->lineWidth/2.0+2:pGC->lineWidth+2;
    if(cx+reach<0||cy+reach<0||cx-reach>state->target->width||cy-reach>state->target->height)return;

    switch (pGC->capStyle) {
    case GV_WIDE_PROJECTING:
        poly[0].x = otherCorner.x;
        poly[0].y = otherCorner.y;
        poly[1].x = corner.x;
        poly[1].y = corner.y;
        poly[2].x = corner.x - (center.y - corner.y);
        poly[2].y = corner.y + (center.x - corner.x);
        poly[3].x = otherCorner.x - (otherCorner.y - center.y);
        poly[3].y = otherCorner.y + (otherCorner.x - center.x);
        poly[4].x = otherCorner.x;
        poly[4].y = otherCorner.y;
        gv_warc_miFillSppPoly(state, pDraw, pGC, 5, poly, xOrg, yOrg, xFtrans, yFtrans);
        break;
    case GV_WIDE_ROUND:
        /*
         * miRoundCap just needs these to be unequal.
         */
        endPoint = center;
        endPoint.x = endPoint.x + 100;
        gv_warc_miRoundCap(state, pDraw, pGC, center, endPoint, corner, otherCorner, 0,
                   -xOrg, -yOrg, xFtrans, yFtrans);
        break;
    }
}

/* MIROUNDCAP -- a private helper function
 * Put Rounded cap on end. pCenter is the center of this end of the gv_warc_line
 * pEnd is the center of the other end of the gv_warc_line. pCorner is one of the
 * two corners at this end of the gv_warc_line.
 * NOTE:  pOtherCorner must be counter-clockwise from pCorner.
 */
 /*ARGSUSED*/ static void
gv_warc_miRoundCap(gv_warc_context *state, gv_wide_target_ptr pDraw,
           gv_wide_gc_ptr pGC,
           gv_warc_SppPointRec pCenter,
           gv_warc_SppPointRec pEnd,
           gv_warc_SppPointRec pCorner,
           gv_warc_SppPointRec pOtherCorner,
           int64_t fLineEnd, int64_t xOrg, int64_t yOrg, double xFtrans, double yFtrans)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;(void)fLineEnd;
    int64_t cpt;
    double width;
    gv_warc_SppArcRec arc;
    gv_warc_SppPointPtr pArcPts;

    width = (pGC->lineWidth ? (double) pGC->lineWidth : (double) 1);

    arc.x = pCenter.x - width / 2;
    arc.y = pCenter.y - width / 2;
    arc.width = width;
    arc.height = width;
    arc.angle1 = -gv_warc_miDatan2(state, pCorner.y - pCenter.y, pCorner.x - pCenter.x);
    if (GV_WARC_PTISEQUAL(pCenter, pEnd))
        arc.angle2 = -180.0;
    else {
        arc.angle2 =
            -gv_warc_miDatan2(state, pOtherCorner.y - pCenter.y,
                      pOtherCorner.x - pCenter.x) - arc.angle1;
        if (arc.angle2 < 0)
            arc.angle2 += 360.0;
    }
    pArcPts = (gv_warc_SppPointPtr) NULL;
    if ((cpt = gv_warc_miGetArcPts(state, &arc, 0, &pArcPts))) {
        /* by drawing with miFillSppPoly and setting the endpoints of the arc
         * to be the corners, we assure that the cap will meet up with the
         * rest of the gv_warc_line */
        gv_warc_miFillSppPoly(state, pDraw, pGC, cpt, pArcPts, -xOrg, -yOrg, xFtrans, yFtrans);
    }
    free(pArcPts);
}

/*
 * To avoid inaccuracy at the cardinal points, use trig functions
 * which are exact for those angles
 */

#ifndef M_PI
#define M_PI	3.14159265358979323846
#endif
#ifndef M_PI_2
#define M_PI_2	1.57079632679489661923
#endif

#define GV_WARC_Dsin(d)	((d) == 0.0 ? 0.0 : ((d) == 90.0 ? 1.0 : sin(d*M_PI/180.0)))
#define GV_WARC_Dcos(d)	((d) == 0.0 ? 1.0 : ((d) == 90.0 ? 0.0 : cos(d*M_PI/180.0)))
#define GV_WARC_mod(a,b)	((a) >= 0 ? (a) % (b) : (b) - (-(a)) % (b))

static double
gv_warc_miDcos(gv_warc_context *state, double a)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t i;

    if (floor(a / 90) == a / 90) {
        i = (int64_t) (a / 90.0);
        switch (GV_WARC_mod(i, 4)) {
        case 0:
            return 1;
        case 1:
            return 0;
        case 2:
            return -1;
        case 3:
            return 0;
        }
    }
    return cos(a * M_PI / 180.0);
}

static double
gv_warc_miDsin(gv_warc_context *state, double a)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t i;

    if (floor(a / 90) == a / 90) {
        i = (int64_t) (a / 90.0);
        switch (GV_WARC_mod(i, 4)) {
        case 0:
            return 0;
        case 1:
            return 1;
        case 2:
            return 0;
        case 3:
            return -1;
        }
    }
    return sin(a * M_PI / 180.0);
}

static double
gv_warc_miDasin(gv_warc_context *state, double v)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    if (v == 0)
        return 0.0;
    if (v == 1.0)
        return 90.0;
    if (v == -1.0)
        return -90.0;
    return asin(v) * (180.0 / M_PI);
}

static double
gv_warc_miDatan2(gv_warc_context *state, double dy, double dx)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    if (dy == 0) {
        if (dx >= 0)
            return 0.0;
        return 180.0;
    }
    else if (dx == 0) {
        if (dy > 0)
            return 90.0;
        return -90.0;
    }
    else if (fabs(dy) == fabs(dx)) {
        if (dy > 0) {
            if (dx > 0)
                return 45.0;
            return 135.0;
        }
        else {
            if (dx > 0)
                return 315.0;
            return 225.0;
        }
    }
    else {
        return atan2(dy, dx) * (180.0 / M_PI);
    }
}

/* MIGETARCPTS -- Converts an arc into a set of gv_warc_line segments -- a helper
 * routine for filled arc and gv_warc_line (round cap) code.
 * Returns the number of points in the arc.  Note that it takes a pointer
 * to a pointer to where it should put the points and an index (cpt).
 * This procedure allocates the space necessary to fit the arc points.
 * Sometimes it's convenient for those points to be at the end of an existing
 * array. (For example, if we want to leave a spare point to make sectors
 * instead of segments.)  So we pass in the gv_warc_malloc(state, )ed chunk that contains the
 * array and an index saying where we should start stashing the points.
 * If there isn't an array already, we just pass in a null pointer and
 * count on realloc() to handle the null pointer correctly.
 */
static int64_t
gv_warc_miGetArcPts(gv_warc_context *state, gv_warc_SppArcPtr parc,     /* points to an arc */
            int64_t cpt,            /* number of points already in arc list */
            gv_warc_SppPointPtr * ppPts)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;                               /* pointer to pointer to arc-list -- modified */
    double st,                  /* Start Theta, start angle */
     et,                        /* End Theta, offset from start theta */
     dt,                        /* Delta Theta, angle to sweep ellipse */
     cdt,                       /* Cos Delta Theta, actually 2 cos(dt) */
     x0, y0,                    /* the recurrence formula needs two points to start */
     x1, y1, x2, y2,            /* this will be the new point generated */
     xc, yc;                    /* the center point */
    int64_t count, i;
    gv_warc_SppPointPtr poly;

    /* The spec says that positive angles indicate counterclockwise motion.
     * Given our coordinate system (with 0,0 in the upper left corner),
     * the screen appears flipped in Y.  The easiest fix is to negate the
     * angles given */

    st = -parc->angle1;

    et = -parc->angle2;

    /* Try to get a delta theta that is within 1/2 pixel.  Then adjust it
     * so that it divides evenly into the total.
     * I'm just using cdt 'cause I'm lazy.
     */
    cdt = parc->width;
    if (parc->height > cdt)
        cdt = parc->height;
    cdt /= 2.0;
    if (cdt <= 0)
        return 0;
    if (cdt < 1.0)
        cdt = 1.0;
    dt = gv_warc_miDasin(state, 1.0 / cdt);    /* minimum step necessary */
    count = et / dt;
    count = llabs(count) + 1;
    dt = et / count;
    count++;

    cdt = 2 * gv_warc_miDcos(state, dt);
    if (!(poly = gv_warc_reallocarray(state, *ppPts, cpt + count, sizeof(gv_warc_SppPointRec))))
        return 0;
    *ppPts = poly;

    xc = parc->width / 2.0;     /* store half width and half height */
    yc = parc->height / 2.0;

    x0 = xc * gv_warc_miDcos(state, st);
    y0 = yc * gv_warc_miDsin(state, st);
    x1 = xc * gv_warc_miDcos(state, st + dt);
    y1 = yc * gv_warc_miDsin(state, st + dt);
    xc += parc->x;              /* by adding initial point, these become */
    yc += parc->y;              /* the center point */

    poly[cpt].x = (xc + x0);
    poly[cpt].y = (yc + y0);
    poly[cpt + 1].x = (xc + x1);
    poly[cpt + 1].y = (yc + y1);

    for (i = 2; i < count; i++) {
        x2 = cdt * x1 - x0;
        y2 = cdt * y1 - y0;

        poly[cpt + i].x = (xc + x2);
        poly[cpt + i].y = (yc + y2);

        x0 = x1;
        y0 = y1;
        x1 = x2;
        y1 = y2;
    }
    /* adjust the last point */
    if (fabs(parc->angle2) >= 360.0)
        poly[cpt + i - 1] = poly[0];
    else {
        poly[cpt + i - 1].x = (gv_warc_miDcos(state, st + et) * parc->width / 2.0 + xc);
        poly[cpt + i - 1].y = (gv_warc_miDsin(state, st + et) * parc->height / 2.0 + yc);
    }

    return count;
}

struct gv_warc_arcData {
    double x0, y0, x1, y1;
    int64_t selfJoin;
};

#define GV_WARC_ADD_REALLOC_STEP	20

static void
gv_warc_addCap(gv_warc_context *state, gv_warc_miArcCapPtr * capsp, int64_t *ncapsp, int64_t *sizep, int64_t end, int64_t arcIndex)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t newsize;
    gv_warc_miArcCapPtr cap;

    if (*ncapsp == *sizep) {
        newsize = *sizep ? *sizep * 2 : GV_WARC_ADD_REALLOC_STEP;
        cap = gv_warc_reallocarray(state, *capsp, newsize, sizeof(**capsp));
        if (!cap)
            return;
        *sizep = newsize;
        *capsp = cap;
    }
    cap = &(*capsp)[*ncapsp];
    cap->end = end;
    cap->arcIndex = arcIndex;
    ++*ncapsp;
}

static void
gv_warc_addJoin(gv_warc_context *state, gv_warc_miArcJoinPtr * joinsp,
        int64_t *njoinsp,
        int64_t *sizep,
        int64_t end0, int64_t index0, int64_t phase0, int64_t end1, int64_t index1, int64_t phase1)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t newsize;
    gv_warc_miArcJoinPtr join;

    if (*njoinsp == *sizep) {
        newsize = *sizep ? *sizep * 2 : GV_WARC_ADD_REALLOC_STEP;
        join = gv_warc_reallocarray(state, *joinsp, newsize, sizeof(**joinsp));
        if (!join)
            return;
        *sizep = newsize;
        *joinsp = join;
    }
    join = &(*joinsp)[*njoinsp];
    join->end0 = end0;
    join->arcIndex0 = index0;
    join->phase0 = phase0;
    join->end1 = end1;
    join->arcIndex1 = index1;
    join->phase1 = phase1;
    ++*njoinsp;
}

static gv_warc_miArcDataPtr
gv_warc_addArc(gv_warc_context *state, gv_warc_miArcDataPtr * arcsp, int64_t *narcsp, int64_t *sizep, gv_warc_arc * xarc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t newsize;
    gv_warc_miArcDataPtr arc;

    if (*narcsp == *sizep) {
        newsize = *sizep ? *sizep * 2 : GV_WARC_ADD_REALLOC_STEP;
        arc = gv_warc_reallocarray(state, *arcsp, newsize, sizeof(**arcsp));
        if (!arc)
            return NULL;
        *sizep = newsize;
        *arcsp = arc;
    }
    arc = &(*arcsp)[*narcsp];
    arc->arc = *xarc;
    ++*narcsp;
    return arc;
}

static void
gv_warc_miFreeArcs(gv_warc_context *state, gv_warc_miPolyArcPtr arcs, gv_wide_gc_ptr pGC)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t iphase;

    for (iphase = ((pGC->lineStyle == GV_WIDE_DOUBLE) ? 1 : 0);
         iphase >= 0; iphase--) {
        if (arcs[iphase].narcs > 0)
            free(arcs[iphase].arcs);
        if (arcs[iphase].njoins > 0)
            free(arcs[iphase].joins);
        if (arcs[iphase].ncaps > 0)
            free(arcs[iphase].caps);
    }
    free(arcs);
}

/*
 * map angles to radial distance.  This only deals with the first quadrant
 */

/*
 * a polygonal approximation to the arc for computing arc lengths
 */

#define GV_WARC_DASH_MAP_SIZE	91

#define GV_WARC_dashIndexToAngle(di)	((((double) (di)) * 90.0) / ((double) GV_WARC_DASH_MAP_SIZE - 1))
#define GV_WARC_xAngleToDashIndex(xa)	((((long) (xa)) * (GV_WARC_DASH_MAP_SIZE - 1)) / (90 * 64))
#define GV_WARC_dashIndexToXAngle(di)	((((long) (di)) * (90 * 64)) / (GV_WARC_DASH_MAP_SIZE - 1))
#define GV_WARC_dashXAngleStep	(((double) (90 * 64)) / ((double) (GV_WARC_DASH_MAP_SIZE - 1)))

typedef struct {
    double map[GV_WARC_DASH_MAP_SIZE];
} gv_warc_dashMap;

static int64_t gv_warc_computeAngleFromPath(gv_warc_context *state, int64_t startAngle, int64_t endAngle, gv_warc_dashMap * map,
                                int64_t *lenp, int64_t backwards);

static void
gv_warc_computeDashMap(gv_warc_context *state, gv_warc_arc * arcp, gv_warc_dashMap * map)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t di;
    double a, x, y, prevx = 0.0, prevy = 0.0, dist;

    for (di = 0; di < GV_WARC_DASH_MAP_SIZE; di++) {
        a = GV_WARC_dashIndexToAngle(di);
        x = ((double) arcp->width / 2.0) * gv_warc_miDcos(state, a);
        y = ((double) arcp->height / 2.0) * gv_warc_miDsin(state, a);
        if (di == 0) {
            map->map[di] = 0.0;
        }
        else {
            dist = hypot(x - prevx, y - prevy);
            map->map[di] = map->map[di - 1] + dist;
        }
        prevx = x;
        prevy = y;
    }
}

typedef enum { GV_WARC_HORIZONTAL, GV_WARC_VERTICAL, GV_WARC_OTHER } gv_warc_arcTypes;

/* this routine is a bit gory */

static gv_warc_miPolyArcPtr
gv_warc_miComputeArcs(gv_warc_context *state, gv_warc_arc * parcs, int64_t narcs, gv_wide_gc_ptr pGC)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t isDashed, isDoubleDash;
    int64_t dashOffset;
    gv_warc_miPolyArcPtr arcs;
    int64_t start, i, j, k = 0, nexti, nextk = 0;
    int64_t joinSize[2];
    int64_t capSize[2];
    int64_t arcSize[2];
    int64_t angle2;
    double a0, a1;
    struct gv_warc_arcData *data;
    gv_warc_miArcDataPtr arc;
    gv_warc_arc xarc;
    int64_t iphase, prevphase = 0, joinphase;
    int64_t arcsJoin;
    int64_t selfJoin;

    int64_t iDash = 0, dashRemaining = 0;
    int64_t iDashStart = 0, dashRemainingStart = 0, iphaseStart;
    int64_t startAngle, spanAngle, endAngle, backwards = 0;
    int64_t prevDashAngle, dashAngle;
    gv_warc_dashMap map;

    isDashed = !(pGC->lineStyle == GV_WIDE_SOLID);
    isDoubleDash = (pGC->lineStyle == GV_WIDE_DOUBLE);
    dashOffset = pGC->dashOffset;

    data = gv_warc_xallocarray(state, narcs, sizeof(struct gv_warc_arcData));
    if (!data)
        return NULL;
    arcs = gv_warc_xallocarray(state, isDoubleDash ? 2 : 1, sizeof(*arcs));
    if (!arcs) {
        free(data);
        return NULL;
    }
    for (i = 0; i < narcs; i++) {
        a0 = GV_WARC_todeg(parcs[i].angle1);
        angle2 = parcs[i].angle2;
        if (angle2 > GV_WARC_FULLCIRCLE)
            angle2 = GV_WARC_FULLCIRCLE;
        else if (angle2 < -GV_WARC_FULLCIRCLE)
            angle2 = -GV_WARC_FULLCIRCLE;
        data[i].selfJoin = angle2 == GV_WARC_FULLCIRCLE || angle2 == -GV_WARC_FULLCIRCLE;
        a1 = GV_WARC_todeg(parcs[i].angle1 + angle2);
        data[i].x0 =
            parcs[i].x + (double) parcs[i].width / 2 * (1 + gv_warc_miDcos(state, a0));
        data[i].y0 =
            parcs[i].y + (double) parcs[i].height / 2 * (1 - gv_warc_miDsin(state, a0));
        data[i].x1 =
            parcs[i].x + (double) parcs[i].width / 2 * (1 + gv_warc_miDcos(state, a1));
        data[i].y1 =
            parcs[i].y + (double) parcs[i].height / 2 * (1 - gv_warc_miDsin(state, a1));
    }

    for (iphase = 0; iphase < (isDoubleDash ? 2 : 1); iphase++) {
        arcs[iphase].njoins = 0;
        arcs[iphase].joins = 0;
        joinSize[iphase] = 0;

        arcs[iphase].ncaps = 0;
        arcs[iphase].caps = 0;
        capSize[iphase] = 0;

        arcs[iphase].narcs = 0;
        arcs[iphase].arcs = 0;
        arcSize[iphase] = 0;
    }

    iphase = 0;
    if (isDashed) {
        iDash = 0;
        dashRemaining = pGC->dash[0];
        while (dashOffset > 0) {
            if (dashOffset >= dashRemaining) {
                dashOffset -= dashRemaining;
                iphase = iphase ? 0 : 1;
                iDash++;
                if (iDash == pGC->numInDashList)
                    iDash = 0;
                dashRemaining = pGC->dash[iDash];
            }
            else {
                dashRemaining -= dashOffset;
                dashOffset = 0;
            }
        }
        iDashStart = iDash;
        dashRemainingStart = dashRemaining;
    }
    iphaseStart = iphase;

    for (i = narcs - 1; i >= 0; i--) {
        j = i + 1;
        if (j == narcs)
            j = 0;
        if (data[i].selfJoin || i == j ||
            (GV_WARC_UNEQUAL(data[i].x1, data[j].x0) ||
             GV_WARC_UNEQUAL(data[i].y1, data[j].y0))) {
            if (iphase == 0 || isDoubleDash)
                gv_warc_addCap(state, &arcs[iphase].caps, &arcs[iphase].ncaps,
                       &capSize[iphase], GV_WARC_RIGHT_END, 0);
            break;
        }
    }
    start = i + 1;
    if (start == narcs)
        start = 0;
    i = start;
    for (;;) {
        j = i + 1;
        if (j == narcs)
            j = 0;
        nexti = i + 1;
        if (nexti == narcs)
            nexti = 0;
        if (isDashed) {
            /*
             ** deal with dashed arcs.  Use special rules for certain 0 area arcs.
             ** Presumably, the other 0 area arcs still aren't done right.
             */
            gv_warc_arcTypes arcType = GV_WARC_OTHER;
            uint64_t thisLength;

            if (parcs[i].height == 0
                && (parcs[i].angle1 % GV_WARC_FULLCIRCLE) == 0x2d00
                && parcs[i].angle2 == 0x2d00)
                arcType = GV_WARC_HORIZONTAL;
            else if (parcs[i].width == 0
                     && (parcs[i].angle1 % GV_WARC_FULLCIRCLE) == 0x1680
                     && parcs[i].angle2 == 0x2d00)
                arcType = GV_WARC_VERTICAL;
            if (arcType == GV_WARC_OTHER) {
                /*
                 * precompute an approximation map
                 */
                gv_warc_computeDashMap(state, &parcs[i], &map);
                /*
                 * compute each individual dash segment using the path
                 * length function
                 */
                startAngle = parcs[i].angle1;
                spanAngle = parcs[i].angle2;
                if (spanAngle > GV_WARC_FULLCIRCLE)
                    spanAngle = GV_WARC_FULLCIRCLE;
                else if (spanAngle < -GV_WARC_FULLCIRCLE)
                    spanAngle = -GV_WARC_FULLCIRCLE;
                if (startAngle < 0)
                    startAngle = GV_WARC_FULLCIRCLE - (-startAngle) % GV_WARC_FULLCIRCLE;
                if (startAngle >= GV_WARC_FULLCIRCLE)
                    startAngle = startAngle % GV_WARC_FULLCIRCLE;
                endAngle = startAngle + spanAngle;
                backwards = spanAngle < 0;
            }
            else {
                xarc = parcs[i];
                if (arcType == GV_WARC_VERTICAL) {
                    xarc.angle1 = 0x1680;
                    startAngle = parcs[i].y;
                    endAngle = startAngle + parcs[i].height;
                }
                else {
                    xarc.angle1 = 0x2d00;
                    startAngle = parcs[i].x;
                    endAngle = startAngle + parcs[i].width;
                }
            }
            dashAngle = startAngle;
            selfJoin = data[i].selfJoin && (iphase == 0 || isDoubleDash);
            /*
             * add dashed arcs to each bucket
             */
            arc = 0;
            while (dashAngle != endAngle) {
                prevDashAngle = dashAngle;
                if (arcType == GV_WARC_OTHER) {
                    dashAngle = gv_warc_computeAngleFromPath(state, prevDashAngle, endAngle,
                                                     &map, &dashRemaining,
                                                     backwards);
                    /* avoid troubles with huge arcs and small dashes */
                    if (dashAngle == prevDashAngle) {
                        if (backwards)
                            dashAngle--;
                        else
                            dashAngle++;
                    }
                }
                else {
                    thisLength = (dashAngle + dashRemaining <= endAngle) ?
                        dashRemaining : endAngle - dashAngle;
                    if (arcType == GV_WARC_VERTICAL) {
                        xarc.y = dashAngle;
                        xarc.height = thisLength;
                    }
                    else {
                        xarc.x = dashAngle;
                        xarc.width = thisLength;
                    }
                    dashAngle += thisLength;
                    dashRemaining -= thisLength;
                }
                if (iphase == 0 || isDoubleDash) {
                    if (arcType == GV_WARC_OTHER) {
                        xarc = parcs[i];
                        spanAngle = prevDashAngle;
                        if (spanAngle < 0)
                            spanAngle = GV_WARC_FULLCIRCLE - (-spanAngle) % GV_WARC_FULLCIRCLE;
                        if (spanAngle >= GV_WARC_FULLCIRCLE)
                            spanAngle = spanAngle % GV_WARC_FULLCIRCLE;
                        xarc.angle1 = spanAngle;
                        spanAngle = dashAngle - prevDashAngle;
                        if (backwards) {
                            if (dashAngle > prevDashAngle)
                                spanAngle = -GV_WARC_FULLCIRCLE + spanAngle;
                        }
                        else {
                            if (dashAngle < prevDashAngle)
                                spanAngle = GV_WARC_FULLCIRCLE + spanAngle;
                        }
                        if (spanAngle > GV_WARC_FULLCIRCLE)
                            spanAngle = GV_WARC_FULLCIRCLE;
                        if (spanAngle < -GV_WARC_FULLCIRCLE)
                            spanAngle = -GV_WARC_FULLCIRCLE;
                        xarc.angle2 = spanAngle;
                    }
                    arc = gv_warc_addArc(state, &arcs[iphase].arcs, &arcs[iphase].narcs,
                                 &arcSize[iphase], &xarc);
                    if (!arc)
                        goto arcfail;
                    /*
                     * cap each end of an on/off dash
                     */
                    if (!isDoubleDash) {
                        if (prevDashAngle != startAngle) {
                            gv_warc_addCap(state, &arcs[iphase].caps,
                                   &arcs[iphase].ncaps,
                                   &capSize[iphase], GV_WARC_RIGHT_END,
                                   arc - arcs[iphase].arcs);

                        }
                        if (dashAngle != endAngle) {
                            gv_warc_addCap(state, &arcs[iphase].caps,
                                   &arcs[iphase].ncaps,
                                   &capSize[iphase], GV_WARC_LEFT_END,
                                   arc - arcs[iphase].arcs);
                        }
                    }
                    arc->cap = arcs[iphase].ncaps;
                    arc->join = arcs[iphase].njoins;
                    arc->render = 0;
                    arc->selfJoin = 0;
                    if (dashAngle == endAngle)
                        arc->selfJoin = selfJoin;
                }
                prevphase = iphase;
                if (dashRemaining <= 0) {
                    ++iDash;
                    if (iDash == pGC->numInDashList)
                        iDash = 0;
                    iphase = iphase ? 0 : 1;
                    dashRemaining = pGC->dash[iDash];
                }
            }
            /*
             * make sure a place exists for the position data when
             * drawing a zero-length arc
             */
            if (startAngle == endAngle) {
                prevphase = iphase;
                if (!isDoubleDash && iphase == 1)
                    prevphase = 0;
                arc = gv_warc_addArc(state, &arcs[prevphase].arcs, &arcs[prevphase].narcs,
                             &arcSize[prevphase], &parcs[i]);
                if (!arc)
                    goto arcfail;
                arc->join = arcs[prevphase].njoins;
                arc->cap = arcs[prevphase].ncaps;
                arc->selfJoin = data[i].selfJoin;
            }
        }
        else {
            arc = gv_warc_addArc(state, &arcs[iphase].arcs, &arcs[iphase].narcs,
                         &arcSize[iphase], &parcs[i]);
            if (!arc)
                goto arcfail;
            arc->join = arcs[iphase].njoins;
            arc->cap = arcs[iphase].ncaps;
            arc->selfJoin = data[i].selfJoin;
            prevphase = iphase;
        }
        if (prevphase == 0 || isDoubleDash)
            k = arcs[prevphase].narcs - 1;
        if (iphase == 0 || isDoubleDash)
            nextk = arcs[iphase].narcs;
        if (nexti == start) {
            nextk = 0;
            if (isDashed) {
                iDash = iDashStart;
                iphase = iphaseStart;
                dashRemaining = dashRemainingStart;
            }
        }
        arcsJoin = narcs > 1 && i != j &&
            GV_WARC_ISEQUAL(data[i].x1, data[j].x0) &&
            GV_WARC_ISEQUAL(data[i].y1, data[j].y0) &&
            !data[i].selfJoin && !data[j].selfJoin;
        if (arc) {
            if (arcsJoin)
                arc->render = 0;
            else
                arc->render = 1;
        }
        if (arcsJoin &&
            (prevphase == 0 || isDoubleDash) && (iphase == 0 || isDoubleDash)) {
            joinphase = iphase;
            if (isDoubleDash) {
                if (nexti == start)
                    joinphase = iphaseStart;
                /*
                 * if the join is right at the dash,
                 * draw the join in foreground
                 * This is because the foreground
                 * arcs are computed second, the results
                 * of which are needed to draw the join
                 */
                if (joinphase != prevphase)
                    joinphase = 0;
            }
            if (joinphase == 0 || isDoubleDash) {
                gv_warc_addJoin(state, &arcs[joinphase].joins,
                        &arcs[joinphase].njoins,
                        &joinSize[joinphase],
                        GV_WARC_LEFT_END, k, prevphase, GV_WARC_RIGHT_END, nextk, iphase);
                arc->join = arcs[prevphase].njoins;
            }
        }
        else {
            /*
             * cap the left end of this arc
             * unless it joins itself
             */
            if ((prevphase == 0 || isDoubleDash) && !arc->selfJoin) {
                gv_warc_addCap(state, &arcs[prevphase].caps, &arcs[prevphase].ncaps,
                       &capSize[prevphase], GV_WARC_LEFT_END, k);
                arc->cap = arcs[prevphase].ncaps;
            }
            if (isDashed && !arcsJoin) {
                iDash = iDashStart;
                iphase = iphaseStart;
                dashRemaining = dashRemainingStart;
            }
            nextk = arcs[iphase].narcs;
            if (nexti == start) {
                nextk = 0;
                iDash = iDashStart;
                iphase = iphaseStart;
                dashRemaining = dashRemainingStart;
            }
            /*
             * cap the right end of the next arc.  If the
             * next arc is actually the first arc, only
             * cap it if it joins with this arc.  This
             * case will occur when the final dash segment
             * of an on/off dash is off.  Of course, this
             * cap will be drawn at a strange time, but that
             * hardly matters...
             */
            if ((iphase == 0 || isDoubleDash) &&
                (nexti != start || (arcsJoin && isDashed)))
                gv_warc_addCap(state, &arcs[iphase].caps, &arcs[iphase].ncaps,
                       &capSize[iphase], GV_WARC_RIGHT_END, nextk);
        }
        i = nexti;
        if (i == start)
            break;
    }
    /*
     * make sure the last section is rendered
     */
    for (iphase = 0; iphase < (isDoubleDash ? 2 : 1); iphase++)
        if (arcs[iphase].narcs > 0) {
            arcs[iphase].arcs[arcs[iphase].narcs - 1].render = 1;
            arcs[iphase].arcs[arcs[iphase].narcs - 1].join =
                arcs[iphase].njoins;
            arcs[iphase].arcs[arcs[iphase].narcs - 1].cap = arcs[iphase].ncaps;
        }
    free(data);
    return arcs;
 arcfail:
    gv_warc_miFreeArcs(state, arcs, pGC);
    free(data);
    return NULL;
}

static double
gv_warc_angleToLength(gv_warc_context *state, int64_t angle, gv_warc_dashMap * map)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double len, excesslen, sidelen = map->map[GV_WARC_DASH_MAP_SIZE - 1], totallen;
    int64_t di;
    int64_t excess;
    bool oddSide = false;

    totallen = 0;
    if (angle >= 0) {
        while (angle >= 90 * 64) {
            angle -= 90 * 64;
            totallen += sidelen;
            oddSide = !oddSide;
        }
    }
    else {
        while (angle < 0) {
            angle += 90 * 64;
            totallen -= sidelen;
            oddSide = !oddSide;
        }
    }
    if (oddSide)
        angle = 90 * 64 - angle;

    di = GV_WARC_xAngleToDashIndex(angle);
    excess = angle - GV_WARC_dashIndexToXAngle(di);

    len = map->map[di];
    /*
     * linearly interpolate between this point and the next
     */
    if (excess > 0) {
        excesslen = (map->map[di + 1] - map->map[di]) *
            ((double) excess) / GV_WARC_dashXAngleStep;
        len += excesslen;
    }
    if (oddSide)
        totallen += (sidelen - len);
    else
        totallen += len;
    return totallen;
}

/*
 * len is along the arc, but may be more than one rotation
 */

static int64_t
gv_warc_lengthToAngle(gv_warc_context *state, double len, gv_warc_dashMap * map)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double sidelen = map->map[GV_WARC_DASH_MAP_SIZE - 1];
    int64_t angle, angleexcess;
    bool oddSide = false;
    int64_t a0, a1, a;

    angle = 0;
    /*
     * step around the ellipse, subtracting sidelens and
     * adding 90 degrees.  oddSide will tell if the
     * map should be interpolated in reverse
     */
    if (len >= 0) {
        if (sidelen == 0)
            return 2 * GV_WARC_FULLCIRCLE;      /* infinity */
        while (len >= sidelen) {
            angle += 90 * 64;
            len -= sidelen;
            oddSide = !oddSide;
        }
    }
    else {
        if (sidelen == 0)
            return -2 * GV_WARC_FULLCIRCLE;     /* infinity */
        while (len < 0) {
            angle -= 90 * 64;
            len += sidelen;
            oddSide = !oddSide;
        }
    }
    if (oddSide)
        len = sidelen - len;
    a0 = 0;
    a1 = GV_WARC_DASH_MAP_SIZE - 1;
    /*
     * binary search for the closest pre-computed length
     */
    while (a1 - a0 > 1) {
        a = (a0 + a1) / 2;
        if (len > map->map[a])
            a0 = a;
        else
            a1 = a;
    }
    angleexcess = GV_WARC_dashIndexToXAngle(a0);
    /*
     * linearly interpolate to the next point
     */
    angleexcess += (len - map->map[a0]) /
        (map->map[a0 + 1] - map->map[a0]) * GV_WARC_dashXAngleStep;
    if (oddSide)
        angle += (90 * 64) - angleexcess;
    else
        angle += angleexcess;
    return angle;
}

/*
 * compute the angle of an ellipse which corresponds to
 * the given path length.  Note that the correct solution
 * to this problem is an eliptic integral, we'll punt and
 * approximate (it's only for dashes anyway).  This
 * approximation uses a polygon.
 *
 * The remaining portion of len is stored in *lenp -
 * this will be negative if the arc extends beyond
 * len and positive if len extends beyond the arc.
 */

static int64_t
gv_warc_computeAngleFromPath(gv_warc_context *state, int64_t startAngle, int64_t endAngle,      /* normalized absolute angles in *64 degrees */
                     gv_warc_dashMap * map, int64_t *lenp, int64_t backwards)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t a0, a1, a;
    double len0;
    int64_t len;

    a0 = startAngle;
    a1 = endAngle;
    len = *lenp;
    if (backwards) {
        /*
         * flip the problem around to always be
         * forwards
         */
        a0 = GV_WARC_FULLCIRCLE - a0;
        a1 = GV_WARC_FULLCIRCLE - a1;
    }
    if (a1 < a0)
        a1 += GV_WARC_FULLCIRCLE;
    len0 = gv_warc_angleToLength(state, a0, map);
    a = gv_warc_lengthToAngle(state, len0 + len, map);
    if (a > a1) {
        a = a1;
        len -= gv_warc_angleToLength(state, a1, map) - len0;
    }
    else
        len = 0;
    if (backwards)
        a = GV_WARC_FULLCIRCLE - a;
    *lenp = len;
    return a;
}

/*
 * scan convert wide arcs.
 */

/*
 * draw zero width/height arcs
 */

static void
gv_warc_drawZeroArc(gv_warc_context *state, gv_wide_target_ptr pDraw,
            gv_wide_gc_ptr pGC,
            gv_warc_arc * tarc, int64_t lw, gv_warc_miArcFacePtr left, gv_warc_miArcFacePtr right)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;(void)pDraw;(void)pGC;
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0, w, h, x, y;
    double xmax, ymax, xmin, ymin;
    int64_t a0, a1;
    double a, startAngle, endAngle;
    double l, lx, ly;

    l = lw / 2.0;
    a0 = tarc->angle1;
    a1 = tarc->angle2;
    if (a1 > GV_WARC_FULLCIRCLE)
        a1 = GV_WARC_FULLCIRCLE;
    else if (a1 < -GV_WARC_FULLCIRCLE)
        a1 = -GV_WARC_FULLCIRCLE;
    w = (double) tarc->width / 2.0;
    h = (double) tarc->height / 2.0;
    /*
     * play in X coordinates right away
     */
    startAngle = -((double) a0 / 64.0);
    endAngle = -((double) (a0 + a1) / 64.0);

    xmax = -w;
    xmin = w;
    ymax = -h;
    ymin = h;
    a = startAngle;
    for (;;) {
        x = w * gv_warc_miDcos(state, a);
        y = h * gv_warc_miDsin(state, a);
        if (a == startAngle) {
            x0 = x;
            y0 = y;
        }
        if (a == endAngle) {
            x1 = x;
            y1 = y;
        }
        if (x > xmax)
            xmax = x;
        if (x < xmin)
            xmin = x;
        if (y > ymax)
            ymax = y;
        if (y < ymin)
            ymin = y;
        if (a == endAngle)
            break;
        if (a1 < 0) {           /* clockwise */
            if (floor(a / 90.0) == floor(endAngle / 90.0))
                a = endAngle;
            else
                a = 90 * (floor(a / 90.0) + 1);
        }
        else {
            if (ceil(a / 90.0) == ceil(endAngle / 90.0))
                a = endAngle;
            else
                a = 90 * (ceil(a / 90.0) - 1);
        }
    }
    lx = ly = l;
    if ((x1 - x0) + (y1 - y0) < 0)
        lx = ly = -l;
    if (h) {
        ly = 0.0;
        lx = -lx;
    }
    else
        lx = 0.0;
    if (right) {
        right->center.x = x0;
        right->center.y = y0;
        right->clock.x = x0 - lx;
        right->clock.y = y0 - ly;
        right->counterClock.x = x0 + lx;
        right->counterClock.y = y0 + ly;
    }
    if (left) {
        left->center.x = x1;
        left->center.y = y1;
        left->clock.x = x1 + lx;
        left->clock.y = y1 + ly;
        left->counterClock.x = x1 - lx;
        left->counterClock.y = y1 - ly;
    }

    x0 = xmin;
    x1 = xmax;
    y0 = ymin;
    y1 = ymax;
    if (ymin != y1) {
        xmin = -l;
        xmax = l;
    }
    else {
        ymin = -l;
        ymax = l;
    }
    if (xmax != xmin && ymax != ymin) {
        int64_t minx, maxx, miny, maxy;
        gv_warc_rectangle rect;

        minx = gv_warc_checked_ceil(state, xmin + w) + tarc->x;
        maxx = gv_warc_checked_ceil(state, xmax + w) + tarc->x;
        miny = gv_warc_checked_ceil(state, ymin + h) + tarc->y;
        maxy = gv_warc_checked_ceil(state, ymax + h) + tarc->y;
        rect.x = minx;
        rect.y = miny;
        rect.width = maxx - minx;
        rect.height = maxy - miny;
        int64_t bottom=rect.y+rect.height;
        if(bottom>state->target->height)bottom=state->target->height;
        for(int64_t y=rect.y<0 ? 0:rect.y;y<bottom;++y)
            gv_wide_span(state->target,state->pixel,rect.x,y,rect.width);
    }
}

/*
 * this computes the ellipse y value associated with the
 * bottom of the tail.
 */

static void
gv_warc_tailEllipseY(gv_warc_context *state, struct gv_warc_arc_def *def, struct gv_warc_accelerators *acc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double t;

    acc->tail_y = 0.0;
    if (def->w == def->h)
        return;
    t = def->l * def->w;
    if (def->w > def->h) {
        if (t < acc->h2)
            return;
    }
    else {
        if (t > acc->h2)
            return;
    }
    t = 2.0 * def->h * t;
    t = (GV_WARC_CUBED_ROOT_4 * acc->h2 - cbrt(t * t)) / acc->h2mw2;
    if (t > 0.0)
        acc->tail_y = def->h / GV_WARC_CUBED_ROOT_2 * sqrt(t);
}

/*
 * inverse functions -- compute edge coordinates
 * from the ellipse
 */

static double
gv_warc_outerXfromXY(gv_warc_context *state, double x, double y, struct gv_warc_arc_def *def, struct gv_warc_accelerators *acc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;(void)def;
    return x + (x * acc->h2l) / sqrt(x * x * acc->h4 + y * y * acc->w4);
}

static double
gv_warc_outerYfromXY(gv_warc_context *state, double x, double y, struct gv_warc_arc_def *def, struct gv_warc_accelerators *acc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;(void)def;
    return y + (y * acc->w2l) / sqrt(x * x * acc->h4 + y * y * acc->w4);
}

static double
gv_warc_innerXfromXY(gv_warc_context *state, double x, double y, struct gv_warc_arc_def *def, struct gv_warc_accelerators *acc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;(void)def;
    return x - (x * acc->h2l) / sqrt(x * x * acc->h4 + y * y * acc->w4);
}

static double
gv_warc_innerYfromXY(gv_warc_context *state, double x, double y, struct gv_warc_arc_def *def, struct gv_warc_accelerators *acc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;(void)def;
    return y - (y * acc->w2l) / sqrt(x * x * acc->h4 + y * y * acc->w4);
}

static double
gv_warc_innerYfromY(gv_warc_context *state, double y, struct gv_warc_arc_def *def, struct gv_warc_accelerators *acc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double x;

    x = (def->w / def->h) * sqrt(acc->h2 - y * y);

    return y - (y * acc->w2l) / sqrt(x * x * acc->h4 + y * y * acc->w4);
}

static void
gv_warc_computeLine(gv_warc_context *state, double x1, double y1, double x2, double y2, struct gv_warc_line *gv_warc_line)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    if (y1 == y2)
        gv_warc_line->valid = 0;
    else {
        gv_warc_line->m = (x1 - x2) / (y1 - y2);
        gv_warc_line->b = x1 - y1 * gv_warc_line->m;
        gv_warc_line->valid = 1;
    }
}

/*
 * compute various gv_warc_accelerators for an ellipse.  These
 * are simply values that are used repeatedly in
 * the computations
 */

static void
gv_warc_computeAcc(gv_warc_context *state, gv_warc_arc * tarc, int64_t lw, struct gv_warc_arc_def *def, struct gv_warc_accelerators *acc)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    def->w = ((double) tarc->width) / 2.0;
    def->h = ((double) tarc->height) / 2.0;
    def->l = ((double) lw) / 2.0;
    acc->h2 = def->h * def->h;
    acc->w2 = def->w * def->w;
    acc->h4 = acc->h2 * acc->h2;
    acc->w4 = acc->w2 * acc->w2;
    acc->h2l = acc->h2 * def->l;
    acc->w2l = acc->w2 * def->l;
    acc->h2mw2 = acc->h2 - acc->w2;
    acc->fromIntX = (tarc->width & 1) ? 0.5 : 0.0;
    acc->fromIntY = (tarc->height & 1) ? 0.5 : 0.0;
    acc->xorg = tarc->x + (tarc->width >> 1);
    acc->yorgu = tarc->y + (tarc->height >> 1);
    acc->yorgl = acc->yorgu + (tarc->height & 1);
    gv_warc_tailEllipseY(state, def, acc);
}

/*
 * compute y value bounds of various portions of the arc,
 * the outer edge, the ellipse and the inner edge.
 */

static void
gv_warc_computeBound(gv_warc_context *state, struct gv_warc_arc_def *def,
             struct gv_warc_arc_bound *gv_warc_bound,
             struct gv_warc_accelerators *acc, gv_warc_miArcFacePtr right, gv_warc_miArcFacePtr left)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double t;
    double innerTaily;
    double tail_y;
    struct gv_warc_bound innerx, outerx;
    struct gv_warc_bound ellipsex;

    gv_warc_bound->ellipse.GV_WARC_MIN = GV_WARC_Dsin(def->a0) * def->h;
    gv_warc_bound->ellipse.GV_WARC_MAX = GV_WARC_Dsin(def->a1) * def->h;
    if (def->a0 == 45 && def->w == def->h)
        ellipsex.GV_WARC_MIN = gv_warc_bound->ellipse.GV_WARC_MIN;
    else
        ellipsex.GV_WARC_MIN = GV_WARC_Dcos(def->a0) * def->w;
    if (def->a1 == 45 && def->w == def->h)
        ellipsex.GV_WARC_MAX = gv_warc_bound->ellipse.GV_WARC_MAX;
    else
        ellipsex.GV_WARC_MAX = GV_WARC_Dcos(def->a1) * def->w;
    gv_warc_bound->outer.GV_WARC_MIN = gv_warc_outerYfromXY(state, ellipsex.GV_WARC_MIN, gv_warc_bound->ellipse.GV_WARC_MIN, def, acc);
    gv_warc_bound->outer.GV_WARC_MAX = gv_warc_outerYfromXY(state, ellipsex.GV_WARC_MAX, gv_warc_bound->ellipse.GV_WARC_MAX, def, acc);
    gv_warc_bound->inner.GV_WARC_MIN = gv_warc_innerYfromXY(state, ellipsex.GV_WARC_MIN, gv_warc_bound->ellipse.GV_WARC_MIN, def, acc);
    gv_warc_bound->inner.GV_WARC_MAX = gv_warc_innerYfromXY(state, ellipsex.GV_WARC_MAX, gv_warc_bound->ellipse.GV_WARC_MAX, def, acc);

    outerx.GV_WARC_MIN = gv_warc_outerXfromXY(state, ellipsex.GV_WARC_MIN, gv_warc_bound->ellipse.GV_WARC_MIN, def, acc);
    outerx.GV_WARC_MAX = gv_warc_outerXfromXY(state, ellipsex.GV_WARC_MAX, gv_warc_bound->ellipse.GV_WARC_MAX, def, acc);
    innerx.GV_WARC_MIN = gv_warc_innerXfromXY(state, ellipsex.GV_WARC_MIN, gv_warc_bound->ellipse.GV_WARC_MIN, def, acc);
    innerx.GV_WARC_MAX = gv_warc_innerXfromXY(state, ellipsex.GV_WARC_MAX, gv_warc_bound->ellipse.GV_WARC_MAX, def, acc);

    /*
     * save the gv_warc_line end points for the
     * cap code to use.  Careful here, these are
     * in cartesean coordinates (y increasing upwards)
     * while the cap code uses inverted coordinates
     * (y increasing downwards)
     */

    if (right) {
        right->counterClock.y = gv_warc_bound->outer.GV_WARC_MIN;
        right->counterClock.x = outerx.GV_WARC_MIN;
        right->center.y = gv_warc_bound->ellipse.GV_WARC_MIN;
        right->center.x = ellipsex.GV_WARC_MIN;
        right->clock.y = gv_warc_bound->inner.GV_WARC_MIN;
        right->clock.x = innerx.GV_WARC_MIN;
    }

    if (left) {
        left->clock.y = gv_warc_bound->outer.GV_WARC_MAX;
        left->clock.x = outerx.GV_WARC_MAX;
        left->center.y = gv_warc_bound->ellipse.GV_WARC_MAX;
        left->center.x = ellipsex.GV_WARC_MAX;
        left->counterClock.y = gv_warc_bound->inner.GV_WARC_MAX;
        left->counterClock.x = innerx.GV_WARC_MAX;
    }

    gv_warc_bound->left.GV_WARC_MIN = gv_warc_bound->inner.GV_WARC_MAX;
    gv_warc_bound->left.GV_WARC_MAX = gv_warc_bound->outer.GV_WARC_MAX;
    gv_warc_bound->right.GV_WARC_MIN = gv_warc_bound->inner.GV_WARC_MIN;
    gv_warc_bound->right.GV_WARC_MAX = gv_warc_bound->outer.GV_WARC_MIN;

    gv_warc_computeLine(state, innerx.GV_WARC_MIN, gv_warc_bound->inner.GV_WARC_MIN, outerx.GV_WARC_MIN, gv_warc_bound->outer.GV_WARC_MIN,
                &acc->right);
    gv_warc_computeLine(state, innerx.GV_WARC_MAX, gv_warc_bound->inner.GV_WARC_MAX, outerx.GV_WARC_MAX, gv_warc_bound->outer.GV_WARC_MAX,
                &acc->left);

    if (gv_warc_bound->inner.GV_WARC_MIN > gv_warc_bound->inner.GV_WARC_MAX) {
        t = gv_warc_bound->inner.GV_WARC_MIN;
        gv_warc_bound->inner.GV_WARC_MIN = gv_warc_bound->inner.GV_WARC_MAX;
        gv_warc_bound->inner.GV_WARC_MAX = t;
    }
    tail_y = acc->tail_y;
    if (tail_y > gv_warc_bound->ellipse.GV_WARC_MAX)
        tail_y = gv_warc_bound->ellipse.GV_WARC_MAX;
    else if (tail_y < gv_warc_bound->ellipse.GV_WARC_MIN)
        tail_y = gv_warc_bound->ellipse.GV_WARC_MIN;
    innerTaily = gv_warc_innerYfromY(state, tail_y, def, acc);
    if (gv_warc_bound->inner.GV_WARC_MIN > innerTaily)
        gv_warc_bound->inner.GV_WARC_MIN = innerTaily;
    if (gv_warc_bound->inner.GV_WARC_MAX < innerTaily)
        gv_warc_bound->inner.GV_WARC_MAX = innerTaily;
    gv_warc_bound->inneri.GV_WARC_MIN = gv_warc_checked_ceil(state, gv_warc_bound->inner.GV_WARC_MIN - acc->fromIntY);
    gv_warc_bound->inneri.GV_WARC_MAX = floor(gv_warc_bound->inner.GV_WARC_MAX - acc->fromIntY);
    gv_warc_bound->outeri.GV_WARC_MIN = gv_warc_checked_ceil(state, gv_warc_bound->outer.GV_WARC_MIN - acc->fromIntY);
    gv_warc_bound->outeri.GV_WARC_MAX = floor(gv_warc_bound->outer.GV_WARC_MAX - acc->fromIntY);
}

/*
 * this section computes the x value of the span at y
 * intersected with the specified face of the ellipse.
 *
 * this is the GV_WARC_MIN/GV_WARC_MAX X value over the set of normal
 * lines to the entire ellipse,  the equation of the
 * normal lines is:
 *
 *     ellipse_x h^2                   h^2
 * x = ------------ y + ellipse_x (1 - --- )
 *     ellipse_y w^2                   w^2
 *
 * compute the derivative with-respect-to ellipse_y and solve
 * for zero:
 *
 *       (w^2 - h^2) ellipse_y^3 + h^4 y
 * 0 = - ----------------------------------
 *       h w ellipse_y^2 sqrt (h^2 - ellipse_y^2)
 *
 *             (   h^4 y     )
 * ellipse_y = ( ----------  ) ^ (1/3)
 *             ( (h^2 - w^2) )
 *
 * The other two solutions to the equation are imaginary.
 *
 * This gives the position on the ellipse which generates
 * the normal with the largest/smallest x intersection point.
 *
 * Now compute the second derivative to check whether
 * the intersection is a minimum or maximum:
 *
 *    h (y0^3 (w^2 - h^2) + h^2 y (3y0^2 - 2h^2))
 * -  -------------------------------------------
 *          w y0^3 (sqrt (h^2 - y^2)) ^ 3
 *
 * as we only care about the sign,
 *
 * - (y0^3 (w^2 - h^2) + h^2 y (3y0^2 - 2h^2))
 *
 * or (to use gv_warc_accelerators),
 *
 * y0^3 (h^2 - w^2) - h^2 y (3y0^2 - 2h^2)
 *
 */

/*
 * computes the position on the ellipse whose normal gv_warc_line
 * intersects the given scan gv_warc_line maximally
 */

static double
gv_warc_hookEllipseY(gv_warc_context *state, double scan_y,
             struct gv_warc_arc_bound *gv_warc_bound, struct gv_warc_accelerators *acc, int64_t left)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double ret;

    if (acc->h2mw2 == 0) {
        if ((scan_y > 0 && !left) || (scan_y < 0 && left))
            return gv_warc_bound->ellipse.GV_WARC_MIN;
        return gv_warc_bound->ellipse.GV_WARC_MAX;
    }
    ret = (acc->h4 * scan_y) / (acc->h2mw2);
    if (ret >= 0)
        return cbrt(ret);
    else
        return -cbrt(-ret);
}

/*
 * computes the X value of the intersection of the
 * given scan gv_warc_line with the right side of the lower hook
 */

static double
gv_warc_hookX(gv_warc_context *state, double scan_y,
      struct gv_warc_arc_def *def,
      struct gv_warc_arc_bound *gv_warc_bound, struct gv_warc_accelerators *acc, int64_t left)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double ellipse_y, x;
    double maxMin;

    if (def->w != def->h) {
        ellipse_y = gv_warc_hookEllipseY(state, scan_y, gv_warc_bound, acc, left);
        if (GV_WARC_boundedLe(ellipse_y, gv_warc_bound->ellipse)) {
            /*
             * compute the value of the second
             * derivative
             */
            maxMin = ellipse_y * ellipse_y * ellipse_y * acc->h2mw2 -
                acc->h2 * scan_y * (3 * ellipse_y * ellipse_y - 2 * acc->h2);
            if ((left && maxMin > 0) || (!left && maxMin < 0)) {
                if (ellipse_y == 0)
                    return def->w + left ? -def->l : def->l;
                x = (acc->h2 * scan_y - ellipse_y * acc->h2mw2) *
                    sqrt(acc->h2 - ellipse_y * ellipse_y) /
                    (def->h * def->w * ellipse_y);
                return x;
            }
        }
    }
    if (left) {
        if (acc->left.valid && GV_WARC_boundedLe(scan_y, gv_warc_bound->left)) {
            x = GV_WARC_intersectLine(scan_y, acc->left);
        }
        else {
            if (acc->right.valid)
                x = GV_WARC_intersectLine(scan_y, acc->right);
            else
                x = def->w - def->l;
        }
    }
    else {
        if (acc->right.valid && GV_WARC_boundedLe(scan_y, gv_warc_bound->right)) {
            x = GV_WARC_intersectLine(scan_y, acc->right);
        }
        else {
            if (acc->left.valid)
                x = GV_WARC_intersectLine(scan_y, acc->left);
            else
                x = def->w - def->l;
        }
    }
    return x;
}

/*
 * generate the set of spans with
 * the given y coordinate
 */

static void
gv_warc_arcSpan(gv_warc_context *state, int64_t y,
        int64_t lx,
        int64_t lw,
        int64_t rx,
        int64_t rw,
        struct gv_warc_arc_def *def,
        struct gv_warc_arc_bound *bounds, struct gv_warc_accelerators *acc, int64_t mask)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    int64_t linx, loutx, rinx, routx;
    double x, altx;

    if (GV_WARC_boundedLe(y, bounds->inneri)) {
        linx = -(lx + lw);
        rinx = rx;
    }
    else {
        /*
         * intersection with left face
         */
        x = gv_warc_hookX(state, y + acc->fromIntY, def, bounds, acc, 1);
        if (acc->right.valid && GV_WARC_boundedLe(y + acc->fromIntY, bounds->right)) {
            altx = GV_WARC_intersectLine(y + acc->fromIntY, acc->right);
            if (altx < x)
                x = altx;
        }
        linx = -gv_warc_checked_ceil(state, acc->fromIntX - x);
        rinx = gv_warc_checked_ceil(state, acc->fromIntX + x);
    }
    if (GV_WARC_boundedLe(y, bounds->outeri)) {
        loutx = -lx;
        routx = rx + rw;
    }
    else {
        /*
         * intersection with right face
         */
        x = gv_warc_hookX(state, y + acc->fromIntY, def, bounds, acc, 0);
        if (acc->left.valid && GV_WARC_boundedLe(y + acc->fromIntY, bounds->left)) {
            altx = x;
            x = GV_WARC_intersectLine(y + acc->fromIntY, acc->left);
            if (x < altx)
                x = altx;
        }
        loutx = -gv_warc_checked_ceil(state, acc->fromIntX - x);
        routx = gv_warc_checked_ceil(state, acc->fromIntX + x);
    }
    if (routx > rinx) {
        if (mask & 1)
            gv_warc_newFinalSpan(state, acc->yorgu - y, acc->xorg + rinx, acc->xorg + routx);
        if (mask & 8)
            gv_warc_newFinalSpan(state, acc->yorgl + y, acc->xorg + rinx, acc->xorg + routx);
    }
    if (loutx > linx) {
        if (mask & 2)
            gv_warc_newFinalSpan(state, acc->yorgu - y, acc->xorg - loutx, acc->xorg - linx);
        if (mask & 4)
            gv_warc_newFinalSpan(state, acc->yorgl + y, acc->xorg - loutx, acc->xorg - linx);
    }
}

static void
gv_warc_arcSpan0(gv_warc_context *state, int64_t lx,
         int64_t lw,
         int64_t rx,
         int64_t rw,
         struct gv_warc_arc_def *def,
         struct gv_warc_arc_bound *bounds, struct gv_warc_accelerators *acc, int64_t mask)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double x;

    if (GV_WARC_boundedLe(0, bounds->inneri) &&
        acc->left.valid && GV_WARC_boundedLe(0, bounds->left) && acc->left.b > 0) {
        x = def->w - def->l;
        if (acc->left.b < x)
            x = acc->left.b;
        lw = gv_warc_checked_ceil(state, acc->fromIntX - x) - lx;
        rw += rx;
        rx = gv_warc_checked_ceil(state, acc->fromIntX + x);
        rw -= rx;
    }
    gv_warc_arcSpan(state, 0, lx, lw, rx, rw, def, bounds, acc, mask);
}

static void
gv_warc_tailSpan(gv_warc_context *state, int64_t y,
         int64_t lw,
         int64_t rw,
         struct gv_warc_arc_def *def,
         struct gv_warc_arc_bound *bounds, struct gv_warc_accelerators *acc, int64_t mask)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    double yy, xalt, x, lx, rx;
    int64_t n;

    if (GV_WARC_boundedLe(y, bounds->outeri))
        gv_warc_arcSpan(state, y, 0, lw, -rw, rw, def, bounds, acc, mask);
    else if (def->w != def->h) {
        yy = y + acc->fromIntY;
        x = gv_warc_tailX(state, yy, def, bounds, acc);
        if (yy == 0.0 && x == -rw - acc->fromIntX)
            return;
        if (acc->right.valid && GV_WARC_boundedLe(yy, bounds->right)) {
            rx = x;
            lx = -x;
            xalt = GV_WARC_intersectLine(yy, acc->right);
            if (xalt >= -rw - acc->fromIntX && xalt <= rx)
                rx = xalt;
            n = gv_warc_checked_ceil(state, acc->fromIntX + lx);
            if (lw > n) {
                if (mask & 2)
                    gv_warc_newFinalSpan(state, acc->yorgu - y, acc->xorg + n, acc->xorg + lw);
                if (mask & 4)
                    gv_warc_newFinalSpan(state, acc->yorgl + y, acc->xorg + n, acc->xorg + lw);
            }
            n = gv_warc_checked_ceil(state, acc->fromIntX + rx);
            if (n > -rw) {
                if (mask & 1)
                    gv_warc_newFinalSpan(state, acc->yorgu - y, acc->xorg - rw, acc->xorg + n);
                if (mask & 8)
                    gv_warc_newFinalSpan(state, acc->yorgl + y, acc->xorg - rw, acc->xorg + n);
            }
        }
        gv_warc_arcSpan(state, y,
                gv_warc_checked_ceil(state, acc->fromIntX - x), 0,
                gv_warc_checked_ceil(state, acc->fromIntX + x), 0, def, bounds, acc, mask);
    }
}

/*
 * create whole arcs out of pieces.  This code is
 * very bad.
 */
static void
gv_warc_mirrorSppPoint(gv_warc_context *state, int64_t quadrant, gv_warc_SppPointPtr sppPoint)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    switch (quadrant) {
    case 0:
        break;
    case 1:
        sppPoint->x = -sppPoint->x;
        break;
    case 2:
        sppPoint->x = -sppPoint->x;
        sppPoint->y = -sppPoint->y;
        break;
    case 3:
        sppPoint->y = -sppPoint->y;
        break;
    }
    /*
     * and translate to X coordinate system
     */
    sppPoint->y = -sppPoint->y;
}

/*
 * split an arc into pieces which are scan-converted
 * in the first-quadrant and mirrored into position.
 * This is necessary as the scan-conversion code can
 * only deal with arcs completely contained in the
 * first quadrant.
 */

static gv_warc_miArcSpanData *
gv_warc_drawArc(gv_warc_context *state, gv_warc_arc * tarc, int64_t l, int64_t a0, int64_t a1, gv_warc_miArcFacePtr right,
        gv_warc_miArcFacePtr left, gv_warc_miArcSpanData *spdata)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;                               /* save end gv_warc_line points */
    struct gv_warc_arc_def def;
    struct gv_warc_accelerators acc;
    int64_t startq, endq, curq;
    int64_t rightq, leftq = 0, righta = 0, lefta = 0;
    gv_warc_miArcFacePtr passRight, passLeft;
    int64_t q0 = 0, q1 = 0, mask;
    struct band {
        int64_t a0, a1;
        int64_t mask;
    } band[5], sweep[20];
    int64_t bandno, sweepno;
    int64_t i, j;
    int64_t flipRight = 0, flipLeft = 0;
    int64_t copyEnd = 0;

    if (!spdata)
        spdata = gv_warc_miComputeWideEllipse(state, l, tarc);
    if (!spdata)
        return NULL;

    if (a1 < a0)
        a1 += 360 * 64;
    startq = a0 / (90 * 64);
    if (a0 == a1)
        endq = startq;
    else
        endq = (a1 - 1) / (90 * 64);
    bandno = 0;
    curq = startq;
    rightq = -1;
    for (;;) {
        switch (curq) {
        case 0:
            if (a0 > 90 * 64)
                q0 = 0;
            else
                q0 = a0;
            if (a1 < 360 * 64)
                q1 = GV_WARC_MIN(a1, 90 * 64);
            else
                q1 = 90 * 64;
            if (curq == startq && a0 == q0 && rightq < 0) {
                righta = q0;
                rightq = curq;
            }
            if (curq == endq && a1 == q1) {
                lefta = q1;
                leftq = curq;
            }
            break;
        case 1:
            if (a1 < 90 * 64)
                q0 = 0;
            else
                q0 = 180 * 64 - GV_WARC_MIN(a1, 180 * 64);
            if (a0 > 180 * 64)
                q1 = 90 * 64;
            else
                q1 = 180 * 64 - GV_WARC_MAX(a0, 90 * 64);
            if (curq == startq && 180 * 64 - a0 == q1) {
                righta = q1;
                rightq = curq;
            }
            if (curq == endq && 180 * 64 - a1 == q0) {
                lefta = q0;
                leftq = curq;
            }
            break;
        case 2:
            if (a0 > 270 * 64)
                q0 = 0;
            else
                q0 = GV_WARC_MAX(a0, 180 * 64) - 180 * 64;
            if (a1 < 180 * 64)
                q1 = 90 * 64;
            else
                q1 = GV_WARC_MIN(a1, 270 * 64) - 180 * 64;
            if (curq == startq && a0 - 180 * 64 == q0) {
                righta = q0;
                rightq = curq;
            }
            if (curq == endq && a1 - 180 * 64 == q1) {
                lefta = q1;
                leftq = curq;
            }
            break;
        case 3:
            if (a1 < 270 * 64)
                q0 = 0;
            else
                q0 = 360 * 64 - GV_WARC_MIN(a1, 360 * 64);
            q1 = 360 * 64 - GV_WARC_MAX(a0, 270 * 64);
            if (curq == startq && 360 * 64 - a0 == q1) {
                righta = q1;
                rightq = curq;
            }
            if (curq == endq && 360 * 64 - a1 == q0) {
                lefta = q0;
                leftq = curq;
            }
            break;
        }
        band[bandno].a0 = q0;
        band[bandno].a1 = q1;
        band[bandno].mask = 1 << curq;
        bandno++;
        if (curq == endq)
            break;
        curq++;
        if (curq == 4) {
            a0 = 0;
            a1 -= 360 * 64;
            curq = 0;
            endq -= 4;
        }
    }
    sweepno = 0;
    for (;;) {
        q0 = 90 * 64;
        mask = 0;
        /*
         * find left-most point
         */
        for (i = 0; i < bandno; i++)
            if (band[i].a0 <= q0) {
                q0 = band[i].a0;
                q1 = band[i].a1;
                mask = band[i].mask;
            }
        if (!mask)
            break;
        /*
         * locate next point of change
         */
        for (i = 0; i < bandno; i++)
            if (!(mask & band[i].mask)) {
                if (band[i].a0 == q0) {
                    if (band[i].a1 < q1)
                        q1 = band[i].a1;
                    mask |= band[i].mask;
                }
                else if (band[i].a0 < q1)
                    q1 = band[i].a0;
            }
        /*
         * create a new sweep
         */
        sweep[sweepno].a0 = q0;
        sweep[sweepno].a1 = q1;
        sweep[sweepno].mask = mask;
        sweepno++;
        /*
         * subtract the sweep from the affected bands
         */
        for (i = 0; i < bandno; i++)
            if (band[i].a0 == q0) {
                band[i].a0 = q1;
                /*
                 * check if this band is empty
                 */
                if (band[i].a0 == band[i].a1)
                    band[i].a1 = band[i].a0 = 90 * 64 + 1;
            }
    }
    gv_warc_computeAcc(state, tarc, l, &def, &acc);
    for (j = 0; j < sweepno; j++) {
        mask = sweep[j].mask;
        passRight = passLeft = 0;
        if (mask & (1 << rightq)) {
            if (sweep[j].a0 == righta)
                passRight = right;
            else if (sweep[j].a1 == righta) {
                passLeft = right;
                flipRight = 1;
            }
        }
        if (mask & (1 << leftq)) {
            if (sweep[j].a1 == lefta) {
                if (passLeft)
                    copyEnd = 1;
                passLeft = left;
            }
            else if (sweep[j].a0 == lefta) {
                if (passRight)
                    copyEnd = 1;
                passRight = left;
                flipLeft = 1;
            }
        }
        gv_warc_drawQuadrant(state, &def, &acc, sweep[j].a0, sweep[j].a1, mask,
                     passRight, passLeft, spdata);
    }
    /*
     * when copyEnd is set, both ends of the arc were computed
     * at the same time; drawQuadrant only takes one end though,
     * so the left end will be the only one holding the data.  Copy
     * it from there.
     */
    if (copyEnd)
        *right = *left;
    /*
     * mirror the coordinates generated for the
     * faces of the arc
     */
    if (right) {
        gv_warc_mirrorSppPoint(state, rightq, &right->clock);
        gv_warc_mirrorSppPoint(state, rightq, &right->center);
        gv_warc_mirrorSppPoint(state, rightq, &right->counterClock);
        if (flipRight) {
            gv_warc_SppPointRec temp;

            temp = right->clock;
            right->clock = right->counterClock;
            right->counterClock = temp;
        }
    }
    if (left) {
        gv_warc_mirrorSppPoint(state, leftq, &left->counterClock);
        gv_warc_mirrorSppPoint(state, leftq, &left->center);
        gv_warc_mirrorSppPoint(state, leftq, &left->clock);
        if (flipLeft) {
            gv_warc_SppPointRec temp;

            temp = left->clock;
            left->clock = left->counterClock;
            left->counterClock = temp;
        }
    }
    return spdata;
}

static void
gv_warc_drawQuadrant(gv_warc_context *state, struct gv_warc_arc_def *def,
             struct gv_warc_accelerators *acc,
             int64_t a0,
             int64_t a1,
             int64_t mask,
             gv_warc_miArcFacePtr right, gv_warc_miArcFacePtr left, gv_warc_miArcSpanData * spdata)
{
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    (void)state;
    struct gv_warc_arc_bound gv_warc_bound;
    double yy, x, xalt;
    int64_t y, miny, maxy;
    int64_t n;
    gv_warc_miArcSpan *span;

    def->a0 = ((double) a0) / 64.0;
    def->a1 = ((double) a1) / 64.0;
    gv_warc_computeBound(state, def, &gv_warc_bound, acc, right, left);
    yy = gv_warc_bound.inner.GV_WARC_MIN;
    if (gv_warc_bound.outer.GV_WARC_MIN < yy)
        yy = gv_warc_bound.outer.GV_WARC_MIN;
    miny = gv_warc_checked_ceil(state, yy - acc->fromIntY);
    yy = gv_warc_bound.inner.GV_WARC_MAX;
    if (gv_warc_bound.outer.GV_WARC_MAX > yy)
        yy = gv_warc_bound.outer.GV_WARC_MAX;
    maxy = floor(yy - acc->fromIntY);
    y = spdata->k;
    span = spdata->spans;
    if (spdata->top) {
        if (a1 == 90 * 64 && (mask & 1))
            gv_warc_newFinalSpan(state, acc->yorgu - y - 1, acc->xorg, acc->xorg + 1);
        span++;
    }
#ifndef GV_WARC_DIAGNOSTIC_NO_ROW_CULL
    /* Endpoint faces were already computed. Crop only emitted geometry rows;
     * the upper/lower mirrored intervals may be disjoint,so keep their union. */
    int64_t visible_min=INT64_MAX/4,visible_max=-INT64_MAX/4;
    if(mask&3){visible_min=acc->yorgu-(int64_t)state->target->height+1;visible_max=acc->yorgu;}
    if(mask&12){
        int64_t low=-acc->yorgl,high=(int64_t)state->target->height-1-acc->yorgl;
        if(low<visible_min)visible_min=low;if(high>visible_max)visible_max=high;
    }
    if(miny<visible_min)miny=visible_min;if(maxy>visible_max)maxy=visible_max;
#endif
    if(miny>maxy)return;
    n=spdata->count1;
    if(y>maxy){int64_t skip=n<y-maxy ? n:y-maxy;span+=skip;y-=skip;n-=skip;}
    for (; --n >= 0;) {
        if (y < miny)
            return;
        if (y <= maxy) {
            gv_warc_arcSpan(state, y,
                    span->lx, -span->lx, 0, span->lx + span->lw,
                    def, &gv_warc_bound, acc, mask);
            if (span->rw + span->rx)
                gv_warc_tailSpan(state, y, -span->rw, -span->rx, def, &gv_warc_bound, acc, mask);
        }
        y--;
        span++;
    }
    if (y < miny)
        return;
    if (spdata->hole) {
        if (y <= maxy)
            gv_warc_arcSpan(state, y, 0, 0, 0, 1, def, &gv_warc_bound, acc, mask & 0xc);
    }
    n=spdata->count2;
    if(y>maxy){int64_t skip=n<y-maxy ? n:y-maxy;span+=skip;y-=skip;n-=skip;}
    for (; --n >= 0;) {
        if (y < miny)
            return;
        if (y <= maxy)
            gv_warc_arcSpan(state, y, span->lx, span->lw, span->rx, span->rw,
                    def, &gv_warc_bound, acc, mask);
        y--;
        span++;
    }
    if (spdata->bot && miny <= y && y <= maxy) {
        n = mask;
        if (y == miny)
            n &= 0xc;
        if (span->rw <= 0) {
            gv_warc_arcSpan0(state, span->lx, -span->lx, 0, span->lx + span->lw,
                     def, &gv_warc_bound, acc, n);
            if (span->rw + span->rx)
                gv_warc_tailSpan(state, y, -span->rw, -span->rx, def, &gv_warc_bound, acc, n);
        }
        else
            gv_warc_arcSpan0(state, span->lx, span->lw, span->rx, span->rw,
                     def, &gv_warc_bound, acc, n);
        y--;
    }
    if(y>maxy)y=maxy;
    while (y >= miny) {
        yy = y + acc->fromIntY;
        if (def->w == def->h) {
            xalt = def->w - def->l;
            x = -sqrt(xalt * xalt - yy * yy);
        }
        else {
            x = gv_warc_tailX(state, yy, def, &gv_warc_bound, acc);
            if (acc->left.valid && GV_WARC_boundedLe(yy, gv_warc_bound.left)) {
                xalt = GV_WARC_intersectLine(yy, acc->left);
                if (xalt < x)
                    x = xalt;
            }
            if (acc->right.valid && GV_WARC_boundedLe(yy, gv_warc_bound.right)) {
                xalt = GV_WARC_intersectLine(yy, acc->right);
                if (xalt < x)
                    x = xalt;
            }
        }
        gv_warc_arcSpan(state, y,
                gv_warc_checked_ceil(state, acc->fromIntX - x), 0,
                gv_warc_checked_ceil(state, acc->fromIntX + x), 0, def, &gv_warc_bound, acc, mask);
        y--;
    }
}

static bool gv_warc_single(gv_wide_target_ptr target,gv_wide_gc_ptr gc,gv_warc_arc arc)
{
    gv_warc_context state_value={.target=target,.pixel=1},*state=&state_value;
    /* An ellipse plus stroke/caps is inside this conservative circle. */
    double cx=arc.x+arc.width/2.0,cy=arc.y+arc.height/2.0;
    double nx=fmin(fmax(cx,0),target->width ? target->width-1:0);
    double ny=fmin(fmax(cy,0),target->height ? target->height-1:0);
    if(hypot(cx-nx,cy-ny)>fmax(arc.width,arc.height)/2.0+gc->lineWidth+2)return true;
    if(gc->lineStyle==GV_WIDE_SOLID&&arc.width&&arc.height&&
       (arc.angle2>=GV_WARC_FULLCIRCLE||arc.angle2<=-GV_WARC_FULLCIRCLE)){
        gv_warc_miFillWideEllipse(state,target,gc,&arc);return !target->failed;
    }
    gv_warc_miPolyArcPtr arcs=gv_warc_miComputeArcs(state,&arc,1,gc);
    if(!arcs)return false;
    for(int phase=gc->lineStyle==GV_WIDE_DOUBLE;phase>=0&&!target->failed;--phase){
        state->pixel=phase ? 0:1;int64_t cap=0;
        gv_warc_miArcSpanData *spans=NULL;
        for(int64_t i=0;i<arcs[phase].narcs&&!target->failed;++i){
            gv_warc_miArcDataPtr piece=&arcs[phase].arcs[i];
            spans=gv_warc_miArcSegment(state,target,gc,piece->arc,
                &piece->bounds[GV_WARC_RIGHT_END],&piece->bounds[GV_WARC_LEFT_END],spans);
            if(piece->render){
                if(piece->selfJoin&&cap<piece->cap)++cap;
                while(cap<piece->cap&&!target->failed){
                    gv_warc_miArcCapPtr c=&arcs[phase].caps[cap++];
                    gv_warc_miArcDataPtr a=&arcs[phase].arcs[c->arcIndex];
                    gv_warc_miArcCap(state,target,gc,&a->bounds[c->end],c->end,
                        a->arc.x,a->arc.y,a->arc.width/2.0,a->arc.height/2.0);
                }
            }
        }
        free(spans);
    }
    gv_warc_miFreeArcs(state,arcs,gc);return !target->failed;
}

#undef GV_WARC_ADD_REALLOC_STEP
#undef GV_WARC_CUBED_ROOT_2
#undef GV_WARC_CUBED_ROOT_4
#undef GV_WARC_DASH_MAP_SIZE
#undef GV_WARC_Dcos
#undef GV_WARC_Dsin
#undef GV_WARC_EPSILON
#undef GV_WARC_ISEQUAL
#undef GV_WARC_LEFT_END
#undef GV_WARC_MIFILLARCSTEP
#undef GV_WARC_MIFILLINARCSTEP
#undef GV_WARC_MIWIDEARCSETUP
#undef GV_WARC_PTISEQUAL
#undef GV_WARC_RIGHT_END
#undef GV_WARC_SQSECANT
#undef GV_WARC_UNEQUAL
#undef GV_WARC_boundedLe
#undef GV_WARC_dashIndexToAngle
#undef GV_WARC_dashIndexToXAngle
#undef GV_WARC_dashXAngleStep
#undef GV_WARC_intersectLine
#undef GV_WARC_mod
#undef GV_WARC_todeg
#undef GV_WARC_xAngleToDashIndex
#undef GV_WARC_MIN
#undef GV_WARC_MAX
#undef GV_WARC_FULLCIRCLE
#endif
