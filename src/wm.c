/* Translate the Xlib window-manager helpers to local window properties. */
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "text-property.h"

void XSetWMName(Display *display, Window window, XTextProperty *text)
{
    if (text && text->nitems <= INT_MAX)
        XChangeProperty(display, window, XA_WM_NAME, text->encoding, text->format,
                        PropModeReplace, text->value, (int) text->nitems);
}

int XStoreName(Display *display, Window window, const char *name)
{
    size_t length = name ? strlen(name) : 0;
    if (length > INT_MAX)
        return 0;
    return XChangeProperty(display, window, XA_WM_NAME, XA_STRING, 8, PropModeReplace,
                           (const unsigned char *) name, (int) length);
}

void XSetWMIconName(Display *display, Window window, XTextProperty *text)
{
    if (text && text->nitems <= INT_MAX)
        XChangeProperty(display, window, XA_WM_ICON_NAME, text->encoding, text->format,
                        PropModeReplace, text->value, (int) text->nitems);
}

void XSetWMNormalHints(Display *display, Window window, XSizeHints *hints)
{
    if (!hints)
        return;
    long fields[] = {hints->flags, hints->x, hints->y, hints->width, hints->height,
                     hints->min_width, hints->min_height, hints->max_width, hints->max_height,
                     hints->width_inc, hints->height_inc, hints->min_aspect.x, hints->min_aspect.y,
                     hints->max_aspect.x, hints->max_aspect.y, hints->base_width,
                     hints->base_height, hints->win_gravity};
    XChangeProperty(display, window, XA_WM_NORMAL_HINTS, XA_WM_SIZE_HINTS, 32,
                    PropModeReplace, (const unsigned char *) fields,
                    (int) (sizeof(fields) / sizeof(*fields)));
}

int XSetWMHints(Display *display, Window window, XWMHints *hints)
{
    if (!hints)
        return 0;
    unsigned long fields[] = {(unsigned long) hints->flags, (unsigned long) hints->input,
                              (unsigned long) hints->initial_state, hints->icon_pixmap,
                              hints->icon_window, (unsigned long) hints->icon_x,
                              (unsigned long) hints->icon_y, hints->icon_mask, hints->window_group};
    return XChangeProperty(display, window, XA_WM_HINTS, XA_WM_HINTS, 32, PropModeReplace,
                           (const unsigned char *) fields, (int) (sizeof(fields) / sizeof(*fields)));
}

XWMHints *XGetWMHints(Display *display, Window window)
{
    Atom type;
    int format;
    unsigned long count, remaining;
    unsigned char *bytes;
    int status = XGetWindowProperty(display, window, XA_WM_HINTS, 0, 9, False,
                                    XA_WM_HINTS, &type, &format, &count, &remaining, &bytes);
    if (status != Success || type != XA_WM_HINTS || format != 32 || count < 8) {
        XFree(bytes);
        return NULL;
    }
    const unsigned long *fields = (const unsigned long *) bytes;
    XWMHints *hints = malloc(sizeof(*hints));
    if (hints) {
        *hints = (XWMHints){.flags = (long) fields[0], .input = (Bool) fields[1],
                            .initial_state = (int) fields[2], .icon_pixmap = fields[3],
                            .icon_window = fields[4], .icon_x = (int) fields[5],
                            .icon_y = (int) fields[6], .icon_mask = fields[7],
                            .window_group = count > 8 ? fields[8] : None};
    }
    XFree(bytes);
    return hints;
}

int XSetClassHint(Display *display, Window window, XClassHint *hint)
{
    if (!hint)
        return 0;
    const char *name = hint->res_name ? hint->res_name : "";
    const char *class_name = hint->res_class ? hint->res_class : "";
    size_t name_size = strlen(name) + 1;
    size_t class_size = strlen(class_name) + 1;
    if (name_size > INT_MAX || class_size > INT_MAX - name_size)
        return 0;
    size_t size = name_size + class_size;
    unsigned char *packed = malloc(size);
    if (!packed)
        return 0;
    memcpy(packed, name, name_size);
    memcpy(packed + name_size, class_name, class_size);
    int result = XChangeProperty(display, window, XA_WM_CLASS, XA_STRING, 8,
                                 PropModeReplace, packed, (int) size);
    free(packed);
    return result;
}

