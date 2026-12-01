/* Included by windows.c. The advertised visuals have fixed 8-bit RGB ramps. */
#include <X11/Xcms.h>
#include <ctype.h>
#include <math.h>

/* Supplied by the bundled Xlib; this is a client-side parser/converter. */
extern Status _XcmsResolveColorString(XcmsCCC,const char **,XcmsColor *,XcmsColorFormat);
extern int _XcmsLRGB_InitScrnDefault(Display *,int,XcmsPerScrnInfo *);
static XcmsPerScrnInfo color_screen_info;
static XcmsCCCRec color_converter;
static XcmsCCC local_color_converter(Display *display)
{
    if(!color_converter.pPerScrnInfo) {
        /* DefaultCCC assumes a complete Xlib connection. Reuse only its pure
         * default profile/conversion routines, with owned public CCC structures. */
        if(!_XcmsLRGB_InitScrnDefault(display,DefaultScreen(display),&color_screen_info))return NULL;
        color_converter=(XcmsCCCRec){.dpy=display,.screenNumber=DefaultScreen(display),
            .visual=DefaultVisual(display,DefaultScreen(display)),.pPerScrnInfo=&color_screen_info,
            .gamutCompProc=XcmsTekHVCClipC};
    }
    return &color_converter;
}

static struct local_colormap *color_map(Display *display,Colormap id)
{
    return id==DefaultColormap(display,DefaultScreen(display)) ? &default_colormap:*colormap_link(id);
}
static struct color_client **color_client_link(struct local_colormap *map,XID owner)
{
    struct color_client **link=&map->clients;
    while(*link&&(*link)->owner!=owner)link=&(*link)->next;
    return link;
}
static void prune_color_client(struct color_client **link)
{
    struct color_client *client=*link;if(!client)return;
    for(unsigned c=0;c<3;++c)for(unsigned i=0;i<256;++i)if(client->references[c][i])return;
    *link=client->next;free(client);--color_client_count;
}
void gv_direct_drop_colors(struct gv_resource_range range)
{
    pthread_mutex_lock(&window_lock);
    struct local_colormap *map=&default_colormap;
    for(;;){
        struct color_client **link=&map->clients;
        while(*link){struct color_client *client=*link;
            if(!gv_id_owned(client->owner,range)){link=&client->next;continue;}
            for(unsigned c=0;c<3;++c)for(unsigned i=0;i<256;++i)
                map->references[c][i]-=client->references[c][i];
            *link=client->next;free(client);--color_client_count;
        }
        map=map==&default_colormap ? colormaps:map->next;if(!map)break;
    }
    pthread_mutex_unlock(&window_lock);
}
static void resolve_rgb(XColor *color)
{
    unsigned r=color->red>>8,g=color->green>>8,b=color->blue>>8;
    color->pixel=(r<<16)|(g<<8)|b;
    color->red=r*257; color->green=g*257; color->blue=b*257;
}
Status XAllocColor(Display *display,Colormap id,XColor *color)
{
    GV_XREQUEST(display,X_AllocColor,true);
    XColor actual=*color;resolve_rgb(&actual);
    unsigned components[]={actual.red>>8,actual.green>>8,actual.blue>>8};
    pthread_mutex_lock(&window_lock);
    struct local_colormap *map=color_map(display,id);bool allocated=map!=NULL;
    if(map) {
        for(unsigned c=0;c<3;++c)if(map->references[c][components[c]]==UINT32_MAX)allocated=false;
        struct color_client **link=color_client_link(map,gv_direct_client_id(display));
        if(allocated&&!*link){
            if(color_client_count==16384||!(*link=calloc(1,sizeof(**link))))allocated=false;
            else {(*link)->owner=gv_direct_client_id(display);++color_client_count;}
        }
        if(allocated)for(unsigned c=0;c<3;++c){
            ++map->references[c][components[c]];++(*link)->references[c][components[c]];}
    }
    pthread_mutex_unlock(&window_lock);
    if(!map)gv_direct_xerror(display,BadColor,id);
    if(allocated)*color=actual;
    return allocated;
}
Status XAllocColorCells(Display *display,Colormap id,Bool contiguous,unsigned long *planes,
                       unsigned nplanes,unsigned long *pixels,unsigned npixels)
{
    GV_XREQUEST(display,X_AllocColorCells,true);
    (void)planes;(void)pixels;
    if(!gv_direct_colormap(display,id))return gv_direct_xerror(display,BadColor,id);
    if(!npixels||npixels>65535||nplanes>65535||(contiguous!=False&&contiguous!=True))
        return gv_direct_xerror(display,BadValue,!npixels||npixels>65535 ? npixels:nplanes);
    /* A TrueColor colormap has no writable cells. Allocation fails normally. */
    return 0;
}
Status XAllocColorPlanes(Display *display,Colormap id,Bool contiguous,unsigned long *pixels,
                        int count,int red,int green,int blue,unsigned long *rm,unsigned long *gm,unsigned long *bm)
{
    GV_XREQUEST(display,X_AllocColorPlanes,true);
    (void)pixels;(void)rm;(void)gm;(void)bm;
    if(!gv_direct_colormap(display,id))return gv_direct_xerror(display,BadColor,id);
    if(count<=0||count>65535||red<0||green<0||blue<0||red>65535||green>65535||blue>65535||
       (contiguous!=False&&contiguous!=True))return gv_direct_xerror(display,BadValue,0);
    return 0;
}
int XFreeColors(Display *display,Colormap id,unsigned long *pixels,int count,unsigned long planes)
{
    GV_XREQUEST(display,X_FreeColors,false);
    if(count<0||(count&&!pixels))return gv_direct_xerror(display,BadValue,count);
    if(count>65532)return gv_direct_xerror(display,BadLength,count);
    uint32_t mask=(uint32_t)planes;int error=Success;unsigned long resource=id;
    pthread_mutex_lock(&window_lock);struct local_colormap *map=color_map(display,id);
    struct color_client **link=map ? color_client_link(map,gv_direct_client_id(display)):NULL;
    if(!map)error=BadColor;
    else for(int i=0;i<count;++i) {
        uint32_t pixel=(uint32_t)pixels[i];
        if(pixel&~0xffffffU){error=BadValue;resource=pixel;continue;}
        for(unsigned channel=0;channel<3;++channel) {
            unsigned shift=16-channel*8,base=(pixel>>shift)&255,parts=(mask>>shift)&255,subset=0;
            do {
                unsigned component=base|subset;
                if(*link&&(*link)->references[channel][component]){
                    --(*link)->references[channel][component];--map->references[channel][component];}
                else if(error!=BadValue){error=BadAccess;resource=pixel;}
                subset=(subset-parts)&parts;
            } while(subset);
        }
    }
    if(map&&count&&(mask&~0xffffffU)){error=BadValue;resource=(uint32_t)pixels[0]|mask;}
    if(link)prune_color_client(link);
    pthread_mutex_unlock(&window_lock);
    return error ? gv_direct_xerror(display,error,resource):1;
}
int XQueryColors(Display *display,Colormap id,XColor *colors,int count)
{
    GV_XREQUEST(display,X_QueryColors,true);
    if(!gv_direct_colormap(display,id))return gv_direct_xerror(display,BadColor,id);
    if(count<0||(count&&!colors))return gv_direct_xerror(display,BadValue,count);
    if(count>65533)return gv_direct_xerror(display,BadLength,count);
    for(int i=0;i<count;++i)if((uint32_t)colors[i].pixel&~0xffffffU)
        return gv_direct_xerror(display,BadValue,(uint32_t)colors[i].pixel);
    for(int i=0;i<count;++i) {
        uint32_t pixel=colors[i].pixel;
        colors[i].red=((pixel>>16)&255)*257;colors[i].green=((pixel>>8)&255)*257;colors[i].blue=(pixel&255)*257;
        colors[i].flags=DoRed|DoGreen|DoBlue;
    }
    return 1;
}
int XQueryColor(Display *display,Colormap id,XColor *color){return XQueryColors(display,id,color,1);}
int XStoreColors(Display *display,Colormap id,XColor *colors,int count)
{
    GV_XREQUEST(display,X_StoreColors,false);(void)colors;
    if(!gv_direct_colormap(display,id))return gv_direct_xerror(display,BadColor,id);
    if(count<0)return gv_direct_xerror(display,BadValue,count);
    if(count>21844)return gv_direct_xerror(display,BadLength,count);
    return gv_direct_xerror(display,BadAccess,id); /* All advertised color cells are read-only. */
}
int XStoreColor(Display *display,Colormap id,XColor *color){return XStoreColors(display,id,color,1);}

