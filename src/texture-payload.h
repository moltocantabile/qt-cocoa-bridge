#pragma once

/* Binary records immediately follow their owning command. */
#define GV_TEXTURE_DATA 64u
#define GV_TEXTURE_LIMIT (4u * 1024u * 1024u)
#define GV_TEXTURE_CHUNK 192u

static inline unsigned gv_texel_bytes(unsigned format, unsigned type)
{
    unsigned components;
    switch (format) {
    case 0x1900: case 0x1901: case 0x1902: case 0x1903: case 0x1904:
    case 0x1905: case 0x1906: case 0x1909:
        components = 1; break;
    case 0x190a: case 0x8227:
        components = 2; break;
    case 0x1907: case 0x80e0:
        components = 3; break;
    case 0x1908: case 0x80e1: case 0x8000:
        components = 4; break;
    default:
        return 0;
    }
    switch (type) {
    case 0x1400: case 0x1401:
        return components;
    case 0x1402: case 0x1403: case 0x140b:
        return components * 2;
    case 0x1404: case 0x1405: case 0x1406:
        return components * 4;
    case 0x8032: case 0x8362:
        return components == 3 ? 1 : 0;
    case 0x8363: case 0x8364:
        return components == 3 ? 2 : 0;
    case 0x8033: case 0x8034: case 0x8365: case 0x8366:
        return components == 4 ? 2 : 0;
    case 0x8035: case 0x8036: case 0x8367: case 0x8368:
        return components == 4 ? 4 : 0;
    default:
        return 0;
    }
}
