#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/Xproto.h>
#include <X11/extensions/shape.h>
#include <GL/glx.h>
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
static Display *display;
static Window window;
static GLXContext threaded;
static pthread_barrier_t barrier;
static unsigned long pixel_at(Drawable drawable, int x, int y);
static XErrorEvent captured_error;
static unsigned error_count,after_count;
static int reenter_error;
static unsigned long reentrant_serial;
static int capture_error(Display *d, XErrorEvent *error) {
    assert(d==display);captured_error=*error;++error_count;
    if(reenter_error){reenter_error=0;reentrant_serial=NextRequest(d);assert(XInternAtom(d,"GV_TEST_ERROR_REENTRY",False));}
    return 0;
}
static int count_after(Display *d) { assert(d==display);++after_count;return 0; }
static void verify_error(unsigned before, int code, int request, XID resource, unsigned long serial) {
    XSync(display,False);
    if(error_count!=before+1||captured_error.error_code!=code||captured_error.request_code!=request||
       captured_error.resourceid!=resource||captured_error.serial!=serial) {
        fprintf(stderr,"error mismatch count %u/%u code %u/%d request %u/%d resource %#lx/%#lx serial %lu/%lu\n",
            error_count,before+1,captured_error.error_code,code,captured_error.request_code,request,
            captured_error.resourceid,resource,captured_error.serial,serial);abort();
    }
}
static void *publish_property(void *opaque) {
    Window target=(Window)opaque;pthread_barrier_wait(&barrier);
    unsigned char value=7;assert(XChangeProperty(display,target,XA_WM_NAME,XA_STRING,8,PropModeReplace,&value,1));
    return NULL;
}
static void request_contract(void) {
    XErrorHandler previous=XSetErrorHandler(capture_error);XSync(display,True);
    unsigned before=error_count;unsigned long serial=NextRequest(display);
    assert(!XDestroyWindow(display,0x7ffffff0));assert(error_count==before);
    verify_error(before,BadWindow,X_DestroyWindow,0x7ffffff0,serial);
    before=error_count;serial=NextRequest(display);reenter_error=1;
    assert(!XDestroyWindow(display,0x7ffffff0));verify_error(before,BadWindow,X_DestroyWindow,0x7ffffff0,serial);
    assert(reentrant_serial==serial+2&&LastKnownRequestProcessed(display)>=reentrant_serial);
    before=error_count;
    for(unsigned i=0;i<4097;++i)assert(!XDestroyWindow(display,0x7ffffff0));
    XSync(display,False);assert(error_count==before+4097);
    assert(!XSynchronize(display,True));before=error_count;serial=NextRequest(display);
    assert(!XMapWindow(display,0x7ffffff0));
    assert(error_count==before+1&&captured_error.serial==serial&&captured_error.request_code==X_MapWindow);
    assert(XSynchronize(display,False));
    assert(!XSetAfterFunction(display,count_after));unsigned calls=after_count;
    Window owner=XCreateSimpleWindow(display,DefaultRootWindow(display),5,5,32,32,0,0,0);
    assert(owner&&after_count==calls+1);assert(XSetAfterFunction(display,NULL)==count_after);
    XSelectInput(display,owner,SubstructureNotifyMask|PropertyChangeMask);XSync(display,True);
    XSetWindowAttributes attributes={.event_mask=ExposureMask|StructureNotifyMask};
    serial=NextRequest(display);
    Window input=XCreateWindow(display,owner,1,1,8,8,0,0,InputOnly,CopyFromParent,CWEventMask,&attributes);
    assert(input&&NextRequest(display)==serial+1);
    XEvent event;assert(XCheckWindowEvent(display,owner,SubstructureNotifyMask,&event)&&event.type==CreateNotify);
    assert(event.xcreatewindow.window==input&&event.xcreatewindow.serial==serial);
    serial=NextRequest(display);assert(XMapWindow(display,input));assert(NextRequest(display)==serial+1);
    assert(!XCheckTypedWindowEvent(display,input,Expose,&event));
    assert(XCheckWindowEvent(display,input,StructureNotifyMask,&event)&&event.type==MapNotify&&event.xmap.serial==serial);
    XWindowAttributes actual;assert(XGetWindowAttributes(display,input,&actual));assert(actual.class==InputOnly&&actual.depth==0);
    attributes.background_pixel=123;before=error_count;serial=NextRequest(display);
    assert(!XChangeWindowAttributes(display,input,CWBackPixel,&attributes));
    verify_error(before,BadMatch,X_ChangeWindowAttributes,input,serial);
    before=error_count;serial=NextRequest(display);assert(!XGetImage(display,input,0,0,1,1,AllPlanes,ZPixmap));
    verify_error(before,BadMatch,X_GetImage,input,serial);
    before=error_count;serial=NextRequest(display);assert(!XCreateGC(display,input,0,NULL));
    verify_error(before,BadMatch,X_CreateGC,input,serial);
    GC gc=XCreateGC(display,owner,0,NULL);assert(gc);XSetForeground(display,gc,0x123456);
    before=error_count;serial=NextRequest(display);assert(!XSetFunction(display,gc,99));
    verify_error(before,BadValue,X_ChangeGC,0,serial);
    assert(XDrawPoint(display,owner,gc,0,0));assert(pixel_at(owner,0,0)==0x123456);
    Pixmap bitmap=XCreatePixmap(display,owner,4,4,1);assert(bitmap);
    before=error_count;serial=NextRequest(display);assert(!XDrawPoint(display,bitmap,gc,0,0));
    verify_error(before,BadMatch,X_PolyPoint,bitmap,serial);
    before=error_count;serial=NextRequest(display);assert(!XSetTile(display,gc,bitmap));
    verify_error(before,BadMatch,X_ChangeGC,bitmap,serial);XFreePixmap(display,bitmap);
    GC bad=(GC)(uintptr_t)0x7ffffff0;before=error_count;serial=NextRequest(display);
    assert(!XDrawPoint(display,owner,bad,0,0));verify_error(before,BadGC,X_PolyPoint,(XID)bad,serial);
    before=error_count;serial=NextRequest(display);assert(!XGetAtomName(display,0x7ffffff0));
    verify_error(before,BadAtom,X_GetAtomName,0x7ffffff0,serial);
    unsigned char text='a';assert(XChangeProperty(display,owner,XA_WM_NAME,XA_STRING,8,PropModeReplace,&text,1));
    before=error_count;serial=NextRequest(display);
    assert(!XChangeProperty(display,owner,XA_WM_NAME,XA_ATOM,8,PropModeAppend,&text,1));
    verify_error(before,BadMatch,X_ChangeProperty,owner,serial);
    XSync(display,True);XLockDisplay(display);XLockDisplay(display);
    pthread_t producer;pthread_barrier_init(&barrier,NULL,2);
    assert(!pthread_create(&producer,NULL,publish_property,(void *)owner));pthread_barrier_wait(&barrier);
    XWindowEvent(display,owner,PropertyChangeMask,&event);
    assert(event.type==PropertyNotify&&event.xproperty.atom==XA_WM_NAME);
    XUnlockDisplay(display);XUnlockDisplay(display);pthread_join(producer,NULL);pthread_barrier_destroy(&barrier);
    XFreeGC(display,gc);XDestroyWindow(display,owner);XSync(display,True);XSetErrorHandler(previous);
    puts("PASS request/error serials, synchronization/after callbacks, InputOnly, GC/resource validation and blocking display-lock handoff");
}
static void *reject_owned(void *unused) {
    (void)unused;unsigned before=error_count;unsigned long serial=NextRequest(display);
    assert(!glXMakeCurrent(display,window,threaded));XSync(display,False);
    assert(error_count==before+1&&captured_error.error_code==BadAccess&&captured_error.request_code==130&&captured_error.minor_code==5&&captured_error.serial==serial);
    return NULL;
}

