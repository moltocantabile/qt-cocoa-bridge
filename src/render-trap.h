/* Bounded trapezoid coverage; the temporary mask is cropped to destination
 * geometry before allocation, never to an untrusted full coordinate extent. */
_Static_assert(sizeof(XTrapezoid)==sizeof(pixman_trapezoid_t),"trapezoid ABI");
static int64_t render_floor_fixed(int64_t x)
{
    int64_t q=x/65536;return q-(x<0&&x%65536!=0);
}
static int64_t render_ceil_fixed(int64_t x)
{
    int64_t q=x/65536;return q+(x>0&&x%65536!=0);
}
static int64_t trap_edge_x(const XLineFixed *edge,int32_t y,bool ceiling)
{
    int64_t dy=(int64_t)edge->p2.y-edge->p1.y,dx=(int64_t)edge->p2.x-edge->p1.x;
    /* The caller bounds both factors to INT_MAX before multiplication. */
    int64_t numerator=((int64_t)y-edge->p1.y)*dx;
    if(dy<0){dy=-dy;numerator=-numerator;}
    int64_t q=numerator/dy,r=numerator%dy;
    if(ceiling&&r>0)++q;if(!ceiling&&r<0)--q;
    q+=edge->p1.x;
    return q;
}
static bool trap_bounds(const XTrapezoid *trap,unsigned width,unsigned height,struct gv_box *box)
{
    if(trap->top>=trap->bottom||trap->left.p1.y==trap->left.p2.y||trap->right.p1.y==trap->right.p2.y)return false;
    int64_t l1=trap_edge_x(&trap->left,trap->top,false),l2=trap_edge_x(&trap->left,trap->bottom,false);
    int64_t r1=trap_edge_x(&trap->right,trap->top,true),r2=trap_edge_x(&trap->right,trap->bottom,true);
    int64_t left=render_floor_fixed(l1<l2 ? l1:l2),right=render_ceil_fixed(r1>r2 ? r1:r2);
    int64_t top=render_floor_fixed(trap->top),bottom=render_ceil_fixed(trap->bottom);
    if(left<0)left=0;if(top<0)top=0;if(right>width)right=width;if(bottom>height)bottom=height;
    if(right<=left||bottom<=top)return false;
    *box=(struct gv_box){left,top,right,bottom};return true;
}
/* Pixman's fixed edge stepper uses signed 32-bit differences. Bound these
 * before entering it; a rejected oversized geometry cannot corrupt a scene. */
