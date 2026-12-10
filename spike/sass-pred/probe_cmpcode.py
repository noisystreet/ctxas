#!/usr/bin/env python3
"""验证 ISETP 比较码：不改源码，改**已编译字节**，再让 nvdisasm 解码。

为什么需要这招：ptxas 对比较做 De Morgan（`a < b` 一律编成 `ISETP.GE` 并把用它的
地方翻过来），所以从 nvcc 的产物里根本看不到 LT/LE/EQ。
但 nvdisasm 的解码器认得所有比较码 —— 于是反过来：抠一条已知的 ISETP，
只改 w2 byte1 的 bit4..6，看它被判成什么指令。

用法：python3 probe_cmpcode.py（需要先跑 gen_bra.py 产出 b_lt.cubin）
"""
import subprocess

data = bytearray(open('b_lt.cubin', 'rb').read())
pat = b'\x0c\x72\x00\x00'  # ISETP.GE.U32 的 w0（小端）

for i in range(len(data) - 16):
    if data[i:i + 4] != pat:
        continue
    for code, tag in [(0x10, 'LT'), (0x20, 'EQ'), (0x30, 'LE'), (0x40, 'GT')]:
        d = bytearray(data)
        d[i + 9] = code  # w2 的 byte1，bit4..6
        fn = f'probe_{tag}.cubin'
        open(fn, 'wb').write(d)
        sass = subprocess.run(['nvdisasm', fn], capture_output=True, text=True, check=True).stdout
        hit = [l.strip() for l in sass.splitlines() if 'ISETP' in l]
        print(f'byte1={code:#04x} -> {hit[0] if hit else "<no ISETP>"}')
    break
