#!/usr/bin/env python3
"""BAR.SYNC 的字段定位：用 ptxas 汇编 `bar.sync N` 样本，提取真字节。

用法：python3 gen_bar.py
"""
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ARCH = "sm_80"

PTX = """\
.version 7.0
.target sm_80
.address_size 64
.visible .entry k(.param .u64 p)
{{
  .reg .b64 %rd<2>;
  ld.param.u64 %rd1, [p];
  bar.sync {n};
  ret;
}}
"""


def main() -> int:
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        for n in (0, 1, 2):
            src = work / f"b{n}.ptx"
            src.write_text(PTX.format(n=n), encoding="utf-8")
            cubin = work / f"b{n}.cubin"
            subprocess.run(["ptxas", f"-arch={ARCH}", str(src), "-o", str(cubin)],
                           check=True, capture_output=True)
            r = subprocess.run(["nvdisasm", "-c", "-hex", str(cubin)],
                               capture_output=True, text=True)
            for ln in r.stdout.splitlines():
                if "BAR" in ln:
                    print(f"bar.sync {n}: {ln.strip()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
