"""Typed fixed-function calls added only to the native display provider.

Keep the original opcode inventory ahead of these entries. Scalar/vector
families preserve the native argument types, including normalized integers;
client arrays, variable buffers and returned pointers require separate paths.
"""

SCALARS = {}
VECTORS = {}
RECT_VECTORS = {}


def group(signature, names):
    for name in names.split():
        SCALARS[name] = signature.split()


def family(base, dimensions, types):
    for count in dimensions:
        for suffix, kind in types:
            name = f"gl{base}{count}{suffix}"
            SCALARS[name] = [kind] * count
            VECTORS[name + "v"] = {"prefix": [], "type": kind, "length": count}


coordinates = [("d", "D"), ("f", "F"), ("i", "I"), ("s", "S")]
colors = [("b", "C"), ("d", "D"), ("f", "F"), ("i", "I"),
          ("s", "S"), ("ub", "B"), ("ui", "U"), ("us", "H")]
family("Color", (3, 4), colors)
family("Normal", (3,), colors[:5])
family("Vertex", (2, 3, 4), coordinates)
family("TexCoord", (1, 2, 3, 4), coordinates)
family("RasterPos", (2, 3, 4), coordinates)
family("EvalCoord", (1, 2), coordinates[:2])
for suffix, kind in coordinates + [("ub", "B")]:
    SCALARS[f"glIndex{suffix}"] = [kind]
    VECTORS[f"glIndex{suffix}v"] = {"prefix": [], "type": kind, "length": 1}
for suffix, kind in coordinates:
    SCALARS[f"glRect{suffix}"] = [kind] * 4
    RECT_VECTORS[f"glRect{suffix}v"] = (f"glRect{suffix}", kind)

group("U F", "glAccum glLightModelf glPixelStoref")
group("F F F F", "glClearAccum")
group("I I I I U", "glCopyPixels")
group("D D", "glDepthRange")
group("U I I", "glEvalMesh1")
group("U I I I I", "glEvalMesh2")
group("I", "glEvalPoint1")
group("I I", "glEvalPoint2")
group("U", "glIndexMask glListBase glLogicOp")
group("U U I", "glLighti glMateriali glTexEnvi")
group("U U D", "glTexGend")
group("U U F", "glTexGenf")
group("F F", "glPixelZoom")
group("F F F", "glScalef")
group("I D D", "glMapGrid1d")
group("I F F", "glMapGrid1f")
group("I D D I D D", "glMapGrid2d")
group("I F F I F F", "glMapGrid2f")
VECTORS["glEdgeFlagv"] = {"prefix": [], "type": "B", "length": 1}
VECTORS["glMultMatrixf"] = {"prefix": [], "type": "F", "length": 16}
for name, prefix, kind, rule in (
    ("glLightiv", ["U", "U"], "I", "light"),
    ("glMaterialiv", ["U", "U"], "I", "material"),
    ("glLightModeliv", ["U"], "I", "lightmodel"),
    ("glFogiv", ["U"], "I", "fog"),
    ("glTexGenfv", ["U", "U"], "F", "texgen"),
    ("glTexGendv", ["U", "U"], "D", "texgen"),
    ("glTexGeniv", ["U", "U"], "I", "texgen"),
    ("glTexEnvfv", ["U", "U"], "F", "texenv"),
    ("glTexEnviv", ["U", "U"], "I", "texenv"),
    ("glTexParameterfv", ["U", "U"], "F", "texparameter"),
    ("glTexParameteriv", ["U", "U"], "I", "texparameter"),
):
    VECTORS[name] = {"prefix": prefix, "type": kind, "length": rule}

# Fixed-size results use native typed getters, not conversion of a floating
# query: integer light/material colors have their own normalization rules.
PARAMETER_QUERIES = {"glGetClipPlane": {"prefix": ["U"], "type": "D"}}
for family_name in ("Light", "Material", "TexEnv", "TexParameter", "TexGen", "TexLevelParameter"):
    kinds = (("d", "D"), ("f", "F"), ("i", "I")) if family_name == "TexGen" else (("f", "F"), ("i", "I"))
    for suffix, kind in kinds:
        PARAMETER_QUERIES[f"glGet{family_name}{suffix}v"] = {
            "prefix": ["U", "I", "U"] if family_name == "TexLevelParameter" else ["U", "U"],
            "type": kind,
        }