static void color_contract(void) {
    Colormap map=XCreateColormap(display,DefaultRootWindow(display),DefaultVisual(display,0),AllocNone);assert(map);
    XColor color={.pixel=99,.flags=DoGreen};unsigned long serial=NextRequest(display);
    assert(XParseColor(display,map,"#123",&color)&&color.red==0x1000&&color.green==0x2000&&color.blue==0x3000);
    assert(color.pixel==99&&NextRequest(display)==serial);
    assert(XParseColor(display,map,"rgb:1/22/3333",&color)&&color.red==0x1111&&color.green==0x2222&&color.blue==0x3333);
    assert(XParseColor(display,map,"Light Goldenrod Yellow",&color)&&color.red==0xfafa&&color.green==0xfafa&&color.blue==0xd2d2);
    assert(XParseColor(display,map,"RGBi:1.0/0.0/0.0",&color)&&color.red>=0xff00&&color.green==0&&color.blue==0);
    assert(XParseColor(display,map,"CIEXYZ:0.3227/0.28133/0.2493",&color));
    assert(XParseColor(display,map,"CIELab:50/0/0",&color));
    assert(XParseColor(display,map,"TekHVC:20/50/20",&color));
    XColor saved=color;
    assert(!XParseColor(display,map,"rgb:1/2/3junk",&color)&&!memcmp(&saved,&color,sizeof color));
    assert(!XParseColor(display,map,"RGBi:nan/0/0",&color)&&!memcmp(&saved,&color,sizeof color));
    assert(!XParseColor(display,map,"this color does not exist",&color));
    XColor exact={.pixel=19},screen={.pixel=20};assert(XLookupColor(display,map,"#123",&exact,&screen));
    assert(exact.pixel==19&&screen.pixel==20&&exact.red==0x1000&&screen.red==0x1010);
    assert(XAllocNamedColor(display,map,"#123",&screen,&exact)&&screen.pixel==0x102030&&exact.pixel==screen.pixel);
    color=exact;color.flags=DoGreen;assert(XAllocColor(display,map,&color)&&color.flags==DoGreen);
    XColor query={.pixel=color.pixel};assert(XQueryColor(display,map,&query)&&query.red==screen.red&&query.flags==7);
    XErrorHandler old=XSetErrorHandler(capture_error);unsigned before=error_count;
    unsigned long planes=77,pixel=88;assert(!XAllocColorCells(display,map,False,&planes,1,&pixel,1));
    assert(planes==77&&pixel==88&&error_count==before);
    assert(XFreeColors(display,map,&color.pixel,1,0));assert(XFreeColors(display,map,&color.pixel,1,0));
    serial=NextRequest(display);assert(!XFreeColors(display,map,&color.pixel,1,0));
    verify_error(before,BadAccess,X_FreeColors,color.pixel,serial);
    before=error_count;serial=NextRequest(display);assert(!XStoreColor(display,map,&color));
    verify_error(before,BadAccess,X_StoreColors,map,serial);
    query.pixel=0x1000000;saved=query;before=error_count;serial=NextRequest(display);
    assert(!XQueryColor(display,map,&query)&&!memcmp(&saved,&query,sizeof query));
    verify_error(before,BadValue,X_QueryColors,query.pixel,serial);
    XFreeColormap(display,map);before=error_count;serial=NextRequest(display);assert(!XAllocColor(display,map,&color));
    verify_error(before,BadColor,X_AllocColor,map,serial);XSetErrorHandler(old);
    puts("PASS color syntax/Xcms conversion, exact versus screen RGB, read-only TrueColor semantics, reference counts and errors");
}
static void *retain_destroyed(void *unused) {
    (void)unused; assert(glXMakeCurrent(display,window,threaded));
    pthread_barrier_wait(&barrier); pthread_barrier_wait(&barrier);
    glClearColor(.5,0,0,1); glClear(GL_COLOR_BUFFER_BIT); glFinish();
    assert(glGetError()==GL_NO_ERROR);
    /* Thread exit releases a context whose public handle was already destroyed. */
    return NULL;
}

static unsigned long pixel_at(Drawable drawable, int x, int y) {
    XImage *image=XGetImage(display,drawable,x,y,1,1,AllPlanes,ZPixmap); assert(image);
    unsigned long pixel=XGetPixel(image,0,0); XDestroyImage(image); return pixel;
}

static void gravity_contract(Window root, GC brush) {
    Window canvas=XCreateSimpleWindow(display,root,10,10,12,12,0,0,0x102030);
    XSetWindowAttributes attributes={.bit_gravity=SouthEastGravity};
    assert(XChangeWindowAttributes(display,canvas,CWBitGravity,&attributes));assert(XMapWindow(display,canvas));
    XSetFunction(display,brush,GXcopy);XSetForeground(display,brush,0xffffff);
    assert(XDrawPoint(display,canvas,brush,3,3));
    Window anchored=XCreateSimpleWindow(display,canvas,1,1,2,2,0,0,0),
           stationary=XCreateSimpleWindow(display,canvas,8,8,2,2,0,0,0),
           unmap=XCreateSimpleWindow(display,canvas,5,5,2,2,0,0,0);
    attributes.win_gravity=SouthEastGravity;XChangeWindowAttributes(display,anchored,CWWinGravity,&attributes);
    attributes.win_gravity=StaticGravity;XChangeWindowAttributes(display,stationary,CWWinGravity,&attributes);
    attributes.win_gravity=UnmapGravity;XChangeWindowAttributes(display,unmap,CWWinGravity,&attributes);
    XMapWindow(display,anchored);XMapWindow(display,stationary);XMapWindow(display,unmap);
    XSelectInput(display,canvas,SubstructureNotifyMask);XSync(display,True);
    assert(XMoveResizeWindow(display,canvas,12,13,18,20));
    assert(pixel_at(canvas,9,11)==0xffffff&&pixel_at(canvas,3,3)==0x102030);
    XWindowAttributes a;XGetWindowAttributes(display,anchored,&a);assert(a.x==7&&a.y==9);
    XGetWindowAttributes(display,stationary,&a);assert(a.x==6&&a.y==5);
    XGetWindowAttributes(display,unmap,&a);assert(a.map_state==IsUnmapped);
    int gravity=0,unmapped=0;XEvent event;
    while(XPending(display)){XNextEvent(display,&event);gravity+=event.type==GravityNotify;
        unmapped+=event.type==UnmapNotify&&event.xunmap.from_configure;}
    assert(gravity==2&&unmapped==1);
    attributes.bit_gravity=ForgetGravity;XChangeWindowAttributes(display,canvas,CWBitGravity,&attributes);
    XResizeWindow(display,canvas,22,24);assert(pixel_at(canvas,9,11)==0x102030);
    XDestroyWindow(display,canvas);
    puts("PASS pixel gravity, child anchoring/static coordinates, resize unmap and structure events");
}

