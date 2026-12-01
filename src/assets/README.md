# Cursor font asset

`cursor.pcf.gz` is the X.Org cursor-misc bitmap font, copied from the existing
workspace font asset. It contains 154 glyphs (77 standard source/mask pairs).
Its embedded COPYRIGHT property states: `These "glyphs" are unencumbered`.

Upstream: https://gitlab.freedesktop.org/xorg/font/cursor-misc

The build embeds the decompressed font in the guest provider. FreeType reads
that memory only when a core cursor/font is requested; no X server, font server,
XQuartz installation or host font directory is used at runtime.

`Xrender.h` is the X.Org libXrender client ABI header from the existing workspace
SDK. Its complete permissive SuSE copyright/license notice is retained in the
file. It is used only at compile time by the local Render implementation and
its diagnostic; it introduces no XQuartz runtime dependency.

Upstream API: https://gitlab.freedesktop.org/xorg/lib/libxrender
