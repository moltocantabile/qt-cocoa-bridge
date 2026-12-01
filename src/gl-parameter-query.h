#ifndef GV_GL_PARAMETER_QUERY_H
#define GV_GL_PARAMETER_QUERY_H

/* Result arities shared by the guest and host. All are at most four values;
 * the native getter remains responsible for target/face/level validity. */
static inline unsigned gv_gl_parameter_size(unsigned operation,unsigned parameter)
{
    switch(operation) {
    case OP_glGetClipPlane: return 4;
    case OP_glGetLightfv: case OP_glGetLightiv:
        return gv_gl_vector_size(OP_glLightfv,parameter);
    case OP_glGetMaterialfv: case OP_glGetMaterialiv:
        return parameter==GL_AMBIENT_AND_DIFFUSE ? 0:gv_gl_vector_size(OP_glMaterialfv,parameter);
    case OP_glGetTexEnvfv: case OP_glGetTexEnviv:
        return gv_gl_vector_size(OP_glTexEnvfv,parameter);
    case OP_glGetTexGendv: case OP_glGetTexGenfv: case OP_glGetTexGeniv:
        return gv_gl_vector_size(OP_glTexGenfv,parameter);
    case OP_glGetTexParameterfv: case OP_glGetTexParameteriv:
        return parameter==GL_TEXTURE_RESIDENT ? 1:gv_gl_vector_size(OP_glTexParameterfv,parameter);
    case OP_glGetTexLevelParameterfv: case OP_glGetTexLevelParameteriv:
        switch(parameter) {
        case GL_TEXTURE_WIDTH: case GL_TEXTURE_HEIGHT: case GL_TEXTURE_DEPTH:
        case GL_TEXTURE_INTERNAL_FORMAT: case GL_TEXTURE_BORDER:
        case GL_TEXTURE_RED_SIZE: case GL_TEXTURE_GREEN_SIZE: case GL_TEXTURE_BLUE_SIZE:
        case GL_TEXTURE_ALPHA_SIZE: case GL_TEXTURE_LUMINANCE_SIZE: case GL_TEXTURE_INTENSITY_SIZE:
        case GL_TEXTURE_DEPTH_SIZE: case GL_TEXTURE_COMPRESSED: case GL_TEXTURE_COMPRESSED_IMAGE_SIZE:
            return 1;
        }
        return 0;
    default: return 0;
    }
}
#endif