static void border_contract(Window root, GC brush) {
    Window canvas=XCreateSimpleWindow(display,root,0,0,40,40,0,0,0xeeeeee);XMapWindow(display,canvas);
    Window child=XCreateSimpleWindow(display,canvas,5,7,10,12,3,0x456789,0x112233);assert(XMapWindow(display,child));
    assert(pixel_at(canvas,5,7)==0x456789&&pixel_at(canvas,8,10)==0x112233&&pixel_at(canvas,20,24)==0x456789);
    assert(pixel_at(child,-3,-3)==0x456789&&pixel_at(child,10,0)==0x456789);
    XSetSubwindowMode(display,brush,IncludeInferiors);XSetForeground(display,brush,0xffffff);
    assert(XFillRectangle(display,canvas,brush,0,0,40,40));assert(pixel_at(canvas,5,7)==0x456789&&pixel_at(canvas,8,10)==0xffffff);
    Pixmap tile=XCreatePixmap(display,canvas,2,2,DefaultDepth(display,0));assert(tile);
    XSetForeground(display,brush,0xaabbcc);XFillRectangle(display,tile,brush,0,0,2,2);
    XSetForeground(display,brush,0x123456);XDrawPoint(display,tile,brush,1,1);
    XSetWindowAttributes attributes={.border_pixmap=tile};assert(XChangeWindowAttributes(display,child,CWBorderPixmap,&attributes));
    XFreePixmap(display,tile);assert(pixel_at(child,-1,-1)==0x123456&&pixel_at(child,-2,-2)==0xaabbcc);
    Window inherited=XCreateWindow(display,child,1,1,2,2,1,CopyFromParent,InputOutput,NULL,0,NULL);assert(inherited);XMapWindow(display,inherited);
    assert(pixel_at(inherited,-1,-1)==0x123456);
    attributes.border_pixel=0xff0000;assert(XChangeWindowAttributes(display,child,CWBorderPixel,&attributes));
    assert(pixel_at(child,-1,-1)==0xff0000&&pixel_at(inherited,-1,-1)==0x123456);
    XDestroyWindow(display,canvas);XSetSubwindowMode(display,brush,ClipByChildren);
    puts("PASS solid/tiled border readback, border protection, CopyFromParent and released-tile lifetime");
}

static void copy_exposure_contract(Window root, GC brush) {
    Window src=XCreateSimpleWindow(display,root,0,0,8,8,0,0,0xaabbcc),
           dst=XCreateSimpleWindow(display,root,12,0,8,8,0,0,0x123456);
    Window child=XCreateSimpleWindow(display,src,2,2,2,2,0,0,0x445566);
    XMapWindow(display,src);XMapWindow(display,child);XMapWindow(display,dst);
    XSetFunction(display,brush,GXcopy);XSetForeground(display,brush,0xffffff);XFillRectangle(display,dst,brush,0,0,8,8);
    XRectangle clip={1,1,6,5};XSetClipRectangles(display,brush,0,0,&clip,1,Unsorted);
    XSetFunction(display,brush,GXxor);XSetPlaneMask(display,brush,0xff);XSync(display,True);
    unsigned long serial=NextRequest(display);assert(XCopyArea(display,src,dst,brush,-2,0,8,8,0,0));
    assert(pixel_at(dst,0,1)==0xffffff&&pixel_at(dst,1,1)==0x123456&&pixel_at(dst,2,1)==0xffff33);
    assert(pixel_at(dst,4,2)==0x123456&&pixel_at(dst,4,4)==0xffff33&&pixel_at(dst,6,6)==0xffffff);
    XEvent event;unsigned count=0,area=0;int remaining=-1;
    while(XCheckTypedEvent(display,GraphicsExpose,&event)) {
        assert(event.xgraphicsexpose.drawable==dst&&event.xgraphicsexpose.serial==serial&&event.xgraphicsexpose.major_code==X_CopyArea);
        if(remaining>=0)assert(event.xgraphicsexpose.count==remaining-1);
        remaining=event.xgraphicsexpose.count;area+=event.xgraphicsexpose.width*event.xgraphicsexpose.height;++count;
    }
    assert(count==2&&area==9&&remaining==0&&!XCheckTypedEvent(display,NoExpose,&event));
    XSetClipMask(display,brush,None);XSetFunction(display,brush,GXcopy);XSetPlaneMask(display,brush,AllPlanes);
    XSetSubwindowMode(display,brush,IncludeInferiors);assert(XCopyArea(display,src,dst,brush,0,0,8,8,0,0));
    assert(pixel_at(dst,2,2)==0x445566&&pixel_at(dst,0,0)==0xaabbcc);
    assert(XCheckTypedEvent(display,NoExpose,&event)&&event.xnoexpose.drawable==dst);
    assert(!XCheckTypedEvent(display,GraphicsExpose,&event));
    XSetGraphicsExposures(display,brush,False);XSetWindowBackgroundPixmap(display,dst,None);
    assert(XCopyArea(display,src,dst,brush,-8,-8,8,8,0,0));assert(pixel_at(dst,2,2)==0x445566);
    assert(!XCheckTypedEvent(display,GraphicsExpose,&event)&&!XCheckTypedEvent(display,NoExpose,&event));
    XSetGraphicsExposures(display,brush,True);XSetSubwindowMode(display,brush,ClipByChildren);
    XDestroyWindow(display,src);XDestroyWindow(display,dst);
    puts("PASS partial CopyArea, source-child clipping, destination clip/planes, background repair and coalesced GraphicsExpose/NoExpose");
}

