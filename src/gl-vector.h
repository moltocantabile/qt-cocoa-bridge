#ifndef GV_DIRECT_GL_VECTOR_H
#define GV_DIRECT_GL_VECTOR_H
static inline unsigned gv_gl_vector_size(unsigned operation,unsigned parameter)
{
    if (operation == OP_glClipPlane)
        return 4;
    switch (operation) {
    case OP_glTexGenfv: case OP_glTexGendv: case OP_glTexGeniv:
        if (parameter == GL_OBJECT_PLANE || parameter == GL_EYE_PLANE) return 4;
        return parameter == GL_TEXTURE_GEN_MODE ? 1 : 0;
    case OP_glTexEnvfv: case OP_glTexEnviv:
        switch (parameter) {
        case GL_TEXTURE_ENV_COLOR: return 4;
        case GL_TEXTURE_ENV_MODE: case GL_TEXTURE_LOD_BIAS:
        case GL_COMBINE_RGB: case GL_COMBINE_ALPHA:
        case GL_SOURCE0_RGB: case GL_SOURCE1_RGB: case GL_SOURCE2_RGB:
        case GL_SOURCE0_ALPHA: case GL_SOURCE1_ALPHA: case GL_SOURCE2_ALPHA:
        case GL_OPERAND0_RGB: case GL_OPERAND1_RGB: case GL_OPERAND2_RGB:
        case GL_OPERAND0_ALPHA: case GL_OPERAND1_ALPHA: case GL_OPERAND2_ALPHA:
        case GL_RGB_SCALE: case GL_ALPHA_SCALE: case GL_COORD_REPLACE: return 1;
        }
        break;
    case OP_glTexParameterfv: case OP_glTexParameteriv:
        switch (parameter) {
        case GL_TEXTURE_BORDER_COLOR: return 4;
        case GL_TEXTURE_MIN_FILTER: case GL_TEXTURE_MAG_FILTER:
        case GL_TEXTURE_WRAP_S: case GL_TEXTURE_WRAP_T: case GL_TEXTURE_WRAP_R:
        case GL_TEXTURE_PRIORITY: case GL_TEXTURE_MIN_LOD: case GL_TEXTURE_MAX_LOD:
        case GL_TEXTURE_BASE_LEVEL: case GL_TEXTURE_MAX_LEVEL: case GL_GENERATE_MIPMAP:
        case GL_DEPTH_TEXTURE_MODE: case GL_TEXTURE_COMPARE_MODE: case GL_TEXTURE_COMPARE_FUNC: return 1;
        }
        break;
    case OP_glLightfv: case OP_glLightiv:
        switch (parameter) {
        case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_POSITION: return 4;
        case GL_SPOT_DIRECTION: return 3;
        case GL_SPOT_EXPONENT: case GL_SPOT_CUTOFF: case GL_CONSTANT_ATTENUATION:
        case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION: return 1;
        }
        break;
    case OP_glMaterialfv: case OP_glMaterialiv:
        switch (parameter) {
        case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_EMISSION:
        case GL_AMBIENT_AND_DIFFUSE: return 4;
        case GL_COLOR_INDEXES: return 3;
        case GL_SHININESS: return 1;
        }
        break;
    case OP_glLightModelfv: case OP_glLightModeliv:
        if (parameter == GL_LIGHT_MODEL_AMBIENT)
            return 4;
        if (parameter == GL_LIGHT_MODEL_LOCAL_VIEWER || parameter == GL_LIGHT_MODEL_TWO_SIDE ||
            parameter == GL_LIGHT_MODEL_COLOR_CONTROL)
            return 1;
        break;
    case OP_glFogfv: case OP_glFogiv:
        if (parameter == GL_FOG_COLOR)
            return 4;
        if (parameter == GL_FOG_MODE || parameter == GL_FOG_DENSITY || parameter == GL_FOG_START ||
            parameter == GL_FOG_END || parameter == GL_FOG_INDEX || parameter == GL_FOG_COORD_SRC)
            return 1;
        break;
    default: break;
    }
    return 0;
}

#endif
