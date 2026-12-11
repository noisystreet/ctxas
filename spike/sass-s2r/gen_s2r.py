#!/usr/bin/env python3
"""S2R 的编码差分：改 word2 的 byte1 让 nvdisasm 判 SR 编号。

用法：python3 gen_s2r.py（需要 nvcc + nvdisasm）
"""
import struct, subprocess, tempfile
from pathlib import Path

with tempfile.TemporaryDirectory() as tmp:
    w = Path(tmp)
    src = w / 'k.cu'
    src.write_text('extern "C" __global__ void k(unsigned int* out, unsigned int x) {\n'
                   '    out[0] = x + threadIdx.x + blockIdx.x;\n}\n')
    cubin = w / 'k.cubin'
    subprocess.run(['nvcc','-cubin','-arch=sm_89',str(src),'-o',str(cubin)], check=True)
    data = bytearray(cubin.read_bytes())
    shoff = struct.unpack_from('<Q', data, 0x28)[0]
    shent = struct.unpack_from('<H', data, 0x3A)[0]
    shnum = struct.unpack_from('<H', data, 0x3C)[0]
    shstr = struct.unpack_from('<H', data, 0x3E)[0]
    so = struct.unpack_from('<Q', data, shoff + shstr * shent + 0x18)[0]
    for i in range(shnum):
        o = shoff + i * shent
        no = struct.unpack_from('<I', data, o)[0]
        end = data.index(b'\0', so + no)
        if data[so+no:end].decode().startswith('.text.'):
            text_off = struct.unpack_from('<Q', data, o + 0x18)[0]
            break
    # 找第一条 S2R（索引 1）
    idx = 1
    base = text_off + idx * 16
    print('原 word2 =', hex(int.from_bytes(data[base+8:base+12], 'little')))
    for sr in (0x00, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27):
        d = bytearray(data); d[base+9] = sr
        (w/'p.cubin').write_bytes(d)
        r = subprocess.run(['nvdisasm','-c',str(w/'p.cubin')], capture_output=True, text=True)
        if r.returncode:
            print(f'  sr={sr:#04x}: 解析失败'); continue
        rows = [l.split('*/',1)[1].strip().rstrip(';').strip()
                for l in r.stdout.splitlines() if l.strip().startswith('/*') and '*/' in l]
        print(f'  sr={sr:#04x} -> {rows[idx] if idx < len(rows) else "?"}')
