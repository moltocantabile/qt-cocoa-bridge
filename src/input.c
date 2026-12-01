/* Local XIM objects and native macOS composition. No X server or XIM daemon. */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <dlfcn.h>
#include <iconv.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "guest.h"
#include "keyboard-symbols.h"

enum { INPUT_OBJECT_LIMIT=4096, ARG_LIMIT=128 };
struct pair {const char *name;uintptr_t value;};
struct nested {struct nested *next;unsigned count;struct pair pair[];};
struct _XIM {
    struct _XIM *next;
    Display *display;
    unsigned refs;
    bool deleted;
    char *locale,*codeset,*name,*class_name;
    XIMCallback destroy;
};
struct ic_values {
    XIMStyle style;
    Window client,focus;
    XPoint spot;
    XRectangle area,needed;
    XFontSet fontset;
    Colormap colormap,std_colormap;
    unsigned long foreground,background,background_pixmap,cursor,reset,preedit_state;
    int line_space;
    XIMCallback start,draw,done,caret,state_notify,geometry;
    char *name,*class_name;
};
struct _XIC {
    struct _XIC *next;
    XIM im;
    unsigned refs;
    uint32_t id,generation;
    uint64_t last_filter;
    bool deleted,focused,qt_callbacks,composing;
    bool published;
    struct gv_direct_request last_publish;
    unsigned long initial_preedit_state;
    int preedit_limit;
    struct ic_values values;
    char *preedit;
    unsigned preedit_units;
};
struct instantiate {
    struct instantiate *next;
    Display *display;
    XIDProc callback;
    XPointer data;
    char *name,*class_name;
};
static XIM methods;
static XIC contexts;
static struct nested *lists;
static struct instantiate *callbacks;
static uint32_t next_context=1;
static unsigned object_count;
static pthread_once_t input_once=PTHREAD_ONCE_INIT;
static pthread_mutex_t input_lock;
static void initialize_input(void)
{
    pthread_mutexattr_t attr;pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr,PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&input_lock,&attr);pthread_mutexattr_destroy(&attr);
}
static void unlock_input(unsigned *unused){(void)unused;pthread_mutex_unlock(&input_lock);XUnlockDisplay(NULL);}
#define INPUT_LOCK() unsigned input_scope __attribute__((cleanup(unlock_input)))=0; \
    XLockDisplay(NULL);pthread_once(&input_once,initialize_input);pthread_mutex_lock(&input_lock)
static bool known_im(XIM im){for(XIM p=methods;p;p=p->next)if(p==im)return true;return false;}
static bool known_ic(XIC ic){for(XIC p=contexts;p;p=p->next)if(p==ic)return true;return false;}
static struct nested *known_list(uintptr_t value)
{
    for(struct nested *p=lists;p;p=p->next)if((uintptr_t)p==value)return p;
    return NULL;
}
static void release_im(XIM im)
{
    if(--im->refs)return;
    free(im->locale);free(im->codeset);free(im->name);free(im->class_name);free(im);
}
static void release_ic(XIC ic)
{
    if(--ic->refs)return;
    release_im(ic->im);free(ic->values.name);free(ic->values.class_name);free(ic->preedit);free(ic);
}
static bool same_string(const char *a,const char *b){return !strcmp(a ? a:"",b ? b:"");}
static char *copy_string(const char *p){return p&&strnlen(p,4097)<=4096 ? strdup(p):NULL;}

/* Xlib's name/value varargs use one machine-word value slot on this x86-64
 * ABI, including the public XVaNestedList constructor used for set and get. */
static unsigned arguments(va_list ap,struct pair out[ARG_LIMIT])
{
    unsigned n=0;const char *name;
    while(n<ARG_LIMIT&&(name=va_arg(ap,const char *)))out[n++]=(struct pair){name,va_arg(ap,uintptr_t)};
    return n;
}
XVaNestedList XVaCreateNestedList(int unused,...)
{
    (void)unused;struct pair pairs[ARG_LIMIT];va_list ap;va_start(ap,unused);
    unsigned count=arguments(ap,pairs);va_end(ap);if(count==ARG_LIMIT)return NULL;
    size_t bytes=0;for(unsigned i=0;i<count;++i){size_t n=strnlen(pairs[i].name,257);if(n>256)return NULL;bytes+=n+1;}
    INPUT_LOCK();if(object_count>=INPUT_OBJECT_LIMIT)return NULL;
    struct nested *list=malloc(sizeof(*list)+count*sizeof(struct pair)+bytes);if(!list)return NULL;
    list->count=count;char *names=(char *)(list->pair+count);
    for(unsigned i=0;i<count;++i){size_t n=strlen(pairs[i].name)+1;memcpy(names,pairs[i].name,n);list->pair[i]=(struct pair){names,pairs[i].value};names+=n;}
    list->next=lists;lists=list;++object_count;return list;
}
bool gv_direct_input_free(void *data)
{
    INPUT_LOCK();struct nested **link=&lists;
    while(*link&&*link!=data)link=&(*link)->next;
    if(!*link)return false;
    struct nested *p=*link;*link=p->next;free(p);--object_count;return true;
}