static unsigned shape_area(Window target,int kind) {
    int count,order;XRectangle *r=XShapeGetRectangles(display,target,kind,&count,&order);assert(r&&order==YXBanded);
    unsigned area=0;for(int i=0;i<count;++i)area+=(unsigned)r[i].width*r[i].height;XFree(r);return area;
}
static void shape_contract(Window root,GC brush,GLXContext context) {
    int event_base,error_base,major,minor,opcode;assert(XShapeQueryExtension(display,&event_base,&error_base));
    assert(XShapeQueryVersion(display,&major,&minor)&&major==1&&minor==1);
    assert(XQueryExtension(display,"SHAPE",&opcode,&event_base,&error_base)&&event_base>=LASTEvent);
    XExtCodes *codes=XInitExtension(display,"SHAPE");assert(codes&&codes->major_opcode==opcode);
    Window canvas=XCreateSimpleWindow(display,root,0,0,40,40,0,0,0x112233),
        child=XCreateSimpleWindow(display,canvas,4,5,16,16,2,0x778899,0xff0000);
    XMapWindow(display,canvas);XMapWindow(display,child);XShapeSelectInput(display,child,ShapeNotifyMask);
    assert(XShapeInputSelected(display,child)==ShapeNotifyMask);XSync(display,True);
    XRectangle l[]={{0,0,8,16},{8,8,8,8}};
    unsigned long serial=NextRequest(display);XShapeCombineRectangles(display,child,ShapeBounding,0,0,l,2,ShapeSet,Unsorted);
    XEvent event;assert(XCheckTypedWindowEvent(display,child,event_base+ShapeNotify,&event));
    XShapeEvent *changed=(XShapeEvent *)&event;assert(changed->kind==ShapeBounding&&changed->shaped&&changed->serial==serial);
    assert(shape_area(child,ShapeBounding)==192);assert(pixel_at(canvas,7,8)==0xff0000&&pixel_at(canvas,18,9)==0x112233);
    XRectangle clip[]={{0,0,4,16},{4,8,12,8}};XShapeCombineRectangles(display,child,ShapeClip,0,0,clip,2,ShapeSet,Unsorted);
    assert(pixel_at(canvas,11,10)==0x778899);XSetForeground(display,brush,0x00ff00);XSetFunction(display,brush,GXcopy);
    assert(XFillRectangle(display,child,brush,0,0,16,16));
    assert(pixel_at(child,2,3)==0x00ff00&&pixel_at(child,5,3)==0x778899&&pixel_at(canvas,18,9)==0x112233);
    XRectangle input={0,8,16,8};XShapeCombineRectangles(display,child,ShapeInput,0,0,&input,1,ShapeSet,Unsorted);
    int x,y;Window hit;assert(XTranslateCoordinates(display,canvas,canvas,7,8,&x,&y,&hit)&&hit==None);
    assert(XTranslateCoordinates(display,canvas,canvas,8,17,&x,&y,&hit)&&hit==child);
    Bool bs,cs;unsigned bw,bh,cw,ch;int bx,by,cx,cy;
    assert(XShapeQueryExtents(display,child,&bs,&bx,&by,&bw,&bh,&cs,&cx,&cy,&cw,&ch)&&bs&&cs&&bw==16&&bh==16);
    XResizeWindow(display,child,8,8);assert(shape_area(child,ShapeBounding)==192);XResizeWindow(display,child,16,16);
    XShapeCombineMask(display,child,ShapeClip,0,0,None,ShapeUnion);XShapeCombineMask(display,child,ShapeInput,0,0,None,ShapeSet);
    XRectangle remove={0,0,4,4};XShapeCombineRectangles(display,child,ShapeBounding,0,0,&remove,1,ShapeSubtract,Unsorted);
    assert(shape_area(child,ShapeBounding)==176);XShapeCombineRectangles(display,child,ShapeBounding,0,0,&remove,1,ShapeUnion,Unsorted);
    assert(shape_area(child,ShapeBounding)==192);XRectangle square={0,0,16,16};
    XShapeCombineRectangles(display,child,ShapeBounding,0,0,&square,1,ShapeInvert,Unsorted);assert(shape_area(child,ShapeBounding)==64);
    Region region=XCreateRegion();XUnionRectWithRegion(&square,region,region);
    XShapeCombineRegion(display,child,ShapeBounding,0,0,region,ShapeSet);XDestroyRegion(region);assert(shape_area(child,ShapeBounding)==256);
    char bits[]={0x0f,(char)0xf0};Pixmap mask=XCreateBitmapFromData(display,child,bits,8,2);
    XShapeCombineMask(display,child,ShapeBounding,-1,2,mask,ShapeSet);XFreePixmap(display,mask);assert(shape_area(child,ShapeBounding)==8);
    XShapeOffsetShape(display,child,ShapeBounding,2,3);assert(XShapeQueryExtents(display,child,&bs,&bx,&by,&bw,&bh,&cs,&cx,&cy,&cw,&ch));
    assert(bs&&!cs&&bx==1&&by==5&&bw==8&&bh==2);
    XShapeCombineShape(display,canvas,ShapeClip,2,3,child,ShapeBounding,ShapeSet);assert(shape_area(canvas,ShapeClip)==8);
    XShapeCombineMask(display,canvas,ShapeClip,0,0,None,ShapeSet);
    Window input_only=XCreateWindow(display,canvas,0,0,4,4,0,0,InputOnly,CopyFromParent,0,NULL);
    XErrorHandler old=XSetErrorHandler(capture_error);unsigned before=error_count;serial=NextRequest(display);
    XShapeCombineMask(display,input_only,ShapeClip,0,0,None,ShapeSet);
    verify_error(before,BadMatch,opcode,input_only,serial);assert(captured_error.minor_code==2);XSetErrorHandler(old);
    assert(glXMakeCurrent(display,window,context));
    XRectangle glshape[]={{0,0,32,64},{32,32,32,32}};XShapeCombineRectangles(display,window,ShapeBounding,0,0,glshape,2,ShapeSet,Unsorted);
    glClearColor(1,0,1,.25);glClear(GL_COLOR_BUFFER_BIT);glFinish();glFlush();
    assert(pixel_at(window,8,8)==0xff00ff&&pixel_at(window,48,8)==0);
    unsigned char rgba[4];glReadPixels(8,8,1,1,GL_RGBA,GL_UNSIGNED_BYTE,rgba);assert(rgba[3]>=63&&rgba[3]<=64);
    GC shaped_brush=XCreateGC(display,window,0,NULL);assert(shaped_brush);
    XSetForeground(display,shaped_brush,0x123456);glEnable(0xffff);
    assert(XFillRectangle(display,window,shaped_brush,8,8,4,4));
    assert(glGetError()==GL_INVALID_ENUM&&glGetError()==GL_NO_ERROR);
    assert(pixel_at(window,8,8)==0x123456&&pixel_at(window,7,8)==0xff00ff&&pixel_at(window,48,8)==0);
    glReadPixels(7,8,1,1,GL_RGBA,GL_UNSIGNED_BYTE,rgba);assert(rgba[3]>=63&&rgba[3]<=64);
    XFreeGC(display,shaped_brush);
    XShapeCombineMask(display,window,ShapeBounding,0,0,None,ShapeSet);
    assert(pixel_at(window,48,8)==0&&pixel_at(window,8,8)==0x123456);
    glClearColor(0,1,1,1);glClear(GL_COLOR_BUFFER_BIT);glFinish();assert(pixel_at(window,48,8)==0x00ffff);
    XDestroyWindow(display,canvas);XSync(display,True);
    puts("PASS SHAPE regions/ops/masks/offsets, dynamic resize, border/ancestor clipping, input hit testing, extension errors and native GL composition/state");
}

