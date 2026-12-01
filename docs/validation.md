# Extraction validation — 2026-12-01

The extracted repository was built from its new directory on Apple Silicon macOS using explicitly supplied Linux SDK/Qt4 dependency paths. Neither the build script nor launcher needs the original directory layout or a named container.

| Check | Outcome |
| --- | --- |
| Native runtime dependency | Built from the separate `elfuse-macos` source repository; static Linux guest exit0. |
| Default provider / Qt companion / Cocoa host | Full compile and link passed.336 GL1.1 entry points present; required API gate empty. |
| Optional application adapter | Full build with `--gaussview-adapter --demo --checks` passed; generic graphics acceptance against this build passed. |
| Generic Qt4 demo | Original Qt Unicode clipboard round trip and actual GL clear/readback passed; native window/menu/present logged; normal exit0 and session socket removed. |
| Combined graphics acceptance | X request/errors, TrueColor handling, GL typed queries/arrays, feedback, texture/pixel transfer, FBConfig/pixmaps, raster/fonts, borders, SHAPE/ancestor clipping, gravity, reparenting and thread/context cleanup all passed against the extracted host/provider. |
| Python CLI / source checks | Build/run help and Python compilation passed. |
| Source packaging | No compiled ELF/Mach-O executables, credential patterns, original application binaries, datasets, local SDKs or Apple fonts in the source commit. |

The generic demo source is `examples/qt4-demo.cpp`; the combined check is `tests/graphics.c`. Build both with `--demo --checks`. Run either with `tools/run.py` and your configured runtime/sysroot/library paths. To keep automated demo clipboard changes on a private pasteboard, set `GVN_DIRECT_PASTEBOARD=local.qt-cocoa.demo-check` in the launcher's host environment.

Earlier application-specific acceptance is not represented as universal compatibility. Qt4 private ABI, Xlib version, font availability and macOS permissions can differ between installations. Validate a new application's actual workflows using its own authorized binaries. Failed/unsupported capability paths remain explicit.

Logs, generated files, SDKs and session artifacts remain ignored in the local checkout. No original proprietary application is necessary to compile or run the generic source example, provided its documented open-source dependencies are supplied.