static bool unicode_next(const char **p,const char *end,uint32_t *code)
{
    if(*p==end)return false;
    unsigned char c=(unsigned char)*(*p)++;unsigned n;
    if(c<0x80){*code=c;return c!=0;}
    if(c>=0xc2&&c<=0xdf){*code=c&31;n=1;}
    else if(c>=0xe0&&c<=0xef){*code=c&15;n=2;}
    else if(c>=0xf0&&c<=0xf4){*code=c&7;n=3;}
    else return false;
    if((size_t)(end-*p)<n)return false;
    for(unsigned i=0;i<n;++i){c=(unsigned char)*(*p)++;if((c&0xc0)!=0x80)return false;*code=(*code<<6)|(c&63);}
    return *code>=(n==1 ? 0x80:n==2 ? 0x800:0x10000)&&*code<=0x10ffff&&(*code<0xd800||*code>0xdfff);
}
static bool unicode_counts(const char *text,size_t size,unsigned *characters,unsigned *units)
{
    const char *p=text,*end=text+size;*characters=*units=0;
    while(p<end){uint32_t c;if(!unicode_next(&p,end,&c))return false;++*characters;*units+=c>0xffff ? 2:1;}
    return true;
}
static unsigned character_position(const char *text,unsigned position)
{
    const char *p=text,*end=text+strlen(text);unsigned chars=0,units=0;
    while(p<end&&units<position){uint32_t c;if(!unicode_next(&p,end,&c))break;units+=c>0xffff ? 2:1;++chars;}
    return chars;
}
static char *locale_text(XIM im,const char *text,size_t size,size_t *length)
{
    if(!strcasecmp(im->codeset,"UTF-8")||!strcasecmp(im->codeset,"UTF8")) {
        char *copy=malloc(size+1);if(copy){memcpy(copy,text,size);copy[size]=0;*length=size;}return copy;
    }
    iconv_t converter=iconv_open(im->codeset,"UTF-8");if(converter==(iconv_t)-1)return NULL;
    size_t capacity=size*4+16,remaining=capacity-1,input=size;char *result=malloc(capacity),*out=result,*in=(char *)text;
    if(!result){iconv_close(converter);return NULL;}
    bool ok=iconv(converter,&in,&input,&out,&remaining)!=(size_t)-1&&
            iconv(converter,NULL,NULL,&out,&remaining)!=(size_t)-1;
    iconv_close(converter);if(!ok){free(result);return NULL;}
    *out=0;*length=out-result;return result;
}

static bool publish_ic(XIC ic,unsigned flags)
{
    struct gv_direct_request request={.operation=GV_DIRECT_INPUT_STATE,.context=ic->id,
        .shared=ic->generation,.window_flags=flags,.width=1,.height=ic->values.line_space>0 ? ic->values.line_space:16};
    if(!(flags&4)&&!gv_direct_input_geometry(ic->im->display,ic->values.focus ? ic->values.focus:ic->values.client,&request))return false;
    request.x+=ic->values.spot.x;request.y+=ic->values.spot.y;
    const struct gv_direct_request *old=&ic->last_publish;
    if(!(flags&(GV_DIRECT_INPUT_RESET|4))&&ic->published&&old->shared==request.shared&&old->window==request.window&&
       old->window_flags==request.window_flags&&old->x==request.x&&old->y==request.y&&old->width==request.width&&old->height==request.height)return true;
    struct gv_direct_reply reply;
    bool success=gv_direct_exchange(request,&reply)&&reply.success;
    if(success){ic->last_publish=request;ic->last_publish.window_flags&=~GV_DIRECT_INPUT_RESET;ic->published=!(flags&4);}
    return success;
}
XIM XOpenIM(Display *display,struct _XrmHashBucketRec *database,char *name,char *class_name)
{
    (void)database;if(!display)return NULL;INPUT_LOCK();if(object_count>=INPUT_OBJECT_LIMIT)return NULL;
    XIM im=calloc(1,sizeof(*im));if(!im)return NULL;
    im->display=display;im->refs=1;
    im->locale=strdup(setlocale(LC_CTYPE,NULL));im->codeset=strdup(nl_langinfo(CODESET));
    im->name=copy_string(name ? name:"");im->class_name=copy_string(class_name ? class_name:"");
    if(!im->locale||!im->codeset||!im->name||!im->class_name){release_im(im);return NULL;}
    im->next=methods;methods=im;++object_count;return im;
}
Display *XDisplayOfIM(XIM im){INPUT_LOCK();return known_im(im) ? im->display:NULL;}
char *XLocaleOfIM(XIM im){INPUT_LOCK();return known_im(im) ? im->locale:NULL;}
XIM XIMOfIC(XIC ic){INPUT_LOCK();return known_ic(ic) ? ic->im:NULL;}