static void window_contract(GLXContext context) {
    Window root=XCreateSimpleWindow(display,DefaultRootWindow(display),80,100,96,96,0,0,0x112233);
    XSizeHints hints={.flags=PMinSize|PMaxSize|PBaseSize|PResizeInc|PAspect|PWinGravity,
        .min_width=42,.min_height=34,.max_width=170,.max_height=154,
        .base_width=10,.base_height=10,.width_inc=8,.height_inc=6,
        .min_aspect={1,1},.max_aspect={2,1},.win_gravity=NorthWestGravity};
    XSetWMNormalHints(display,root,&hints);
    XSizeHints actual={0};long supplied=0;assert(XGetWMNormalHints(display,root,&actual,&supplied));
    assert(actual.flags==hints.flags&&actual.width_inc==8&&actual.base_height==10&&(supplied&PWinGravity));
    assert(XMapWindow(display,root)); XWindowAttributes attrs;assert(XGetWindowAttributes(display,root,&attrs));
    assert((attrs.width-10)%8==0&&(attrs.height-10)%6==0&&attrs.width>=attrs.height);
    XDeleteProperty(display,root,XInternAtom(display,"WM_NORMAL_HINTS",False));
    assert(XResizeWindow(display,root,96,96));assert(XClearWindow(display,root));
    Window parent=XCreateSimpleWindow(display,root,20,20,24,24,0,0,0x112233);
    Window red=XCreateSimpleWindow(display,parent,-8,-8,32,32,0,0,0xff0000);
    Window blue=XCreateSimpleWindow(display,root,30,30,20,20,0,0,0x0000ff);
    assert(XMapWindow(display,parent)&&XMapWindow(display,red)&&XMapWindow(display,blue));
    assert(XClearWindow(display,parent)&&XClearWindow(display,red)&&XClearWindow(display,blue));
    assert(pixel_at(root,19,20)==0x112233&&pixel_at(root,20,20)==0xff0000);
    assert(pixel_at(root,35,35)==0x0000ff&&pixel_at(root,45,20)==0x112233);
    GC brush=XCreateGC(display,root,0,NULL);assert(brush);
    XSetForeground(display,brush,0xffffff);XSetFunction(display,brush,GXxor);
    assert(XFillRectangle(display,root,brush,0,0,96,96));
    assert(pixel_at(root,5,5)==0xeeddcc&&pixel_at(root,20,20)==0xff0000&&pixel_at(root,35,35)==0x0000ff);
    XSetSubwindowMode(display,brush,IncludeInferiors);assert(XFillRectangle(display,root,brush,0,0,96,96));
    assert(pixel_at(root,5,5)==0x112233&&pixel_at(root,20,20)==0x00ffff&&pixel_at(root,35,35)==0xffff00);
    assert(XRaiseWindow(display,parent)); assert(pixel_at(root,35,35)==0xff0000);
    assert(XReparentWindow(display,red,root,60,60));
    assert(pixel_at(root,68,68)==0x00ffff);
    XErrorHandler previous=XSetErrorHandler(capture_error);unsigned before=error_count;unsigned long serial=NextRequest(display);
    assert(!XReparentWindow(display,root,red,0,0));verify_error(before,BadMatch,X_ReparentWindow,root,serial);XSetErrorHandler(previous);
    Window queried_root,queried_parent,*children=NULL;unsigned n=0;
    assert(XQueryTree(display,root,&queried_root,&queried_parent,&children,&n)&&n==3&&children[n-1]==red);XFree(children);
    assert(glXMakeCurrent(display,window,context));
    assert(XReparentWindow(display,window,root,1,1));
    glClearColor(1,0,1,1);glClear(GL_COLOR_BUFFER_BIT);glFinish();
    assert(pixel_at(root,2,2)==0xff00ff);
    assert(XReparentWindow(display,window,DefaultRootWindow(display),10,10));
    glClearColor(0,1,1,1);glClear(GL_COLOR_BUFFER_BIT);glFinish();assert(pixel_at(window,1,1)==0x00ffff);
    XSetSubwindowMode(display,brush,ClipByChildren);XSetFunction(display,brush,GXcopy);XSetForeground(display,brush,0xabcdef);
    assert(XFillRectangle(display,window,brush,2,3,4,5));assert(pixel_at(window,2,3)==0xabcdef&&pixel_at(window,1,3)==0x00ffff);
    XSetWindowAttributes retained={.bit_gravity=NorthWestGravity};
    assert(XChangeWindowAttributes(display,window,CWBitGravity,&retained));
    assert(XResizeWindow(display,window,72,70));
    assert(pixel_at(window,2,3)==0xabcdef&&pixel_at(window,1,3)==0x00ffff);
    assert(XResizeWindow(display,window,64,64));
    assert(pixel_at(window,2,3)==0xabcdef);
    GLint draw_buffer=0;glGetIntegerv(GL_DRAW_BUFFER,&draw_buffer);assert(draw_buffer==GL_FRONT);
    Pixmap tile=XCreatePixmap(display,root,2,2,DefaultDepth(display,0));assert(tile);
    XSetForeground(display,brush,0x123456);assert(XFillRectangle(display,tile,brush,0,0,2,2));
    assert(XSetWindowBackgroundPixmap(display,blue,tile));XFreePixmap(display,tile);
    assert(XClearWindow(display,blue)&&pixel_at(blue,1,1)==0x123456);
    gravity_contract(root,brush);
    border_contract(root,brush);
    copy_exposure_contract(root,brush);
    shape_contract(root,brush,context);
    XFreeGC(display,brush);XDestroyWindow(display,root);
    puts("PASS size hints, ancestor clipping, composed readback, ClipByChildren/IncludeInferiors, stacking, reparent and live GL migration");
}
static void gl_query_pixel_contract(void) {
    while(glGetError()){}
    GLdouble matrix[18];for(unsigned i=0;i<18;++i)matrix[i]=99;
    glGetDoublev(GL_MODELVIEW_MATRIX,matrix+1);
    assert(matrix[0]==99&&matrix[17]==99&&matrix[1]==1&&matrix[16]==1&&matrix[2]==0);
    GLboolean mask[6]={2,2,2,2,2,2};glGetBooleanv(GL_COLOR_WRITEMASK,mask+1);
    assert(mask[0]==2&&mask[5]==2&&mask[1]&&mask[2]&&mask[3]&&mask[4]);
    GLint pair[4]={73,73,73,73};glGetIntegerv(GL_POLYGON_MODE,pair+1);
    assert(pair[0]==73&&pair[3]==73&&pair[1]==GL_FILL&&pair[2]==GL_FILL);
    GLint value=17;glGetIntegerv(0xffffffff,&value);assert(value==17&&glGetError()==GL_INVALID_ENUM);
    glEnable(0xffffffff);glGetIntegerv(GL_MAX_TEXTURE_SIZE,&value);assert(value>0&&glGetError()==GL_INVALID_ENUM);
    glEnable(0xffffffff);glGetIntegerv(GL_MAX_TEXTURE_SIZE,&value);
    glLineWidth(-1);glGetIntegerv(GL_MAX_TEXTURE_SIZE,&value);
    unsigned error1=glGetError(),error2=glGetError();
    assert((error1==GL_INVALID_ENUM&&error2==GL_INVALID_VALUE)||(error1==GL_INVALID_VALUE&&error2==GL_INVALID_ENUM));
    assert(glGetError()==GL_NO_ERROR);
    value=71;GLuint untouched=91;unsigned char output[64];memset(output,0xa5,sizeof(output));
    glBegin(GL_POINTS);glGetIntegerv(GL_VIEWPORT,&value);glGenTextures(1,&untouched);
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,output);assert(glGetError()==GL_NO_ERROR);glEnd();
    assert(value==71&&untouched==91&&output[0]==0xa5&&glGetError()==GL_INVALID_OPERATION);
    assert(glGetError()==GL_NO_ERROR);
    GLint formats=0;glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS,&formats);assert(formats>=0&&formats<=4096);
    GLint *list=malloc((formats+2)*sizeof(GLint));assert(list);
    for(int i=0;i<formats+2;++i)list[i]=1234;
    glGetIntegerv(GL_COMPRESSED_TEXTURE_FORMATS,list+1);assert(list[0]==1234&&list[formats+1]==1234);free(list);
    glGetIntegerv(GL_VERTEX_ARRAY_SIZE,&value);assert(value==4);
    glGetIntegerv(GL_VERTEX_ARRAY_TYPE,&value);assert(value==GL_FLOAT);
    glEnableClientState(GL_VERTEX_ARRAY);assert(glIsEnabled(GL_VERTEX_ARRAY));
    glGetIntegerv(GL_VERTEX_ARRAY,&value);assert(value==1);glDisableClientState(GL_VERTEX_ARRAY);
    GLfloat vertices[8]={0};glVertexPointer(2,GL_FLOAT,16,vertices);
    glGetIntegerv(GL_VERTEX_ARRAY_STRIDE,&value);assert(value==16);
    glVertexPointer(4,GL_FLOAT,0,NULL);
    assert(glGenLists(-1)==0&&glGetError()==GL_INVALID_VALUE);
    glGenTextures(-1,&untouched);assert(untouched==91&&glGetError()==GL_INVALID_VALUE);
    glGenTextures(0,NULL);assert(glGetError()==GL_NO_ERROR);
    glLineWidth(NAN);glColor4d(NAN,0,0,1); /* Legal wire floats must not terminate the session. */
    glLineWidth(1);glColor4d(1,1,1,1);while(glGetError()){}
    glReadPixels(0,0,-1,1,GL_RGBA,GL_UNSIGNED_BYTE,output);assert(glGetError()==GL_INVALID_VALUE);
    glReadPixels(0,0,1,1,GL_RGBA,GL_BITMAP,output);assert(glGetError()==GL_INVALID_ENUM);
    glReadPixels(0,0,1,1,GL_BGR,GL_UNSIGNED_SHORT_5_6_5,output);assert(glGetError()==GL_INVALID_OPERATION);
    glReadPixels(0,0,INT_MAX,1,GL_RGBA,GL_UNSIGNED_BYTE,output);assert(glGetError()==GL_OUT_OF_MEMORY);
    glReadPixels(0,0,1,1,GL_COLOR_INDEX,GL_UNSIGNED_BYTE,output);assert(glGetError()==GL_INVALID_OPERATION);
    for(unsigned i=0;i<sizeof(output);++i)assert(output[i]==0xa5);
    glReadPixels(0,0,0,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);assert(glGetError()==GL_NO_ERROR);
    GLint stencil=0;glGetIntegerv(GL_STENCIL_BITS,&stencil);assert(stencil>0);
    glClearStencil(1);glClear(GL_STENCIL_BUFFER_BIT);
    glPixelStorei(GL_PACK_ALIGNMENT,4);glPixelStorei(GL_PACK_ROW_LENGTH,13);
    glPixelStorei(GL_PACK_SKIP_PIXELS,3);glPixelStorei(GL_PACK_SKIP_ROWS,1);glPixelStorei(GL_PACK_LSB_FIRST,1);
    glReadPixels(0,0,11,2,GL_STENCIL_INDEX,GL_BITMAP,output);assert(glGetError()==GL_NO_ERROR);
    if(output[4]!=0xfd||output[5]!=0xbf||output[8]!=0xfd||output[9]!=0xbf)
        fprintf(stderr,"bitmap pack: %02x %02x %02x %02x\n",output[4],output[5],output[8],output[9]);
    assert(output[4]==0xfd&&output[5]==0xbf&&output[8]==0xfd&&output[9]==0xbf);
    for(unsigned i=0;i<sizeof(output);++i)if(i!=4&&i!=5&&i!=8&&i!=9)assert(output[i]==0xa5);
    glPixelStorei(GL_PACK_ALIGNMENT,8);glPixelStorei(GL_PACK_ROW_LENGTH,0);
    glPixelStorei(GL_PACK_SKIP_ROWS,0);glPixelStorei(GL_PACK_SKIP_PIXELS,0);glPixelStorei(GL_PACK_LSB_FIRST,0);
    glPixelStorei(GL_UNPACK_ALIGNMENT,8);
    GLint maximum=0;glGetIntegerv(GL_MAX_CLIENT_ATTRIB_STACK_DEPTH,&maximum);assert(maximum>0&&maximum<10000);
    for(int i=0;i<maximum;++i)glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,output);
    const unsigned char pixel[4]={17,33,65,255};glRasterPos3d(-1,-1,0);glDrawPixels(1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,output);assert(!memcmp(output,pixel,4));
    glGetIntegerv(GL_CLIENT_ATTRIB_STACK_DEPTH,&value);assert(value==maximum);
    glGetIntegerv(GL_PACK_ALIGNMENT,&value);assert(value==8);
    glGetIntegerv(GL_UNPACK_ALIGNMENT,&value);assert(value==8);assert(glGetError()==GL_NO_ERROR);
    for(int i=0;i<maximum;++i)glPopClientAttrib();
    glPixelStorei(GL_PACK_ALIGNMENT,4);glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    assert(glGetError()==GL_NO_ERROR);
    puts("PASS typed/variable GL queries, retained errors/output, Begin/End, local array queries, pixel bounds/bitmap packing and full client stack isolation");
}

