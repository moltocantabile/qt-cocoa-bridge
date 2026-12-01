/* Render 0.4 triangles/strips/fans share the picture and bounded mask paths. */
_Static_assert(sizeof(XTriangle)==sizeof(pixman_triangle_t),"triangle ABI");
static XTriangle render_triangle_at(const void *shapes,unsigned index,int kind)
{
    if(!kind)return ((const XTriangle *)shapes)[index];
    const XPointFixed *points=shapes;
    return (XTriangle){points[kind==1 ? index:0],points[index+1],points[index+2]};
}
static bool triangle_safe(const XTriangle *t,const struct gv_box *box)
{
    const XPointFixed p[]={t->p1,t->p2,t->p3};
    for(unsigned i=0;i<3;++i){
        int64_t x=(int64_t)p[i].x-(int64_t)box->x1*65536,y=(int64_t)p[i].y-(int64_t)box->y1*65536;
        if(x<INT_MIN||x>INT_MAX||y<INT_MIN||y>INT_MAX)return false;
        for(unsigned j=0;j<i;++j){int64_t dx=(int64_t)p[i].x-p[j].x,dy=(int64_t)p[i].y-p[j].y;
            if(dx<-INT_MAX||dx>INT_MAX||dy<-INT_MAX||dy>INT_MAX)return false;}
    }
    return true;
}
static void composite_triangles(Display *display,int operation,Picture source,Picture destination,
                                const XRenderPictFormat *mask_format,int sx,int sy,const void *shapes,int count,int kind)
{
    unsigned op=(uint8_t)operation;
    if(!valid_render_op(op)){gv_direct_xerror(display,GV_RENDER_ERROR+BadPictOp,op);return;}
    struct render_picture *src=find_picture(source),*dst=find_picture(destination);
    if(!src||!dst){gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,!src ? source:destination);return;}
    int format=mask_format ? render_format(mask_format->id):-1;
    if(mask_format&&format<0){gv_direct_xerror(display,GV_RENDER_ERROR+BadPictFormat,mask_format->id);return;}
    if(format!=PictStandardA1&&format!=PictStandardA4)format=mask_format ? PictStandardA8:
        dst->attributes.poly_edge==PolyEdgeSharp ? PictStandardA1:PictStandardA8;
    if(count<0||(count&&!shapes)){gv_direct_xerror(display,BadValue,0);return;}
    if(count>GV_REGION_LIMIT){gv_direct_xerror(display,BadAlloc,0);return;}
    if(kind)count=count>2 ? count-2:0;if(!count)return;
    struct gv_box *boxes=calloc(count,sizeof(*boxes));struct gv_box bounds={INT_MAX,INT_MAX,0,0};
    struct render_snapshot s={0},d={0};size_t budget=(size_t)count*sizeof(*boxes);uint64_t work=0;
    bool ok=boxes&&open_picture_snapshot(display,src,&s,false,false,&budget)&&open_picture_snapshot(display,dst,&d,true,false,&budget);
    for(int i=0;i<count&&ok;++i){
        XTriangle t=render_triangle_at(shapes,i,kind);const struct gv_box origin={0};
        if(!triangle_safe(&t,&origin)){ok=false;break;}
        const XPointFixed p[]={t.p1,t.p2,t.p3};int32_t l=p[0].x,r=l,top=p[0].y,bottom=top;
        for(unsigned j=1;j<3;++j){if(p[j].x<l)l=p[j].x;if(p[j].x>r)r=p[j].x;if(p[j].y<top)top=p[j].y;if(p[j].y>bottom)bottom=p[j].y;}
        struct gv_box b={render_floor_fixed(l),render_floor_fixed(top),render_ceil_fixed(r),render_ceil_fixed(bottom)};
        if(b.x1<0)b.x1=0;if(b.y1<0)b.y1=0;if(b.x2>(int)d.scene.width)b.x2=d.scene.width;if(b.y2>(int)d.scene.height)b.y2=d.scene.height;
        if(b.x2<=b.x1||b.y2<=b.y1)continue;
        work+=(uint64_t)(b.x2-b.x1)*(b.y2-b.y1);if(work>GV_DIRECT_TRANSFER_LIMIT/4){ok=false;break;}
        boxes[i]=b;if(b.x1<bounds.x1)bounds.x1=b.x1;if(b.y1<bounds.y1)bounds.y1=b.y1;
        if(b.x2>bounds.x2)bounds.x2=b.x2;if(b.y2>bounds.y2)bounds.y2=b.y2;
    }
    for(int i=0;i<count&&ok;++i)if(boxes[i].x2>boxes[i].x1&&boxes[i].y2>boxes[i].y1){
        XTriangle t=render_triangle_at(shapes,i,kind);if(!triangle_safe(&t,mask_format ? &bounds:&boxes[i]))ok=false;
    }
    XTriangle first=render_triangle_at(shapes,0,kind);
    int source_x=(int16_t)sx-render_floor_fixed(first.p1.x),source_y=(int16_t)sy-render_floor_fixed(first.p1.y);
    pixman_image_t *mask=NULL;unsigned char *bits=NULL;
    if(ok&&work&&mask_format){mask=trap_mask(format,&bounds,budget,&bits);ok=mask!=NULL;}
    for(int i=0;i<count&&ok;++i){
        if(boxes[i].x2<=boxes[i].x1||boxes[i].y2<=boxes[i].y1)continue;
        const struct gv_box *b=mask_format ? &bounds:&boxes[i];
        if(!mask_format){mask=trap_mask(format,b,budget,&bits);ok=mask!=NULL;if(!ok)break;}
        XTriangle t=render_triangle_at(shapes,i,kind);pixman_triangle_t triangle;memcpy(&triangle,&t,sizeof(t));
        render_api.add_triangles(mask,-b->x1,-b->y1,1,&triangle);
        if(!mask_format){render_api.image_composite32(op,s.image,mask,d.image,source_x+b->x1,source_y+b->y1,0,0,
            b->x1,b->y1,b->x2-b->x1,b->y2-b->y1);render_api.image_unref(mask);mask=NULL;free(bits);bits=NULL;}
    }
    if(ok&&mask_format&&work)render_api.image_composite32(op,s.image,mask,d.image,source_x+bounds.x1,source_y+bounds.y1,
        0,0,bounds.x1,bounds.y1,bounds.x2-bounds.x1,bounds.y2-bounds.y1);
    if(ok&&work)ok=commit_picture_snapshot(display,&d);
    if(mask)render_api.image_unref(mask);free(bits);free(boxes);close_picture_snapshot(&d);close_picture_snapshot(&s);
    if(!ok)gv_direct_xerror(display,BadAlloc,0);
}
void XRenderCompositeTriangles(Display *d,int op,Picture src,Picture dst,const XRenderPictFormat *format,int x,int y,const XTriangle *triangles,int count)
{
    RENDER_REQUEST(d,X_RenderTriangles,false);composite_triangles(d,op,src,dst,format,x,y,triangles,count,0);
}
void XRenderCompositeTriStrip(Display *d,int op,Picture src,Picture dst,const XRenderPictFormat *format,int x,int y,const XPointFixed *points,int count)
{
    RENDER_REQUEST(d,X_RenderTriStrip,false);composite_triangles(d,op,src,dst,format,x,y,points,count,1);
}
void XRenderCompositeTriFan(Display *d,int op,Picture src,Picture dst,const XRenderPictFormat *format,int x,int y,const XPointFixed *points,int count)
{
    RENDER_REQUEST(d,X_RenderTriFan,false);composite_triangles(d,op,src,dst,format,x,y,points,count,2);
}
