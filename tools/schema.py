"""Typed capture/replay schema. Unimplemented entry points remain explicit."""
from pathlib import Path
import hashlib,json
HERE=Path(__file__).resolve().parent
BASE=HERE
SCALARS={}
def group(signature,names):
    for name in names.split():SCALARS[name]=signature.split() if signature else []
group('', 'glEnd glEndList glFinish glFlush glInitNames glLoadIdentity glPopAttrib glPopClientAttrib glPopMatrix glPopName glPushMatrix')
group('U','glBegin glCallList glClear glCullFace glDepthFunc glDisable glDisableClientState glDrawBuffer glEnable glEnableClientState glFrontFace glLoadName glMatrixMode glPushAttrib glPushClientAttrib glPushName glShadeModel glStencilMask')
group('I','glClearStencil glIndexi')
group('B','glDepthMask')
group('F','glClearIndex glLineWidth glPointSize')
group('D','glClearDepth')
group('U U','glBindTexture glBlendFunc glColorMaterial glHint glNewList glPolygonMode')
group('U F','glAlphaFunc glFogf glLightModelf glPixelTransferf')
group('U I','glFogi glLightModeli glPixelStorei glPixelTransferi')
group('U U F','glLightf glMaterialf glTexEnvf glTexParameterf')
group('U U I','glTexGeni glTexParameteri')
group('U U U','glStencilOp')
group('U I U','glStencilFunc')
group('I I I I','glViewport glScissor')
group('U I I','glDrawArrays')
group('U I','glDeleteLists')
group('I H','glLineStipple')
group('F F','glVertex2f glTexCoord2f glPolygonOffset')
group('D D','glVertex2d glTexCoord2d')
group('F F F','glColor3f glNormal3f glVertex3f glTranslatef')
group('D D D','glColor3d glNormal3d glVertex3d glRasterPos3d glScaled glTranslated')
group('F F F F','glClearColor glColor4f glRotatef glTexCoord4f')
group('D D D D','glColor4d glRotated')
group('B B B B','glColorMask')
group('D D D D D D','glFrustum glOrtho')
# Pointer payloads are copied, never replayed as addresses in the native process.
VECTORS={}
for name,kind,count in [('glColor3fv','F',3),('glColor4fv','F',4),('glColor4dv','D',4),('glNormal3fv','F',3),('glNormal3dv','D',3),('glVertex3fv','F',3),('glVertex3dv','D',3),('glLoadMatrixd','D',16),('glLoadMatrixf','F',16),('glMultMatrixd','D',16)]:
    VECTORS[name]={'prefix':[],'type':kind,'length':count}
for name,prefix,rule in [('glLightfv',['U','U'],'light'),('glMaterialfv',['U','U'],'material'),('glLightModelfv',['U'],'lightmodel'),('glFogfv',['U'],'fog'),('glClipPlane',['U'],'plane')]:
    VECTORS[name]={'prefix':prefix,'type':'D' if rule=='plane' else 'F','length':rule}
QUERY={'glGetDoublev':'D','glGetFloatv':'F','glGetIntegerv':'I','glGetBooleanv':'B'}
SPECIAL=['glGetError','glGetString','glGenLists','glXCreateContext','glXDestroyContext','glXMakeCurrent','glXSwapBuffers','glXGetProcAddress','glXGetProcAddressARB']
TEXTURES={'glGenTextures','glDeleteTextures','glTexImage2D','glTexSubImage2D'}
OBSERVATIONAL={'glXChooseVisual','glXChooseFBConfig','glXGetConfig','glXGetFBConfigAttrib','glXGetVisualFromFBConfig','glXGetClientString','glXQueryExtension','glXQueryExtensionsString','glXQueryServerString','glXQueryVersion','glXIsDirect','glXWaitX','glXGetCurrentContext','glXGetCurrentDrawable'}
NAMES=sorted(set(n for n in json.loads((BASE/'api-manifest.json').read_text())['required_static_apis']['GL'])|set(json.loads((BASE/'api-manifest.json').read_text())['required_static_apis']['GLX'])|set(SPECIAL))
SCALARS={k:v for k,v in SCALARS.items() if k in NAMES}
TABLE=[{'name':n,'scalar':SCALARS.get(n),'vector':VECTORS.get(n),'query':QUERY.get(n),'special':n in SPECIAL,'observational':n in OBSERVATIONAL} for n in NAMES]
def table_digest(table):
    return hashlib.sha256(json.dumps(table,sort_keys=True,separators=(',',':')).encode()).digest()
LEGACY_DIGEST=table_digest(TABLE)
TABLE=[{**entry,'texture':True} if entry['name'] in TEXTURES else entry for entry in TABLE]
DIGEST=table_digest(TABLE)
SIZE=240;SLOTS=24;HEADER=56
CTYPES={'U':'unsigned','I':'int','F':'float','D':'double','B':'unsigned char','H':'unsigned short'}