void XDestroyIC(XIC ic)
{
    INPUT_LOCK();XIC *link=&contexts;while(*link&&*link!=ic)link=&(*link)->next;
    if(!*link)return;
    *link=ic->next;ic->deleted=true;++ic->generation;publish_ic(ic,4);--object_count;release_ic(ic);
}
Status XCloseIM(XIM im)
{
    INPUT_LOCK();XIM *link=&methods;while(*link&&*link!=im)link=&(*link)->next;
    if(!*link)return 0;
    *link=im->next;im->deleted=true;
    for(XIC p=contexts,next;p;p=next){next=p->next;if(p->im==im)XDestroyIC(p);}
    --object_count;release_im(im);return 1;
}
Bool XRegisterIMInstantiateCallback(Display *display,struct _XrmHashBucketRec *database,
                                   char *name,char *class_name,XIDProc callback,XPointer data)
{
    (void)database;if(!display||!callback)return False;INPUT_LOCK();
    for(struct instantiate *p=callbacks;p;p=p->next)
        if(p->display==display&&p->callback==callback&&p->data==data&&same_string(p->name,name)&&same_string(p->class_name,class_name))return True;
    if(object_count>=INPUT_OBJECT_LIMIT)return False;
    struct instantiate *entry=calloc(1,sizeof(*entry));if(!entry)return False;
    entry->name=copy_string(name ? name:"");entry->class_name=copy_string(class_name ? class_name:"");
    if(!entry->name||!entry->class_name){free(entry->name);free(entry->class_name);free(entry);return False;}
    entry->display=display;entry->callback=callback;entry->data=data;entry->next=callbacks;callbacks=entry;++object_count;
    /* The process-local IM is already available. Registration can reenter and
     * unregister itself in this callback, so do not touch entry afterwards. */
    callback(display,data,NULL);return True;
}
Bool XUnregisterIMInstantiateCallback(Display *display,struct _XrmHashBucketRec *database,
                                     char *name,char *class_name,XIDProc callback,XPointer data)
{
    (void)database;INPUT_LOCK();struct instantiate **link=&callbacks;
    while(*link){struct instantiate *p=*link;
        if(p->display==display&&p->callback==callback&&p->data==data&&same_string(p->name,name)&&same_string(p->class_name,class_name)) {
            *link=p->next;free(p->name);free(p->class_name);free(p);--object_count;return True;
        }link=&p->next;
    }return False;
}