static void gl_array_contract(void) {
    GLfloat vertices[4]={1,0,0,2};GLbyte normals[3]={-128,0,127},colors[3]={0,127,-128};
    /* Compare array conversion with the native typed entry points, as in the
     * extended legacy scene; the previous biased zero formula is obsolete. */
    GLdouble expected_color[4],expected_normal[3];
    glColor3bv(colors);glNormal3bv(normals);
    glGetDoublev(GL_CURRENT_COLOR,expected_color);glGetDoublev(GL_CURRENT_NORMAL,expected_normal);
    glVertexPointer(4,GL_FLOAT,0,vertices);glNormalPointer(GL_BYTE,0,normals);glColorPointer(3,GL_BYTE,0,colors);
    glEnableClientState(GL_VERTEX_ARRAY);glEnableClientState(GL_NORMAL_ARRAY);glEnableClientState(GL_COLOR_ARRAY);
    void *pointer=NULL;glGetPointerv(GL_VERTEX_ARRAY_POINTER,&pointer);assert(pointer==vertices);
    glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);glVertexPointer(2,GL_SHORT,0,NULL);
    glDisableClientState(GL_VERTEX_ARRAY);glPopClientAttrib();
    glGetPointerv(GL_VERTEX_ARRAY_POINTER,&pointer);assert(pointer==vertices&&glIsEnabled(GL_VERTEX_ARRAY));
    GLint size;glGetIntegerv(GL_VERTEX_ARRAY_SIZE,&size);assert(size==4);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);glDisableClientState(GL_NORMAL_ARRAY);glPopClientAttrib();
    assert(!glIsEnabled(GL_NORMAL_ARRAY));glEnableClientState(GL_NORMAL_ARRAY);
    GLfloat feedback[16];glFeedbackBuffer(16,GL_3D_COLOR,feedback);glRenderMode(GL_FEEDBACK);
    GLubyte index=0;glDrawElements(GL_POINTS,1,GL_UNSIGNED_BYTE,&index);
    assert(glRenderMode(GL_RENDER)==8&&feedback[0]==GL_POINT_TOKEN&&feedback[1]==48&&feedback[2]==32);
    for(unsigned i=0;i<4;++i){double color=fmax(0,fmin(1,expected_color[i]));assert(fabs(feedback[4+i]-color)<1e-6);}
    GLdouble normal[3];glGetDoublev(GL_CURRENT_NORMAL,normal);
    for(unsigned i=0;i<3;++i)assert(normal[i]==expected_normal[i]);
    glVertexPointer(1,GL_FLOAT,0,NULL);assert(glGetError()==GL_INVALID_VALUE);
    glVertexPointer(4,GL_UNSIGNED_BYTE,0,NULL);assert(glGetError()==GL_INVALID_ENUM);
    glVertexPointer(4,GL_FLOAT,-1,NULL);assert(glGetError()==GL_INVALID_VALUE);
    glGetPointerv(GL_VERTEX_ARRAY_POINTER,&pointer);assert(pointer==vertices);
    glDrawArrays(GL_POINTS,0,-1);assert(glGetError()==GL_INVALID_VALUE);
    glDrawArrays(0xffffffff,0,1);assert(glGetError()==GL_INVALID_ENUM);
    glDrawElements(GL_POINTS,1,GL_FLOAT,&index);assert(glGetError()==GL_INVALID_ENUM);
    glVertexPointer(4,GL_FLOAT,0,(void *)(UINTPTR_MAX-7));glDrawArrays(GL_POINTS,0,1);
    assert(glGetError()==GL_INVALID_OPERATION);glVertexPointer(4,GL_FLOAT,0,vertices);
    glBegin(GL_POINTS);glDisableClientState(GL_VERTEX_ARRAY);glGetPointerv(GL_VERTEX_ARRAY_POINTER,&pointer);glEnd();
    assert(glGetError()==GL_INVALID_OPERATION&&glIsEnabled(GL_VERTEX_ARRAY));
    glPopClientAttrib();assert(glGetError()==GL_STACK_UNDERFLOW);
    GLuint name=77;glGenTextures(-1,&name);glLineWidth(-1);assert(glGetError()==GL_INVALID_VALUE&&glGetError()==GL_NO_ERROR);
    glDisableClientState(GL_VERTEX_ARRAY);glDisableClientState(GL_NORMAL_ARRAY);glDisableClientState(GL_COLOR_ARRAY);
    glDrawArrays(GL_POINTS,0,1);assert(glGetError()==GL_NO_ERROR);
    glVertexPointer(4,GL_FLOAT,0,NULL);glNormalPointer(GL_FLOAT,0,NULL);glColorPointer(4,GL_FLOAT,0,NULL);
    glColor4d(1,1,1,1);glNormal3d(0,0,1);
    puts("PASS client array validation/pointers, four-component vertices, signed conversion, selective stack restore, range checks and duplicate error flags");
}

