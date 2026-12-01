# Provenance

Extracted on2026-12-01 from the native display provider developed in a local Linux application compatibility workspace. The extraction retains the working X11/GL/GLX/Cocoa and Qt4 menu/input/clipboard code and internal protocol identifiers. The build and launch entry points were rewritten to take explicit dependency paths and arbitrary application arguments.

The base standard-GL schema, texture payload definitions and code generation were included from the shared command bridge. Optional application-specific text hooks and executable-layout helper were moved to adapters/gaussview. Source implementations retain the numerical and lifecycle fixes from the original project; local test logs, molecules, screenshots, SDKs, application binaries and build products were excluded.

Original bridge code is Apache-2.0. X.Org derived algorithms, Xrender header and cursor font retain their separate notices. The third-party licenses and author credits are identified in NOTICE and the source headers. The originating source tree had no version-control history; this repository begins at an extraction snapshot, not a fabricated history.