static int color_hex(unsigned char c)
{
    if(c>='0'&&c<='9')return c-'0';
    if(c>='A'&&c<='F')return c-'A'+10;
    if(c>='a'&&c<='f')return c-'a'+10;
    return -1;
}
static bool color_name_equal(const char *a,const char *b)
{
    for(;;) {
        while(isspace((unsigned char)*a))++a;
        while(isspace((unsigned char)*b))++b;
        if(tolower((unsigned char)*a)!=tolower((unsigned char)*b))return false;
        if(!*a)return true;
        ++a;++b;
    }
}
static bool parse_rgb(Display *display,const char *name,XColor *color)
{
    if(!name)return false;
    size_t length=strnlen(name,65535);if(!length||length==65535)return false;
    unsigned short components[3];
    if(*name=='#') {
        unsigned digits=(length-1)/3;
        if((length-1)%3||digits<1||digits>4)return false;
        for(unsigned channel=0;channel<3;++channel) {
            unsigned value=0;
            for(unsigned i=0;i<digits;++i){int n=color_hex(name[1+channel*digits+i]);if(n<0)return false;value=(value<<4)|n;}
            components[channel]=value<<(16-4*digits);
        }
    } else if(!strncasecmp(name,"rgb:",4)) {
        const char *p=name+4;
        for(unsigned channel=0;channel<3;++channel) {
            unsigned value=0,n=0;int digit;
            while((digit=color_hex(*p))>=0){if(++n>4)return false;value=(value<<4)|digit;++p;}
            if(!n||*p!=(channel==2 ? '\0':'/'))return false;
            components[channel]=(uint64_t)value*65535/((1U<<(n*4))-1);if(channel<2)++p;
        }
    } else if(strchr(name,':')) {
        /* Bound and validate numeric text before entering the bundled Xcms
         * converter. Its supported CIE/TekHVC spaces and gamut mapping remain
         * available without sending a request through the real Xlib socket. */
        const char *p=strchr(name,':')+1;
        for(unsigned i=0;i<3;++i) {
            char *end;double v=strtod(p,&end);
            if(end==p||!isfinite(v)||*end!=(i==2 ? '\0':'/'))return false;
            p=end+(i<2);
        }
        XcmsCCC ccc=local_color_converter(display);if(!ccc)return false;
        XcmsColor converted={0};const char *input=name;
        Status status=_XcmsResolveColorString(ccc,&input,&converted,XcmsRGBFormat);
        if(status!=XcmsSuccess&&status!=XcmsSuccessWithCompression)return false;
        if(converted.format!=XcmsRGBFormat)return false;
        components[0]=converted.spec.RGB.red;components[1]=converted.spec.RGB.green;components[2]=converted.spec.RGB.blue;
    } else {
        FILE *file=fopen("/etc/X11/rgb.txt","r");if(!file)return false;
        char line[512],entry[448];unsigned r,g,b;bool found=false;
        while(fgets(line,sizeof(line),file))
            if(sscanf(line,"%u %u %u %447[^\n]",&r,&g,&b,entry)==4&&r<=255&&g<=255&&b<=255&&color_name_equal(name,entry)) {
                components[0]=r*257;components[1]=g*257;components[2]=b*257;found=true;break;
            }
        fclose(file);if(!found)return false;
    }
    color->red=components[0];color->green=components[1];color->blue=components[2];color->flags=DoRed|DoGreen|DoBlue;
    return true;
}
Status XParseColor(Display *display,Colormap id,const char *name,XColor *color)
{
    /* Numerical syntax is client-side. Named colors use the server database. */
    if(name&&(*name=='#'||strchr(name,':'))) {
        XLockDisplay(display);bool ok=parse_rgb(display,name,color);XUnlockDisplay(display);return ok;
    }
    GV_XREQUEST(display,X_LookupColor,true);
    if(!gv_direct_colormap(display,id))return gv_direct_xerror(display,BadColor,id);
    return parse_rgb(display,name,color);
}
Status XLookupColor(Display *display,Colormap id,const char *name,XColor *exact,XColor *screen)
{
    GV_XREQUEST(display,X_LookupColor,true);
    if(!gv_direct_colormap(display,id))return gv_direct_xerror(display,BadColor,id);
    XColor parsed={0};if(!parse_rgb(display,name,&parsed))return 0;
    exact->red=parsed.red;exact->green=parsed.green;exact->blue=parsed.blue;exact->flags=parsed.flags;
    resolve_rgb(&parsed);screen->red=parsed.red;screen->green=parsed.green;screen->blue=parsed.blue;screen->flags=parsed.flags;
    return 1;
}
Status XAllocNamedColor(Display *display,Colormap id,const char *name,XColor *screen,XColor *exact)
{
    GV_XREQUEST(display,X_AllocNamedColor,true);
    if(!gv_direct_colormap(display,id))return gv_direct_xerror(display,BadColor,id);
    XColor parsed={0};if(!parse_rgb(display,name,&parsed))return 0;
    XColor allocated=parsed;if(!XAllocColor(display,id,&allocated))return 0;
    parsed.pixel=allocated.pixel;*exact=parsed;*screen=allocated;return 1;
}
int XStoreNamedColor(Display *display,Colormap id,const char *name,unsigned long pixel,int flags)
{
    GV_XREQUEST(display,X_StoreNamedColor,false);(void)name;(void)pixel;(void)flags;
    if(!gv_direct_colormap(display,id))return gv_direct_xerror(display,BadColor,id);
    return gv_direct_xerror(display,BadAccess,id);
}
