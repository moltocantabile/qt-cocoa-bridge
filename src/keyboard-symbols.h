#ifndef GV_KEYBOARD_SYMBOLS_H
#define GV_KEYBOARD_SYMBOLS_H
#include <stdint.h>
#include <stddef.h>
#include "unicode-keysyms.inc"
static inline uint32_t unicode_keysym(uint32_t scalar)
{
    if(scalar>0x10ffff||(scalar>=0xd800&&scalar<=0xdfff))return 0;
    if(scalar<=255)return scalar;
    size_t low=0,high=sizeof(unicode_keysyms)/sizeof(*unicode_keysyms);
    while(low<high) {
        size_t middle=low+(high-low)/2;
        if(unicode_keysyms[middle].unicode<scalar)low=middle+1;else high=middle;
    }
    return low<sizeof(unicode_keysyms)/sizeof(*unicode_keysyms)&&unicode_keysyms[low].unicode==scalar ?
        unicode_keysyms[low].keysym:0x01000000u|scalar;
}
static inline uint32_t keysym_unicode(uint32_t symbol)
{
    if(symbol<=255)return symbol;
    if(symbol>=0x01000100&&symbol<=0x0110ffff) {
        uint32_t scalar=symbol&0xffffff;return scalar>=0xd800&&scalar<=0xdfff ? 0:scalar;
    }
    size_t low=0,high=sizeof(keysym_unicodes)/sizeof(*keysym_unicodes);
    while(low<high) {
        size_t middle=low+(high-low)/2;
        if(keysym_unicodes[middle].keysym<symbol)low=middle+1;else high=middle;
    }
    return low<sizeof(keysym_unicodes)/sizeof(*keysym_unicodes)&&keysym_unicodes[low].keysym==symbol ?
        keysym_unicodes[low].unicode:0;
}
#endif
