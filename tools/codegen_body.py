# Additional direct-backend calls share the existing opcode inventory, without
# changing the independent command-capture/replay backend's wire format.
direct_scalars = {
    "glCopyTexImage2D": "U I U I I I I I".split(),
    "glCopyTexSubImage2D": "U I I I I I I I".split(),
    "glPassThrough": ["F"],
    "glVertex4d": ["D"] * 4,
    "glIndexd": ["D"],
    "glEdgeFlag": ["B"],
    "glSecondaryColor3d": ["D"] * 3,
    "glFogCoordd": ["D"],
    "glReadBuffer": ["U"],
}
direct_scalars.update((name, kinds) for name, kinds in LEGACY_SCALARS.items()
                      if name not in SCALARS and name not in direct_scalars)
direct_vectors = {name: vector for name, vector in LEGACY_VECTORS.items() if name not in VECTORS}
NAMES = [*NAMES, *(name for name in (*direct_scalars, *direct_vectors) if name not in NAMES)]
NAMES += [name for name in PARAMETER_QUERIES if name not in NAMES]
bulk_names = "glMap1d glMap1f glMap2d glMap2f glGetMapdv glGetMapfv glGetMapiv glPixelMapfv glPixelMapuiv glPixelMapusv glGetPixelMapfv glGetPixelMapuiv glGetPixelMapusv glGetPolygonStipple glCallLists".split()
NAMES += [name for name in bulk_names if name not in NAMES]
texture_scalars = {
    "glCopyTexImage1D": "U I U I I I I".split(),
    "glCopyTexSubImage1D": "U I I I I I".split(),
}
texture_names = "glIsTexture glPrioritizeTextures glTexSubImage1D".split()
NAMES += [*texture_scalars, *texture_names]
direct_scalars.update(texture_scalars)
# Array secondary colors need the same typed native conversion as primary
# colors. Append this family without renumbering any existing command.
for suffix, kind in (("b", "C"), ("ub", "B"), ("s", "S"), ("us", "H"),
                     ("i", "I"), ("ui", "U"), ("f", "F"), ("d", "D")):
    name = "glSecondaryColor3" + suffix
    if name not in NAMES:
        NAMES.append(name)
        direct_scalars[name] = [kind] * 3
    NAMES.append(name + "v")
    direct_vectors[name + "v"] = {"prefix": [], "type": kind, "length": 3}
SCALARS = {**SCALARS, **direct_scalars}
VECTORS = {**VECTORS, **direct_vectors}


def vector_count(name, vector):
    n, length = len(vector["prefix"]), vector["length"]
    if isinstance(length, int):
        assert n + length <= 24
        return f"r->count == {n + length}"
    return (f"(gv_gl_vector_size(OP_{name}, r->args[{n-1}].d) && "
            f"r->count == {n} + gv_gl_vector_size(OP_{name}, r->args[{n-1}].d))")


replay = []
for name, kinds in direct_scalars.items():
    args = ", ".join(f"({CTYPES[kind]}) r->args[{i}].d" for i, kind in enumerate(kinds))
    replay.append(f"case OP_{name}: if (r->count != {len(kinds)}) return false; {name}({args}); break;")
for name, vector in direct_vectors.items():
    n, ctype = len(vector["prefix"]), CTYPES[vector["type"]]
    args = [*(f"({CTYPES[kind]}) r->args[{i}].d" for i, kind in enumerate(vector["prefix"])), "values"]
    replay.append(f"case OP_{name}: {{ if (!({vector_count(name, vector)})) return false; "
                  f"{ctype} values[16]; for (unsigned i = {n}; i < r->count; ++i) "
                  f"values[i - {n}] = ({ctype}) r->args[i].d; {name}({', '.join(args)}); break; }}")
(build / "direct-replay.inc").write_text("\n".join(replay) + "\n")

# Floating-point GL arguments may contain NaN/infinity. Only values converted
# to integers need a finite, integral, range check before native dispatch.
validation = []
integer_limits = {"U": (0, "UINT32_MAX"), "I": ("INT32_MIN", "INT32_MAX"),
                  "B": (0, 255), "H": (0, 65535), "C": (-128, 127), "S": (-32768, 32767)}
def integer_checks(kinds):
    return [f"valid_integer(r->args[{i}].d, {integer_limits[k][0]}, {integer_limits[k][1]})"
            for i, k in enumerate(kinds) if k in integer_limits]
for name, kinds in SCALARS.items():
    checks = [f"r->count == {len(kinds)}", *integer_checks(kinds)]
    validation.append(f"case OP_{name}: return " + " && ".join(checks) + ";")
for name, vector in VECTORS.items():
    n = len(vector["prefix"])
    checks = " && ".join([*integer_checks(vector["prefix"]), vector_count(name, vector)])
    if vector["type"] in integer_limits:
        minimum, maximum = integer_limits[vector["type"]]
        validation.append(f"case OP_{name}: if (!({checks})) return false; "
                          f"for (unsigned i = {n}; i < r->count; ++i) "
                          f"if (!valid_integer(r->args[i].d, {minimum}, {maximum})) return false; return true;")
    else:
        validation.append(f"case OP_{name}: return {checks};")