enum attribute_kind {A_LONG,A_INT,A_POINT,A_RECT,A_CALLBACK,A_STRING};
struct attribute {const char *name;size_t offset,size;enum attribute_kind kind;bool preedit;};
#define ATTRIBUTE(name,field,kind,nested) {name,offsetof(struct ic_values,field),sizeof(((struct ic_values *)0)->field),kind,nested}
static const struct attribute attributes[]={
    ATTRIBUTE(XNInputStyle,style,A_LONG,false),ATTRIBUTE(XNClientWindow,client,A_LONG,false),
    ATTRIBUTE(XNFocusWindow,focus,A_LONG,false),ATTRIBUTE(XNResourceName,name,A_STRING,false),
    ATTRIBUTE(XNResourceClass,class_name,A_STRING,false),ATTRIBUTE(XNGeometryCallback,geometry,A_CALLBACK,false),
    ATTRIBUTE(XNResetState,reset,A_LONG,false),ATTRIBUTE(XNSpotLocation,spot,A_POINT,true),
    ATTRIBUTE(XNArea,area,A_RECT,true),ATTRIBUTE(XNAreaNeeded,needed,A_RECT,true),
    ATTRIBUTE(XNFontSet,fontset,A_LONG,true),ATTRIBUTE(XNColormap,colormap,A_LONG,true),
    ATTRIBUTE(XNStdColormap,std_colormap,A_LONG,true),ATTRIBUTE(XNForeground,foreground,A_LONG,true),
    ATTRIBUTE(XNBackground,background,A_LONG,true),ATTRIBUTE(XNBackgroundPixmap,background_pixmap,A_LONG,true),
    ATTRIBUTE(XNLineSpace,line_space,A_INT,true),ATTRIBUTE(XNCursor,cursor,A_LONG,true),
    ATTRIBUTE(XNPreeditState,preedit_state,A_LONG,true),ATTRIBUTE(XNPreeditStartCallback,start,A_CALLBACK,true),
    ATTRIBUTE(XNPreeditDrawCallback,draw,A_CALLBACK,true),ATTRIBUTE(XNPreeditDoneCallback,done,A_CALLBACK,true),
    ATTRIBUTE(XNPreeditCaretCallback,caret,A_CALLBACK,true),ATTRIBUTE(XNPreeditStateNotifyCallback,state_notify,A_CALLBACK,true),
};
#undef ATTRIBUTE
static const XIMStyle styles[]={XIMPreeditCallbacks|XIMStatusNothing};
static bool supported_style(XIMStyle style){return style==styles[0];}
static void preedit_callback(XIC,const char *,unsigned,unsigned);
static void identify_callbacks(XIC ic)
{
    Dl_info owner={0};
    ic->qt_callbacks=dladdr((void *)ic->values.draw.callback,&owner)&&owner.dli_fname&&strstr(owner.dli_fname,"libQtGui");
}
static char *ic_pairs(XIC ic,const struct pair *pairs,unsigned count,bool get,bool creating,bool preedit,unsigned depth,unsigned *budget)
{
    if(depth>8)return (char *)XNVaNestedList;
    for(unsigned i=0;i<count;++i) {
        if(!(*budget)--)return (char *)pairs[i].name;
        const char *name=pairs[i].name;uintptr_t value=pairs[i].value;
        if(!strcmp(name,XNVaNestedList)||!strcmp(name,XNPreeditAttributes)) {
            struct nested *list=known_list(value);if(!list)return (char *)name;
            char *error=ic_pairs(ic,list->pair,list->count,get,creating,preedit||!strcmp(name,XNPreeditAttributes),depth+1,budget);
            if(error)return error;continue;
        }
        if(get&&!strcmp(name,XNFilterEvents)){if(!value)return (char *)name;*(long *)value=KeyPressMask|KeyReleaseMask;continue;}
        const struct attribute *a=NULL;
        for(unsigned j=0;j<sizeof(attributes)/sizeof(*attributes);++j)
            if(!strcmp(name,attributes[j].name)&&attributes[j].preedit==preedit){a=&attributes[j];break;}
        if(!a)return (char *)name;
        void *field=(char *)&ic->values+a->offset;
        if(get) {
            if(!value)return (char *)name;
            if(a->kind==A_LONG||a->kind==A_INT)memcpy((void *)value,field,a->size);
            else {
                size_t bytes=a->kind==A_STRING ? strlen(*(char **)field ? *(char **)field:"")+1:a->size;
                void *copy=malloc(bytes);if(!copy)return (char *)name;
                memcpy(copy,a->kind==A_STRING ? (*(char **)field ? *(char **)field:""):field,bytes);
                *(void **)value=copy;
            }
        } else {
            if(!strcmp(name,XNInputStyle)&&(!creating||!supported_style(value)))return (char *)name;
            if(!strcmp(name,XNClientWindow)&&ic->values.client&&value!=ic->values.client)return (char *)name;
            if((!strcmp(name,XNClientWindow)||!strcmp(name,XNFocusWindow))&&value) {
                struct gv_direct_request r={0};if(!gv_direct_input_geometry(ic->im->display,value,&r))return (char *)name;
            }
            if(!strcmp(name,XNResetState)&&value!=XIMInitialState&&value!=XIMPreserveState)return (char *)name;
            if(!strcmp(name,XNPreeditState)&&value!=XIMPreeditEnable&&value!=XIMPreeditDisable)return (char *)name;
            if(a->kind==A_LONG)memcpy(field,&value,a->size);
            else if(a->kind==A_INT){int v=(int)(uint32_t)value;memcpy(field,&v,sizeof(v));}
            else if(a->kind==A_STRING) {
                char *copy=copy_string((char *)value);if(!copy)return (char *)name;free(*(char **)field);*(char **)field=copy;
            } else {if(!value)return (char *)name;memcpy(field,(void *)value,a->size);}
        }
    }return NULL;
}
XIC XCreateIC(XIM im,...)
{
    INPUT_LOCK();if(!known_im(im)||object_count>=INPUT_OBJECT_LIMIT||!next_context)return NULL;
    struct pair pairs[ARG_LIMIT];va_list ap;va_start(ap,im);unsigned n=arguments(ap,pairs);va_end(ap);
    if(n==ARG_LIMIT)return NULL;
    XIC ic=calloc(1,sizeof(*ic));if(!ic)return NULL;
    ic->im=im;++im->refs;ic->refs=1;ic->generation=1;ic->id=next_context++;
    ic->values.reset=XIMInitialState;ic->values.preedit_state=XIMPreeditEnable;
    unsigned budget=1024;char *error=ic_pairs(ic,pairs,n,false,true,false,0,&budget);
    if(error||!supported_style(ic->values.style)||!ic->values.start.callback||!ic->values.draw.callback||!ic->values.done.callback) {
        release_ic(ic);return NULL;
    }
    if(!ic->values.focus)ic->values.focus=ic->values.client;
    ic->initial_preedit_state=ic->values.preedit_state;
    identify_callbacks(ic);
    ic->next=contexts;contexts=ic;++object_count;return ic;
}
char *XSetICValues(XIC ic,...)
{
    INPUT_LOCK();if(!known_ic(ic))return (char *)XNClientWindow;
    struct pair pairs[ARG_LIMIT];va_list ap;va_start(ap,ic);unsigned n=arguments(ap,pairs);va_end(ap);
    if(n==ARG_LIMIT)return (char *)XNVaNestedList;
    Window old_focus=ic->values.focus;
    unsigned long old_state=ic->values.preedit_state;
    unsigned budget=1024;char *error=ic_pairs(ic,pairs,n,false,false,false,0,&budget);
    if(!ic->values.focus)ic->values.focus=ic->values.client;
    if(old_focus!=ic->values.focus||old_state!=ic->values.preedit_state)++ic->generation;
    identify_callbacks(ic);
    bool disabled=old_state!=ic->values.preedit_state&&ic->values.preedit_state==XIMPreeditDisable;
    if(ic->focused)publish_ic(ic,(ic->values.preedit_state==XIMPreeditEnable ? GV_DIRECT_INPUT_ENABLED:0)|(disabled ? GV_DIRECT_INPUT_RESET:0));
    ++ic->refs;
    if(disabled&&ic->composing)preedit_callback(ic,"",0,0);
    if(!ic->deleted&&old_state!=ic->values.preedit_state&&ic->values.state_notify.callback) {
        XIMPreeditStateNotifyCallbackStruct state={.state=ic->values.preedit_state};
        ic->values.state_notify.callback((XIM)ic,ic->values.state_notify.client_data,(XPointer)&state);
    }
    release_ic(ic);
    return error;
}
char *XGetICValues(XIC ic,...)
{
    INPUT_LOCK();if(!known_ic(ic))return (char *)XNClientWindow;
    struct pair pairs[ARG_LIMIT];va_list ap;va_start(ap,ic);unsigned n=arguments(ap,pairs);va_end(ap);
    if(n==ARG_LIMIT)return (char *)XNVaNestedList;
    unsigned budget=1024;return ic_pairs(ic,pairs,n,true,false,false,0,&budget);
}
static XIMValuesList *values_list(bool im)
{
    static const char *im_values[]={XNQueryInputStyle,XNDestroyCallback,XNResourceName,XNResourceClass,XNQueryIMValuesList,XNQueryICValuesList};
    unsigned n=im ? sizeof(im_values)/sizeof(*im_values):sizeof(attributes)/sizeof(*attributes)+3;
    XIMValuesList *list=malloc(sizeof(*list)+n*sizeof(char *));if(!list)return NULL;
    list->count_values=n;list->supported_values=(char **)(list+1);
    for(unsigned i=0;i<n;++i)list->supported_values[i]=(char *)(im ? im_values[i]:
        i<sizeof(attributes)/sizeof(*attributes) ? attributes[i].name:
        i==n-3 ? XNFilterEvents:i==n-2 ? XNPreeditAttributes:XNVaNestedList);
    return list;
}
static char *im_arguments(XIM im,va_list ap,bool get)
{
    const char *name;unsigned count=0;
    while((name=va_arg(ap,const char *))) {
        if(++count>ARG_LIMIT)return (char *)name;
        void *value=va_arg(ap,void *);if(!value)return (char *)name;
        if(get&&!strcmp(name,XNQueryInputStyle)) {
            XIMStyles *v=malloc(sizeof(*v)+sizeof(styles));if(!v)return (char *)name;
            v->count_styles=sizeof(styles)/sizeof(*styles);v->supported_styles=(XIMStyle *)(v+1);memcpy(v->supported_styles,styles,sizeof(styles));*(XIMStyles **)value=v;
        } else if(get&&(!strcmp(name,XNQueryIMValuesList)||!strcmp(name,XNQueryICValuesList))) {
            XIMValuesList *v=values_list(!strcmp(name,XNQueryIMValuesList));if(!v)return (char *)name;*(XIMValuesList **)value=v;
        } else if(!strcmp(name,XNDestroyCallback)) {
            if(get){XIMCallback *v=malloc(sizeof(*v));if(!v)return (char *)name;*v=im->destroy;*(XIMCallback **)value=v;}
            else im->destroy=*(XIMCallback *)value;
        } else if(!strcmp(name,XNResourceName)||!strcmp(name,XNResourceClass)) {
            char **field=!strcmp(name,XNResourceName) ? &im->name:&im->class_name;
            char *copy=copy_string(get ? *field:value);if(!copy)return (char *)name;
            if(get)*(char **)value=copy;else{free(*field);*field=copy;}
        } else return (char *)name;
    }return NULL;
}
char *XSetIMValues(XIM im,...){INPUT_LOCK();if(!known_im(im))return (char *)XNQueryInputStyle;va_list ap;va_start(ap,im);char *error=im_arguments(im,ap,false);va_end(ap);return error;}
char *XGetIMValues(XIM im,...){INPUT_LOCK();if(!known_im(im))return (char *)XNQueryInputStyle;va_list ap;va_start(ap,im);char *error=im_arguments(im,ap,true);va_end(ap);return error;}
void XSetICFocus(XIC ic)
{
    INPUT_LOCK();if(!known_ic(ic))return;
    for(XIC p=contexts;p;p=p->next)if(p!=ic&&p->im->display==ic->im->display&&p->focused){p->focused=false;++p->generation;publish_ic(p,0);}
    if(!ic->focused)++ic->generation;ic->focused=true;
    publish_ic(ic,ic->values.preedit_state==XIMPreeditEnable ? GV_DIRECT_INPUT_ENABLED:0);
}
void XUnsetICFocus(XIC ic)
{
    INPUT_LOCK();if(!known_ic(ic)||!ic->focused)return;
    ic->focused=false;++ic->generation;publish_ic(ic,0);
}

