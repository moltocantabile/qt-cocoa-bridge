# Optional GaussView adapter

These are source-only compatibility helpers preserved from the original integration. The generic bridge and demo do not require them.

- `qt-files.c` and `qt-text-files.h` adapt the original SCUtil/GCom UTF8 text boundaries. Build with `tools/build.py --gaussview-adapter` and the otherwise normal SDK arguments to include them. This flag adds application-specific interposition symbols to the provider.
- `gv611_compat.py` prepares a locally supplied GaussView6.1.1 ELF copy, verifying the exact expected layout and instruction bytes before changing it. It is not applied automatically by the generic launcher. Advanced callers can import `prepare_viewer(Path(source), Path(output))`, then pass the resulting local executable to `tools/run.py`.

Users must provide their own authorized installation and compatible libraries. No application binary, private library, generated patched executable, input chemistry file or Apple font is distributed here. The adapter is version-specific and makes no compatibility claim for another application release.
