import subprocess, tempfile, struct, re
from pathlib import Path

SRC = '''
__global__ void k_{name}(unsigned* out, unsigned x) {{
    unsigned a = x * 3u + threadIdx.x;
    unsigned b = x ^ (threadIdx.x + 0x55u);
    out[0] = ({expr}) ? 1u : 2u;
}}
'''

REL = {
  'lt': 'a < b', 'le': 'a <= b', 'eq': 'a == b',
  'ne': 'a != b', 'gt': 'a > b', 'ge': 'a >= b',
}

for name, expr in REL.items():
    cu = Path(f'/tmp/pspike/k_{name}.cu')
    cu.write_text(SRC.format(name=name, expr=expr))
    subprocess.run(['nvcc','-arch=sm_89','-cubin','-o',f'/tmp/pspike/k_{name}.cubin',str(cu)],
                   check=True, capture_output=True)
    sass = subprocess.run(['nvdisasm', f'/tmp/pspike/k_{name}.cubin'],
                          check=True, capture_output=True, text=True).stdout
    for line in sass.splitlines():
        if 'ISETP' in line:
            print(f'{name:3s} ({expr:8s})  {line.strip()}')
            break