static void preedit_callback(XIC ic,const char *text,unsigned selected,unsigned selected_length)
{
    size_t size=strlen(text);unsigned characters,units;if(!unicode_counts(text,size,&characters,&units))return;
    bool start=!ic->composing&&characters,done=ic->composing&&!characters;
    uint32_t generation=ic->generation;
    if(start) {
        ic->composing=true;ic->preedit_limit=0;
        /* Xlib stores all callbacks as XIMProc, although this callback's
         * documented ABI returns int and receives an XIC. */
        union {XIMProc generic;int (*start)(XIC,XPointer,XPointer);} callback={.generic=ic->values.start.callback};
        if(callback.start)ic->preedit_limit=callback.start(ic,ic->values.start.client_data,NULL);
        if(ic->deleted||ic->generation!=generation)return;
    }
    size_t bytes;char *encoded=locale_text(ic->im,text,size,&bytes);if(!encoded)return;
    char *visible=NULL;
    if(ic->preedit_limit>0&&bytes>(unsigned)ic->preedit_limit) {
        /* Limit the displayed preedit to the callback's byte capacity, without
         * splitting a Unicode scalar. Keep the full composition for reset and
         * commit. Conversion is bounded to O(log n) complete prefixes. */
        size_t *ends=malloc((characters+1)*sizeof(*ends));
        visible=malloc(size+1);
        if(!ends||!visible){free(ends);free(visible);free(encoded);return;}
        const char *p=text,*end=text+size;ends[0]=0;
        for(unsigned i=1;i<=characters;++i){uint32_t c;unicode_next(&p,end,&c);ends[i]=p-text;}
        unsigned low=0,high=characters;
        while(low<high) {
            unsigned mid=low+(high-low+1)/2;size_t n=0;
            char *candidate=locale_text(ic->im,text,ends[mid],&n);
            bool fits=candidate&&n<=(unsigned)ic->preedit_limit;free(candidate);
            if(fits)low=mid;else high=mid-1;
        }
        memcpy(visible,text,ends[low]);visible[ends[low]]=0;free(ends);free(encoded);
        encoded=locale_text(ic->im,visible,strlen(visible),&bytes);
        if(!encoded){free(visible);return;}
        unicode_counts(visible,strlen(visible),&characters,&units);
    }
    unsigned count=ic->qt_callbacks ? units:characters;
    const char *shown=visible ? visible:text;
    if(!ic->qt_callbacks){unsigned end=character_position(shown,selected+selected_length);selected=character_position(shown,selected);selected_length=end-selected;}
    if(selected>count)selected=count;if(selected_length>count-selected)selected_length=count-selected;
    XIMFeedback *feedback=calloc(count ? count:1,sizeof(*feedback));char *copy=strdup(text);
    if(!feedback||!copy){free(feedback);free(copy);free(encoded);free(visible);return;}
    for(unsigned i=0;i<count;++i)feedback[i]=i>=selected&&i<selected+selected_length ? XIMReverse:XIMUnderline;
    XIMText ximtext={.length=count,.feedback=feedback,.encoding_is_wchar=False,.string.multi_byte=encoded};
    XIMPreeditDrawCallbackStruct draw={.caret=selected,.chg_first=0,
      /* Qt's nonempty replacement accepts -1, but its deletion calls
       * QString::remove(), where a negative length removes nothing. */
      .chg_length=ic->qt_callbacks&&count ? -1:(int)ic->preedit_units,.text=count ? &ximtext:NULL};
    free(ic->preedit);ic->preedit=copy;ic->preedit_units=count;ic->composing=size!=0;
    if(!ic->deleted&&ic->values.draw.callback)ic->values.draw.callback((XIM)ic,ic->values.draw.client_data,(XPointer)&draw);
    if(!ic->deleted&&done&&ic->values.done.callback)ic->values.done.callback((XIM)ic,ic->values.done.client_data,NULL);
    free(feedback);free(encoded);free(visible);
}
Bool XFilterEvent(XEvent *event,Window window)
{
    if(!event||event->type!=KeyPress||event->xkey.keycode)return False;
    struct gv_direct_event native;char *text;size_t length;uint64_t identity;
    if(!gv_direct_key_text(&event->xkey,&native,&text,&length,&identity))return False;
    INPUT_LOCK();XIC ic;for(ic=contexts;ic&&ic->id!=native.detail;ic=ic->next){}
    bool ime=native.type==GV_DIRECT_PREEDIT||native.type==GV_DIRECT_TEXT_COMMIT;
    if(!ime){free(text);return False;}
    if(!ic||ic->generation!=native.unicode||(window&&window!=(ic->values.focus ? ic->values.focus:ic->values.client))){free(text);return True;}
    if(getenv("GVN_DIRECT_TRACE_INPUT"))fprintf(stderr,"gv-direct: IME filter type=%u bytes=%zu time=%u identity=%llu previous=%llu\n",
        native.type,length,native.time,(unsigned long long)identity,(unsigned long long)ic->last_filter);
    ++ic->refs;
    if(native.type==GV_DIRECT_PREEDIT&&ic->last_filter!=identity) {
        ic->last_filter=identity;preedit_callback(ic,text,native.x<0 ? 0:native.x,native.y<0 ? 0:native.y);
    }
    if(native.type==GV_DIRECT_TEXT_COMMIT&&ic->last_filter!=identity) {
        ic->last_filter=identity;bool done=ic->composing;
        free(ic->preedit);ic->preedit=NULL;ic->preedit_units=0;ic->composing=false;
        if(done&&ic->values.done.callback)ic->values.done.callback((XIM)ic,ic->values.done.client_data,NULL);
    }
    release_ic(ic);free(text);return native.type==GV_DIRECT_PREEDIT;
}

