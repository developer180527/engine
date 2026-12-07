#!/usr/bin/env python3
"""One page of the whole C API, made from the headers in include/eng.

    python3 scripts/gen_api_reference.py            writes build/eng_api.md
    python3 scripts/gen_api_reference.py -o <file>

Never committed: the headers are the reference, and this is a view of them.
Each declaration is shown with the comment above it."""
import argparse
import re
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SKIP = {"engine.h", "eng_client.h", "eng_libgui_client.h"}   # an include list, and generated forwarding


def page(root: Path) -> str:
    out = ["# The engine's C API", "", "Made from `include/eng/` by `scripts/gen_api_reference.py`.", ""]
    for h in sorted(root.glob("*.h")):
        if h.name in SKIP:
            continue
        text = h.read_text(encoding="utf-8")
        names = re.findall(r"\b(eng[A-Z]\w*)\s*\(", "\n".join(
            l for l in text.splitlines() if l.startswith("ENG_API")))
        body = re.sub(r"(?m)^\s*#\s*(ifndef|define|endif|ifdef|else|if|elif)\b.*\n", "", text)
        body = re.sub(r"(?m)^ENG_EXTERN_C_(BEGIN|END)\n", "", body)
        out += [f"## {h.name}", ""]
        if names:
            out += ["Functions: " + ", ".join(f"`{n}`" for n in names), ""]
        out += ["```c", re.sub(r"\n{3,}", "\n\n", body).strip(), "```", ""]
    return "\n".join(out)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("-o", "--out", type=Path, default=REPO / "build" / "eng_api.md")
    a = ap.parse_args()
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_text(page(REPO / "include" / "eng"), encoding="utf-8")
    print(a.out)
