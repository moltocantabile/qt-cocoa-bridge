# Qt Cocoa Bridge

A native macOS display bridge for Linux x86-64 Xlib/Qt4 applications running through [elfuse-macos](https://github.com/moltocantabile/elfuse-macos). A guest-side shared library implements X11 drawing, window/input state, GLX and legacy OpenGL, and a native arm64 Cocoa host renders and manages independent macOS windows over a private local Unix socket.

The bridge includes native menu-bar integration, Unicode composition, clipboard exchange, cursor handling, raster/font/Render paths, offscreen GL resources and bounded transfer/recovery logic. The original application continues running its own widgets and event loop. XQuartz and remote-display software are not required.

This is an extraction of the working Qt4 frontend. Its tested ABI is Linux x86-64 Qt4.8/Xlib plus macOS Cocoa/legacy OpenGL. It is not a Qt5/Qt6 platform plugin or a general X server. New applications should be validated against their own libraries and used APIs. Unsupported external extensions retain explicit capability negotiation.

## Layout

- `src/`: guest display provider, native Cocoa host, Qt widget/menu companion, protocol and drawing engines.
- `tools/`: configurable build, code generation and session launcher.
- `examples/qt4-demo.cpp`: an application-independent text/menu/clipboard/OpenGL example.
- `adapters/gaussview/`: optional original application compatibility helpers, separated from the default build.
- `docs/`: architecture, dependencies and validation.

## Dependencies and build

Use Apple Silicon macOS with Xcode Command Line Tools, Python3 and Docker for Linux linking. Supply a Linux x86-64 SDK containing glibc/GCC C++ headers, Xlib/Xext headers, FreeType, pixman and the corresponding libraries; also supply matching Qt4 headers and runtime libraries. SDK contents, Qt libraries, Apple fonts and application binaries are external dependencies. See [docs/dependencies.md](docs/dependencies.md).

Build a small linker image once:

```sh
docker build --platform linux/amd64 -t qt-cocoa-toolchain:local -f tools/Dockerfile .
```

Build the bridge and generic demonstration:

```sh
python3 tools/build.py \
  --sdk /path/to/linux-sdk \
  --qt-headers /path/to/qt4/include/qt4 \
  --qt-libs /path/to/qt4/lib \
  --demo --checks
```

The SDK prefix contains `usr/include` and `usr/lib/x86_64-linux-gnu`. GCC11 C++ header paths are the default; change `--cxx-version` for a matching SDK. `--link-image` can select an existing Linux amd64 image containing GNU `ld` and `nm`. Normal Docker context and environment variables are honored. No named container or originating-workspace path is required.

Outputs are `build/display.so`, `build/qt-appearance.so`, `build/Qt Cocoa Host.app` and, with `--demo`, `build/qt4-demo`. The build checks336 GL1.1 entry points and refuses unresolved required APIs. Code generation can be run separately with `--generate-only`.

## Run

```sh
python3 tools/run.py \
  --runtime /path/to/elfuse-macos/build/elfuse \
  --sysroot /path/to/linux-sysroot \
  --library-path /path/to/qt4/lib \
  -- build/qt4-demo --auto-exit
```

Remove `--auto-exit` to interact with the example, or replace the executable and arguments after `--` with another Linux application. The demo checks its actual GL pixel readback and Unicode clipboard round trip before exiting. To run the combined X11/GL/GLX checks, use the same launcher options with `build/graphics-check` after `--`. The launcher records private session logs under `.runs/`, handles renderer failure and cleans up both processes and their socket.

Use `--app-dir` for an application's `plugins/imageformats` prefix, `--fallback-font` for a local user-supplied font, and repeated `--env NAME=VALUE` for guest configuration. The environment/protocol prefix `GVN_DIRECT_*` and internal `gv_direct_*` names are retained for compatibility. The bridge does not bundle fonts from macOS or require them to build.

For the original application-specific optional helpers, see [adapters/gaussview/README.md](adapters/gaussview/README.md).

## Licensing and validation

Original bridge code is Apache-2.0. Adapted X.Org algorithms and assets retain their original notices; see [NOTICE](NOTICE), [XORG-ARC-NOTICE.txt](XORG-ARC-NOTICE.txt), [XORG-WIDE-LINE-NOTICE.txt](XORG-WIDE-LINE-NOTICE.txt) and asset headers. Qt and supplied SDK dependencies remain separately licensed.

See [docs/architecture.md](docs/architecture.md) for the translation boundary and [docs/validation.md](docs/validation.md) for extraction verification and limits. The reusable extraction includes source only; it does not redistribute the original application or its datasets.
