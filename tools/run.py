#!/usr/bin/env python3
"""Run an arbitrary Linux x86-64 Xlib/Qt4 application through the Cocoa bridge."""
import argparse,os,signal,subprocess,tempfile,time
from pathlib import Path
root=Path(__file__).resolve().parents[1]
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--runtime',type=Path,required=True,help='Built elfuse executable')
p.add_argument('--sysroot',type=Path,required=True)
p.add_argument('--library-path',action='append',type=Path,default=[],help='Linux runtime libraries; repeatable')
p.add_argument('--app-dir',type=Path,help='Application prefix containing plugins/imageformats')
p.add_argument('--fallback-font',type=Path,help='Optional user-supplied TTF/OTF')
p.add_argument('--env',action='append',default=[],metavar='NAME=VALUE',help='Additional guest environment')
p.add_argument('--timeout',type=float,default=0)
p.add_argument('command',nargs=argparse.REMAINDER,help='-- /path/to/linux-application [arguments]')
a=p.parse_args();command=a.command
if command[:1]==['--']:command=command[1:]
if not command:p.error('A guest executable is required after --')
if a.timeout<0:p.error('Timeout must be nonnegative')
a.runtime=a.runtime.resolve();a.sysroot=a.sysroot.resolve();executable=Path(command[0]).resolve()
build=root/'build';host=build/'Qt Cocoa Host.app/Contents/MacOS/Qt Cocoa Host'
for required in [a.runtime,executable,host,build/'display.so',build/'qt-appearance.so']:
 if not required.is_file():p.error('Missing file: '+str(required))
runs=root/'.runs';runs.mkdir(exist_ok=True);run=Path(tempfile.mkdtemp(prefix='session-',dir=runs));run.chmod(0o700)
for name in ['home','tmp','config']:(run/name).mkdir(mode=0o700)
socket=run/'cocoa.sock';environment=os.environ.copy()
for name in ['DISPLAY','WAYLAND_DISPLAY','XAUTHORITY','LD_PRELOAD','LD_LIBRARY_PATH']:environment.pop(name,None)
environment.update(ELFUSE_DISABLE_AOT='1',ELFUSE_SPARSE_ZERO='1',ELFUSE_TMPDIR=str(run/'tmp'),TMPDIR=str(run/'tmp'),CFFIXED_USER_HOME=str(run/'home'))
values={'HOME':str(run/'home'),'DISPLAY':'qt-cocoa-native','GVN_DIRECT_SOCKET':str(socket),'LD_PRELOAD':str(build/'display.so'),'LD_LIBRARY_PATH':':'.join(map(str,[build,*[x.resolve() for x in a.library_path]])),'LC_ALL':'C.UTF-8','QT_GRAPHICSSYSTEM':'raster','XDG_CONFIG_HOME':str(run/'config'),'GVN_DIRECT_STYLE':str(root/'src/modern.qss')}
if a.app_dir:values['QT_COCOA_APP_DIR']=str(a.app_dir.resolve())
if a.fallback_font:values['GVN_DIRECT_FALLBACK_FONT']=str(a.fallback_font.resolve())
for entry in a.env:
 key,sep,value=entry.partition('=')
 if not sep or not key:p.error('--env requires NAME=VALUE')
 values[key]=value
args=[str(a.runtime),'--timeout','0','--sysroot',str(a.sysroot)]
for key,value in values.items():args+=['--env',key+'='+value]
args += [str(executable),*command[1:]]
def interrupted(number,frame):raise SystemExit(128+number)
for number in [signal.SIGTERM,signal.SIGHUP]:signal.signal(number,interrupted)
renderer=guest=None
print('Session logs:',run,flush=True)
try:
 with (run/'host.log').open('wb') as hlog,(run/'guest.log').open('wb') as glog:
  renderer=subprocess.Popen([str(host),str(socket)],stdout=hlog,stderr=subprocess.STDOUT,env=environment)
  deadline=time.monotonic()+5
  while not socket.exists() and renderer.poll() is None and time.monotonic()<deadline:time.sleep(.02)
  if renderer.poll() is not None or not socket.exists():raise SystemExit('Cocoa endpoint failed; see '+str(run/'host.log'))
  guest=subprocess.Popen(args,stdout=glog,stderr=subprocess.STDOUT,env=environment,start_new_session=True)
  deadline=time.monotonic()+a.timeout if a.timeout else None
  while guest.poll() is None:
   if renderer.poll() is not None:raise SystemExit(71)
   if deadline and time.monotonic()>=deadline:raise SystemExit(124)
   try:guest.wait(timeout=.25)
   except subprocess.TimeoutExpired:pass
  result=guest.returncode
finally:
 if guest and guest.poll() is None:
  os.killpg(guest.pid,signal.SIGTERM)
  try:guest.wait(timeout=5)
  except subprocess.TimeoutExpired:os.killpg(guest.pid,signal.SIGKILL);guest.wait()
 if renderer and renderer.poll() is None:
  renderer.terminate()
  try:renderer.wait(timeout=5)
  except subprocess.TimeoutExpired:renderer.kill();renderer.wait()
 socket.unlink(missing_ok=True)
raise SystemExit(result if result>=0 else 128-result)
