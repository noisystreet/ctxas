#!/usr/bin/env python3
"""hacc 真产物 e2e_half_convert.ptx（f32 → f16 → f32）真机对照：ctxas vs ptxas 的 cubin。"""
import ctypes, struct, subprocess, sys, tempfile
from pathlib import Path

CTXAS = Path('../../build/ctxas').resolve()
PTX = Path('../../../hacc/build/tests/e2e_half_convert.ptx').resolve()
ARCH = 'sm_80'


def make_stub(n: int) -> str:
    body = '\n'.join('\tadd.u32 \t%r' + str(i) + ', %r' + str(i - 1 if i > 1 else 1) + ', 1;'
                      for i in range(1, n))
    return ('.version 8.0\n.target sm_80\n.address_size 64\n\n'
            '.visible .entry roundtrip_k(.param .u64 p0, .param .u64 p1, .param .u32 p2)\n{\n'
            '\t.reg .b64 \t%rd<4>;\n\t.reg .b32 \t%r<' + str(n + 2) + '>;\n'
            '\t.local .align 8 .b8 stub_dep[8];\n'
            '\tld.param.u64 \t%rd1, [p1];\n' + body +
            '\n\tst.global.u32 \t[%rd1], %r' + str(n - 1) + ';\n'
            '\tmov.u64 \t%rd2, stub_dep;\n\tst.local.u32 \t[%rd2], %r1;\n\tret;\n}\n')


def text_insns(cubin: bytes, name: str) -> int:
    shoff = struct.unpack_from('<Q', cubin, 0x28)[0]
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', cubin, 0x3A)
    sec = lambda i: struct.unpack_from('<IIQQQQIIQQ', cubin, shoff + i * shentsize)
    strtab = sec(shstrndx)[4]
    for i in range(shnum):
        s = sec(i)
        start = strtab + s[0]
        if cubin[start:cubin.index(b'\0', start)].decode() == name:
            return s[5] // 16
    raise SystemExit('no ' + name)


def run(cubin: Path, inp, n):
    cu = ctypes.CDLL('libcuda.so.1')
    cu.cuInit(0)
    dev = ctypes.c_int()
    cu.cuDeviceGet(ctypes.byref(dev), 0)
    ctx = ctypes.c_void_p()
    cu.cuCtxCreate_v2(ctypes.byref(ctx), 0, dev)
    try:
        mod = ctypes.c_void_p()
        if cu.cuModuleLoadData(ctypes.byref(mod), cubin.read_bytes()) != 0:
            return 'load 拒绕'
        fn = ctypes.c_void_p()
        if cu.cuModuleGetFunction(ctypes.byref(fn), mod, b'roundtrip_k') != 0:
            return 'GetFunction 失败'
        d_in = ctypes.c_uint64()
        d_out = ctypes.c_uint64()
        cu.cuMemAlloc_v2(ctypes.byref(d_in), len(inp))
        cu.cuMemcpyHtoD_v2(ctypes.c_void_p(d_in.value), inp, len(inp))
        cu.cuMemAlloc_v2(ctypes.byref(d_out), len(inp))
        cu.cuMemsetD8_v2(d_out, 0, len(inp))
        p0 = ctypes.c_uint64(d_in.value)
        p1 = ctypes.c_uint64(d_out.value)
        p2 = ctypes.c_uint32(n)
        params = (ctypes.c_void_p * 3)(ctypes.cast(ctypes.byref(p0), ctypes.c_void_p),
                                       ctypes.cast(ctypes.byref(p1), ctypes.c_void_p),
                                       ctypes.cast(ctypes.byref(p2), ctypes.c_void_p))
        if cu.cuLaunchKernel(fn, 1, 1, 1, 32, 1, 1, 0, None, params, None) != 0:
            return 'launch 失败'
        rv = cu.cuCtxSynchronize()
        if rv != 0:
            return 'sync 失败 (%d)' % rv
        out = (ctypes.c_uint32 * (len(inp) // 4))()
        cu.cuMemcpyDtoH_v2(out, ctypes.c_void_p(d_out.value), len(inp))
        return list(out)
    finally:
        cu.cuCtxDestroy_v2(ctx)


def main():
    vals = [1.0, -2.5, 0.25, 3.0, 1.5, -0.125, 7.0, 0.0625] * 4
    inp = b''.join(struct.pack('<f', v) for v in vals)
    n = 32
    with tempfile.TemporaryDirectory() as tmp:
        w = Path(tmp)
        (w / 'stub.ptx').write_text(make_stub(120))
        stub = w / 'stub.cubin'
        subprocess.run(['ptxas', '--opt-level=0', '-arch=' + ARCH, str(w / 'stub.ptx'), '-o', str(stub)], check=True)
        sass = w / 'a.sass'
        r = subprocess.run([str(CTXAS), 'lower', str(PTX), '-o', str(sass)], capture_output=True, text=True)
        if r.returncode != 0:
            print('lower 失败', r.stderr[:400])
            return 1
        room = text_insns(stub.read_bytes(), '.text.roundtrip_k')
        lines = [l for l in sass.read_text().splitlines() if l.strip()]
        print('room', room, 'body', len(lines))
        if len(lines) > room:
            print('stub 不够大')
            return 1
        lines += ['NOP'] * (room - len(lines))
        sass.write_text('\n'.join(lines) + '\n')
        binf = w / 'a.bin'
        subprocess.run([str(CTXAS), 'emit-text', str(sass), '-o', str(binf)], check=True)
        ours = w / 'ours.cubin'
        rr = subprocess.run([str(CTXAS), 'rebuild-cubin', str(stub), '-o', str(ours),
                             '--text', str(binf), '--regcount=64'], capture_output=True, text=True)
        if rr.returncode != 0:
            print('rebuild 失败', rr.stderr[:400])
            return 1
        ref = w / 'ref.cubin'
        subprocess.run(['ptxas', '-arch=' + ARCH, str(PTX), '-o', str(ref)], check=True)
        x = run(ours, inp, n)
        y = run(ref, inp, n)
        if isinstance(x, str):
            print('ours:', x); return 1
        if isinstance(y, str):
            print('ref:', y); return 1
        same = x == y
        print('一致' if same else '不一致')
        if not same:
            bad = [i for i in range(len(x)) if x[i] != y[i]]
            print('不同的字数:', len(bad), '前几个:', bad[:8])
            for i in bad[:8]:
                print('  [{}] ours={:#010x} ref={:#010x}'.format(i, x[i], y[i]))
        print('out[0..3] =', [hex(v) for v in x[:4]])
        return 0 if same else 1


sys.exit(main())