(build / "direct-validation.inc").write_text("\n".join(validation) + "\n")

parameter_queries = []
for name, vector in PARAMETER_QUERIES.items():
    prefix, ctype = vector["prefix"], CTYPES[vector["type"]]
    n = len(prefix)
    checks = [f"call->count == {n}", *(check.replace("r->", "call->") for check in integer_checks(prefix))]
    args = [*(f"({CTYPES[kind]}) call->args[{i}].d" for i, kind in enumerate(prefix)), "values"]
    parameter_queries.append(f"case OP_{name}: {{\n"
        f"    if (!({' && '.join(checks)})) return false;\n"
        f"    unsigned length = gv_gl_parameter_size(OP_{name}, (unsigned)call->args[{n-1}].d);\n"
        "    if (!length) { record_gl_error(state, GL_INVALID_ENUM); return true; }\n"
        f"    {ctype} values[4] = {{0}}; {name}({', '.join(args)});\n"
        "    if (!collect_gl_errors(state)) { memcpy(reply->text, values, length * sizeof(*values)); reply->value = length; }\n"
        "    return true;\n}")
(build / "direct-queries.inc").write_text("\n".join(parameter_queries) + "\n")

opcodes = ",\n".join(f"    OP_{name} = {index}" for index, name in enumerate(NAMES))
op_names = ",\n".join(f'    "{name}"' for name in NAMES)
(build / "opcodes.inc").write_text(f"enum {{\n{opcodes}\n}};\n"
                                    f"static const char *const op_names[] = {{\n{op_names}\n}};\n")
wrappers = []
symbols = {"glGetError", "glGetString", "glGenLists", "glIsList", "glIsEnabled", "glFlush",
           "glFinish", "glXWaitX", "glXWaitGL", "glXGetProcAddress", "glXGetProcAddressARB",
           "glXChooseVisual", "glXGetConfig", "glXQueryExtension", "glXQueryVersion",
           "glXQueryExtensionsString", "glXQueryServerString", "glXGetClientString",
           "glXCreateContext", "glXDestroyContext", "glXMakeCurrent", "glXSwapBuffers",
           "glXGetCurrentContext", "glXGetCurrentDrawable", "glXGetCurrentDisplay", "glXIsDirect"}
symbols.update(("glEnableClientState", "glDisableClientState", "glVertexPointer", "glNormalPointer",
                "glColorPointer", "glTexCoordPointer", "glDrawArrays", "glDrawElements",
                "glGenTextures", "glDeleteTextures", "glTexImage2D", "glTexSubImage2D",
                "glSelectBuffer", "glRenderMode", "glReadPixels", "glFeedbackBuffer",
                "glBitmap", "glDrawPixels", "glPolygonStipple", "glTexImage1D",
                "glGetTexImage", "glGetTexLevelParameteriv", "glXChooseFBConfig",
                "glXGetFBConfigAttrib", "glXGetVisualFromFBConfig", "glXCreatePixmap",
                "glXCreateGLXPixmap", "glXDestroyPixmap", "glXDestroyGLXPixmap", "glXUseXFont"))
symbols.update(("glPushClientAttrib", "glPopClientAttrib", "glGetPointerv", "glIndexPointer",
                "glEdgeFlagPointer", "glSecondaryColorPointer", "glFogCoordPointer"))
symbols.update(bulk_names)
symbols.update((*texture_names, "glAreTexturesResident", "glInterleavedArrays", "glArrayElement"))
for name, kinds in SCALARS.items():
    if name in symbols:
        continue
    params = ", ".join(f"{CTYPES[kind]} a{i}" for i, kind in enumerate(kinds)) or "void"
    args = ", .args = {" + ", ".join(f"{{.d = a{i}}}" for i in range(len(kinds))) + "}" if kinds else ""
    wrappers.append(f"void {name}({params})\n{{\n"
                    f"    emit((struct gv_gl_call){{.op = OP_{name}, .count = {len(kinds)}{args}}});\n}}")
    symbols.add(name)
for name, (scalar, kind) in RECT_VECTORS.items():
    ctype = CTYPES[kind]
    wrappers.append(f"void {name}(const {ctype} *first, const {ctype} *second)\n{{\n"
                    "    if (!active_arrays) return;\n"
                    "    if (!first || !second) { gv_direct_gl_error(GL_INVALID_VALUE); return; }\n"
                    f"    {scalar}(first[0], first[1], second[0], second[1]);\n}}")
    symbols.add(name)
