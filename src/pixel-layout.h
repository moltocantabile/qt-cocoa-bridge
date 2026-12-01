#ifndef GV_DIRECT_PIXEL_LAYOUT_H
#define GV_DIRECT_PIXEL_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "protocol.h"
#include "texture-payload.h"

/* Both sides derive the same compact size; no driver receives a guest pointer.
 * The stride describes client memory, while row/size describe wire memory. */
struct gv_pixel_layout {
    size_t row, size, stride, image_stride, start, span;
    unsigned bit, bits;
};

static inline unsigned gv_pixel_bits(unsigned format, unsigned type)
{
    if (type == 0x1a00) /* GL_BITMAP */
        return format == 0x1900 || format == 0x1901 ? 1 : 0;
    return 8 * gv_texel_bytes(format, type);
}

/* A known packed type with an incompatible format is INVALID_OPERATION;
 * unknown type/format tokens are INVALID_ENUM (OpenGL 2.1 pixel rules). */
static inline unsigned gv_pixel_error(unsigned format, unsigned type)
{
    if (!gv_texel_bytes(format, 0x1401)) return 0x0500;
    if (type == 0x1a00)
        return format == 0x1900 || format == 0x1901 ? 0 : 0x0500;
    switch (type) {
    case 0x8032: case 0x8362: case 0x8363: case 0x8364:
        return format == 0x1907 ? 0 : 0x0502;
    case 0x8033: case 0x8034: case 0x8365: case 0x8366:
    case 0x8035: case 0x8036: case 0x8367: case 0x8368:
        return format == 0x1908 || format == 0x80e1 ? 0 : 0x0502;
    default: return gv_pixel_bits(format, type) ? 0 : 0x0500;
    }
}

static inline bool gv_pixel_layout(unsigned width, unsigned height, unsigned depth,
                                    unsigned bits, unsigned alignment, unsigned row_length,
                                    unsigned skip_rows, unsigned skip_pixels,
                                    unsigned image_height, unsigned skip_images,
                                    struct gv_pixel_layout *layout)
{
    *layout = (struct gv_pixel_layout){.bits = bits};
    if (!bits || (alignment != 1 && alignment != 2 && alignment != 4 && alignment != 8))
        return false;
    if (!width || !height || !depth)
        return true;
    uint64_t row = ((uint64_t)width * bits + 7) / 8;
    uint64_t stride = (((uint64_t)(row_length ? row_length : width) * bits + 7) / 8 + alignment - 1) &
                       ~((uint64_t)alignment - 1);
    if (row > GV_DIRECT_TRANSFER_LIMIT || stride > GV_DIRECT_TRANSFER_LIMIT ||
        height > GV_DIRECT_TRANSFER_LIMIT / row || depth > GV_DIRECT_TRANSFER_LIMIT / (row * height))
        return false;
    uint64_t image_stride = stride * (image_height ? image_height : height);
    uint64_t start = (uint64_t)skip_rows * stride + (uint64_t)skip_pixels * bits / 8;
    unsigned bit = (unsigned)((uint64_t)skip_pixels * bits % 8);
    if (image_stride > GV_DIRECT_TRANSFER_LIMIT || start > GV_DIRECT_TRANSFER_LIMIT ||
        (skip_images && image_stride > GV_DIRECT_TRANSFER_LIMIT / skip_images))
        return false;
    start += image_stride * skip_images;
    uint64_t span = start + (depth - 1) * image_stride + (height - 1) * stride +
                    ((uint64_t)width * bits + bit + 7) / 8;
    if (span > GV_DIRECT_TRANSFER_LIMIT)
        return false;
    *layout = (struct gv_pixel_layout){.row = row, .size = row * height * depth,
        .stride = stride, .image_stride = image_stride, .start = start, .span = span,
        .bit = bit, .bits = bits};
    return true;
}

#endif