int XSetCommand(Display *display, Window window, char **argv, int argc)
{
    if (argc < 0 || (argc && !argv))
        return 0;
    size_t size = 0;
    for (int i = 0; i < argc; ++i) {
        size_t item = argv[i] ? strlen(argv[i]) + 1 : 1;
        if (item > INT_MAX - size)
            return 0;
        size += item;
    }
    unsigned char *packed = malloc(size ? size : 1);
    if (!packed)
        return 0;
    size_t offset = 0;
    for (int i = 0; i < argc; ++i) {
        const char *arg = argv[i] ? argv[i] : "";
        size_t length = strlen(arg) + 1;
        memcpy(packed + offset, arg, length);
        offset += length;
    }
    int result = XChangeProperty(display, window, XA_WM_COMMAND, XA_STRING, 8,
                                 PropModeReplace, packed, (int) size);
    free(packed);
    return result;
}

void XSetWMProperties(Display *display, Window window, XTextProperty *name,
                      XTextProperty *icon, char **argv, int argc, XSizeHints *normal,
                      XWMHints *hints, XClassHint *class_hint)
{
    if (name)
        XSetWMName(display, window, name);
    if (icon)
        XSetWMIconName(display, window, icon);
    if (argv)
        XSetCommand(display, window, argv, argc);
    if (normal)
        XSetWMNormalHints(display, window, normal);
    if (hints)
        XSetWMHints(display, window, hints);
    if (class_hint)
        XSetClassHint(display, window, class_hint);
}

Status XSetWMProtocols(Display *display, Window window, Atom *protocols, int count)
{
    return XChangeProperty(display, window, XInternAtom(display, "WM_PROTOCOLS", False),
                           XA_ATOM, 32, PropModeReplace, (const unsigned char *) protocols, count);
}

int XSetTransientForHint(Display *display, Window window, Window owner)
{
    return XChangeProperty(display, window, XA_WM_TRANSIENT_FOR, XA_WINDOW, 32,
                           PropModeReplace, (const unsigned char *) &owner, 1);
}

Status XSetWMColormapWindows(Display *display, Window window, Window *windows, int count)
{
    return XChangeProperty(display, window, XInternAtom(display, "WM_COLORMAP_WINDOWS", False),
                           XA_WINDOW, 32, PropModeReplace, (const unsigned char *) windows, count);
}

Status XGetWMColormapWindows(Display *display, Window window, Window **windows, int *count)
{
    Atom type;
    int format;
    unsigned long items, remaining;
    unsigned char *bytes;
    *windows = NULL;
    *count = 0;
    Atom property = XInternAtom(display, "WM_COLORMAP_WINDOWS", False);
    int status = XGetWindowProperty(display, window, property, 0, INT_MAX, False,
                                    XA_WINDOW, &type, &format, &items, &remaining, &bytes);
    if (status != Success || type != XA_WINDOW || format != 32 || remaining || items > INT_MAX) {
        XFree(bytes);
        return 0;
    }
    *windows = (Window *) bytes;
    *count = (int) items;
    return 1;
}

Status XGetWMNormalHints(Display *display, Window window, XSizeHints *hints, long *supplied)
{
    if (!hints || !supplied) return 0;
    Atom type = None; int format = 0; unsigned long count = 0, remaining = 0;
    unsigned char *bytes = NULL;
    int status = XGetWindowProperty(display,window,XA_WM_NORMAL_HINTS,0,18,False,
        XA_WM_SIZE_HINTS,&type,&format,&count,&remaining,&bytes);
    if (status != Success || type != XA_WM_SIZE_HINTS || format != 32 || count < 15) {
        XFree(bytes); return 0;
    }
    const unsigned long *f = (const unsigned long *)bytes;
    *supplied = USPosition|USSize|PPosition|PSize|PMinSize|PMaxSize|PResizeInc|PAspect;
    *hints = (XSizeHints){.flags=f[0],.x=(int)f[1],.y=(int)f[2],.width=(int)f[3],.height=(int)f[4],
        .min_width=(int)f[5],.min_height=(int)f[6],.max_width=(int)f[7],.max_height=(int)f[8],
        .width_inc=(int)f[9],.height_inc=(int)f[10],.min_aspect={(int)f[11],(int)f[12]},
        .max_aspect={(int)f[13],(int)f[14]}};
    if (count >= 18) {
        hints->base_width=(int)f[15]; hints->base_height=(int)f[16]; hints->win_gravity=(int)f[17];
        *supplied |= PBaseSize|PWinGravity;
    }
    hints->flags &= *supplied;
    XFree(bytes); return 1;
}