for name, vector in VECTORS.items():
    prefix = vector["prefix"]
    ctype = CTYPES[vector["type"]]
    params = ", ".join([*(f"{CTYPES[kind]} a{i}" for i, kind in enumerate(prefix)), f"const {ctype} *values"])
    length = vector["length"]
    count_expr = str(length) if isinstance(length, int) else f"vector_length(OP_{name}, a{len(prefix)-1})"
    args = ", .args = {" + ", ".join(f"{{.d = a{i}}}" for i in range(len(prefix))) + "}" if prefix else ""
    wrappers.append(f"void {name}({params})\n{{\n"
                    "    if (!active_arrays) return;\n"
                    f"    unsigned length = {count_expr};\n"
                    "    if (!length) return;\n"
                    "    if (!values) { gv_direct_gl_error(GL_INVALID_VALUE); return; }\n"
                    f"    struct gv_gl_call call = {{.op = OP_{name}, .count = {len(prefix)} + length{args}}};\n"
                    f"    for (unsigned i = 0; i < length; ++i)\n        call.args[{len(prefix)} + i].d = values[i];\n"
                    "    emit(call);\n}")
    symbols.add(name)
for name, kind in QUERY.items():
    ctype = CTYPES[kind]
    conversion = "(state.values[i] != 0)" if kind == "B" else "state.values[i]"
    wrappers.append(f"void {name}(unsigned parameter, {ctype} *values)\n{{\n"
                    "    if (!values) { gv_direct_gl_error(GL_INVALID_VALUE); return; }\n"
                    "    struct gv_state_values state;\n"
                    f"    if (!get_state(OP_{name}, parameter, &state)) return;\n"
                    "    for (unsigned i = 0; i < state.count; ++i)\n"
                    f"        values[i] = ({ctype}) {conversion};\n"
                    "    if (state.values != state.fixed) free(state.values);\n}")
    symbols.add(name)
for name, vector in PARAMETER_QUERIES.items():
    prefix, ctype = vector["prefix"], CTYPES[vector["type"]]
    params = ", ".join([*(f"{CTYPES[kind]} a{i}" for i, kind in enumerate(prefix)), f"{ctype} *values"])
    args = ", ".join(f"{{.d = a{i}}}" for i in range(len(prefix)))
    wrappers.append(f"void {name}({params})\n{{\n"
        "    if (!gv_direct_current_context()) return;\n"
        "    if (!values) { gv_direct_gl_error(GL_INVALID_VALUE); return; }\n"
        f"    struct gv_direct_reply reply = query((struct gv_gl_call){{.op = OP_{name}, .count = {len(prefix)}, .args = {{{args}}}}});\n"
        "    if (!reply.value) return;\n"
        f"    unsigned length = gv_gl_parameter_size(OP_{name}, a{len(prefix)-1});\n"
        "    if (!length || reply.value != length) { gv_direct_gl_error(GL_INVALID_OPERATION); return; }\n"
        "    if ((uintptr_t)values > UINTPTR_MAX - length * sizeof(*values)) { gv_direct_gl_error(GL_INVALID_VALUE); return; }\n"
        "    memcpy(values, reply.text, length * sizeof(*values));\n}")
    symbols.add(name)
(build / "guest-gl.inc").write_text("\n\n".join(wrappers) + "\n")
(build / "guest-gl-symbols.inc").write_text("".join(f'    "{name}",\n' for name in sorted(symbols)))

atom_header = (headers / "X11/Xatom.h").read_text()
atoms = [(name, int(number)) for name, number in
         re.findall(r"^#define\s+XA_(\w+)\s+\(\(Atom\)\s*(\d+)\)", atom_header, re.M)
         if name != "LAST_PREDEFINED"]
if sorted(number for _, number in atoms) != list(range(1, 69)):
    raise ValueError("Expected the 68 predefined X atoms")
(build / "predefined-atoms.inc").write_text("".join(f'[{number}] = "{name}",\n' for name, number in atoms))
keysym_header = (headers / "X11/keysymdef.h").read_text()
unicode_keysyms = {}
for symbol, character in re.findall(r"^#define\s+XK_\w+\s+0x([0-9a-fA-F]+)\s+/\* U\+([0-9A-Fa-f]+)", keysym_header, re.M):
    symbol, character = int(symbol, 16), int(character, 16)
    if character > 255 and symbol < 0x01000000:
        unicode_keysyms.setdefault(character, symbol)
license_notice = keysym_header[:keysym_header.index("*/") + 2]
(build / "unicode-keysyms.inc").write_text(license_notice + "\n/* Generated from workspace X11 keysym definitions. */\n"
    "static const struct { uint32_t unicode,keysym; } unicode_keysyms[] = {\n" +
    "".join(f"{{0x{character:x},0x{symbol:x}}},\n" for character, symbol in sorted(unicode_keysyms.items())) + "};\n"
    "static const struct { uint32_t keysym,unicode; } keysym_unicodes[] = {\n" +
    "".join(f"{{0x{symbol:x},0x{character:x}}},\n" for symbol, character in sorted((s,c) for c,s in unicode_keysyms.items())) + "};\n")
cursor_font = gzip.decompress((here / "assets/cursor.pcf.gz").read_bytes())
(build / "cursor-font.inc").write_text("static const unsigned char cursor_font[] = {\n" +
    ",\n".join(",".join(str(b) for b in cursor_font[i:i+32]) for i in range(0,len(cursor_font),32)) + "\n};\n")
