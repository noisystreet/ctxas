import struct, subprocess, tempfile
from pathlib import Path
OUT = Path('tests/golden/sass')

def read_text(cubin):
    data = cubin.read_bytes()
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
            off, size = struct.unpack_from('<QQ', data, o + 0x18)
            return data[off:off+size]
    raise SystemExit('no .text')

def disasm(cubin):
    out = subprocess.run(['nvdisasm','-c',str(cubin)], capture_output=True, text=True).stdout
    r = []
    for line in out.splitlines():
        line = line.strip()
        if line.startswith('/*') and '*/' in line:
            body = line.split('*/',1)[1].strip().rstrip(';').strip()
            if body:
                r.append(body)
    return r

def write(name, rows, note):
    p = OUT / f'{name}.txt'
    with p.open('w', encoding='utf-8') as f:
        f.write(f'# {note}\n')
        f.write('# 格式：<SASS 文本>\t<16 字节 hex>\n')
        for t, raw in rows:
            f.write(f'{t}\t{raw.hex()}\n')
    print(f'{name}: {len(rows)}')

with tempfile.TemporaryDirectory() as tmp:
    w = Path(tmp)
    src = w / 'loop.cu'
    src.write_text('''
extern "C" __global__ void k(unsigned int* out, unsigned int x, unsigned int n) {
    unsigned int acc = 0;
    for (unsigned int i = 0; i < n; i++) { acc += x * (i + 1u); }
    out[0] = acc;
}
''')
    cubin = w / 'loop.cubin'
    subprocess.run(['nvcc','-cubin','-arch=sm_89',str(src),'-o',str(cubin)], check=True, capture_output=True)
    text = read_text(cubin)
    insns = [text[i:i+16] for i in range(0, len(text), 16)]
    texts = disasm(cubin)
    assert len(insns) == len(texts), f'{len(texts)} vs {len(insns)}'

    # 真条件分支：@!P0 BRA / @!P1 BRA
    cond = [(texts[i], insns[i]) for i, t in enumerate(texts) if t.startswith('@') and 'BRA' in t]
    write('bra_cond', cond[:2], '由 spike/sass-pred/gen_control2.py 生成（循环里的真条件分支）')

    # ISETP 立即数源：第二操作数是 0x.. 形式
    imm = [(texts[i], insns[i]) for i, t in enumerate(texts)
           if t.startswith('ISETP') and '0x' in t.split(',')[-2]]
    write('isetp_imm', imm[:1], '由 spike/sass-pred/gen_control2.py 生成（立即数源，opcode 0x780c）')
