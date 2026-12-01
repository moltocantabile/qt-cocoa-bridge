/* Local X text properties. The locale codecs are the shipped libX11 codecs;
 * only atom lookup/storage belongs to our Display. Calling Xlib's public
 * property converters would reach its internally bound XInternAtom/XCB path.
 * Codec ABI: libX11 src/xlibi18n/XlcPublic.h (opaque handles, no struct offsets).
 */
#include <wchar.h>
#include <stdint.h>
#include "protocol.h"
typedef struct _XLCd *GVLocale;
typedef struct _XlcConvRec *GVConverter;
extern GVLocale _XlcCurrentLC(void);
extern char *_XGetLCValues(GVLocale,...);
extern GVConverter _XlcOpenConverter(GVLocale,const char *,GVLocale,const char *);
extern void _XlcCloseConverter(GVConverter);
extern int _XlcConvert(GVConverter,XPointer *,int *,XPointer *,int *,XPointer *,int);

struct text_buffer { unsigned char *data; size_t used,capacity,limit; };
static bool text_reserve(struct text_buffer *b,size_t amount)
{
    if(amount>b->limit-b->used)return false;
    size_t need=b->used+amount;if(need<=b->capacity)return true;
    size_t cap=b->capacity?b->capacity:(b->limit<256?b->limit:256);
    while(cap<need)cap=cap>b->limit/2?b->limit:cap*2;
    void *next=realloc(b->data,cap);if(!next)return false;
    b->data=next;b->capacity=cap;return true;
}
/* A growing conversion restarts with a new codec, retaining no partial output.
 * to_left is in output characters, including for wchar_t codecs. */
static int text_convert(GVLocale locale,const char *from_type,const char *to_type,
                        const void *source,size_t length,struct text_buffer *out)
{
    size_t unit=!strcmp(to_type,"wideChar")?sizeof(wchar_t):1;
    if(length>INT_MAX)return XNoMemory;
    if(!strcmp(from_type,to_type)) {
        if(out->limit<unit||length>(out->limit-unit)/unit||!text_reserve(out,(length+1)*unit))return XNoMemory;
        if(length)memcpy(out->data+out->used,source,length*unit);
        out->used+=length*unit;memset(out->data+out->used,0,unit);out->used+=unit;return 0;
    }
    for(;;) {
        if(!text_reserve(out,unit+64))return XNoMemory;
        GVConverter codec=_XlcOpenConverter(locale,from_type,locale,to_type);
        if(!codec)return XConverterNotFound;
        XPointer input=(XPointer)source,output=(XPointer)(out->data+out->used);
        int left=(int)length,available=(int)((out->capacity-out->used)/unit)-1;
        int result=_XlcConvert(codec,&input,&left,&output,&available,NULL,0);
        _XlcCloseConverter(codec);
        if(result<0)return XConverterNotFound;
        if(!left) {
            size_t produced=(unsigned char *)output-(out->data+out->used);
            if(produced>out->capacity-out->used-unit)return XConverterNotFound;
            out->used+=produced;memset(out->data+out->used,0,unit);out->used+=unit;return result;
        }
        if(out->capacity==out->limit)return XNoMemory;
        size_t growth=out->capacity>out->limit/2?out->limit:out->capacity*2;
        if(!text_reserve(out,growth-out->used))return XNoMemory;
    }
}
static const char *text_locale_encoding(GVLocale locale)
{
    char *name=NULL;
    if(_XGetLCValues(locale,"encodingName",&name,NULL))return NULL;
    return name;
}
static int text_list_to_property(Display *display,const void *items,int count,
                                const char *from_type,XICCEncodingStyle style,XTextProperty *result)
{
    if(!result||count<0||(count&&!items))return XConverterNotFound;
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/sizeof(void *))return XNoMemory;
    GVLocale locale=_XlcCurrentLC();if(!locale)return XLocaleNotSupported;
    const char *target=NULL,*atom_name=NULL;
    switch(style) {
    case XStringStyle:case XStdICCTextStyle:target="string";break;
    case XCompoundTextStyle:target="compoundText";atom_name="COMPOUND_TEXT";break;
    case XUTF8StringStyle:target="utf8String";atom_name="UTF8_STRING";break;
    case XTextStyle:target="multiByte";atom_name=text_locale_encoding(locale);if(!atom_name)return XLocaleNotSupported;break;
    default:return XConverterNotFound;
    }
    bool wide=!strcmp(from_type,"wideChar");
