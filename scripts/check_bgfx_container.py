#!/usr/bin/env python3
"""The bgfx shader container we write matches the bgfx we build (the review of 1d8e52f).

src/assets/cookers/shader/bgfx_container.cpp writes bgfx's shader binary
itself (shaderc's job, WO-147), so it copies numbers bgfx keeps in its own
sources: the container version (shaderc.cpp), each vertex attribute's id
(vertexlayout.cpp), the instance-data id, and the uniform flag bits
(bgfx_p.h). None is in a header we can static_assert against, so this reads
both sides: a bgfx update that moves any of them fails here, by name, not as
shaders that load wrong.

Run: python3 scripts/check_bgfx_container.py [root]
Exit 0 they agree, 1 they differ or a number is not found.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path


def number(text: str, pattern: str) -> int | None:
    m = re.search(pattern, text)
    return int(m.group(1), 0) if m else None


def main() -> int:
    root = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent)
    ours = (root / "src/assets/cookers/shader/bgfx_container.cpp").read_text()
    bgfx = root / "third_party/bgfx"
    shaderc = (bgfx / "tools/shaderc/shaderc.cpp").read_text()
    layout = (bgfx / "src/vertexlayout.cpp").read_text()
    private = (bgfx / "src/bgfx_p.h").read_text()
    bad: list[str] = []

    def same(what: str, mine: int | None, theirs: int | None) -> None:
        if mine is None or theirs is None or mine != theirs:
            bad.append(f"{what}: ours {mine}, bgfx's {theirs}")

    same("shader bin version", number(ours, r"kShaderBinVersion\s*=\s*(\w+)"),
         number(shaderc, r"#define\s+BGFX_SHADER_BIN_VERSION\s+(\w+)"))
    same("instance data id", number(ours, r"kInstanceDataId\s*=\s*(\w+)"),
         number(layout, r"kInstanceDataId\s*=\s*(\w+)"))
    for bit in ("kUniformFragmentBit", "kUniformSamplerBit"):
        same(bit, number(ours, bit + r"\s*=\s*(\w+)"), number(private, bit + r"\s*=\s*(\w+)"))

    theirs = {name.lower(): int(v, 16) for name, v in re.findall(r"\{\s*Attrib::(\w+),\s*(0x[0-9a-fA-F]+)\s*\}", layout)}
    mine = re.findall(r'\{"a_(\w+)",\s*(0x[0-9a-fA-F]+)\}', ours)
    if not mine or not theirs:
        bad.append("the attribute tables were not found")
    for name, v in mine:
        same(f"attribute a_{name}", int(v, 16), theirs.get(name))

    for b in bad:
        print("FAIL", b)
    if bad:
        print("check_bgfx_container: bgfx_container.cpp no longer matches third_party/bgfx; update it with bgfx")
        return 1
    print(f"check_bgfx_container: version, {len(mine)} attributes, instance id and uniform bits match bgfx")
    return 0


if __name__ == "__main__":
    sys.exit(main())