static int lookup(XIC ic,XKeyPressedEvent *event,void *buffer,int capacity,KeySym *symbol,Status *status,unsigned encoding)
{
    if(status)*status=XLookupNone;
    if(!known_ic(ic)||!event||event->type!=KeyPress||capacity<0)return 0;
    struct gv_direct_event native={0};char *text=NULL;size_t size=0;
    bool found=gv_direct_key_text(event,&native,&text,&size,NULL);
    KeySym key=NoSymbol;
    if(event->keycode) {
        char fallback[32];int n=XLookupString(event,fallback,sizeof(fallback),&key,NULL);
        if(!found&&n>0) {
            /* XLookupString returns Latin-1, whereas native XIM packets and
             * this common lookup path use UTF-8 before locale conversion. */
            text=malloc((size_t)n*2+1);
            if(text) {
                for(int i=0;i<n;++i) {
                    unsigned char c=(unsigned char)fallback[i];
                    if(c>=128){text[size++]=0xc0|(c>>6);text[size++]=0x80|(c&63);}
                    else text[size++]=c;
                }
                text[size]=0;
            }
        } else if(!found&&key<=UINT32_MAX) {
            uint32_t scalar=keysym_unicode(key);
            if(scalar) {
                text=malloc(5);
                if(text) {
                    if(scalar<128)text[size++]=scalar;
                    else if(scalar<0x800){text[size++]=0xc0|(scalar>>6);text[size++]=0x80|(scalar&63);}
                    else {
                        if(scalar<0x10000)text[size++]=0xe0|(scalar>>12);
                        else {text[size++]=0xf0|(scalar>>18);text[size++]=0x80|((scalar>>12)&63);}
                        text[size++]=0x80|((scalar>>6)&63);text[size++]=0x80|(scalar&63);
                    }
                    text[size]=0;
                }
            }
        }
    } else if(!found||native.type!=GV_DIRECT_TEXT_COMMIT||native.detail!=ic->id||native.unicode!=ic->generation){free(text);return 0;}
    unsigned characters=0,units=0;
    bool nul_key=!found&&event->keycode&&size==1&&text[0]==0;
    if(nul_key)characters=units=1;
    else if(size&&!unicode_counts(text,size,&characters,&units)){free(text);return 0;}
    size_t length=size;void *converted=text;
    if(encoding==1&&size) {
        converted=locale_text(ic->im,text,size,&length);free(text);if(!converted)return 0;
    } else if(encoding==2&&size) {
        wchar_t *wide=malloc(characters*sizeof(*wide));if(!wide){free(text);return 0;}
        const char *p=text,*end=text+size;for(unsigned i=0;i<characters;++i){uint32_t c;unicode_next(&p,end,&c);wide[i]=c;}
        converted=wide;length=characters;free(text);
    }
    if(length>(unsigned)capacity||(length&&!buffer)){if(status)*status=XBufferOverflow;free(converted);return length;}
    if(length)memcpy(buffer,converted,length*(encoding==2 ? sizeof(wchar_t):1));
    if(key&&symbol)*symbol=key;
    if(status)*status=length ? (key ? XLookupBoth:XLookupChars):(key ? XLookupKeySym:XLookupNone);
    free(converted);return length;
}
int Xutf8LookupString(XIC ic,XKeyPressedEvent *event,char *buffer,int capacity,KeySym *symbol,Status *status)
{INPUT_LOCK();return lookup(ic,event,buffer,capacity,symbol,status,0);}
int XmbLookupString(XIC ic,XKeyPressedEvent *event,char *buffer,int capacity,KeySym *symbol,Status *status)
{INPUT_LOCK();return lookup(ic,event,buffer,capacity,symbol,status,1);}
int XwcLookupString(XIC ic,XKeyPressedEvent *event,wchar_t *buffer,int capacity,KeySym *symbol,Status *status)
{INPUT_LOCK();return lookup(ic,event,buffer,capacity,symbol,status,2);}
static char *reset_ic(XIC ic)
{
    if(!known_ic(ic))return NULL;
    char *text=ic->preedit&&*ic->preedit ? strdup(ic->preedit):NULL;
    ++ic->refs;++ic->generation;
    unsigned long old_state=ic->values.preedit_state;
    if(ic->values.reset==XIMInitialState)ic->values.preedit_state=ic->initial_preedit_state;
    publish_ic(ic,GV_DIRECT_INPUT_RESET|(ic->focused&&ic->values.preedit_state==XIMPreeditEnable ? GV_DIRECT_INPUT_ENABLED:0));
    if(ic->composing)preedit_callback(ic,"",0,0);
    if(!ic->deleted&&old_state!=ic->values.preedit_state&&ic->values.state_notify.callback) {
        XIMPreeditStateNotifyCallbackStruct state={.state=ic->values.preedit_state};
        ic->values.state_notify.callback((XIM)ic,ic->values.state_notify.client_data,(XPointer)&state);
    }
    release_ic(ic);return text;
}
char *Xutf8ResetIC(XIC ic){INPUT_LOCK();return reset_ic(ic);}
char *XmbResetIC(XIC ic)
{
    INPUT_LOCK();if(!known_ic(ic))return NULL;XIM im=ic->im;++im->refs;
    char *text=reset_ic(ic);size_t size;char *result=text ? locale_text(im,text,strlen(text),&size):NULL;
    free(text);release_im(im);return result;
}
wchar_t *XwcResetIC(XIC ic)
{
    INPUT_LOCK();char *text=reset_ic(ic);if(!text)return NULL;
    unsigned n,units;unicode_counts(text,strlen(text),&n,&units);wchar_t *wide=calloc(n+1,sizeof(*wide));
    if(wide){const char *p=text,*end=text+strlen(text);for(unsigned i=0;i<n;++i){uint32_t c;unicode_next(&p,end,&c);wide[i]=c;}}
    free(text);return wide;
}

