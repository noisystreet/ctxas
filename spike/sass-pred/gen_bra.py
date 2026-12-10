import subprocess
from pathlib import Path

TPL = '''
__global__ void k_{name}(unsigned* out, unsigned x) {{
    unsigned a = x * 3u + threadIdx.x;
    unsigned b = x ^ (threadIdx.x + 0x55u);
    unsigned r = 0;
    asm("{{ .reg .pred p; setp.{rel}.u32 p, %1, %2; @p bra D%=; add.u32 %0, %0, 7; D%=: }}"
        : "+r"(r) : "r"(a), "r"(b));
    out[0] = r;
}}
'''

REL = ['lt', 'le', 'eq', 'ne', 'gt', 'ge']
for rel in REL:
    p = Path(f'/tmp/pspike/b_{rel}.cu')
    p.write_text(TPL.format(name=f'b_{rel}', rel=rel))
    subprocess.run(['nvcc','-arch=sm_89','-cubin','-o',f'/tmp/pspike/b_{rel}.cubin',str(p)],
                   check=True, capture_output=True)
    sass = subprocess.run(['nvdisasm', f'/tmp/pspike/b_{rel}.cubin'],
                          check=True, capture_output=True, text=True).stdout
    hits = [l.strip() for l in sass.splitlines() if 'ISETP' in l or 'BRA' in l]
    print(f'--- setp.{rel}')
    for h in hits: print('   ', h)
