/* Cursor resources retain their pixels independently of source fonts/pixmaps. */
#include <X11/Xlib.h>
#include <X11/cursorfont.h>
#include <pthread.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "guest.h"

struct local_cursor {
    Cursor id;unsigned references,width,height,x,y;
    bool deleted;unsigned char *classes;
    struct local_cursor *next;
};
static pthread_mutex_t cursor_lock=PTHREAD_MUTEX_INITIALIZER;
static struct local_cursor *cursors;
static unsigned cursor_count;
static size_t cursor_bytes;
static Font core_cursor_font;
static struct local_cursor **cursor_link(Cursor id)
{
    struct local_cursor **link=&cursors;while(*link&&(*link)->id!=id)link=&(*link)->next;return link;
}
bool gv_direct_valid_cursor(Cursor id)
{
    if(!id)return true;
    pthread_mutex_lock(&cursor_lock);struct local_cursor *cursor=*cursor_link(id);
    bool ok=cursor&&!cursor->deleted;pthread_mutex_unlock(&cursor_lock);return ok;
}
bool gv_direct_retain_cursor(Cursor id)
{
    if(!id)return true;
    pthread_mutex_lock(&cursor_lock);struct local_cursor *cursor=*cursor_link(id);
    bool ok=cursor&&!cursor->deleted&&cursor->references<UINT_MAX;
    if(ok)++cursor->references;pthread_mutex_unlock(&cursor_lock);return ok;
}
/* Internal owners may retain an image after its public XID was freed. */
bool gv_direct_ref_cursor(Cursor id)
{
    if(!id)return true;
    pthread_mutex_lock(&cursor_lock);struct local_cursor *cursor=*cursor_link(id);
    bool ok=cursor&&cursor->references<UINT_MAX;
    if(ok)++cursor->references;pthread_mutex_unlock(&cursor_lock);return ok;
}
static void release_cursor(struct local_cursor **link)
{
    struct local_cursor *cursor=*link;if(!cursor||--cursor->references)return;
    struct gv_direct_reply reply;
    gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_CURSOR_FREE,.context=cursor->id},&reply);
    *link=cursor->next;--cursor_count;cursor_bytes-=(size_t)cursor->width*cursor->height*(cursor->classes ? 5:4);
    free(cursor->classes);free(cursor);
}
void gv_direct_release_cursor(Cursor id)
{
    if(!id)return;
    pthread_mutex_lock(&cursor_lock);release_cursor(cursor_link(id));pthread_mutex_unlock(&cursor_lock);
}
static bool publish_cursor(const struct local_cursor *cursor,const XColor *foreground,const XColor *background)
{
    size_t count=(size_t)cursor->width*cursor->height;
    unsigned char *pixels=calloc(count,4);if(!pixels)return false;
    for(size_t i=0;i<count;++i)if(cursor->classes[i]) {
        const XColor *color=cursor->classes[i]==2 ? foreground:background;
        pixels[i*4]=(color->red+128)/257;pixels[i*4+1]=(color->green+128)/257;
        pixels[i*4+2]=(color->blue+128)/257;pixels[i*4+3]=255;
    }
    struct gv_direct_reply reply;
    bool ok=gv_direct_cursor_exchange((struct gv_direct_request){.operation=GV_DIRECT_CURSOR_IMAGE,
        .context=cursor->id,.width=cursor->width,.height=cursor->height,.x=cursor->x,.y=cursor->y,.data_bytes=count*4},pixels,&reply);
    free(pixels);return ok;
}
static Cursor create_cursor(Display *display,unsigned width,unsigned height,unsigned x,unsigned y,
                            const unsigned char *classes,const XColor *foreground,const XColor *background,
                            const unsigned char *rgba)
{
    if(!width||!height||width>GV_CURSOR_DIM||height>GV_CURSOR_DIM||x>=width||y>=height)
        return gv_direct_xerror(display,BadAlloc,0);
    size_t count=(size_t)width*height;
    struct local_cursor *cursor=calloc(1,sizeof(*cursor));
    if(!cursor)return gv_direct_xerror(display,BadAlloc,0);
    if(classes){
        cursor->classes=malloc(count);
        if(!cursor->classes){free(cursor);return gv_direct_xerror(display,BadAlloc,0);}
        memcpy(cursor->classes,classes,count);
    }
    pthread_mutex_lock(&cursor_lock);
    size_t bytes=count*(classes ? 5:4);
    bool ok=cursor_count<GV_CURSOR_COUNT&&bytes<=GV_CURSOR_BYTES-cursor_bytes;
    Cursor id=ok ? gv_direct_alloc_id(display):None;
    ok=id!=None;
    if(ok){
        *cursor=(struct local_cursor){.id=id,.references=1,.width=width,.height=height,.x=x,.y=y,.classes=cursor->classes};
        if(classes)ok=publish_cursor(cursor,foreground,background);
        else {struct gv_direct_reply reply;
            ok=gv_direct_cursor_exchange((struct gv_direct_request){.operation=GV_DIRECT_CURSOR_IMAGE,
                .context=cursor->id,.width=width,.height=height,.x=x,.y=y,.data_bytes=count*4},rgba,&reply);}
    }
    if(ok){cursor->next=cursors;cursors=cursor;++cursor_count;cursor_bytes+=bytes;}
    pthread_mutex_unlock(&cursor_lock);
    if(!ok){free(cursor->classes);free(cursor);return gv_direct_xerror(display,BadAlloc,0);}
    return cursor->id;
}
Cursor gv_direct_create_cursor(Display *display,unsigned width,unsigned height,unsigned x,unsigned y,
                                const unsigned char *classes,const XColor *foreground,const XColor *background)
{
    return create_cursor(display,width,height,x,y,classes,foreground,background,NULL);
}
Cursor gv_direct_create_argb_cursor(Display *display,unsigned width,unsigned height,unsigned x,unsigned y,const uint32_t *argb)
{
    if(!width||!height||width>GV_CURSOR_DIM||height>GV_CURSOR_DIM||x>=width||y>=height)
        return gv_direct_xerror(display,BadAlloc,0);
    size_t count=(size_t)width*height;
    uint32_t colors[2]={0};unsigned ncolors=0;
    for(size_t i=0;i<count&&ncolors<3;++i){
        unsigned a=argb[i]>>24;if(!a)continue;
        if(a!=255){ncolors=3;break;}
        unsigned j=0;while(j<ncolors&&colors[j]!=argb[i])++j;
        if(j==ncolors){if(ncolors<2)colors[ncolors]=argb[i];++ncolors;}
    }
    unsigned char *pixels=calloc(count,ncolors<=2 ? 1:4);
    if(!pixels)return gv_direct_xerror(display,BadAlloc,0);
    Cursor cursor;
    if(ncolors<=2){
        /* Xorg retains a core two-color cursor when possible; recoloring such
         * a Render cursor changes its first/second opaque colors as usual. */
        XColor fg={.red=((colors[0]>>16)&255)*257,.green=((colors[0]>>8)&255)*257,.blue=(colors[0]&255)*257};
        XColor bg={.red=((colors[1]>>16)&255)*257,.green=((colors[1]>>8)&255)*257,.blue=(colors[1]&255)*257};
        for(size_t i=0;i<count;++i)if(argb[i]>>24)pixels[i]=argb[i]==colors[0] ? 2:1;
        cursor=create_cursor(display,width,height,x,y,pixels,&fg,&bg,NULL);
    } else {
        /* Cocoa's cursor bitmap uses straight RGBA; Render stores premultiplied
         * ARGB. Round once, clamp invalid color>alpha input, and clear alpha=0. */
        for(size_t i=0;i<count;++i){unsigned a=argb[i]>>24;pixels[i*4+3]=a;
            if(a)for(unsigned c=0;c<3;++c){unsigned v=(((argb[i]>>(16-8*c))&255)*255+a/2)/a;
                pixels[i*4+c]=v>255 ? 255:v;}}
        cursor=create_cursor(display,width,height,x,y,NULL,NULL,NULL,pixels);
    }
    free(pixels);return cursor;
}
Cursor XCreateGlyphCursor(Display *display,Font source,Font mask,unsigned source_char,unsigned mask_char,
                          const XColor *foreground,const XColor *background)
{
    GV_XREQUEST(display,X_CreateGlyphCursor,false);
    if(!foreground||!background||source_char>65535||(mask&&mask_char>65535))return gv_direct_xerror(display,BadValue,source_char);
    if(!gv_direct_retain_font(source))return gv_direct_xerror(display,BadFont,source);
    if(mask&&!gv_direct_retain_font(mask)){gv_direct_release_font(source);return gv_direct_xerror(display,BadFont,mask);}
    struct gv_font_glyph shape={0},clip={0};
    enum gv_font_glyph_status status=gv_direct_font_glyph(source,source_char,&shape);
    unsigned failed_char=source_char;
    if(status==GV_GLYPH_READY&&mask){failed_char=mask_char;status=gv_direct_font_glyph(mask,mask_char,&clip);}
    gv_direct_release_font(source);if(mask)gv_direct_release_font(mask);
    Cursor result=None;
    if(status!=GV_GLYPH_READY){gv_direct_xerror(display,status==GV_GLYPH_FAILED ? BadAlloc:BadValue,failed_char);goto done;}
    int left=shape.left<0 ? shape.left:0,upper=-shape.top<0 ? -shape.top:0;
    int right=shape.left+(int)shape.width,lower=-shape.top+(int)shape.height;
    if(right<1)right=1;if(lower<1)lower=1;
    if(mask){if(clip.left<left)left=clip.left;if(-clip.top<upper)upper=-clip.top;
        if(clip.left+(int)clip.width>right)right=clip.left+clip.width;
        if(-clip.top+(int)clip.height>lower)lower=-clip.top+clip.height;}
    unsigned width=right-left,height=lower-upper;
    if(width>GV_CURSOR_DIM||height>GV_CURSOR_DIM){gv_direct_xerror(display,BadAlloc,0);goto done;}
    unsigned char *classes=calloc((size_t)width,height);
    if(!classes){gv_direct_xerror(display,BadAlloc,0);goto done;}
    for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x) {
        int sx=(int)x+left-shape.left,sy=(int)y+upper+shape.top;
        int mx=(int)x+left-clip.left,my=(int)y+upper+clip.top;
        bool inside=sx>=0&&sy>=0&&(unsigned)sx<shape.width&&(unsigned)sy<shape.height;
        bool visible=mask ? mx>=0&&my>=0&&(unsigned)mx<clip.width&&(unsigned)my<clip.height&&
            (clip.bitmap[(size_t)my*clip.pitch+mx/8]&(0x80u>>(mx%8))) : inside;
        bool bit=inside&&(shape.bitmap[(size_t)sy*shape.pitch+sx/8]&(0x80u>>(sx%8)));
        classes[(size_t)y*width+x]=visible ? (bit ? 2:1):0;
    }
    result=gv_direct_create_cursor(display,width,height,-left,-upper,classes,foreground,background);free(classes);
