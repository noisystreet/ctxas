import struct, sys
def nv_info(blob):
    shoff = struct.unpack_from('<Q', blob, 0x28)[0]
    shent = struct.unpack_from('<H', blob, 0x3A)[0]
    shnum = struct.unpack_from('<H', blob, 0x3C)[0]
    shstr = struct.unpack_from('<H', blob, 0x3E)[0]
    so = struct.unpack_from('<Q', blob, shoff + shstr*shent + 0x18)[0]
    out = {}
    for i in range(shnum):
        o = shoff + i*shent
        no = struct.unpack_from('<I', blob, o)[0]
        end = blob.index(b'\0', so+no)
        name = blob[so+no:end].decode()
        if name.startswith('.nv.info'):
            off, size = struct.unpack_from('<QQ', blob, o+0x18)
            out[name] = blob[off:off+size]
    return out

def scan(data, want):
    """按 4 字节头 + size 扫，只看 want 里的 attr（跳过切不准的尾巴）。"""
    res, p = {}, 0
    while p + 4 <= len(data):
        fmt, attr = data[p], data[p+1]
        sz = struct.unpack_from('<H', data, p+2)[0]
        if attr in want:
            res.setdefault(attr, []).append(data[p+4:p+4+sz].hex())
        step = 4 + sz
        if step < 4 or sz > 64:   # 切歪了，停
            break
        p += step
    return res

blob = open(sys.argv[1],'rb').read()
for name, data in nv_info(blob).items():
    r = scan(data, {0x0a, 0x1b, 0x1c, 0x19})
    print(f'{name} ({len(data)}B):', {hex(k): v for k, v in r.items()})