static bool trap_edge_safe(const XLineFixed *edge,const XTrapezoid *trap,const struct gv_box *box)
{
    int64_t dx=(int64_t)edge->p2.x-edge->p1.x,dy=(int64_t)edge->p2.y-edge->p1.y;
    if(dx<-INT_MAX||dx>INT_MAX||dy<-INT_MAX||dy>INT_MAX)return false;
    const XPointFixed points[]={edge->p1,edge->p2};
    for(unsigned i=0;i<2;++i){
        int64_t x=(int64_t)points[i].x-(int64_t)box->x1*65536;
        int64_t y=(int64_t)points[i].y-(int64_t)box->y1*65536;
        int64_t top=(int64_t)trap->top-points[i].y,bottom=(int64_t)trap->bottom-points[i].y;
        if(x<INT_MIN||x>INT_MAX||y<INT_MIN||y>INT_MAX||top<-INT_MAX||top>INT_MAX||bottom<-INT_MAX||bottom>INT_MAX)return false;
    }
    return true;
}
static pixman_image_t *trap_mask(int format,const struct gv_box *box,size_t budget,unsigned char **bits)
{
    unsigned depth=format==PictStandardA1 ? 1:format==PictStandardA4 ? 4:8;
    unsigned width=box->x2-box->x1,height=box->y2-box->y1,stride=(width*depth+31)/32*4;
    size_t bytes=(size_t)stride*height;
    *bits=bytes<=GV_DIRECT_TRANSFER_LIMIT-budget ? calloc(1,bytes):NULL;
    if(!*bits)return NULL;
    return render_api.image_create_bits(render_pixel_formats[format],width,height,(uint32_t *)*bits,stride);
}
void XRenderCompositeTrapezoids(Display *display,int operation,Picture source,Picture destination,
                                const XRenderPictFormat *mask_format,int sx,int sy,const XTrapezoid *traps,int count)
{
    RENDER_REQUEST(display,X_RenderTrapezoids,false);
    unsigned op=(uint8_t)operation;
    if(!valid_render_op(op)){gv_direct_xerror(display,GV_RENDER_ERROR+BadPictOp,op);return;}
    struct render_picture *src=find_picture(source),*dst=find_picture(destination);
    if(!src||!dst){gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,!src ? source:destination);return;}
    int format=mask_format ? render_format(mask_format->id):-1;
    if(mask_format&&format<0){gv_direct_xerror(display,GV_RENDER_ERROR+BadPictFormat,mask_format->id);return;}
    /* Like fbShapes, derive polygon coverage from the format's alpha width. */
    if(format!=PictStandardA1&&format!=PictStandardA4)format=mask_format ? PictStandardA8:
        dst->attributes.poly_edge==PolyEdgeSharp ? PictStandardA1:PictStandardA8;
    if(count<0||(count&&!traps)){gv_direct_xerror(display,BadValue,0);return;}
    if(count>GV_REGION_LIMIT){gv_direct_xerror(display,BadAlloc,0);return;}if(!count)return;
    struct render_snapshot s={0},d={0};size_t budget=(size_t)count*sizeof(struct gv_box);
    struct gv_box *boxes=calloc(count,sizeof(*boxes));
    bool ok=boxes&&open_picture_snapshot(display,src,&s,false,false,&budget)&&open_picture_snapshot(display,dst,&d,true,false,&budget);
    struct gv_box bounds={INT_MAX,INT_MAX,0,0};uint64_t work=0;
    for(int i=0;i<count&&ok;++i){
        const XTrapezoid *trap=&traps[i];
        if(trap->top>=trap->bottom||trap->left.p1.y==trap->left.p2.y||trap->right.p1.y==trap->right.p2.y)continue;
        const struct gv_box origin={0};
        if(!trap_edge_safe(&trap->left,trap,&origin)||!trap_edge_safe(&trap->right,trap,&origin)){ok=false;break;}
        if(!trap_bounds(&traps[i],d.scene.width,d.scene.height,&boxes[i]))continue;
        const struct gv_box *b=&boxes[i];work+=(uint64_t)(b->x2-b->x1)*(b->y2-b->y1);
        if(work>GV_DIRECT_TRANSFER_LIMIT/4){ok=false;break;}
        if(b->x1<bounds.x1)bounds.x1=b->x1;if(b->y1<bounds.y1)bounds.y1=b->y1;
        if(b->x2>bounds.x2)bounds.x2=b->x2;if(b->y2>bounds.y2)bounds.y2=b->y2;
    }
    for(int i=0;i<count&&ok;++i)if(boxes[i].x2>boxes[i].x1&&boxes[i].y2>boxes[i].y1){
        const struct gv_box *b=mask_format ? &bounds:&boxes[i];
        if(!trap_edge_safe(&traps[i].left,&traps[i],b)||!trap_edge_safe(&traps[i].right,&traps[i],b))ok=false;
    }
    int source_x=(int16_t)sx-render_floor_fixed(traps[0].left.p1.x);
    int source_y=(int16_t)sy-render_floor_fixed(traps[0].left.p1.y);
    pixman_image_t *mask=NULL;unsigned char *bits=NULL;
    if(ok&&work&&mask_format){mask=trap_mask(format,&bounds,budget,&bits);ok=mask!=NULL;}
    for(int i=0;i<count&&ok;++i){
        const struct gv_box *b=mask_format ? &bounds:&boxes[i];
        if(boxes[i].x2<=boxes[i].x1||boxes[i].y2<=boxes[i].y1)continue;
        if(!mask_format){mask=trap_mask(format,b,budget,&bits);ok=mask!=NULL;if(!ok)break;}
        pixman_trapezoid_t trap;memcpy(&trap,&traps[i],sizeof(trap));
        render_api.rasterize_trapezoid(mask,&trap,-b->x1,-b->y1);
        if(!mask_format){
            render_api.image_composite32(op,s.image,mask,d.image,source_x+b->x1,source_y+b->y1,0,0,
                b->x1,b->y1,b->x2-b->x1,b->y2-b->y1);
            render_api.image_unref(mask);mask=NULL;free(bits);bits=NULL;
        }
    }
    if(ok&&mask_format&&work)render_api.image_composite32(op,s.image,mask,d.image,source_x+bounds.x1,source_y+bounds.y1,
        0,0,bounds.x1,bounds.y1,bounds.x2-bounds.x1,bounds.y2-bounds.y1);
    if(ok&&work)ok=commit_picture_snapshot(display,&d);
    if(mask)render_api.image_unref(mask);free(bits);free(boxes);close_picture_snapshot(&d);close_picture_snapshot(&s);
    if(!ok)gv_direct_xerror(display,BadAlloc,0);
}
