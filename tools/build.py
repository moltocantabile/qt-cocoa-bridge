#!/usr/bin/env python3
"""Build the x86-64 Linux provider and native arm64 Cocoa host."""
import argparse,gzip,json,os,plistlib,re,shutil,subprocess,sys
from pathlib import Path

root=Path(__file__).resolve().parents[1]
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--sdk',type=Path,required=True,help='Linux SDK prefix containing usr/include and usr/lib/x86_64-linux-gnu')
p.add_argument('--qt-headers',type=Path,required=True,help='Qt4 include root containing QtGui and QtCore')
p.add_argument('--qt-libs',type=Path,required=True,help='Directory containing Linux libQtGui.so.4 and libQtCore.so.4')
p.add_argument('--link-image',default='qt-cocoa-toolchain:local',help='Linux amd64 Docker image with GNU ld and nm')
p.add_argument('--cxx-version',default='11')
p.add_argument('--gaussview-adapter',action='store_true',help='Include optional application-specific text conversion helpers')
p.add_argument('--generate-only',action='store_true')
p.add_argument('--demo',action='store_true',help='Build the generic Qt4/OpenGL demonstration as well')
p.add_argument('--checks',action='store_true',help='Build the combined X11/GL/GLX acceptance executable')
a=p.parse_args()
a.sdk=a.sdk.resolve();a.qt_headers=a.qt_headers.resolve();a.qt_libs=a.qt_libs.resolve()
here=root/'src';build=root/'build';bridge=build
build.mkdir(exist_ok=True);headers=a.sdk/'usr/include';qt_headers=a.qt_headers
for file in [headers/'X11/Xlib.h',headers/'freetype2/ft2build.h',headers/'pixman-1/pixman.h',qt_headers/'QtGui/QApplication',headers/f'c++/{a.cxx_version}/new']:
 if not file.is_file():p.error('Missing SDK header: '+str(file))
env={**os.environ,'TMPDIR':str(build)}
compiler=['clang','-target','x86_64-linux-gnu','-fPIC','-O2','-Wall','-Wextra','-Werror']
def linux(tool,*args,capture=False):
 mounts=sorted({root,a.sdk,a.qt_headers,a.qt_libs},key=str)
 command=['docker','run','--rm','--platform','linux/amd64']
 for path in mounts:command+=['-v',str(path)+':'+str(path)+('' if path==root else ':ro')]
 return subprocess.run([*command,'--entrypoint',tool,a.link_image,*map(str,args)],env=env,check=True,text=True,capture_output=capture)

sys.path.insert(0,str(root/'tools'))
from schema import CTYPES,NAMES,QUERY,SCALARS,VECTORS
from direct_schema import SCALARS as LEGACY_SCALARS,VECTORS as LEGACY_VECTORS,RECT_VECTORS,PARAMETER_QUERIES
CTYPES={**CTYPES,'C':'signed char','S':'short'}
# Existing code generator is shared verbatim with the original extraction.
exec(compile((root/'tools/codegen_body.py').read_text(),'codegen_body.py','exec'))
# Native dispatch for the original scalar/vector schema.
from schema import SCALARS as BASE_SCALARS,VECTORS as BASE_VECTORS
replay=[]
for name,kinds in BASE_SCALARS.items():
 args=', '.join('('+CTYPES[k]+')r->args['+str(i)+'].d' for i,k in enumerate(kinds))
 replay.append('case OP_'+name+': if(r->count!='+str(len(kinds))+')return false; '+name+'('+args+'); break;')
for name,v in BASE_VECTORS.items():
 prefix=v['prefix'];kind=CTYPES[v['type']];n=len(prefix);length=v['length']
 check='r->count!='+str(n+length) if isinstance(length,int) else 'r->count<='+str(n)+'||r->count>'+str(n+4)
 args=['('+CTYPES[k]+')r->args['+str(i)+'].d' for i,k in enumerate(prefix)]+['values']
 replay.append('case OP_'+name+': { if('+check+')return false; '+kind+' values[16]; for(unsigned i='+str(n)+';i<r->count;++i)values[i-'+str(n)+']=r->args[i].d; '+name+'('+', '.join(args)+'); break; }')
(build/'replay-calls.inc').write_text('\n'.join(replay)+'\n')
if a.generate_only:
 print('Generated protocol wrappers and native dispatch in',build);raise SystemExit(0)
parts=['display','input','clipboard','cursor','windows','wm','region','raster','fonts','glx','gl','arrays']
providers=[]
include=['-I',str(build),'-I',str(here),'-isystem',str(headers/'x86_64-linux-gnu'),'-isystem',str(headers),'-isystem',str(headers/'freetype2'),'-isystem',str(headers/'pixman-1')]
for name in parts:
 obj=build/(name+'.o');subprocess.run([*compiler,*include,'-c',str(here/(name+'.c')),'-o',str(obj)],env=env,check=True);providers.append(obj)
cxx_includes=[headers/f'c++/{a.cxx_version}',headers/f'x86_64-linux-gnu/c++/{a.cxx_version}',headers/'x86_64-linux-gnu',headers,qt_headers,qt_headers/'QtCore',qt_headers/'QtGui']
cxx=[*compiler,'-std=c++11','-fno-exceptions','-nostdinc++','-I',str(build),'-I',str(here),*[x for inc in cxx_includes for x in ['-isystem',str(inc)]]]
obj=build/'qt-mime-guard.o';subprocess.run([*cxx,'-c',str(here/'qt-mime-guard.cpp'),'-o',str(obj)],env=env,check=True);providers.append(obj)
if a.gaussview_adapter:
 adapter=root/'adapters/gaussview';obj=build/'qt-files.o'
 subprocess.run([*compiler,*include,'-c',str(adapter/'qt-files.c'),'-o',str(obj)],env=env,check=True);providers.append(obj)
 cxx+=['-DQT_COCOA_GAUSSVIEW_ADAPTER=1','-I',str(adapter)]
