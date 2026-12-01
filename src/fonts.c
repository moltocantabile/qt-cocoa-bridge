/* Core X fonts backed by the workspace's FreeType and bundled DejaVu faces. */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <dlfcn.h>
#include <fnmatch.h>
#include <limits.h>
#include <locale.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "guest.h"

#define FT_API(X) X(Init_FreeType) X(New_Face) X(New_Memory_Face) X(Select_Size) X(Set_Charmap) X(Set_Pixel_Sizes) X(Load_Char) X(Done_Face) X(Get_Char_Index)
#include "cursor-font.inc"
struct freetype_api {
#define DECLARE(name) __typeof__(FT_##name) *name;
    FT_API(DECLARE)
#undef DECLARE
};
static struct freetype_api ft;
static FT_Library library;
static pthread_once_t font_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t font_lock = PTHREAD_MUTEX_INITIALIZER;
struct local_font {
    Font id;
    unsigned references;
    bool deleted;
    FT_Face face;
    XFontStruct metrics;
    char *name;
    struct local_font *next;
};
static struct local_font *fonts;
static const char font_path[] = "/usr/share/fonts/truetype/dejavu";
static const char *const font_names[] = {
    "fixed", "variable",
    "-misc-dejavu sans-medium-r-normal--13-130-75-75-p-0-iso8859-1",
    "-misc-dejavu sans-bold-r-normal--13-130-75-75-p-0-iso8859-1",
    "-misc-dejavu sans mono-medium-r-normal--13-130-75-75-m-0-iso8859-1",
    "-misc-dejavu sans mono-bold-r-normal--13-130-75-75-m-0-iso8859-1",
    "-misc-dejavu serif-medium-r-normal--13-130-75-75-p-0-iso8859-1",
    "-misc-dejavu serif-bold-r-normal--13-130-75-75-p-0-iso8859-1",
    "cursor",
};

