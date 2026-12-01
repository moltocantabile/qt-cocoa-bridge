/* Render glyph storage and text, sharing the picture snapshots above. */
enum { RENDER_GLYPH_LIMIT=65536,RENDER_GLYPHSET_LIMIT=4096 };
struct render_glyph {
    uint32_t id,sequence;XGlyphInfo info;unsigned stride;
    size_t cost;unsigned char *bits;pixman_image_t *image;bool removed;
};
struct render_glyphset {
    int format;unsigned references,count,capacity;
    struct render_glyph **glyphs;
};
struct render_glyph_name {GlyphSet id;struct render_glyphset *set;struct render_glyph_name *next;};
static struct render_glyph_name *glyph_names;
static unsigned glyph_name_count,render_glyph_count;
static size_t glyph_storage_bytes;
static struct render_glyph_name **glyph_name_link(GlyphSet id)
{
    struct render_glyph_name **link=&glyph_names;while(*link&&(*link)->id!=id)link=&(*link)->next;return link;
}
static struct render_glyphset *find_glyphset(Display *display,GlyphSet id)
{
    struct render_glyph_name *name=*glyph_name_link(id);
    if(!name)gv_direct_xerror(display,GV_RENDER_ERROR+BadGlyphSet,id);
    return name ? name->set:NULL;
}
static struct render_glyph *find_render_glyph(const struct render_glyphset *set,uint32_t id)
{
    unsigned lo=0,hi=set->count;
    while(lo<hi){unsigned mid=lo+(hi-lo)/2;if(set->glyphs[mid]->id<id)lo=mid+1;else hi=mid;}
    return lo<set->count&&set->glyphs[lo]->id==id&&!set->glyphs[lo]->removed ? set->glyphs[lo]:NULL;
}
static GlyphSet name_glyphset(Display *display,struct render_glyphset *set)
{
    if(glyph_name_count>=RENDER_GLYPHSET_LIMIT||set->references==UINT_MAX)
        return gv_direct_xerror(display,BadAlloc,0);
    struct render_glyph_name *name=malloc(sizeof(*name));if(!name)return gv_direct_xerror(display,BadAlloc,0);
    GlyphSet id=gv_direct_alloc_id(display);if(!id){free(name);return gv_direct_xerror(display,BadAlloc,0);}
    *name=(struct render_glyph_name){id,set,glyph_names};glyph_names=name;
    ++glyph_name_count;++set->references;return name->id;
}
GlyphSet XRenderCreateGlyphSet(Display *display,const XRenderPictFormat *format)
{
    RENDER_REQUEST(display,X_RenderCreateGlyphSet,false);
    int index=format ? render_format(format->id):-1;
    if(index<0)return gv_direct_xerror(display,GV_RENDER_ERROR+BadPictFormat,format ? format->id:0);
    pthread_once(&render_once,load_render);if(!render_ready)return gv_direct_xerror(display,BadAlloc,0);
    struct render_glyphset *set=calloc(1,sizeof(*set));if(!set)return gv_direct_xerror(display,BadAlloc,0);
    set->format=index;GlyphSet result=name_glyphset(display,set);if(!result)free(set);return result;
}
GlyphSet XRenderReferenceGlyphSet(Display *display,GlyphSet existing)
{
    RENDER_REQUEST(display,X_RenderReferenceGlyphSet,false);
    struct render_glyphset *set=find_glyphset(display,existing);return set ? name_glyphset(display,set):None;
}
static void free_render_glyph(struct render_glyph *glyph)
{
    if(!glyph)return;if(glyph->image)render_api.image_unref(glyph->image);free(glyph->bits);free(glyph);
}
void XRenderFreeGlyphSet(Display *display,GlyphSet id)
{
    RENDER_REQUEST(display,X_RenderFreeGlyphSet,false);
    struct render_glyph_name **link=glyph_name_link(id),*name=*link;
    if(!name){gv_direct_xerror(display,GV_RENDER_ERROR+BadGlyphSet,id);return;}
    *link=name->next;--glyph_name_count;struct render_glyphset *set=name->set;free(name);
    if(--set->references)return;
    for(unsigned i=0;i<set->count;++i){glyph_storage_bytes-=set->glyphs[i]->cost;free_render_glyph(set->glyphs[i]);}
    glyph_storage_bytes-=(size_t)set->capacity*sizeof(*set->glyphs);render_glyph_count-=set->count;
    free(set->glyphs);free(set);
}
static int compare_render_glyphs(const void *a,const void *b)
{
    const struct render_glyph *x=*(const struct render_glyph **)a,*y=*(const struct render_glyph **)b;
    if(x->id!=y->id)return (x->id>y->id)-(x->id<y->id);
    return (x->sequence>y->sequence)-(x->sequence<y->sequence);
}
void XRenderAddGlyphs(Display *display,GlyphSet id,const Glyph *ids,const XGlyphInfo *info,int count,const char *images,int image_bytes)
{
    RENDER_REQUEST(display,X_RenderAddGlyphs,false);
    struct render_glyphset *set=find_glyphset(display,id);if(!set)return;
    if(count<0||image_bytes<0||(count&&(!ids||!info))||(image_bytes&&!images)){gv_direct_xerror(display,BadValue,0);return;}
    if(count>RENDER_GLYPH_LIMIT){gv_direct_xerror(display,BadAlloc,0);return;}
    unsigned depth=render_formats[set->format].depth,bpp=depth>=24 ? 32:depth==1 ? 1:8;
    size_t expected=0,reservation=(size_t)count*sizeof(struct render_glyph *);
    for(int i=0;i<count;++i){
        size_t stride=((size_t)info[i].width*bpp+31)/32*4;
        expected+=stride*info[i].height;
        /* Include packed data, object and a conservative pixman image allowance. */
        reservation+=((size_t)info[i].width*(depth>=24 ? 32:depth)+31)/32*4*info[i].height+sizeof(struct render_glyph)+256;
        if(expected>GV_DIRECT_TRANSFER_LIMIT||reservation>GV_DIRECT_TRANSFER_LIMIT){gv_direct_xerror(display,BadAlloc,0);return;}
    }
    /* Protocol images are individually padded to 32 bits; never read beyond
     * the caller's declared bytes merely to mimic libXrender's padding read. */
    if(expected!=(size_t)image_bytes){gv_direct_xerror(display,BadLength,0);return;}
    if(!count)return;
    size_t table_max=(size_t)(set->count+count)*sizeof(struct render_glyph *);
    if(reservation+table_max>GV_DIRECT_TRANSFER_LIMIT-glyph_storage_bytes){gv_direct_xerror(display,BadAlloc,0);return;}
    struct render_glyph **added=calloc(count,sizeof(*added));if(!added){gv_direct_xerror(display,BadAlloc,0);return;}
    size_t offset=0;bool ok=true;
    for(int i=0;i<count;++i){
        struct render_glyph *g=calloc(1,sizeof(*g));added[i]=g;if(!g){ok=false;break;}
        *g=(struct render_glyph){.id=(uint32_t)ids[i],.sequence=i,.info=info[i]};
        g->stride=((unsigned)g->info.width*(depth>=24 ? 32:depth)+31)/32*4;
        size_t bytes=(size_t)g->stride*g->info.height;g->cost=bytes+sizeof(*g)+256;
        unsigned wire_stride=((unsigned)g->info.width*bpp+31)/32*4;
        if(bytes){
            g->bits=calloc(1,bytes);if(!g->bits){ok=false;break;}
            for(unsigned y=0;y<g->info.height;++y){
                const unsigned char *src=(const unsigned char *)images+offset+(size_t)y*wire_stride;
                unsigned char *dst=g->bits+(size_t)y*g->stride;
                if(depth==4){for(unsigned x=0;x<g->info.width;++x)dst[x/2]|=(src[x]&15)<<((x%2)*4);}
                else memcpy(dst,src,g->stride);
            }
            g->image=render_api.image_create_bits(render_pixel_formats[set->format],g->info.width,g->info.height,(uint32_t *)g->bits,g->stride);
            if(!g->image){ok=false;break;}
            render_api.image_set_component_alpha(g->image,depth>=24);
        }
        offset+=(size_t)wire_stride*g->info.height;
    }
    if(!ok){for(int i=0;i<count;++i)free_render_glyph(added[i]);free(added);gv_direct_xerror(display,BadAlloc,0);return;}
    qsort(added,count,sizeof(*added),compare_render_glyphs);
    unsigned unique=0;
    for(int i=0;i<count;++i){
        if(unique&&added[unique-1]->id==added[i]->id)free_render_glyph(added[--unique]);
        added[unique++]=added[i];
    }
    unsigned replacements=0;
    for(unsigned i=0;i<unique;++i)if(find_render_glyph(set,added[i]->id))++replacements;
    unsigned final_count=set->count+unique-replacements;
    if(render_glyph_count+unique-replacements>RENDER_GLYPH_LIMIT)ok=false;
    struct render_glyph **merged=ok ? malloc((size_t)final_count*sizeof(*merged)):NULL;
    if(!merged){for(unsigned i=0;i<unique;++i)free_render_glyph(added[i]);free(added);gv_direct_xerror(display,BadAlloc,0);return;}
    unsigned old=0,next=0,out=0;
    while(old<set->count||next<unique){
        if(next==unique||(old<set->count&&set->glyphs[old]->id<added[next]->id))merged[out++]=set->glyphs[old++];
        else{
            if(old<set->count&&set->glyphs[old]->id==added[next]->id){
                glyph_storage_bytes-=set->glyphs[old]->cost;free_render_glyph(set->glyphs[old++]);
            }
            glyph_storage_bytes+=added[next]->cost;merged[out++]=added[next++];
        }
    }
    glyph_storage_bytes-=(size_t)set->capacity*sizeof(*set->glyphs);
    glyph_storage_bytes+=(size_t)final_count*sizeof(*merged);render_glyph_count+=unique-replacements;
    free(set->glyphs);free(added);set->glyphs=merged;set->count=set->capacity=final_count;
}
void XRenderFreeGlyphs(Display *display,GlyphSet id,const Glyph *ids,int count)
{
    RENDER_REQUEST(display,X_RenderFreeGlyphs,false);
    struct render_glyphset *set=find_glyphset(display,id);if(!set)return;
    if(count<0||(count&&!ids)){gv_direct_xerror(display,BadValue,0);return;}
    if(count>RENDER_GLYPH_LIMIT){gv_direct_xerror(display,BadAlloc,0);return;}
    for(int i=0;i<count;++i){struct render_glyph *g=find_render_glyph(set,(uint32_t)ids[i]);
        if(!g){gv_direct_xerror(display,GV_RENDER_ERROR+BadGlyph,(uint32_t)ids[i]);break;}g->removed=true;}
    unsigned kept=0;
    for(unsigned i=0;i<set->count;++i){struct render_glyph *g=set->glyphs[i];
        if(g->removed){glyph_storage_bytes-=g->cost;--render_glyph_count;free_render_glyph(g);}else set->glyphs[kept++]=g;}
    set->count=kept;
    if(!kept){glyph_storage_bytes-=(size_t)set->capacity*sizeof(*set->glyphs);free(set->glyphs);set->glyphs=NULL;set->capacity=0;}
}
struct render_positioned_glyph {struct render_glyph *glyph;int x,y;};
/* All three public element structs have identical fields except pointer type.
 * memcpy avoids aliasing the caller's struct through a different element type. */
