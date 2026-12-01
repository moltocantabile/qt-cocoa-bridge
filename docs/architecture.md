# Translation boundaries

```text
Linux x86-64 application + original Qt4/Xlib libraries
    │ ELFUSE Linux syscall/runtime translation
    │ LD_PRELOAD display.so: X11 resources, raster, GLX and GL dispatch
    │ qt-appearance.so: Qt actions, text focus, style and native menu updates
    ▼
private Unix socket: versioned bounded requests, replies and input channel
    ▼
arm64 Cocoa host: NSWindow, raster layers, OpenGL contexts, native input,
                 menus, clipboard and cursor objects
```

`protocol.h` defines the current version47 wire layouts, limits and operations. Provider and host must be built and deployed together. Guest pointers do not cross the process boundary. Large output is staged and chunked; replies are validated before publishing caller-visible results. The local protocol is intended for a cooperating application of the same user, not as a public network service.

The guest registry owns X identifiers, windows/pixmaps, fonts, regions, selections, input state and GL context/thread ownership. The Cocoa host owns native windows, contexts and OS services. Acknowledged state changes and explicit failure paths keep the two registries coordinated. The capability surface advertises implemented legacy behavior and preserves absence negotiation for extensions unavailable in this runtime.

`tools/schema.py`, `direct_schema.py` and `codegen_body.py` generate the typed GL entry points and native dispatch. `api-manifest.json` is a list of standard API names, with no application import paths or binary metadata. Build-time checks ensure required symbols have real definitions or permitted original-library contracts.

The default build is application-independent. Text-file hooks for one original application's private classes, and its executable-layout compatibility helper, live under `adapters/gaussview` and are opt-in. They are not needed by the example. No Qt toolkit source or original application source/binaries are included.
