#!/usr/bin/env python3
"""Convert compiled SPIR-V binaries (.spv) into a C++ header with uint32_t arrays."""

import struct
import sys
from pathlib import Path


def read_words(path: Path) -> list[int]:
    data = path.read_bytes()
    if len(data) % 4 != 0:
        raise ValueError(f"{path} size ({len(data)}) is not a multiple of 4")
    return list(struct.unpack(f"<{len(data) // 4}I", data))


def format_array(name: str, words: list[int]) -> str:
    lines = [f"static constexpr uint32_t {name}[] = {{"]
    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08x}u" for w in words[i : i + 8])
        lines.append(f"    {chunk},")
    lines.append("};")
    return "\n".join(lines)


def main() -> int:
    if len(sys.argv) != 4:
        print(f"Usage: {sys.argv[0]} <vert.spv> <frag.spv> <output.h>", file=sys.stderr)
        return 1

    vert_words = read_words(Path(sys.argv[1]))
    frag_words = read_words(Path(sys.argv[2]))
    out_path = Path(sys.argv[3])
    out_path.parent.mkdir(parents=True, exist_ok=True)

    header = (
        "#pragma once\n"
        "#include <cstdint>\n\n"
        "namespace igt {\n\n"
        + format_array("kOverlayVertSpv", vert_words)
        + "\n\n"
        + format_array("kOverlayFragSpv", frag_words)
        + "\n\n} // namespace igt\n"
    )
    out_path.write_text(header, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
