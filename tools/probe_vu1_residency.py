import ctypes as ct
import itertools
import pathlib
import random
import re
import subprocess as sp
import tempfile

SOURCE = r'''
#include <cstdint>
using word = uint32_t;
using vec = word __attribute__((vector_size(16)));
struct state { vec vf[4], acc; word pc, steps; };
struct events { word count, hash, fail; };
using hook = bool (*)(events*,word,word);
extern "C" bool observe(events *e,word pc,word value)
{
    ++e->count; e->hash=(e->hash*33u)^pc^value;
    return e->fail != pc+1;
}
static inline vec read(const vec *vf,word index)
{
    return index==0?vec{0,0,0,0x3f800000u}:vf[index];
}
template<bool partial> static inline void pair(vec *vf,vec &acc,word pc)
{
    // Lower and upper read before writes; lower commits first.
    const word dst=1+pc%3, src=1+(pc+1)%3;
    const vec lower=read(vf,src), upper=read(vf,dst)+read(vf,src)+acc;
    if constexpr(partial) {
        vf[src][0]=lower[1]; vf[src][2]=lower[3];
        vf[dst][1]=upper[1]; vf[dst][3]=upper[3];
        acc[0]=upper[0]; acc[2]=upper[2];
    } else {
        vf[src]=lower; vf[dst]=upper; acc=upper;
    }
}
template<bool local,bool partial,bool dynamic>
__attribute__((always_inline)) static inline word execute(state *s,events *e,hook cb,word entry,word budget)
{
    vec temporary[4], accumulator;
    vec *vf=s->vf; vec *acc=&s->acc;
    if constexpr(local) {
        for(word i=1;i<4;++i) temporary[i]=vf[i];
        accumulator=*acc; vf=temporary; acc=&accumulator;
    }
    word pc=dynamic?entry:0, steps=0; bool ok=true;
    for(;pc<8 && steps<budget;++pc) {
        pair<partial>(vf,*acc,pc); ++steps;
        if(cb && !cb(e,pc,read(vf,1)[0])) {ok=false;break;}
    }
    if constexpr(local) {
        for(word i=1;i<4;++i) s->vf[i]=vf[i];
        s->acc=*acc;
    }
    s->pc=pc; s->steps=steps; return ok?steps:0;
}
#define GEN(name,partial,dynamic) \
extern "C" word base_##name(state*s,events*e,hook cb,word entry,word budget){return execute<false,partial,dynamic>(s,e,cb,entry,budget);} \
extern "C" word pilot_##name(state*s,events*e,hook cb,word entry,word budget){return execute<true,partial,dynamic>(s,e,cb,entry,budget);}
GEN(static_full,false,false)
GEN(static_partial,true,false)
GEN(dynamic_full,false,true)
GEN(dynamic_partial,true,true)
'''

class State(ct.Structure):
    _fields_=[('vf',ct.c_uint32*16),('acc',ct.c_uint32*4),('pc',ct.c_uint32),('steps',ct.c_uint32),('pad',ct.c_uint32*2)]

class Events(ct.Structure):
    _fields_=[('count',ct.c_uint32),('hash',ct.c_uint32),('fail',ct.c_uint32)]

NAMES=('static_full','static_partial','dynamic_full','dynamic_partial')

def run():
    rng=random.Random(0x5900); total=0
    with tempfile.TemporaryDirectory() as td:
        p=pathlib.Path(td); src=p/'probe.cpp'; src.write_text(SOURCE)
        for arch,opt in itertools.product(('x86-64','x86-64-v3'),('0','3')):
            obj=p/'probe.o'; so=p/f'{arch}-{opt}.so'
            flags=['clang++','-std=c++23','-Wall','-Wextra','-Werror','-fPIC','-O'+opt,'-march='+arch]
            sp.run(flags+['-c',str(src),'-o',str(obj)],check=True)
            sp.run(flags+['-shared',str(src),'-o',str(so)],check=True)
            lib=ct.CDLL(str(so)); cb=ct.cast(lib.observe,ct.c_void_p)
            asm=sp.check_output(['objdump','-d','--no-show-raw-insn',str(obj)],text=True)
            sizes={m[3]:(int(m[0],16),int(m[1],16)) for m in re.findall(r'^([0-9a-f]+) ([0-9a-f]+) (\w) (\w+)$',sp.check_output(['nm','-S','--defined-only',str(obj)],text=True),re.M)}
            bodies=re.split(r'^\s*[0-9a-f]+ <([^>]+)>:\s*$',asm,flags=re.M); counts={}
            for j in range(1,len(bodies),2):
                name=bodies[j]
                if name in sizes:
                    insns=[(int(a,16),op) for a,op in re.findall(r'^\s*([0-9a-f]+):\s+(.+)$',bodies[j+1],re.M) if sizes[name][0]<=int(a,16)<sizes[name][0]+sizes[name][1]]
                    counts[name]=(len(insns),sum('%rsp' in op or '%rbp' in op for _,op in insns))
            for name in NAMES:
                symbols=['base_'+name,'pilot_'+name]; fns=[getattr(lib,s) for s in symbols]
                for f in fns:
                    f.argtypes=[ct.POINTER(State),ct.POINTER(Events),ct.c_void_p,ct.c_uint32,ct.c_uint32]; f.restype=ct.c_uint32
                for entry,budget,mode in itertools.product(range(9),(0,1,3,8),(0,1,2,3)):
                    for _ in range(16):
                        init=State.from_buffer_copy(rng.randbytes(ct.sizeof(State))); results=[]
                        for f in fns:
                            s=State.from_buffer_copy(init); assert ct.addressof(s)%16==0
                            e=Events(0,0,entry+1 if mode==2 else 5 if mode==3 else 0)
                            rc=f(ct.byref(s),ct.byref(e),None if mode==0 else cb,entry,budget)
                            results.append((rc,bytes(s),bytes(e)))
                        assert results[0]==results[1],(arch,opt,name,entry,budget,mode)
                        total+=1
                print(arch,opt,name,*(f'{counts[s][0]}/{sizes[s][1]}/{counts[s][1]}' for s in symbols))
    print('comparisons',total)

if __name__=='__main__': run()
