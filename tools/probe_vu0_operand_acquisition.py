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
struct state { vec vf[32], acc; word q, i, pending; };
struct runtime { state *vu; int (*sync)(runtime *, state *); word mode, calls; };
__attribute__((always_inline)) static inline vec read_vf(state *s, word index)
{
    return index == 0 ? vec{0,0,0,0x3f800000u} : s->vf[index];
}
__attribute__((always_inline)) static inline vec broadcast(word v) { return vec{v,v,v,v}; }
extern "C" int synchronize(runtime *r, state *s)
{
    ++r->calls;
    s->vf[1][2] ^= 0x12345678u;
    s->vf[2][1] ^= 0x98765432u;
    s->acc[0] ^= 17u;
    r->vu->q ^= 29u;
    return r->mode == 1;
}
template<word mask, word source, bool to_acc, bool use_acc, bool explicit_reads>
__attribute__((always_inline)) static inline int operation(state *s,runtime *r,word fs,word ft,word fd)
{
    if (!r || !r->vu || !r->sync) return 1;
    state *vu=r->vu;
    if (r->sync(r,s) || (source==2 && vu->pending)) return 1;
    vec a=read_vf(s,fs), b{}, acc{}, old{};
    if constexpr (!explicit_reads) {
        b=read_vf(s,ft); acc=vu->acc; old=to_acc?acc:read_vf(s,fd);
        word q=vu->q, i=vu->i;
        if constexpr(source==1) b=broadcast(b[2]);
        if constexpr(source==2) b=broadcast(q);
        if constexpr(source==3) b=broadcast(i);
    } else {
        if constexpr(source==0) b=read_vf(s,ft);
        if constexpr(source==1) b=broadcast(ft==0?0u:s->vf[ft][2]);
        if constexpr(source==2) b=broadcast(vu->q);
        if constexpr(source==3) b=broadcast(vu->i);
        if constexpr(use_acc || (to_acc && mask!=15)) acc=vu->acc;
        if constexpr(mask!=15) old=to_acc?acc:read_vf(s,fd);
    }
    // Integer vector expression only: isolates operand acquisition/merge,
    // not guest FMAC arithmetic, exception flags or timing.
    vec next=a+b;
    if constexpr(use_acc) next+=acc;
    if constexpr(mask!=15) {
        for(word lane=0;lane<4;++lane) if(!(mask&(8u>>lane))) next[lane]=old[lane];
    }
    if constexpr(to_acc) vu->acc=next;
    else if(fd!=0) s->vf[fd]=next;
    return 0;
}
#define GEN(name, mask, src, dst, acc) \
extern "C" int base_##name(state*s,runtime*r,word fs,word ft,word fd){return operation<mask,src,dst,acc,false>(s,r,fs,ft,fd);} \
extern "C" int cand_##name(state*s,runtime*r,word fs,word ft,word fd){return operation<mask,src,dst,acc,true>(s,r,fs,ft,fd);}
GEN(full_vector,15,0,false,false)
GEN(partial_vector,10,0,false,false)
GEN(full_broadcast,15,1,false,false)
GEN(partial_broadcast,10,1,false,false)
GEN(full_q,15,2,false,false)
GEN(partial_i,5,3,false,true)
GEN(full_acc,15,0,true,false)
GEN(partial_acc,5,1,true,true)
GEN(empty_mask,0,0,false,false)
'''

class State(ct.Structure):
    _fields_ = [('vf',ct.c_uint32*128),('acc',ct.c_uint32*4),('q',ct.c_uint32),('i',ct.c_uint32),('pending',ct.c_uint32),('pad',ct.c_uint32)]

class Runtime(ct.Structure):
    _fields_ = [('vu',ct.POINTER(State)),('sync',ct.c_void_p),('mode',ct.c_uint32),('calls',ct.c_uint32)]

NAMES = ('full_vector','partial_vector','full_broadcast','partial_broadcast','full_q','partial_i','full_acc','partial_acc','empty_mask')

def run():
    rng=random.Random(0x5900)
    total=0
    with tempfile.TemporaryDirectory() as td:
        p=pathlib.Path(td); src=p/'probe.cpp'; src.write_text(SOURCE)
        for arch,opt in itertools.product(('x86-64','x86-64-v3'),('0','3')):
            obj=p/'probe.o'; so=p/f'{arch}-{opt}.so'
            flags=['clang++','-std=c++23','-Wall','-Wextra','-Werror','-fPIC','-O'+opt,'-march='+arch]
            sp.run(flags+['-c',str(src),'-o',str(obj)],check=True)
            sp.run(flags+['-shared',str(src),'-o',str(so)],check=True)
            lib=ct.CDLL(str(so))
            asm=sp.check_output(['objdump','-d','--no-show-raw-insn',str(obj)],text=True)
            sizes={m[3]:(int(m[0],16),int(m[1],16)) for m in re.findall(r'^([0-9a-f]+) ([0-9a-f]+) (\w) (\w+)$',sp.check_output(['nm','-S','--defined-only',str(obj)],text=True),re.M)}
            bodies=re.split(r'^\s*[0-9a-f]+ <([^>]+)>:\s*$',asm,flags=re.M)
            counts={}
            for j in range(1,len(bodies),2):
                name=bodies[j]; addresses=[int(x,16) for x in re.findall(r'^\s*([0-9a-f]+):\s+\S+',bodies[j+1],re.M)]
                if name in sizes: counts[name]=sum(sizes[name][0]<=a<sizes[name][0]+sizes[name][1] for a in addresses)
            for name in NAMES:
                symbols=['base_'+name,'cand_'+name]; fns=[getattr(lib,s) for s in symbols]
                for f in fns:
                    f.argtypes=[ct.POINTER(State),ct.POINTER(Runtime),ct.c_uint32,ct.c_uint32,ct.c_uint32]; f.restype=ct.c_int
                for mode in range(7):
                    for fs,ft,fd in itertools.product((0,1,2,31),repeat=3):
                        init=State.from_buffer_copy(rng.randbytes(ct.sizeof(State))); init.pending=int(mode==2)
                        results=[]
                        for f in fns:
                            s=State.from_buffer_copy(init); other=State.from_buffer_copy(init)
                            assert ct.addressof(s)%16==0 and ct.addressof(other)%16==0
                            r=Runtime(ct.pointer(other if mode==5 else s),ct.cast(lib.synchronize,ct.c_void_p).value,mode,0)
                            if mode==3: r.sync=None
                            if mode==4: r.vu=None
                            rc=f(ct.byref(s),None if mode==0 else ct.byref(r),fs,ft,fd)
                            results.append((rc,bytes(s),bytes(other),r.calls))
                        assert results[0]==results[1],(arch,opt,name,mode,fs,ft,fd)
                        total+=1
                print(arch,opt,name,*(f'{counts[s]}/{sizes[s][1]}' for s in symbols))
    print('comparisons',total)

if __name__=='__main__': run()