/* Fixed-size event packets are reassembled before anything reaches XIM.
 * No text is truncated at a UTF-8 boundary, and stale focus generations drop. */
bool gv_direct_input_text(Display *display,const struct gv_direct_event *event,const char *text,size_t length)
{
    unsigned chars,units;
    if(length>GV_DIRECT_TEXT_LIMIT||length!=event->width||!unicode_counts(text,length,&chars,&units))return false;
    INPUT_LOCK();XIC ic;for(ic=contexts;ic&&ic->id!=event->detail;ic=ic->next){}
    if(ic&&ic->focused&&ic->generation==event->unicode) {
        display=ic->im->display;
        Window target=ic->values.focus ? ic->values.focus:ic->values.client;
        struct gv_direct_request geometry={0};
        if(gv_direct_input_geometry(display,target,&geometry)&&geometry.window==event->window) {
            if(event->type==GV_DIRECT_TEXT_COMMIT)target=gv_direct_input_target(display,target);
            if(!target)return false;
            XEvent key={.xkey={.type=KeyPress,.display=display,.window=target,.root=DefaultRootWindow(display),
                .keycode=0,.time=event->time,.state=event->modifiers,.same_screen=True}};
            return gv_direct_post_text_event(display,&key,event,text,length);
        }
    }
    return false;
}

