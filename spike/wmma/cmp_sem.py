#!/usr/bin/env python3
"""语义对照：同一份 PTX，ctxas 的 cubin vs ptxas 的 cubin，在 GPU 上比结果。"""
import ctypes, struct, subprocess, sys, tempfile
from pathlib import Path

CTXAS = Path('../../build/ctxas').resolve()
PTX = Path('wmma_sem.ptx').resolve()
ARCH = 'sm_89'

CONT = r'''
extern "C" __global__ void k(unsigned long long o, unsigned n) {
  unsigned *p = (unsigned*)o;
  unsigned s = n;
  #pragma unroll
  for (int i = 0; i < 64; ++i) s = (s ^ (s << 3)) + (unsigned)i;
  p[0] = s;
}
'''


def text_size(cubin: bytes) -> int:
    shoff = struct.unpack_from('<Q', cubin, 0x28)[0]
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', cubin, 0x3A)
    sec = lambda i: struct.unpack_from('<IIQQQQIIQQ', cubin, shoff + i * shentsize)
    strtab = sec(shstrndx)[4]
    for i in range(shnum):
        s = sec(i)
        start = strtab + s[0]
        if cubin[start:cubin.index(b'\0', start)].decode() == '.text.k':
            return s[5] // 16
    raise SystemExit('no .text.k')


def run(cubin: Path, words: int = 32 * 8):
    cu = ctypes.CDLL('libcuda.so.1')
    cu.cuInit(0)
    dev = ctypes.c_int()
    cu.cuDeviceGet(ctypes.byref(dev), 0)
    ctx = ctypes.c_void_p()
    cu.cuCtxCreate_v2(ctypes.byref(ctx), 0, dev)
    try:
        mod = ctypes.c_void_p()
        r = cu.cuModuleLoadData(ctypes.byref(mod), cubin.read_bytes())
        if r != 0:
            return f'load 拒绝 ({r})'
        fn = ctypes.c_void_p()
        cu.cuModuleGetFunction(ctypes.byref(fn), mod, b'k')
        dptr = ctypes.c_uint64()
        cu.cuMemAlloc_v2(ctypes.byref(dptr), words * 4)
        cu.cuMemsetD8_v2(dptr, 0, words * 4)
        p0 = ctypes.c_uint64(dptr.value)
        p1 = ctypes.c_uint32(0)
        params = (ctypes.c_void_p * 2)(ctypes.cast(ctypes.byref(p0), ctypes.c_void_p),
                                       ctypes.cast(ctypes.byref(p1), ctypes.c_void_p))
        if cu.cuLaunchKernel(fn, 1, 1, 1, 32, 1, 1, 0, None, params, None) != 0:
            return 'launch 失败'
        if cu.cuCtxSynchronize() != 0:
            return 'sync 失败'
        buf = (ctypes.c_uint32 * words)()
        cu.cuMemcpyDtoH_v2(buf, ctypes.c_void_p(dptr.value), words * 4)
        cu.cuMemFree_v2(dptr)
        return list(buf)
    finally:
        cu.cuCtxDestroy_v2(ctx)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        w = Path(tmp)
        (w / 'c.cu').write_text(CONT)
        base = w / 'base.cubin'
        subprocess.run(['nvcc', '-cubin', f'-arch={ARCH}', str(w / 'c.cu'), '-o', str(base)], check=True)
        room = text_size(base.read_bytes())
        sass = w / 'a.sass'
        r = subprocess.run([str(CTXAS), 'lower', str(PTX), '-o', str(sass)], capture_output=True, text=True)
        if r.returncode != 0:
            print('lower 失败', r.stderr[:300]); return 1
        body = [l for l in sass.read_text().splitlines() if l.strip()]
        print('room', room, 'body', len(body))
        if len(body) > room:
            print('容器不够大'); return 1
        body += ['NOP'] * (room - len(body))
        sass.write_text('\n'.join(body) + '\n')
        b = w / 'a.bin'
        subprocess.run([str(CTXAS), 'emit-text', str(sass), '-o', str(b)], check=True)
        ours = w / 'ours.cubin'
        subprocess.run([str(CTXAS), 'rebuild-cubin', str(base), '-o', str(ours), '--text', str(b), '--regcount=40'], check=True,
                       capture_output=True)
        ref = w / 'ref.cubin'
        subprocess.run(['/usr/local/cuda/bin/ptxas', '--opt-level=0', f'-arch={ARCH}', str(PTX), '-o', str(ref)], check=True)
        a = run(ours)
        bb = run(ref)
        if isinstance(a, str): print('ours:', a); return 1
        if isinstance(bb, str): print('ref:', bb); return 1
        same = a == bb
        print('一致' if same else '不一致')
        if not same:
            for i, (x, y) in enumerate(zip(a, bb)):
                if x != y:
                    print(f'  [{i}] ours={x:#010x} ref={y:#010x}')
                    if i > 20: break
        print('前 8 字（线程 0）:', [hex(v) for v in a[:8]])
        print('非零字数:', sum(1 for v in a if v))
        return 0 if same else 1


sys.exit(main())