done:
    free(shape.bitmap);free(clip.bitmap);return result;
}
Cursor XCreateFontCursor(Display *display,unsigned glyph)
{
    GV_XREQUEST(display,X_CreateGlyphCursor,false);
    if(glyph>=XC_num_glyphs-1)return gv_direct_xerror(display,BadValue,glyph);
    if(!core_cursor_font)core_cursor_font=XLoadFont(display,"cursor");
    if(!core_cursor_font)return gv_direct_xerror(display,BadAlloc,0);
    XColor black={0},white={.red=65535,.green=65535,.blue=65535};
    return XCreateGlyphCursor(display,core_cursor_font,core_cursor_font,glyph,glyph+1,&black,&white);
}
int XRecolorCursor(Display *display,Cursor id,XColor *foreground,XColor *background)
{
    GV_XREQUEST(display,X_RecolorCursor,false);
    pthread_mutex_lock(&cursor_lock);struct local_cursor *cursor=*cursor_link(id);
    /* Core foreground/background do not alter an ARGB cursor's pixel colors. */
    bool valid=cursor&&!cursor->deleted,ok=valid&&foreground&&background&&
        (!cursor->classes||publish_cursor(cursor,foreground,background));
    pthread_mutex_unlock(&cursor_lock);
    if(!ok)return gv_direct_xerror(display,!valid ? BadCursor:!foreground||!background ? BadValue:BadAlloc,id);
    return 1;
}
int XFreeCursor(Display *display,Cursor id)
{
    GV_XREQUEST(display,X_FreeCursor,false);
    pthread_mutex_lock(&cursor_lock);struct local_cursor **link=cursor_link(id);
    bool valid=*link&&!(*link)->deleted;
    if(valid){(*link)->deleted=true;release_cursor(link);}
    pthread_mutex_unlock(&cursor_lock);return valid ? 1:gv_direct_xerror(display,BadCursor,id);
}
Status XQueryBestCursor(Display *display,Drawable drawable,unsigned width,unsigned height,unsigned *best_width,unsigned *best_height)
{
    GV_XREQUEST(display,X_QueryBestSize,true);
    unsigned depth;int error=gv_direct_drawable_depth(display,drawable,&depth);
    if(error)return gv_direct_xerror(display,error,drawable);
    if(!best_width||!best_height||!width||!height)return gv_direct_xerror(display,BadValue,0);
    *best_width=width>GV_CURSOR_DIM ? GV_CURSOR_DIM:width;*best_height=height>GV_CURSOR_DIM ? GV_CURSOR_DIM:height;return 1;
}

bool gv_direct_cursors_resource(XID id)
{
    if(!id)return false;return gv_direct_valid_cursor(id);
}
void gv_direct_drop_cursors(Display *display,struct gv_resource_range range)
{
    for(;;){
        pthread_mutex_lock(&cursor_lock);struct local_cursor *cursor=cursors;
        while(cursor&&(cursor->deleted||!gv_id_owned(cursor->id,range)))cursor=cursor->next;
        Cursor id=cursor ? cursor->id:None;pthread_mutex_unlock(&cursor_lock);
        if(!id)break;XFreeCursor(display,id);
    }
    if(gv_id_owned(core_cursor_font,range))core_cursor_font=None;
}