/* Resolve only after logical grab routing. The synchronous text batch is
 * posted before the next native event can overtake this key's IME output. */
int gv_direct_input_key(Display *display,Window target,uint32_t token,unsigned state,Display **consumed)
{
    *consumed=NULL;if(!target)return 0;INPUT_LOCK();XIC ic;
    for(ic=contexts;ic;ic=ic->next)
        if(ic->focused&&ic->values.preedit_state==XIMPreeditEnable&&
           (ic->values.focus ? ic->values.focus:ic->values.client)==target)break;
    if(!ic)return 0;
    display=ic->im->display;*consumed=display;
    struct gv_direct_request request={.operation=GV_DIRECT_KEY_RESOLVE,.context=token,.shared=ic->id,.drawable=ic->generation};
    if(!gv_direct_input_geometry(display,target,&request))return 0;
    struct gv_direct_reply reply;void *data;
    if(!gv_direct_key_exchange(request,&reply,&data))return -1;
    /* Validate the complete result before posting any of its records. */
    size_t offset=0;
    while(offset<reply.value) {
        if(reply.value-offset<sizeof(struct gv_direct_event))goto invalid;
        struct gv_direct_event event;memcpy(&event,(char *)data+offset,sizeof(event));offset+=sizeof(event);
        unsigned chars,units;
        if((event.type!=GV_DIRECT_PREEDIT&&event.type!=GV_DIRECT_TEXT_COMMIT)||event.height||
           event.width>GV_DIRECT_TEXT_LIMIT||event.width>reply.value-offset||event.detail!=ic->id||
           event.unicode!=ic->generation||event.window!=request.window||memchr((char *)data+offset,0,event.width)||
           !unicode_counts((char *)data+offset,event.width,&chars,&units))goto invalid;
        offset+=event.width;
    }
    offset=0;
    while(offset<reply.value) {
        struct gv_direct_event event;memcpy(&event,(char *)data+offset,sizeof(event));offset+=sizeof(event);
        event.modifiers=state;
        if(!gv_direct_input_text(display,&event,(char *)data+offset,event.width))goto invalid;
        offset+=event.width;
    }
    free(data);return reply.numbers[0]!=0;
invalid:
    free(data);return -1;
}

void gv_direct_xim_close(Display *display)
{
    INPUT_LOCK();
    for(;;){XIM im=methods;while(im&&im->display!=display)im=im->next;
        if(!im)break;XCloseIM(im);}
    struct instantiate **link=&callbacks;
    while(*link){struct instantiate *p=*link;if(p->display==display){*link=p->next;
            free(p->name);free(p->class_name);free(p);--object_count;}else link=&p->next;}
}
