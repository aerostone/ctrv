#!/usr/bin/env python3
"""从 resources/ctrv.svg 生成 resources/ctrv.ico（Windows 唯一图标源）。

Linux 端（install-linux.sh）也用同一 SVG 转 PNG，因此两端图标完全一致。
用法：python3 tools/make_icon.py [svg] [ico]
依赖：rsvg-convert、Pillow。
"""
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image

SIZES = [16, 20, 24, 32, 48, 64, 128, 256]


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    svg = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "resources" / "ctrv.svg"
    ico = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "resources" / "ctrv.ico"
    with tempfile.TemporaryDirectory() as tmp:
        images = []
        for size in SIZES:
            png = Path(tmp) / f"ctrv-{size}.png"
            subprocess.run(
                ["rsvg-convert", "-w", str(size), "-h", str(size),
                 str(svg), "-o", str(png)],
                check=True,
            )
            images.append(Image.open(png).convert("RGBA"))
        base = images[-1]  # 256x256 作基准，PIL 按 sizes 裁剪缩放
        base.save(ico, format="ICO", sizes=[(s, s) for s in SIZES])
    print(f"wrote {ico} from {svg} ({len(SIZES)} sizes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