defined=linux('nm','-g','--defined-only',*providers,capture=True).stdout
implemented={line.split()[-1] for line in defined.splitlines() if len(line.split())==3}
core={line.strip() for line in (here/'assets/gl-core11.txt').read_text().splitlines() if line.strip() and not line.startswith('#')}
assert len(core)==336
missing=(core-implemented)|(core-symbols)
if missing:raise SystemExit('Missing GL1.1 definitions: '+', '.join(sorted(missing)))
manifest=json.loads((root/'tools/api-manifest.json').read_text())['required_static_apis']
allowed={'XInitThreads','XSetErrorHandler','XSetIOErrorHandler','XrmInitialize','XrmGetStringDatabase','XrmGetResource','XrmDestroyDatabase','XSupportsLocale','XSetLocaleModifiers','XInitImage','XConvertCase','XCreateRegion','XDestroyRegion','XUnionRectWithRegion','XParseGeometry','XFreeStringList','XkbFreeKeyboard','XShmQueryVersion','XShmAttach','XShmDetach','XShmPutImage','XShmCreatePixmap','XSyncInitialize','XkbGetMap','XkbGetState','XkbSelectEventDetails','XkbSetPerClientControls'}
missing=set().union(*map(set,manifest.values()))-implemented-allowed
if missing:raise SystemExit('Unimplemented required APIs: '+', '.join(sorted(missing)))
libdir=a.sdk/'usr/lib/x86_64-linux-gnu'
output=build/'display-new.so'
linux('ld','-shared','-o',output,*providers,'-L',libdir,'-l:libpixman-1.so.0')
undefined=linux('nm','-D','--undefined-only',output,capture=True).stdout
if any(re.search(r'\bgl[A-Z]\w*(?:@.*)?$',line) for line in undefined.splitlines()):raise SystemExit('Unresolved GL provider symbols')
appearance=build/'qt-appearance-new.so';obj=build/'qt-appearance.o'
subprocess.run([*cxx,'-c',str(here/'qt-appearance.cpp'),'-o',str(obj)],env=env,check=True)
linux('ld','-shared','-z','defs','-o',appearance,obj,'-L',a.qt_libs,'-L',libdir,'-l:libQtGui.so.4','-l:libQtCore.so.4','-l:libstdc++.so.6','-l:libc.so.6')
host=build/'host-new'
subprocess.run(['clang','-O2','-fobjc-arc','-fobjc-arc-exceptions','-Wall','-Wextra','-Werror','-Wno-deprecated-declarations','-I',str(build),'-I',str(here),'-framework','Cocoa','-framework','Carbon','-framework','OpenGL','-framework','CoreServices','-framework','ImageIO',str(here/'host.m'),'-o',str(host)],env=env,check=True)
contents=build/'Qt Cocoa Host.app/Contents';executables=contents/'MacOS';executables.mkdir(parents=True,exist_ok=True)
with (contents/'Info.plist').open('wb') as file:plistlib.dump({'CFBundleExecutable':'Qt Cocoa Host','CFBundleIdentifier':'local.qt-cocoa.bridge','CFBundleName':'Qt Cocoa Host','CFBundlePackageType':'APPL','CFBundleVersion':'1'},file)
resources=contents/'Resources';resources.mkdir(exist_ok=True)
for name in ['XORG-ARC-NOTICE.txt','XORG-WIDE-LINE-NOTICE.txt','LICENSE','NOTICE']:
 shutil.copyfile(root/name,resources/name)
output.replace(build/'display.so');appearance.replace(build/'qt-appearance.so');host.replace(executables/'Qt Cocoa Host')
for name in ['libGL.so.1','libXcursor.so.1']:
 alias=build/name
 if not alias.exists():alias.symlink_to('display.so')
(build/'build-info.json').write_text(json.dumps({'protocol':47,'core_gl_entry_points':len(core),'required_unimplemented':sorted(missing),'gaussview_adapter':a.gaussview_adapter},indent=2)+'\n')
print('Built',build/'display.so','and',contents.parent)

if a.demo:
 obj=build/'qt4-demo.o';demo=build/'qt4-demo'
 subprocess.run([*cxx,'-c',str(root/'examples/qt4-demo.cpp'),'-o',str(obj)],env=env,check=True)
 linux('ld','-dynamic-linker','/lib64/ld-linux-x86-64.so.2','-o',demo,libdir/'crt1.o',libdir/'crti.o',obj,'-L',build,'-L',a.qt_libs,'-L',libdir,'-l:display.so','-l:libQtGui.so.4','-l:libQtCore.so.4','-l:libstdc++.so.6','-l:libX11.so.6','-l:libXext.so.6','-l:libm.so.6','-l:libc.so.6',libdir/'crtn.o')
 print('Built',demo)

if a.checks:
 obj=build/'graphics-check.o'
 subprocess.run([*compiler,*include,'-c',str(root/'tests/graphics.c'),'-o',str(obj)],env=env,check=True)
 linux('ld','-dynamic-linker','/lib64/ld-linux-x86-64.so.2','-o',build/'graphics-check',libdir/'crt1.o',libdir/'crti.o',obj,'-L',build,'-L',libdir,'-l:display.so','-l:libX11.so.6','-l:libXext.so.6','-l:libm.so.6','-l:libpthread.so.0','-l:libdl.so.2','-l:libc.so.6',libdir/'crtn.o')
 print('Built',build/'graphics-check')
