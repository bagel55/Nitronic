# mstack-sym.py STACKS STOREPATH...: names each frame in a library under the store paths with addr2line,
# reading the matching debug output (pass the out and debug outputs) by build ID; writes STACKS.sym.
# Needs readelf and addr2line (nix shell nixpkgs#binutils).
# sym.py STACKS LIBDIR... : rewrite libmutter/libst/libshell frames with addr2line names; writes STACKS.sym
import sys, re, subprocess, os, glob, collections
stacks=sys.argv[1]; dirs=sys.argv[2:]
libs={}
for d in dirs:
    for p in glob.glob(d+'/lib/**/*.so*', recursive=True):
        if os.path.isfile(p): libs.setdefault(os.path.basename(p), os.path.realpath(p))
dbg={}
for d in dirs:
    for p in glob.glob(d+'/lib/debug/.build-id/*/*.debug'): dbg[p.split('/')[-2]+p.split('/')[-1][:-6]]=p
def debugfile(lib):
    p=libs.get(lib)
    if not p: return None
    out=subprocess.run(['readelf','-n',p],capture_output=True,text=True).stdout
    m=re.search(r'Build ID: ([0-9a-f]+)',out)
    return dbg.get(m.group(1)) if m else None
lines=[l.rstrip('\n').split(';') for l in open(stacks)]
want=collections.defaultdict(set)
for fr in lines:
    for f in fr:
        lib=f.split('!')[0]; off=f.split('@')[-1]
        if lib in libs: want[lib].add(off)
names={}
for lib,offs in want.items():
    df=debugfile(lib) or libs[lib]
    offs=sorted(offs)
    out=subprocess.run(['addr2line','-f','-C','-e',df]+[hex(int(o,16)-1) for o in offs],capture_output=True,text=True).stdout.split('\n')
    for i,o in enumerate(offs): names[(lib,o)]=out[2*i]
with open(stacks+'.sym','w') as w:
    for fr in lines:
        res=[]
        for f in fr:
            lib=f.split('!')[0]; off=f.split('@')[-1]
            n=names.get((lib,off))
            res.append(lib+'!'+n+'+0x0@'+off if n else f)
        w.write(';'.join(res)+'\n')
