#!/usr/bin/env python3
"""hacc 真产物 e2e_wmma_half.ptx（f16 + wmma + shl.b64 + setp.s64 立即数）真机对照：ctxas vs ptxas。"""
import ctypes, struct, subprocess, sys, tempfile
from pathlib import Path

CTXAS = Path('../../build/ctxas').resolve()
PTX = Path('../../../hacc/build/tests/e2e_wmma_half.ptx').resolve()
ARCH = 'sm_80'


def make_stub(n: int) -> str:
    body = '\n'.join('\tadd.u32 \t%r' + str(i) + ', %r' + str(i - 1 if i > 1 else 1) + ', 1;'
                      for i in range(1, n))
    return ('.version 8.0\n.target sm_80\n.address_size 64\n\n'
            '.visible .entry mma_kernel(.param .u64 p0, .param .u64 p1, .param .u64 p2)\n{\n'
            '\t.reg .b64 \t%rd<4>;\n\t.reg .b32 \t%r<' + str(n + 2) + '>;\n'
            '\t.local .align 8 .b8 stub_dep[152];\n'
            '\t.shared .align 32 .b8 stub_sh[4096];\n'
            '\tld.param.u64 \t%rd1, [p2];\n' + body +
            '\n\tst.global.u32 \t[%rd1], %r' + str(n - 1) + ';\n'
            '\tmov.u64 \t%rd2, stub_dep;\n\tst.local.u32 \t[%rd2], %r1;\n'
            '\tmov.u64 \t%rd3, stub_sh;\n\tst.shared.u32 \t[%rd3], %r1;\n\tret;\n}\n')






def _patch_regcount(b: bytearray, want: int = 96) -> None:
    """把 `.nv.info.*` 里的 EIATTR_REGCOUNT（`04 2f 08 00 <sym:u32> <value:u32>`）改成 want。"""
    shoff = struct.unpack_from('<Q', b, 0x28)[0]
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', b, 0x3A)
    def sec(i):
        return struct.unpack_from('<IIQQQQIIQQ', b, shoff + i * shentsize)
    strtab = sec(shstrndx)[4]
    for i in range(shnum):
        s = sec(i)
        start = strtab + s[0]
        nm = bytes(b[start:b.index(b'\0', start)]).decode() if s[0] else ''
        if not nm.startswith('.nv.info'):
            continue
        chunk = bytes(b[s[4]:s[4] + s[5]])
        k = chunk.find(b'\x04\x2f\x08\x00')
        if k >= 0:
            struct.pack_into('<I', b, s[4] + k + 8, want)
            return

def _patch_text(stub: Path, newtext: Path, out: Path) -> None:
    b = bytearray(stub.read_bytes())
    shoff = struct.unpack_from('<Q', b, 0x28)[0]
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', b, 0x3A)
    def sec(i):
        return struct.unpack_from('<IIQQQQIIQQ', b, shoff + i * shentsize)
    strtab = sec(shstrndx)[4]
    for i in range(shnum):
        s = sec(i)
        start = strtab + s[0]
        nm = bytes(b[start:b.index(b'\0', start)]).decode()
        if nm == '.text.mma_kernel':
            data = newtext.read_bytes()
            assert len(data) == s[5], (len(data), s[5])
            b[s[4]:s[4] + s[5]] = data
            # regcount（`sh_info` 的高字节，`SHI_REGISTERS`）也要改 —— stub 只用了 10 个寄存器，
            # 不改的话驱动按 10 分配 → 跑到 R96 就 illegal instruction（真机 715）。
            info_off = shoff + i * shentsize + 44  # Elf64_Shdr.sh_info 的偏移
            info = struct.unpack_from('<I', b, info_off)[0]
            struct.pack_into('<I', b, info_off, (info & 0x00FFFFFF) | (96 << 24))
            # `.nv.info.mma_kernel` 里还有一份 EIATTR_REGCOUNT（`04 2f 08 00 <sym> <value>`）
            _patch_regcount(b)
            out.write_bytes(bytes(b))
            return
    raise SystemExit('no .text.mma_kernel')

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


def run(cubin: Path, bufs, n_out):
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
        if cu.cuModuleGetFunction(ctypes.byref(fn), mod, b'mma_kernel') != 0:
            return 'GetFunction 失败'
        ptrs = []
        for data in bufs:
            d = ctypes.c_uint64()
            cu.cuMemAlloc_v2(ctypes.byref(d), len(data))
            cu.cuMemcpyHtoD_v2(ctypes.c_void_p(d.value), data, len(data))
            ptrs.append(d)
        pv = [ctypes.c_uint64(d.value) for d in ptrs]
        params = (ctypes.c_void_p * 3)(*[ctypes.cast(ctypes.byref(x), ctypes.c_void_p) for x in pv])
        if cu.cuLaunchKernel(fn, 1, 1, 1, 32, 1, 1, 0, None, params, None) != 0:
            return 'launch 失败'
        rv = cu.cuCtxSynchronize()
        if rv != 0:
            return 'sync 失败 (%d)' % rv
        out = (ctypes.c_uint32 * n_out)()
        cu.cuMemcpyDtoH_v2(out, ctypes.c_void_p(ptrs[2].value), n_out * 4)
        return list(out)
    finally:
        cu.cuCtxDestroy_v2(ctx)


def main():
    # a, b: 256 个 f32（小整数，f16 可精确表示）；out: 256 个 f32（0）
    a = b''.join(struct.pack('<f', float((i % 7) - 3)) for i in range(256))
    b = b''.join(struct.pack('<f', float((i % 5) - 2)) for i in range(256))
    o = b'\0' * 1024
    with tempfile.TemporaryDirectory() as tmp:
        w = Path(tmp)
        (w / 'stub.ptx').write_text(make_stub(260))
        stub = w / 'stub.cubin'
        subprocess.run(['ptxas', '--opt-level=0', '-arch=' + ARCH, str(w / 'stub.ptx'), '-o', str(stub)], check=True)
        sass = w / 'a.sass'
        r = subprocess.run([str(CTXAS), 'lower', str(PTX), '-o', str(sass)], capture_output=True, text=True)
        if r.returncode != 0:
            print('lower 失败', r.stderr[:400])
            return 1
        room = text_insns(stub.read_bytes(), '.text.mma_kernel')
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
        # ⚠️ 不走 rebuild-cubin：它会丢 `.nv.shared.*`（SHT_NOBITS）→ 驱动看到 static shared = 0
        # → generic 访问 shared 窗口就「out of bounds」→ 700。改成**原地替换 .text 字节**。
        _patch_text(stub, binf, ours)
        ref = w / 'ref.cubin'
        subprocess.run(['ptxas', '-arch=' + ARCH, str(PTX), '-o', str(ref)], check=True)
        x = run(ours, (a, b, o), 256)
        y = run(ref, (a, b, o), 256)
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
        print('out[0..3] =', [hex(v) for v in x[:4]], '非零:', sum(1 for v in x if v))
        return 0 if same else 1


sys.exit(main())