static void initialize_fonts(void)
{
    void *module = dlopen("libfreetype.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!module)
        return;
#define RESOLVE(name) ft.name = dlsym(module, "FT_" #name); if (!ft.name) return;
    FT_API(RESOLVE)
#undef RESOLVE
    if (ft.Init_FreeType(&library))
        library = NULL;
}

static struct local_font *find_font(Font id)
{
    for (struct local_font *font = fonts; font; font = font->next)
        if (font->id == id)
            return font;
    return NULL;
}

static XCharStruct char_metrics(FT_Face face)
{
    FT_GlyphSlot glyph = face->glyph;
    return (XCharStruct){.lbearing = glyph->bitmap_left,
        .rbearing = glyph->bitmap_left + (int)glyph->bitmap.width,
        .width = glyph->advance.x / 64, .ascent = glyph->bitmap_top,
        .descent = (int)glyph->bitmap.rows - glyph->bitmap_top};
}

static XFontStruct *copy_metrics(const XFontStruct *source)
{
    XFontStruct *copy = malloc(sizeof(*copy));
    if (!copy)
        return NULL;
    *copy = *source;
    copy->per_char = malloc(256 * sizeof(*copy->per_char));
    copy->properties = source->n_properties ? malloc((size_t)source->n_properties * sizeof(*copy->properties)) : NULL;
    if (!copy->per_char || (source->n_properties && !copy->properties)) {
        free(copy->per_char); free(copy->properties); free(copy); return NULL;
    }
    memcpy(copy->per_char, source->per_char, 256 * sizeof(*copy->per_char));
    if (source->n_properties)
        memcpy(copy->properties, source->properties, (size_t)source->n_properties * sizeof(*copy->properties));
    return copy;
}

char **XListFonts(Display *display, const char *pattern, int maximum, int *count)
{
    GV_XREQUEST(display,X_ListFonts,true);
    (void)display;
    if (count) *count = 0;
    if (!count || !pattern || maximum <= 0)
        return NULL;
    char **names = calloc(sizeof(font_names) / sizeof(*font_names) + 1, sizeof(*names));
    if (!names)
        return NULL;
    for (unsigned i = 0; i < sizeof(font_names) / sizeof(*font_names) && *count < maximum; ++i) {
        if (!fnmatch(pattern, font_names[i], 0)) {
            names[*count] = strdup(font_names[i]);
            if (!names[*count]) { XFreeFontNames(names); *count = 0; return NULL; }
            ++*count;
        }
    }
    if (!*count) { free(names); return NULL; }
    return names;
}

int XFreeFontNames(char **names)
{
    if (names) {
        for (char **name = names; *name; ++name) free(*name);
        free(names);
    }
    return 1;
}

Font XLoadFont(Display *display, const char *pattern)
{
    GV_XREQUEST(display,X_OpenFont,false);
    if (!pattern)
        return None;
    pthread_once(&font_once, initialize_fonts);
    if (!library)
        return None;
    const char *name = NULL;
    for (unsigned i = 0; i < sizeof(font_names) / sizeof(*font_names); ++i)
        if (!fnmatch(pattern, font_names[i], 0)) { name = font_names[i]; break; }
    char *requested = strdup(pattern);
    if (!requested)
        return None;
    char *parts[16] = {0}; unsigned part_count = 1; parts[0] = requested;
    for (char *p = requested; *p && part_count < 16; ++p)
        if (*p == '-') { *p = 0; parts[part_count++] = p + 1; }
    const char *family = part_count > 2 ? parts[2] : pattern;
    bool mono = !strcasecmp(family, "fixed") || strstr(family, "mono") || !strcasecmp(family, "courier");
    bool serif = strstr(family, "serif") || !strcasecmp(family, "times");
    bool sans = strstr(family, "sans") || !strcasecmp(family, "helvetica") || !strcasecmp(family, "variable");
    if (!name && !mono && !serif && !sans) { free(requested); return None; }
    if (name) {
        mono = !strcmp(name, "fixed") || strstr(name, "mono");
        serif = strstr(name, "serif") != NULL;
    }
    bool bold = (part_count > 3 && !strcasecmp(parts[3], "bold")) || (name && strstr(name, "-bold-"));
    int pixels = part_count > 7 ? atoi(parts[7]) : 13;
    if (pixels <= 0) pixels = 13;
    if (pixels > 256) { free(requested); return None; }
    char path[256];
    snprintf(path, sizeof(path), "%s/DejaVu%s%s.ttf", font_path,
             mono ? "SansMono" : serif ? "Serif" : "Sans", bold ? "-Bold" : "");
    struct local_font *font = calloc(1, sizeof(*font));
    if (!font) { free(requested); return None; }
    pthread_mutex_lock(&font_lock);
    bool cursor=name&&!strcmp(name,"cursor");
    bool loaded=cursor ? !ft.New_Memory_Face(library,cursor_font,sizeof(cursor_font),0,&font->face)&&!ft.Select_Size(font->face,0) :
        !ft.New_Face(library, path, 0, &font->face) && !ft.Set_Pixel_Sizes(font->face, 0, pixels);
    if(loaded&&cursor)loaded=font->face->num_charmaps>0&&!ft.Set_Charmap(font->face,font->face->charmaps[0]);
    if (loaded) {
        font->name = strdup(name ? name : pattern);
        font->metrics.per_char = calloc(256, sizeof(XCharStruct));
        font->metrics.properties = calloc(1, sizeof(XFontProp));
        loaded = font->name && font->metrics.per_char && font->metrics.properties;
    }
    bool exhausted=loaded&&!(font->id=gv_direct_alloc_id(display));
    if(exhausted)loaded=false;
    if (!loaded) {
        if (font->face) ft.Done_Face(font->face);
        free(font->name); free(font->metrics.per_char); free(font->metrics.properties); free(font);
        pthread_mutex_unlock(&font_lock); free(requested);
        return exhausted ? gv_direct_xerror(display,BadAlloc,0):None;
    }
    font->references = 1;
    font->metrics.fid = font->id;
    font->metrics.direction = FontLeftToRight;
    font->metrics.min_char_or_byte2 = 0; font->metrics.max_char_or_byte2 = cursor ? 153:255;
    font->metrics.default_char = cursor ? 0:'?'; font->metrics.all_chars_exist = cursor;
    font->metrics.ascent = (font->face->size->metrics.ascender + 63) / 64;
    font->metrics.descent = (-font->face->size->metrics.descender + 63) / 64;
    font->metrics.min_bounds = (XCharStruct){.lbearing=SHRT_MAX,.rbearing=SHRT_MAX,.width=SHRT_MAX,.ascent=SHRT_MAX,.descent=SHRT_MAX};
    font->metrics.max_bounds = (XCharStruct){.lbearing=SHRT_MIN,.rbearing=SHRT_MIN,.width=SHRT_MIN,.ascent=SHRT_MIN,.descent=SHRT_MIN};
    for (unsigned c = 0; c < 256; ++c) {
        if (!ft.Get_Char_Index(font->face, c) || ft.Load_Char(font->face, c, FT_LOAD_RENDER | FT_LOAD_TARGET_MONO))
            continue;
        XCharStruct metric = char_metrics(font->face);
        font->metrics.per_char[c] = metric;
#define BOUNDS(field) if (metric.field < font->metrics.min_bounds.field) font->metrics.min_bounds.field = metric.field; \
                      if (metric.field > font->metrics.max_bounds.field) font->metrics.max_bounds.field = metric.field
        BOUNDS(lbearing); BOUNDS(rbearing); BOUNDS(width); BOUNDS(ascent); BOUNDS(descent);
#undef BOUNDS
    }
    font->metrics.n_properties = 1;
    font->metrics.properties[0] = (XFontProp){.name = XInternAtom(display, "FONT", False),
                                            .card32 = XInternAtom(display, font->name, False)};
    font->next = fonts; fonts = font;
    Font id = font->id;
    pthread_mutex_unlock(&font_lock);
    free(requested);
    return id;
}

XFontStruct *XQueryFont(Display *display, XID id)
{
    GV_XREQUEST(display,X_QueryFont,true);
    id=(uint32_t)id;
    bool gc=false;Font selected=gv_direct_gc_font(display,id,&gc);
    pthread_mutex_lock(&font_lock);
    struct local_font *font = find_font(gc ? selected:id);
    bool valid=font&&(gc||!font->deleted);
    XFontStruct *result = valid ? copy_metrics(&font->metrics) : NULL;
    pthread_mutex_unlock(&font_lock);
    if(result)result->fid=id;
    else gv_direct_xerror(display,valid||gc ? BadAlloc:BadFont,id);
    return result;
}

XFontStruct *XLoadQueryFont(Display *display, const char *name)
{
    Font id = XLoadFont(display, name);
    if (!id) return NULL;
    XFontStruct *result = XQueryFont(display, id);
    if (!result) XUnloadFont(display, id);
    return result;
}

static void release_font_locked(struct local_font **link)
{
    struct local_font *font = *link;
    if (font && --font->references == 0) {
        *link = font->next; ft.Done_Face(font->face);
        free(font->name); free(font->metrics.per_char); free(font->metrics.properties); free(font);
    }
}

bool gv_direct_retain_font(Font id)
{
    pthread_mutex_lock(&font_lock);
    struct local_font *font = find_font(id);
    bool valid = font && !font->deleted && font->references < UINT_MAX;
    if (valid) ++font->references;
    pthread_mutex_unlock(&font_lock);
    return valid;
}

void gv_direct_release_font(Font id)
{
    pthread_mutex_lock(&font_lock);
    struct local_font **link = &fonts;
    while (*link && (*link)->id != id) link = &(*link)->next;
    release_font_locked(link);
    pthread_mutex_unlock(&font_lock);
}

int XUnloadFont(Display *display, Font id)
{
    GV_XREQUEST(display,X_CloseFont,false);
    (void)display;
    pthread_mutex_lock(&font_lock);
    struct local_font **link = &fonts;
    while (*link && (*link)->id != id) link = &(*link)->next;
    struct local_font *font = *link;
    bool found = font && !font->deleted;
    if (found) {
        font->deleted = true;
        release_font_locked(link);
    }
    pthread_mutex_unlock(&font_lock);
    return found;
}

int XFreeFont(Display *display, XFontStruct *font)
{
    if (!font) return 0;
    XUnloadFont(display, font->fid);
    free(font->per_char); free(font->properties); free(font);
    return 1;
}

Bool XGetFontProperty(XFontStruct *font, Atom property, unsigned long *value)
{
    if (font && value)
        for (int i = 0; i < font->n_properties; ++i)
            if (font->properties[i].name == property) { *value = font->properties[i].card32; return True; }
    return False;
}

char **XGetFontPath(Display *display, int *count)
{
    GV_XREQUEST(display,X_GetFontPath,true);
    (void)display;
    if (!count) return NULL;
    *count = 0;
    char **paths = calloc(2, sizeof(*paths));
    if (!paths) return NULL;
    paths[0] = strdup(font_path);
    if (!paths[0]) { free(paths); return NULL; }
    *count = 1; return paths;
}

int XFreeFontPath(char **paths) { return XFreeFontNames(paths); }

enum gv_font_glyph_status gv_direct_font_glyph(Font id, unsigned codepoint, struct gv_font_glyph *result)
{
    memset(result, 0, sizeof(*result));
    pthread_mutex_lock(&font_lock);
    struct local_font *font = find_font(id);
    enum gv_font_glyph_status status=GV_GLYPH_MISSING;
    if (font && ft.Get_Char_Index(font->face, codepoint)) {
        status=GV_GLYPH_FAILED;
        if(ft.Load_Char(font->face,codepoint,FT_LOAD_RENDER|FT_LOAD_TARGET_MONO))goto done;
        FT_GlyphSlot glyph = font->face->glyph;
        size_t pitch=((size_t)glyph->bitmap.width+7)/8;
        unsigned height=glyph->bitmap.rows;
        size_t source_pitch=glyph->bitmap.pitch<0 ? -(int64_t)glyph->bitmap.pitch:glyph->bitmap.pitch;
        if(height && pitch) {
            if(pitch>GV_DIRECT_TRANSFER_LIMIT/height||!glyph->bitmap.buffer||source_pitch<pitch ||
                (height>1&&source_pitch>(SIZE_MAX-pitch)/(height-1)))goto done;
            size_t extent=(height-1)*source_pitch+pitch;
            if((uintptr_t)glyph->bitmap.buffer>UINTPTR_MAX-extent)goto done;
        }
        size_t size=pitch*height;
        unsigned char *bitmap=size ? malloc(size):NULL;
        if(size&&!bitmap)goto done;
        if(pitch)
            for (unsigned y=0;y<height;++y) {
                const unsigned char *row=glyph->bitmap.buffer+
                    (glyph->bitmap.pitch<0 ? height-y-1:y)*source_pitch;
                memcpy(bitmap+y*pitch,row,pitch);
            }
        *result=(struct gv_font_glyph){.width=glyph->bitmap.width,.height=height,.pitch=pitch,
            .left=glyph->bitmap_left,.top=glyph->bitmap_top,.advance=glyph->advance.x/64,.bitmap=bitmap};
        status=GV_GLYPH_READY;
    }
done:
    pthread_mutex_unlock(&font_lock);
    return status;
}

struct local_font_set {
    XFontStruct *font;
    char *base_names, *font_name, *locale;
    XFontSetExtents extents;
};

XFontSet XCreateFontSet(Display *display, const char *base_names, char ***missing,
                        int *missing_count, char **default_string)
{
    if (missing) *missing = NULL;
    if (missing_count) *missing_count = 0;
    if (default_string) *default_string = "?";
    if (!base_names)
        return NULL;
    struct local_font_set *set = calloc(1, sizeof(*set));
    char *list = strdup(base_names);
    if (!set || !list) { free(set); free(list); return NULL; }
    char *save = NULL;
    for (char *name = strtok_r(list, ",", &save); name && !set->font; name = strtok_r(NULL, ",", &save)) {
        while (*name == ' ') ++name;
        set->font = XLoadQueryFont(display, name);
        if (set->font) set->font_name = strdup(name);
    }
    free(list);
    if (!set->font) { free(set); return NULL; }
    set->base_names = strdup(base_names);
    set->locale = strdup(setlocale(LC_CTYPE, NULL));
    if (!set->font_name || !set->base_names || !set->locale) {
        XFreeFont(display, set->font); free(set->font_name); free(set->base_names); free(set->locale); free(set); return NULL;
    }
    XFontStruct *font = set->font;
    set->extents.max_ink_extent = (XRectangle){.x=font->min_bounds.lbearing,.y=-font->max_bounds.ascent,
        .width=font->max_bounds.rbearing-font->min_bounds.lbearing,
        .height=font->max_bounds.ascent+font->max_bounds.descent};
    set->extents.max_logical_extent = (XRectangle){.x=0,.y=-font->ascent,
        .width=font->max_bounds.width,.height=font->ascent+font->descent};
    return (XFontSet)set;
}

void XFreeFontSet(Display *display, XFontSet value)
{
    struct local_font_set *set = (void *)value;
    if (!set) return;
    XFreeFont(display, set->font); free(set->base_names); free(set->font_name); free(set->locale); free(set);
}

int XFontsOfFontSet(XFontSet value, XFontStruct ***fonts_out, char ***names_out)
{
    struct local_font_set *set = (void *)value;
    if (!set || !fonts_out || !names_out) return 0;
    *fonts_out = &set->font; *names_out = &set->font_name; return 1;
}

char *XBaseFontNameListOfFontSet(XFontSet value)
{
    struct local_font_set *set = (void *)value;
    return set ? set->base_names : NULL;
}

char *XLocaleOfFontSet(XFontSet value) { struct local_font_set *set = (void *)value; return set ? set->locale : NULL; }
XFontSetExtents *XExtentsOfFontSet(XFontSet value)
{
    struct local_font_set *set = (void *)value;
    return set ? &set->extents : NULL;
}
Bool XContextDependentDrawing(XFontSet value) { (void)value; return False; }
Bool XDirectionalDependentDrawing(XFontSet value) { (void)value; return False; }
Bool XContextualDrawing(XFontSet value) { (void)value; return False; }

/* Public resource ownership is separate from references held by GCs/cursors. */
bool gv_direct_fonts_resource(XID id)
{
    pthread_mutex_lock(&font_lock);struct local_font *font=find_font(id);
    bool found=font&&!font->deleted;pthread_mutex_unlock(&font_lock);return found;
}
void gv_direct_drop_fonts(Display *display,struct gv_resource_range range)
{
    for(;;){
        pthread_mutex_lock(&font_lock);struct local_font *font=fonts;
        while(font&&(font->deleted||!gv_id_owned(font->id,range)))font=font->next;
        Font id=font ? font->id:None;pthread_mutex_unlock(&font_lock);
        if(!id)break;XUnloadFont(display,id);
    }
}
