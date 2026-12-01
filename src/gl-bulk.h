#ifndef GV_GL_BULK_H
#define GV_GL_BULK_H
#include <stdbool.h>
static inline unsigned gv_map_components(unsigned target,unsigned *dimension)
{
    switch(target) {
    case GL_MAP1_INDEX: case GL_MAP1_TEXTURE_COORD_1: *dimension=1;return 1;
    case GL_MAP1_TEXTURE_COORD_2: *dimension=1;return 2;
    case GL_MAP1_NORMAL: case GL_MAP1_TEXTURE_COORD_3: case GL_MAP1_VERTEX_3: *dimension=1;return 3;
    case GL_MAP1_COLOR_4: case GL_MAP1_TEXTURE_COORD_4: case GL_MAP1_VERTEX_4: *dimension=1;return 4;
    case GL_MAP2_INDEX: case GL_MAP2_TEXTURE_COORD_1: *dimension=2;return 1;
    case GL_MAP2_TEXTURE_COORD_2: *dimension=2;return 2;
    case GL_MAP2_NORMAL: case GL_MAP2_TEXTURE_COORD_3: case GL_MAP2_VERTEX_3: *dimension=2;return 3;
    case GL_MAP2_COLOR_4: case GL_MAP2_TEXTURE_COORD_4: case GL_MAP2_VERTEX_4: *dimension=2;return 4;
    default:*dimension=0;return 0;
    }
}
static inline unsigned gv_pixel_map_size_parameter(unsigned map)
{
    switch(map) {
#define GV_PIXEL_MAP_SIZE(name) case GL_PIXEL_MAP_##name:return GL_PIXEL_MAP_##name##_SIZE
    GV_PIXEL_MAP_SIZE(I_TO_I);GV_PIXEL_MAP_SIZE(S_TO_S);GV_PIXEL_MAP_SIZE(I_TO_R);GV_PIXEL_MAP_SIZE(I_TO_G);
    GV_PIXEL_MAP_SIZE(I_TO_B);GV_PIXEL_MAP_SIZE(I_TO_A);GV_PIXEL_MAP_SIZE(R_TO_R);GV_PIXEL_MAP_SIZE(G_TO_G);
    GV_PIXEL_MAP_SIZE(B_TO_B);GV_PIXEL_MAP_SIZE(A_TO_A);
#undef GV_PIXEL_MAP_SIZE
    default:return 0;
    }
}
static inline bool gv_pixel_map_power_of_two(unsigned map)
{
    return map==GL_PIXEL_MAP_I_TO_I||map==GL_PIXEL_MAP_S_TO_S||map==GL_PIXEL_MAP_I_TO_R||
        map==GL_PIXEL_MAP_I_TO_G||map==GL_PIXEL_MAP_I_TO_B||map==GL_PIXEL_MAP_I_TO_A;
}
static inline unsigned gv_list_element_size(unsigned type)
{
    switch(type) {
    case GL_BYTE:case GL_UNSIGNED_BYTE:return 1;
    case GL_SHORT:case GL_UNSIGNED_SHORT:case GL_2_BYTES:return 2;
    case GL_3_BYTES:return 3;
    case GL_INT:case GL_UNSIGNED_INT:case GL_FLOAT:case GL_4_BYTES:return 4;
    default:return 0;
    }
}
static inline unsigned gv_bulk_query_size(unsigned operation)
{
    switch(operation) {
    case OP_glGetMapdv:return 8;
    case OP_glGetMapfv:case OP_glGetMapiv:case OP_glGetPixelMapfv:case OP_glGetPixelMapuiv:return 4;
    case OP_glGetPixelMapusv:return 2;
    case OP_glGetPolygonStipple:return 1;
    default:return 0;
    }
}
#endif
