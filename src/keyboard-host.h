/* The current native input source owns character mapping; core function keys
 * are preserved by the guest. All native map access runs on the main queue. */
#import <Carbon/Carbon.h>
#include "keyboard-symbols.h"
static uint32_t native_keyboard_map[GV_KEYBOARD_CODES][GV_KEYBOARD_COLUMNS];
static uint32_t native_keyboard_generation=1;
static UInt32 native_keyboard_type;
static bool native_keyboard_ready;

static void invalidate_keyboard_map(void)
{
    native_keyboard_ready=false;
    if(!++native_keyboard_generation)++native_keyboard_generation;
    send_native_event((struct gv_direct_event){.type=GV_DIRECT_KEYBOARD_CHANGED,.detail=native_keyboard_generation});
}
static uint32_t dead_keysym(uint32_t scalar)
{
    if(scalar=='\'')return 0xfe51;
    if(scalar=='"')return 0xfe57;
    /* Spacing and combining spellings used by native dead-key layouts. */
    static const struct {uint32_t spacing,combining,symbol;} accents[]={
        {0x60,0x300,0xfe50},{0xb4,0x301,0xfe51},{0x5e,0x302,0xfe52},{0x7e,0x303,0xfe53},
        {0xaf,0x304,0xfe54},{0x2d8,0x306,0xfe55},{0x2d9,0x307,0xfe56},{0xa8,0x308,0xfe57},
        {0x2da,0x30a,0xfe58},{0x2dd,0x30b,0xfe59},{0x2c7,0x30c,0xfe5a},{0xb8,0x327,0xfe5b},
        {0x2db,0x328,0xfe5c},{0x37a,0x345,0xfe5d},{0x309b,0x3099,0xfe5e},{0x309c,0x309a,0xfe5f},
        {0x323,0x323,0xfe60},{0x309,0x309,0xfe61},{0x31b,0x31b,0xfe62},{0x335,0x335,0xfe63},
        {0x2bc,0x313,0xfe64},{0x2bd,0x314,0xfe65},{0x2f5,0x30f,0xfe66},{0x325,0x325,0xfe67},
        {0x331,0x331,0xfe68},{0x32d,0x32d,0xfe69},{0x330,0x330,0xfe6a},{0x32e,0x32e,0xfe6b},
        {0x324,0x324,0xfe6c},{0x311,0x311,0xfe6d},{0x326,0x326,0xfe6e},{0xa4,0xa4,0xfe6f},
        {0x332,0x332,0xfe90},{0x30d,0x30d,0xfe91},{0x329,0x329,0xfe92},{0x338,0x338,0xfe93},
    };
    for(size_t i=0;i<sizeof(accents)/sizeof(*accents);++i)
        if(scalar==accents[i].spacing||scalar==accents[i].combining)return accents[i].symbol;
    return 0;
}
static uint32_t translated_keysym(const UniChar *text,UniCharCount count,bool dead)
{
    uint32_t scalar;
    if(count==1&&!CFStringIsSurrogateHighCharacter(text[0])&&!CFStringIsSurrogateLowCharacter(text[0]))scalar=text[0];
    else if(count==2&&CFStringIsSurrogateHighCharacter(text[0])&&CFStringIsSurrogateLowCharacter(text[1]))
        scalar=CFStringGetLongCharacterForSurrogatePair(text[0],text[1]);
    else return 0; /* A multi-character key is delivered by native text input. */
    if(dead)return dead_keysym(scalar);
    return scalar>=32&&scalar!=127&&!(scalar>=0xf700&&scalar<=0xf8ff) ? unicode_keysym(scalar):0;
}
static CFDataRef keyboard_layout_data(TISInputSourceRef source)
{
    if(!source)return NULL;
    CFTypeRef value=TISGetInputSourceProperty(source,kTISPropertyUnicodeKeyLayoutData);
    return value&&CFGetTypeID(value)==CFDataGetTypeID() ? (CFDataRef)value:NULL;
}
static bool translate_keyboard_layout(CFDataRef data,UInt32 type,uint32_t output[GV_KEYBOARD_CODES][GV_KEYBOARD_COLUMNS])
{
    if(!data||CFDataGetLength(data)<(CFIndex)sizeof(UCKeyboardLayout))return false;
    const UCKeyboardLayout *layout=(const UCKeyboardLayout *)CFDataGetBytePtr(data);
    for(unsigned code=0;code<GV_KEYBOARD_CODES;++code)for(unsigned shift=0;shift<GV_KEYBOARD_COLUMNS;++shift) {
        UniChar text[255];UniCharCount count=0;UInt32 dead=0;
        UInt32 modifiers=shift ? shiftKey>>8:0;
        if(UCKeyTranslate(layout,code,kUCKeyActionDown,modifiers,type,0,&dead,255,&count,text)!=noErr)return false;
        bool is_dead=dead!=0;
        if(is_dead) {
            dead=0;
            if(UCKeyTranslate(layout,code,kUCKeyActionDown,modifiers,type,kUCKeyTranslateNoDeadKeysMask,&dead,255,&count,text)!=noErr)return false;
        }
        output[code][shift]=translated_keysym(text,count,is_dead);
    }
    return true;
}
static bool prepare_keyboard_map(void)
{
    UInt32 type=LMGetKbdType();
    if(native_keyboard_ready&&type==native_keyboard_type)return true;
    if(native_keyboard_ready)invalidate_keyboard_map();
    TISInputSourceRef source=TISCopyCurrentKeyboardLayoutInputSource();
    CFDataRef data=keyboard_layout_data(source);
    if(!data) {
        if(source)CFRelease(source);
        source=TISCopyCurrentASCIICapableKeyboardLayoutInputSource();data=keyboard_layout_data(source);
    }
    uint32_t symbols[GV_KEYBOARD_CODES][GV_KEYBOARD_COLUMNS];
    bool ok=translate_keyboard_layout(data,type,symbols);
    if(source)CFRelease(source);
    if(!ok)return false;
    memcpy(native_keyboard_map,symbols,sizeof(symbols));native_keyboard_type=type;native_keyboard_ready=true;return true;
}
static bool keyboard_map_request(struct gv_direct_request request,struct gv_direct_reply *reply)
{
    if(request.calls||request.data_bytes||request.x<0||request.x>=GV_KEYBOARD_CODES||
       !request.width||request.width>GV_KEYBOARD_CHUNK||request.width>GV_KEYBOARD_CODES-(unsigned)request.x)return false;
    if(!prepare_keyboard_map())return false;
    reply->value=native_keyboard_generation;
    if(request.context&&request.context!=native_keyboard_generation)return true;
    reply->numbers[0]=request.width;
    memcpy(reply->text,native_keyboard_map[request.x],request.width*GV_KEYBOARD_COLUMNS*sizeof(uint32_t));return true;
}
