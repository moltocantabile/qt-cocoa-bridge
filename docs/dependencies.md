# External build and runtime dependencies

The repository deliberately contains source and permitted small X.Org assets only. Supply these dependencies from a compatible distribution or your own builds:

| Input | Expected layout / use |
| --- | --- |
| Linux x86-64 SDK | `usr/include`, `usr/include/x86_64-linux-gnu`, `usr/lib/x86_64-linux-gnu`; glibc development headers/startup objects and libstdc++ matching the selected GCC headers. |
| X11 SDK | Xlib/Xlibint/Xutil/Xatom/keysymdef headers, Xext/SHAPE/Xrender headers, libX11.so.6 and libXext.so.6. The provider uses private Xlib ABI fields, so match the SDK/runtime generation. |
| FreeType/pixman | Headers at `usr/include/freetype2` and `usr/include/pixman-1`; corresponding shared libraries available in the guest sysroot. Cairo is loaded for remaining polygon paths when used. |
| Qt4 SDK | `QtCore` and `QtGui` include directories; Linux libQtCore.so.4 and libQtGui.so.4. The demo uses the standard GLX interface within a QWidget. Tested with the Qt4.8 ABI and GCC11 C++ header layout. |
| Linux runtime sysroot | Dynamic loader `/lib64/ld-linux-x86-64.so.2`, glibc, X11, font/render libraries, locale data for `C.UTF-8`, and application dependencies. This is separate from the compiler SDK. |
| Native tools | Apple clang, Cocoa/Carbon/OpenGL/CoreServices/ImageIO frameworks, Python3. |
| Linux linker | Default Docker image from `tools/Dockerfile`, or `--link-image` with compatible GNU ld/nm. |

Use your distribution's development packages (libc6-dev, libstdc++ development headers, libx11-dev, libxext-dev, libfreetype-dev and libpixman development headers) to assemble the SDK. Obtain Qt4 from an existing compatible SDK or build the official Qt4 source with the X11/raster backend. Qt4 is a legacy dependency; a current distribution's Qt5/Qt6 package cannot replace its ABI. Distribution and Qt licensing obligations apply to copies you redistribute.

The build mounts the explicitly selected SDK, Qt headers and Qt libraries read-only into an ephemeral linker container. The source/build root is writable. Directory paths with `:` or `,` are unsupported by the Docker volume syntax; use ordinary local paths. Runtime library search paths are configured separately with the launcher's `--library-path`.

Optional native cursor confinement requires the normal macOS permission for an active event tap. When unavailable the bridge reports the unsupported capture request and preserves state. Ordinary in-window pointer interaction does not require claiming global capture.
