/* Texture metadata is queried in the owning native context. Client pointers
 * never cross the process boundary. Outputs commit only after a full reply. */
GLboolean glIsTexture(GLuint texture)
{
    if(!active_arrays)return GL_FALSE;
    return query((struct gv_gl_call){.op=OP_glIsTexture,.count=1,.args={{.d=texture}}}).value!=0;
}
static bool texture_count(GLsizei count,const void *first,const void *second,size_t second_width)
{
    if(!bulk_outside_primitive())return false;
    if(count<0){gv_direct_gl_error(GL_INVALID_VALUE);return false;}
    if((size_t)count>GV_DIRECT_TRANSFER_LIMIT/(sizeof(GLuint)+second_width)){gv_direct_gl_error(GL_OUT_OF_MEMORY);return false;}
    if(count&&(!first||!second||(uintptr_t)first>UINTPTR_MAX-(size_t)count*4||
              (uintptr_t)second>UINTPTR_MAX-(size_t)count*second_width)) {
        gv_direct_gl_error(GL_INVALID_VALUE);return false;
    }
    return true;
}
void glPrioritizeTextures(GLsizei count,const GLuint *textures,const GLclampf *priorities)
{
    if(!texture_count(count,textures,priorities,sizeof(*priorities)))return;
    size_t bytes=(size_t)count*(sizeof(*textures)+sizeof(*priorities));
    struct texture_message *message=texture_message((struct gv_gl_call){
        .op=OP_glPrioritizeTextures,.count=1,.args={{.d=count}}},bytes);
    if(!message)return;
    if(count) {
        memcpy(message->data,textures,(size_t)count*sizeof(*textures));
        memcpy(message->data+(size_t)count*sizeof(*textures),priorities,(size_t)count*sizeof(*priorities));
    }
    send_texture(message,bytes);
}
GLboolean glAreTexturesResident(GLsizei count,const GLuint *textures,GLboolean *residences)
{
    if(!texture_count(count,textures,residences,sizeof(*residences)))return GL_FALSE;
    GLboolean *staged=count ? malloc((size_t)count):NULL;
    if(count&&!staged){gv_direct_gl_error(GL_OUT_OF_MEMORY);return GL_FALSE;}
    gv_direct_gl_flush();struct gv_direct_reply reply={0};
    bool received=gv_direct_texture_residency((struct gv_direct_request){
        .operation=GV_DIRECT_GL_RESIDENCY,.context=gv_direct_current_context(),
        .width=(uint32_t)count,.data_bytes=(size_t)count*sizeof(*textures)},textures,staged,&reply);
    GLboolean resident=GL_FALSE;
    if(!received)gv_direct_gl_error(GL_INVALID_OPERATION);
    else if(reply.value==1&&(reply.numbers[0]==0||reply.numbers[0]==1)) {
        resident=reply.numbers[0]!=0;
        if(!resident&&count) {
            bool valid=true;for(GLsizei i=0;i<count;++i)if(staged[i]>GL_TRUE){valid=false;break;}
            if(valid)memcpy(residences,staged,(size_t)count);else gv_direct_gl_error(GL_INVALID_OPERATION);
        }
    } else if(reply.value)gv_direct_gl_error(GL_INVALID_OPERATION);
    free(staged);return resident;
}