int main(void) {
    setvbuf(stdout,NULL,_IOLBF,0);
    display=XOpenDisplay(NULL); assert(display);
    request_contract();
    color_contract();
    assert(XMaxRequestSize(display)==65535&&XExtendedMaxRequestSize(display)==0);
    char message[96];XGetErrorText(display,BadWindow,message,sizeof(message));assert(strstr(message,"BadWindow"));
    char bounded[5]={'x','x','x','x','g'};
    XGetErrorDatabaseText(display,"MissingResource","MissingType","fallback",bounded,4);
    assert(!strcmp(bounded,"fal")&&bounded[4]=='g');
    window=XCreateSimpleWindow(display,DefaultRootWindow(display),10,10,64,64,0,0,0); assert(window);
    int attributes[]={GLX_RGBA,GLX_DEPTH_SIZE,24,None};
    XVisualInfo *visual=glXChooseVisual(display,0,attributes);assert(visual);
    GLXContext context=glXCreateContext(display,visual,NULL,True);assert(context);
    assert(XMapWindow(display,window));assert(glXMakeCurrent(display,window,context));
    glViewport(0,0,64,64);glMatrixMode(GL_PROJECTION);glLoadIdentity();glMatrixMode(GL_MODELVIEW);glLoadIdentity();
    gl_query_pixel_contract();
    gl_array_contract();
    GLfloat feedback[34];for(unsigned i=0;i<34;++i)feedback[i]=-999;
    glFeedbackBuffer(32,GL_3D_COLOR,feedback);assert(glRenderMode(GL_FEEDBACK)==0);
    glPassThrough(42);glBegin(GL_TRIANGLES);glVertex3f(-.5,-.5,0);glVertex3f(.5,-.5,0);glVertex3f(0,.5,0);glEnd();
    assert(glRenderMode(GL_RENDER)==25);assert(feedback[0]==GL_PASS_THROUGH_TOKEN&&feedback[1]==42);
    assert(feedback[2]==GL_POLYGON_TOKEN&&feedback[3]==3&&feedback[25]==-999&&feedback[32]==-999);
    glFeedbackBuffer(2,GL_3D_COLOR,feedback);glRenderMode(GL_FEEDBACK);glPassThrough(7);glPassThrough(8);
    assert(glRenderMode(GL_RENDER)<0);assert(feedback[32]==-999);
    glFeedbackBuffer(-1,GL_3D_COLOR,feedback);assert(glGetError()==GL_INVALID_VALUE);
    puts("PASS feedback tokens, geometry, overflow, invalid size");
    unsigned char source[64],result[64];memset(source,0xcc,sizeof(source));memset(result,0xa5,sizeof(result));
    for(unsigned y=0;y<2;++y)for(unsigned x=0;x<3;++x){unsigned i=(y+1)*16+3+x*3;source[i]=20+x;source[i+1]=40+y;source[i+2]=80;}
    glPixelStorei(GL_UNPACK_ALIGNMENT,8);glPixelStorei(GL_UNPACK_ROW_LENGTH,5);glPixelStorei(GL_UNPACK_SKIP_ROWS,1);glPixelStorei(GL_UNPACK_SKIP_PIXELS,1);
    GLuint texture;glGenTextures(1,&texture);glBindTexture(GL_TEXTURE_2D,texture);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGB,3,2,0,GL_RGB,GL_UNSIGNED_BYTE,source);
    GLint width=-1;glGetTexLevelParameteriv(GL_TEXTURE_2D,0,GL_TEXTURE_WIDTH,&width);assert(width==3);
    glPixelStorei(GL_PACK_ALIGNMENT,8);glPixelStorei(GL_PACK_ROW_LENGTH,5);glPixelStorei(GL_PACK_SKIP_ROWS,1);glPixelStorei(GL_PACK_SKIP_PIXELS,1);
    glGetTexImage(GL_TEXTURE_2D,0,GL_RGB,GL_UNSIGNED_BYTE,result);
    for(unsigned y=0;y<2;++y)assert(!memcmp(source+(y+1)*16+3,result+(y+1)*16+3,9));
    assert(result[18]==0xa5&&result[28]==0xa5&&result[44]==0xa5);
    width=77;glGetTexLevelParameteriv(GL_TEXTURE_2D,0,0xffffffff,&width);assert(width==77);assert(glGetError()==GL_INVALID_ENUM);
    glPixelStorei(GL_PACK_ALIGNMENT,1);glPixelStorei(GL_PACK_ROW_LENGTH,0);glPixelStorei(GL_PACK_SKIP_ROWS,0);glPixelStorei(GL_PACK_SKIP_PIXELS,0);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);glPixelStorei(GL_UNPACK_ROW_LENGTH,0);glPixelStorei(GL_UNPACK_SKIP_ROWS,0);glPixelStorei(GL_UNPACK_SKIP_PIXELS,0);
    const unsigned char line[]={1,2,3,255,4,5,6,255};glTexImage1D(GL_TEXTURE_1D,0,GL_RGBA,2,0,GL_RGBA,GL_UNSIGNED_BYTE,line);
    memset(result,0,sizeof(result));glGetTexImage(GL_TEXTURE_1D,0,GL_RGBA,GL_UNSIGNED_BYTE,result);assert(!memcmp(line,result,8));
    puts("PASS 1D/2D texture round trips, padded rows/skips, untouched guards, invalid query output");
    glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);glRasterPos3d(-1,-1,0);
    unsigned char red[]={255,0,0,255,255,0,0,255};glDrawPixels(2,1,GL_RGBA,GL_UNSIGNED_BYTE,red);
    glReadPixels(0,0,2,1,GL_RGBA,GL_UNSIGNED_BYTE,result);assert(!memcmp(red,result,8));
    glCopyTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,0,0,2,1,0);glCopyTexSubImage2D(GL_TEXTURE_2D,0,1,0,0,0,1,1);
    glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,result);assert(!memcmp(red,result,8));
    glColor3f(0,1,0);glRasterPos3d(-1,-1,0);unsigned char bitmap=0x09;
    glPixelStorei(GL_UNPACK_LSB_FIRST,1);glPixelStorei(GL_UNPACK_SKIP_PIXELS,3);
    glBitmap(1,1,0,0,3,0,&bitmap);glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,result);assert(result[1]==255);
    GLfloat raster[4];glGetFloatv(GL_CURRENT_RASTER_POSITION,raster);assert(raster[0]==3);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS,0);unsigned char stipple[128];memset(stipple,0xff,sizeof(stipple));glPolygonStipple(stipple);
    const GLfloat plane[]={1,0,0,0};glTexGenfv(GL_S,GL_OBJECT_PLANE,plane);assert(glGetError()==GL_NO_ERROR);
    puts("PASS draw/copy pixels, bitmap bit order/skip/movement, stipple and texture generation");
    int n=0;GLXFBConfig *configs=glXChooseFBConfig(display,0,NULL,&n);assert(configs&&n>=1);
    int value;assert(!glXGetFBConfigAttrib(display,configs[0],GLX_DRAWABLE_TYPE,&value));assert(value&GLX_PIXMAP_BIT);
    Pixmap pixmap=XCreatePixmap(display,window,32,32,visual->depth);assert(pixmap);
    GLXPixmap offscreen=glXCreatePixmap(display,configs[0],pixmap,NULL);assert(offscreen);
    assert(glXMakeCurrent(display,offscreen,context));glDrawBuffer(GL_FRONT);
    glClearColor(0,1,0,1);glClear(GL_COLOR_BUFFER_BIT);glXWaitGL();
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,result);assert(result[1]==255);
    XImage *im=XCreateImage(display,visual->visual,visual->depth,ZPixmap,0,calloc(1,32*32*4),32,32,32,0);assert(im);
    for(int y=0;y<32;++y)for(int x=0;x<32;++x)XPutPixel(im,x,y,y==0?0x0000ff:0xff0000);
    GC gc=XCreateGC(display,pixmap,0,NULL);assert(gc);assert(XPutImage(display,pixmap,gc,im,0,0,0,0,32,32));glXWaitX();
    glReadPixels(0,31,1,1,GL_RGBA,GL_UNSIGNED_BYTE,result);assert(result[2]==255&&result[0]==0);
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,result);assert(result[0]==255&&result[2]==0);
    XFreePixmap(display,pixmap);glXDestroyPixmap(display,offscreen);glClear(GL_COLOR_BUFFER_BIT);glXWaitGL();
    assert(glXMakeCurrent(display,window,context));assert(glGetError()==GL_NO_ERROR);
    XDestroyImage(im);XFreeGC(display,gc);XFree(configs);
    puts("PASS framebuffer configuration, offscreen rendering, X/GL row orientation and deferred deletion");
    Pixmap canvas=XCreatePixmap(display,window,48,32,visual->depth);assert(canvas);
    GC brush=XCreateGC(display,canvas,0,NULL);assert(brush);
    XSetForeground(display,brush,0x112233);assert(XFillRectangle(display,canvas,brush,0,0,48,32));
    XSetFunction(display,brush,GXxor);XSetForeground(display,brush,0xffffff);
    assert(XFillRectangle(display,canvas,brush,4,5,8,7));
    XPoint repeated[]={{1,1},{1,1}};assert(XDrawPoints(display,canvas,brush,repeated,2,CoordModeOrigin));
    XImage *snapshot=XGetImage(display,canvas,0,0,48,32,AllPlanes,ZPixmap);assert(snapshot);
    assert(XGetPixel(snapshot,4,5)==0xeeddcc&&XGetPixel(snapshot,3,5)==0x112233&&XGetPixel(snapshot,1,1)==0x112233);XDestroyImage(snapshot);
    XSetFunction(display,brush,GXcopy);XSetForeground(display,brush,0x00ff00);
    XRectangle cliprect={10,10,4,4};assert(XSetClipRectangles(display,brush,0,0,&cliprect,1,Unsorted));
    assert(XFillRectangle(display,canvas,brush,0,0,48,32));
    snapshot=XGetImage(display,canvas,9,9,6,6,AllPlanes,ZPixmap);assert(snapshot);
    assert(XGetPixel(snapshot,1,1)==0x00ff00&&XGetPixel(snapshot,0,0)==0xeeddcc);XDestroyImage(snapshot);
    XSetClipMask(display,brush,None);assert(XCopyArea(display,canvas,canvas,brush,10,10,4,4,20,20));
    snapshot=XGetImage(display,canvas,20,20,4,4,AllPlanes,ZPixmap);assert(snapshot);assert(XGetPixel(snapshot,0,0)==0x00ff00);XDestroyImage(snapshot);
    XFontStruct *font=XLoadQueryFont(display,"fixed");assert(font&&font->ascent>0&&font->per_char['A'].width>0);
    assert(XSetFont(display,brush,font->fid));XChar2b label[]={{0,'A'},{0,'b'}};
    assert(XDrawString16(display,canvas,brush,1,29,label,2));
    GLuint lists=glGenLists(2);assert(lists);glXUseXFont(font->fid,'A',2,lists);
    glViewport(0,0,64,64);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);glColor3f(1,1,1);
    glRasterPos3d(-.5,-.5,0);glCallList(lists);glFinish();
    unsigned char glyph_pixels[64*64*4];glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,glyph_pixels);
    unsigned lit=0;for(unsigned i=0;i<sizeof(glyph_pixels);i+=4)lit+=glyph_pixels[i]>0;
    if(lit<=5) {
        GLint draw,read,viewport[4],valid;GLfloat pos[4];
        glGetIntegerv(GL_DRAW_BUFFER,&draw);glGetIntegerv(GL_READ_BUFFER,&read);
        glGetIntegerv(GL_VIEWPORT,viewport);glGetIntegerv(GL_CURRENT_RASTER_POSITION_VALID,&valid);
        glGetFloatv(GL_CURRENT_RASTER_POSITION,pos);
        fprintf(stderr,"glyph failure lit=%u error=%#x list=%d draw=%#x read=%#x viewport=%d,%d,%d,%d raster=%g,%g valid=%d\n",
            lit,glGetError(),glIsList(lists),draw,read,viewport[0],viewport[1],viewport[2],viewport[3],pos[0],pos[1],valid);
    }
    assert(lit>5);
    for(unsigned migration=0;migration<12;++migration) {
        Pixmap transient=XCreatePixmap(display,window,16,16,visual->depth);assert(transient);
        GLXPixmap target=glXCreateGLXPixmap(display,visual,transient);assert(target);
        assert(glXMakeCurrent(display,target,context));glClearColor(0,1,0,1);glClear(GL_COLOR_BUFFER_BIT);glFinish();
        assert(glXMakeCurrent(display,window,context));glXDestroyGLXPixmap(display,target);XFreePixmap(display,transient);
        glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);glRasterPos3d(-.5,-.5,0);glCallList(lists);glFinish();
        glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,glyph_pixels);
        lit=0;for(unsigned i=0;i<sizeof(glyph_pixels);i+=4)lit+=glyph_pixels[i]>0;assert(lit>5);
    }
    XFreeFont(display,font);assert(XDrawString16(display,canvas,brush,20,29,label,2));
    glDeleteLists(lists,2);XFreeGC(display,brush);XFreePixmap(display,canvas);assert(glGetError()==GL_NO_ERROR);
    puts("PASS integer raster operations, repeated-point XOR, clipping, overlapping copy, fonts and GLX font lists");
    window_contract(context);
    XErrorHandler glx_previous=XSetErrorHandler(capture_error);
    threaded=context;pthread_t thread;assert(!pthread_create(&thread,NULL,reject_owned,NULL));pthread_join(thread,NULL);
    assert(glXMakeCurrent(display,None,NULL));pthread_barrier_init(&barrier,NULL,2);
    assert(!pthread_create(&thread,NULL,retain_destroyed,NULL));pthread_barrier_wait(&barrier);
    glXDestroyContext(display,context);pthread_barrier_wait(&barrier);pthread_join(thread,NULL);pthread_barrier_destroy(&barrier);
    unsigned glx_before=error_count;unsigned long glx_serial=NextRequest(display);
    assert(!glXMakeCurrent(display,window,context));verify_error(glx_before,160,130,0,glx_serial);assert(captured_error.minor_code==5);
    XSetErrorHandler(glx_previous);
    puts("PASS exclusive thread ownership, cross-thread destroy, automatic release on thread exit");
    XDestroyWindow(display,window);XFree(visual);XCloseDisplay(display);return 0;
}
