import ctypes as ct
import itertools
import pathlib
import random
import re
import subprocess as sp
import tempfile

SOURCE = r'''
#include <stdint.h>
#include <stdbool.h>
typedef struct { uint32_t fcsr, fpr[16]; } state;
typedef struct runtime runtime;
struct runtime { volatile uint64_t attempts, slots; void (*observer)(runtime*,uint32_t); state *cpu; uint32_t trace, failed, mode; };
__attribute__((noinline,cold)) static void publish(runtime *r,uint32_t i) {
    if(r->observer && !r->failed) r->observer(r,i);
    if(r->trace) r->trace += i+1;
}
static inline void count(runtime *r,uint32_t i) {
    if(r) { ++r->attempts; ++r->slots; if(r->observer || r->trace) publish(r,i); }
}
static inline uint32_t update(uint32_t f,uint32_t v,uint32_t i) {
    if(i%3==0) return (f & ~49152u) | ((v&1)?32784u:0u) | ((v&2)?16392u:0u);
    if(i%3==1) return (f & ~8388608u) | ((v&4)?8388608u:0u);
    return f & ~49152u;
}
void observe(runtime *r,uint32_t i) {
    r->cpu->fcsr ^= 0x810008u >> (i%5);
    r->cpu->fpr[i] ^= 7u;
    if(r->mode==2 && i==1) r->observer=0;
    if(r->mode==3 && i==2) r->failed=1;
    if(r->mode==4 && i==1) r->trace=1;
}
#define BASE(i) count(r,i); s->fcsr=update(s->fcsr,s->fpr[i],i);
#define FAST(i) if(r) { ++r->attempts; ++r->slots; } f=update(f,s->fpr[i],i); s->fcsr=f;
#define R2(M) M(0) M(1)
#define R4(M) R2(M) M(2) M(3)
#define R8(M) R4(M) M(4) M(5) M(6) M(7)
#define R16(M) R8(M) M(8) M(9) M(10) M(11) M(12) M(13) M(14) M(15)
#define GEN(n) \
__attribute__((noinline)) void base##n(state*s,runtime*r){R##n(BASE)} \
void cand##n(state*s,runtime*r){if(r && (r->observer || r->trace)){base##n(s,r);return;} uint32_t f=s->fcsr; R##n(FAST)}
GEN(2) GEN(4) GEN(8) GEN(16)
'''

class State(ct.Structure):
    _fields_ = [('fcsr',ct.c_uint32),('fpr',ct.c_uint32*16)]

class Runtime(ct.Structure):
    _fields_ = [('attempts',ct.c_uint64),('slots',ct.c_uint64),('observer',ct.c_void_p),('cpu',ct.POINTER(State)),('trace',ct.c_uint32),('failed',ct.c_uint32),('mode',ct.c_uint32)]

def run():
    rng=random.Random(0x5900)
    total=0
    with tempfile.TemporaryDirectory() as td:
        p=pathlib.Path(td); src=p/'probe.c'; src.write_text(SOURCE)
        for arch,opt in itertools.product(('x86-64','x86-64-v3'),('0','3')):
            obj=p/'probe.o'; so=p/f'{arch}-{opt}.so'
            flags=['clang','-std=c11','-Wall','-Wextra','-Werror','-fPIC','-O'+opt,'-march='+arch]
            sp.run(flags+['-c',str(src),'-o',str(obj)],check=True)
            sp.run(flags+['-shared',str(src),'-o',str(so)],check=True)
            lib=ct.CDLL(str(so))
            asm=sp.check_output(['objdump','-d','--no-show-raw-insn',str(obj)],text=True)
            sizes={m[3]:int(m[1],16) for m in re.findall(r'^([0-9a-f]+) ([0-9a-f]+) (\w) (\w+)$',sp.check_output(['nm','-S','--defined-only',str(obj)],text=True),re.M)}
            bodies=re.split(r'^\s*[0-9a-f]+ <([^>]+)>:\s*$',asm,flags=re.M)
            counts={}
            for i in range(1,len(bodies),2):
                name=bodies[i]; addresses=[int(x,16) for x in re.findall(r'^\s*([0-9a-f]+):\s+\S+',bodies[i+1],re.M)]
                if name in sizes and addresses:
                    counts[name]=sum(a<addresses[0]+sizes[name] for a in addresses)
            for n in (2,4,8,16):
                names=[f'base{n}',f'cand{n}']; fns=[getattr(lib,k) for k in names]
                for f in fns:
                    f.argtypes=[ct.POINTER(State),ct.POINTER(Runtime)]; f.restype=None
                for mode in range(8):
                    for _ in range(128):
                        init=State(rng.getrandbits(32),(ct.c_uint32*16)(*(rng.getrandbits(32) for _ in range(16))))
                        results=[]
                        for f in fns:
                            s=State.from_buffer_copy(init); r=Runtime(5,7,None,ct.pointer(s),int(mode==5),int(mode==6),mode)
                            if 1<=mode<=4 or mode==6: r.observer=ct.cast(lib.observe,ct.c_void_p).value
                            f(ct.byref(s),None if mode==0 else ct.byref(r))
                            results.append((bytes(s),r.attempts,r.slots,r.trace,r.failed,bool(r.observer)))
                        assert results[0]==results[1],(arch,opt,n,mode)
                        total+=1
                b,c=names
                print(arch,opt,n,f'{counts[b]}/{sizes[b]}',f'{counts[c]}/{sizes[c]}',f'{counts[b]+counts[c]}/{sizes[b]+sizes[c]}')
    print('comparisons',total)

if __name__=='__main__': run()