retry:;
    struct text_buffer out={.limit=GV_DIRECT_TRANSFER_LIMIT};int missing=0;
    for(int i=0;i<count;++i) {
        const void *source=wide?(const void *)((wchar_t *const *)items)[i]:(const void *)((char *const *)items)[i];
        size_t bound=GV_DIRECT_TRANSFER_LIMIT/(wide?sizeof(wchar_t):1);
        size_t length=source?(wide?wcsnlen(source,bound):strnlen(source,bound)):0;
        if(length==bound){free(out.data);return XNoMemory;}
        int status=text_convert(locale,from_type,target,source,length,&out);
        if(status<0){free(out.data);return status;}
        if(status&&style==XStdICCTextStyle&&!strcmp(target,"string")) {
            free(out.data);target="compoundText";atom_name="COMPOUND_TEXT";goto retry;
        }
        if(status>INT_MAX-missing){free(out.data);return XConverterNotFound;}missing+=status;
    }
    if(!out.used){if(!text_reserve(&out,1))return XNoMemory;out.data[out.used++]=0;}
    Atom encoding=atom_name?XInternAtom(display,atom_name,False):XA_STRING;
    if(!encoding){free(out.data);return XNoMemory;}
    *result=(XTextProperty){out.data,encoding,8,out.used-1};return missing;
}
static int text_property_to_list(Display *display,const XTextProperty *property,
                                const char *to_type,void *result,int *count_result)
{
    if(!property||!result||!count_result)return XConverterNotFound;
    GVLocale locale=_XlcCurrentLC();if(!locale)return XLocaleNotSupported;
    if(!property->nitems){*(void ***)result=NULL;*count_result=0;return 0;}
    if(property->format!=8||!property->value)return XConverterNotFound;
    if(property->nitems>GV_DIRECT_TRANSFER_LIMIT)return XNoMemory;
    const char *from_type=NULL,*encoding=text_locale_encoding(locale);
    if(property->encoding==XA_STRING)from_type="string";
    else if(property->encoding==XInternAtom(display,"UTF8_STRING",False))from_type="utf8String";
    else if(property->encoding==XInternAtom(display,"COMPOUND_TEXT",False))from_type="compoundText";
    else if(encoding&&property->encoding==XInternAtom(display,encoding,False))from_type="multiByte";
    else return XConverterNotFound;
    size_t count=1;
    for(size_t i=0;i<property->nitems;++i)if(!property->value[i])++count;
    if(count>INT_MAX||count>GV_DIRECT_TRANSFER_LIMIT/sizeof(void *))return XNoMemory;
    void **list=malloc(count*sizeof(*list));if(!list)return XNoMemory;
    struct text_buffer out={.limit=GV_DIRECT_TRANSFER_LIMIT-count*sizeof(*list)};
    size_t offset=0;int missing=0,status=0;
    for(size_t i=0;i<count;++i) {
        const unsigned char *start=property->value+offset;
        const unsigned char *end=memchr(start,0,property->nitems-offset);
        size_t length=end?(size_t)(end-start):property->nitems-offset;
        list[i]=(void *)(uintptr_t)out.used;
        status=text_convert(locale,from_type,to_type,start,length,&out);
        if(status<0)goto fail;
        if(status>INT_MAX-missing){status=XConverterNotFound;goto fail;}missing+=status;
        offset+=length+1;
    }
    for(size_t i=0;i<count;++i)list[i]=out.data+(uintptr_t)list[i];
    *(void ***)result=list;*count_result=(int)count;return missing;
fail:free(out.data);free(list);return status;
}
int XmbTextListToTextProperty(Display *d,char **s,int n,XICCEncodingStyle style,XTextProperty *p)
{ return text_list_to_property(d,s,n,"multiByte",style,p); }
int Xutf8TextListToTextProperty(Display *d,char **s,int n,XICCEncodingStyle style,XTextProperty *p)
{ return text_list_to_property(d,s,n,"utf8String",style,p); }
int XwcTextListToTextProperty(Display *d,wchar_t **s,int n,XICCEncodingStyle style,XTextProperty *p)
{ return text_list_to_property(d,s,n,"wideChar",style,p); }
int XmbTextPropertyToTextList(Display *d,const XTextProperty *p,char ***s,int *n)
{ return text_property_to_list(d,p,"multiByte",s,n); }
int Xutf8TextPropertyToTextList(Display *d,const XTextProperty *p,char ***s,int *n)
{ return text_property_to_list(d,p,"utf8String",s,n); }
int XwcTextPropertyToTextList(Display *d,const XTextProperty *p,wchar_t ***s,int *n)
{ return text_property_to_list(d,p,"wideChar",s,n); }
