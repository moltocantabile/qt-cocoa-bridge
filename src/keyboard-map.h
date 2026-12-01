/* Each connection owns its Xlib lookup cache and refreshes it through
 * XRefreshKeyboardMapping. New connections start uncached. Direct mapping
 * requests read a fresh native snapshot without replacing any lookup cache. */
static bool fetch_keyboard_map(KeySym output[GV_KEYBOARD_CODES][GV_KEYBOARD_COLUMNS])
{
    for(unsigned attempt=0;attempt<3;++attempt) {
        uint32_t generation=0;bool changed=false;
        for(unsigned first=0;first<GV_KEYBOARD_CODES;first+=GV_KEYBOARD_CHUNK) {
            struct gv_direct_reply reply;
            if(!gv_direct_exchange((struct gv_direct_request){.operation=GV_DIRECT_KEYBOARD_MAP,
                .x=first,.width=GV_KEYBOARD_CHUNK,.context=generation},&reply)||!reply.value)return false;
            if(generation&&generation!=reply.value){changed=true;break;}
            if(reply.numbers[0]!=GV_KEYBOARD_CHUNK)return false;
            generation=reply.value;uint32_t symbols[GV_KEYBOARD_CHUNK][GV_KEYBOARD_COLUMNS];
            memcpy(symbols,reply.text,sizeof(symbols));
            for(unsigned key=0;key<GV_KEYBOARD_CHUNK;++key)for(unsigned column=0;column<GV_KEYBOARD_COLUMNS;++column) {
                uint32_t symbol=symbols[key][column];
                if(symbol>0x0110ffff||(symbol>=0x0100d800&&symbol<=0x0100dfff))return false;
                /* Cocoa characters do not replace keypad/function/modifier key identities. */
                output[first+key][column]=physical_key_symbols[first+key][0]>=0xff00 ? physical_key_symbols[first+key][column]:symbol;
            }
        }
        if(!changed)return true;
    }
    return false;
}
static bool load_keyboard_map(Display *display)
{
    struct gv_display_state *client=client_state(display);
    if(client->keyboard_map_valid)return true;
    KeySym next[GV_KEYBOARD_CODES][GV_KEYBOARD_COLUMNS];
    if(!fetch_keyboard_map(next))return false;
    memcpy(client->keyboard_map,next,sizeof(next));client->keyboard_map_valid=true;return true;
}
static KeySym mapped_key_symbol(Display *display,KeyCode code,int index)
{
    if(code<8||code-8>=GV_KEYBOARD_CODES||index<0||index>3)return NoSymbol;
    /* Core columns2/3 reuse group1 when the map has only two columns. */
    unsigned column=(unsigned)index&1;
    KeySym lower,upper,*pair=client_state(display)->keyboard_map[code-8];
    if(pair[1])return pair[column];
    XConvertCase(pair[0],&lower,&upper);
    return column ? (upper==lower ? NoSymbol:upper):lower;
}
static KeySym key_symbol(Display *display,KeyCode code,int index)
{
    XLockDisplay(display);KeySym result=load_keyboard_map(display) ? mapped_key_symbol(display,code,index):NoSymbol;
    XUnlockDisplay(display);return result;
}
int XRefreshKeyboardMapping(XMappingEvent *event)
{
    if(!event||!event->display)return 0;
    if(event->request==MappingKeyboard||event->request==MappingModifier) {
        XLockDisplay(event->display);client_state(event->display)->keyboard_map_valid=false;XUnlockDisplay(event->display);
    }
    return 1;
}

Bool XkbLookupKeySym(Display *display,KeyCode code,unsigned modifiers,unsigned *consumed,KeySym *symbol)
{
    /* XKB is not advertised. Xlib's specified fallback interprets the core
     * map, including the fixed NumLock modifier, without extension traffic. */
    XLockDisplay(display);
    if(!load_keyboard_map(display)){XUnlockDisplay(display);return False;}
    KeySym key=mapped_key_symbol(display,code,0),shifted=mapped_key_symbol(display,code,1);
    if(modifiers&LockMask) {
        KeySym lower,upper,chosen=shifted ? shifted:key;XConvertCase(chosen,&lower,&upper);
        if(!(modifiers&ShiftMask)&&chosen!=key&&(chosen!=upper||lower==upper))XConvertCase(key,&lower,&upper);
        key=upper;
    } else if((modifiers&ShiftMask)&&shifted)key=shifted;
    if(consumed)*consumed=ShiftMask|LockMask|Mod2Mask;
    if(symbol)*symbol=key;
    XUnlockDisplay(display);return True;
}