_Static_assert(sizeof(XGlyphElt8)==sizeof(XGlyphElt32)&&sizeof(XGlyphElt16)==sizeof(XGlyphElt32),"glyph element ABI");
static void render_text(Display *display,int operation,Picture source,Picture destination,const XRenderPictFormat *mask_format,
                        int sx,int sy,const void *elements,int count,unsigned char_bytes)
{
    if(!count)return;
    RENDER_REQUEST(display,X_RenderCompositeGlyphs8+(char_bytes==1 ? 0:char_bytes==2 ? 1:2),false);
    unsigned op=(uint8_t)operation;
    if(!valid_render_op(op)){gv_direct_xerror(display,GV_RENDER_ERROR+BadPictOp,op);return;}
    struct render_picture *src=find_picture(source),*dst=find_picture(destination);
    if(!src||!dst){gv_direct_xerror(display,GV_RENDER_ERROR+BadPicture,!src ? source:destination);return;}
    int format=mask_format ? render_format(mask_format->id):-1;
    if(mask_format&&format<0){gv_direct_xerror(display,GV_RENDER_ERROR+BadPictFormat,mask_format->id);return;}
    if(count<0||!elements){gv_direct_xerror(display,BadValue,0);return;}
    if(count>RENDER_GLYPH_LIMIT){gv_direct_xerror(display,BadAlloc,0);return;}
    unsigned total=0;
    for(int i=0;i<count;++i){XGlyphElt32 elt;memcpy(&elt,(const char *)elements+(size_t)i*sizeof(elt),sizeof(elt));
        if(elt.nchars<0||(elt.nchars&&!elt.chars)){gv_direct_xerror(display,BadValue,0);return;}
        if((unsigned)elt.nchars>RENDER_GLYPH_LIMIT-total){gv_direct_xerror(display,BadAlloc,0);return;}total+=elt.nchars;
        if(!find_glyphset(display,elt.glyphset))return;
    }
    if(!total)return;
    struct render_positioned_glyph *list=malloc((size_t)total*sizeof(*list));if(!list){gv_direct_xerror(display,BadAlloc,0);return;}
    unsigned used=0;int64_t x=0,y=0;int origin_x=0,origin_y=0;bool started=false,ok=true;
    int64_t left=INT_MAX,top=INT_MAX,right=INT_MIN,bottom=INT_MIN;
    for(int i=0;i<count&&ok;++i){XGlyphElt32 elt;memcpy(&elt,(const char *)elements+(size_t)i*sizeof(elt),sizeof(elt));
        if(!elt.nchars)continue;
        x+=(int16_t)elt.xOff;y+=(int16_t)elt.yOff;
        if(!started){origin_x=x;origin_y=y;started=true;}
        struct render_glyphset *set=(*glyph_name_link(elt.glyphset))->set;
        for(int k=0;k<elt.nchars;++k){uint32_t id=0;memcpy(&id,(const char *)elt.chars+(size_t)k*char_bytes,char_bytes);
            struct render_glyph *g=find_render_glyph(set,id);
            /* Xorg ignores absent glyphs without advancing the origin. */
            if(!g)continue;
            int64_t gx=x-g->info.x,gy=y-g->info.y;
            if(gx<INT_MIN||gy<INT_MIN||gx+g->info.width>INT_MAX||gy+g->info.height>INT_MAX){ok=false;break;}
            if(g->image){list[used++]=(struct render_positioned_glyph){g,gx,gy};
                if(gx<left)left=gx;if(gy<top)top=gy;
                if(gx+g->info.width>right)right=gx+g->info.width;if(gy+g->info.height>bottom)bottom=gy+g->info.height;}
            x+=g->info.xOff;y+=g->info.yOff;
        }
    }
    if(!ok){free(list);gv_direct_xerror(display,BadValue,0);return;}
    if(!used){free(list);return;}
    struct render_snapshot s={0},d={0};size_t budget=(size_t)total*sizeof(*list);
    ok=open_picture_snapshot(display,src,&s,false,false,&budget)&&open_picture_snapshot(display,dst,&d,true,false,&budget);
    pixman_image_t *mask=NULL;unsigned char *mask_bits=NULL;
    if(ok){if(left<0)left=0;if(top<0)top=0;if(right>d.scene.width)right=d.scene.width;if(bottom>d.scene.height)bottom=d.scene.height;}
    if(ok&&right>left&&bottom>top){
        if(mask_format){
            unsigned depth=render_formats[format].depth,w=right-left,h=bottom-top;
            unsigned stride=(w*(depth>=24 ? 32:depth)+31)/32*4;size_t bytes=(size_t)stride*h;
            if(bytes>GV_DIRECT_TRANSFER_LIMIT-budget)ok=false;
            else{mask_bits=calloc(1,bytes);mask=mask_bits ? render_api.image_create_bits(render_pixel_formats[format],w,h,(uint32_t *)mask_bits,stride):NULL;ok=mask!=NULL;}
            if(ok)render_api.image_set_component_alpha(mask,depth>=24);
        }
        uint64_t work=0;
        for(unsigned i=0;i<used&&ok;++i){
            struct render_positioned_glyph *p=&list[i];
            int64_t l=p->x<left ? left:p->x,t=p->y<top ? top:p->y;
            int64_t r=(int64_t)p->x+p->glyph->info.width,b=(int64_t)p->y+p->glyph->info.height;
            if(r>right)r=right;if(b>bottom)b=bottom;if(r<=l||b<=t)continue;
            work+=(r-l)*(b-t);if(work>GV_DIRECT_TRANSFER_LIMIT/4){ok=false;break;}
            if(mask)render_api.image_composite32(PIXMAN_OP_ADD,p->glyph->image,NULL,mask,l-p->x,t-p->y,0,0,l-left,t-top,r-l,b-t);
            else render_api.image_composite32(op,s.image,p->glyph->image,d.image,(int16_t)sx+l-origin_x,(int16_t)sy+t-origin_y,
                l-p->x,t-p->y,l,t,r-l,b-t);
        }
        if(ok&&mask)render_api.image_composite32(op,s.image,mask,d.image,(int16_t)sx+left-origin_x,(int16_t)sy+top-origin_y,
            0,0,left,top,right-left,bottom-top);
        if(ok)ok=commit_picture_snapshot(display,&d);
    }
    if(mask)render_api.image_unref(mask);free(mask_bits);free(list);close_picture_snapshot(&d);close_picture_snapshot(&s);
    if(!ok)gv_direct_xerror(display,BadAlloc,0);
}
#define RENDER_TEXT(BITS,CTYPE) \
void XRenderCompositeText##BITS(Display *d,int op,Picture src,Picture dst,const XRenderPictFormat *f,int sx,int sy,int dx,int dy,const XGlyphElt##BITS *elts,int n) \
{(void)dx;(void)dy;render_text(d,op,src,dst,f,sx,sy,elts,n,BITS/8);} \
void XRenderCompositeString##BITS(Display *d,int op,Picture src,Picture dst,const XRenderPictFormat *f,GlyphSet set,int sx,int sy,int dx,int dy,const CTYPE *chars,int n) \
{XGlyphElt##BITS elt={set,chars,n,dx,dy};render_text(d,op,src,dst,f,sx,sy,&elt,n ? 1:0,BITS/8);}
/* libXrender's Text APIs take positioning from elts, ignoring dx/dy. String
 * APIs encode those parameters as the first element's offset. */
RENDER_TEXT(8,char)
RENDER_TEXT(16,unsigned short)
RENDER_TEXT(32,unsigned int)
#undef RENDER_TEXT
