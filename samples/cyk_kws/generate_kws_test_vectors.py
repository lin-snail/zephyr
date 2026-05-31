#!/usr/bin/env python3
"""Generate VMEM and C header files from kws_test_vectors.npz.

Layout rules:
- Sections are packed in NPZ key order.
- Each section starts at a 16-byte aligned byte offset.
- Numeric arrays use NumPy's native little-endian byte layout in C order.
- Fixed-width byte strings are emitted as their raw bytes.
- Scalar strings are emitted as raw bytes without a trailing NUL.
- The VMEM is emitted as 32-bit little-endian words with word-based @addresses.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import math
import sys

import numpy as np


ALIGNMENT = 16
WORDS_PER_LINE = 7


@dataclass
class Section:
    name: str
    offset: int
    size: int
    dtype: str
    shape: tuple[int, ...]


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) // alignment * alignment


def array_to_bytes(array: np.ndarray) -> bytes:
    if array.dtype.kind in {"i", "u", "f", "b"}:
        data = np.ascontiguousarray(array)
        if data.dtype.byteorder == ">":
            data = data.byteswap().newbyteorder()
        return data.tobytes(order="C")

    if array.dtype.kind == "S":
        if array.shape == ():
            return bytes(array.item())
        return np.ascontiguousarray(array).tobytes(order="C")

    raise TypeError(f"Unsupported dtype for VMEM export: {array.dtype}")


def build_blob(npz_path: Path) -> tuple[list[Section], bytes]:
    npz = np.load(npz_path, allow_pickle=True)
    blob = bytearray()
    sections: list[Section] = []

    for name in npz.files:
        array = npz[name]
        payload = array_to_bytes(array)
        offset = align_up(len(blob), ALIGNMENT)
        if offset > len(blob):
            blob.extend(b"\x00" * (offset - len(blob)))
        blob.extend(payload)
        sections.append(
            Section(
                name=name,
                offset=offset,
                size=len(payload),
                dtype=str(array.dtype),
                shape=tuple(array.shape),
            )
        )

    return sections, bytes(blob)


def blob_to_words(blob: bytes) -> list[int]:
    padded_size = align_up(len(blob), 4)
    blob = blob + b"\x00" * (padded_size - len(blob))
    return [int.from_bytes(blob[i : i + 4], "little") for i in range(0, len(blob), 4)]


def write_vmem(vmem_path: Path, npz_name: str, sections: list[Section], words: list[int]) -> None:
    with vmem_path.open("w", encoding="ascii") as f:
        f.write("/* Auto-generated from ")
        f.write(npz_name)
        f.write(" */\n")
        f.write("/* Section layout (byte offsets):\n")
        for section in sections:
            f.write(
                f" * {section.name}: offset=0x{section.offset:08X} "
                f"size=0x{section.size:08X} dtype={section.dtype} shape={section.shape}\n"
            )
        f.write(" */\n")

        for start in range(0, len(words), WORDS_PER_LINE):
            chunk = words[start : start + WORDS_PER_LINE]
            f.write(f"@{start:08X} ")
            f.write(" ".join(f"{word:08X}" for word in chunk))
            f.write("\n")


def macro_name(stem: str) -> str:
    return "".join(ch if ch.isalnum() else "_" for ch in stem).upper()


def write_header(
    header_path: Path,
    vmem_name: str,
    array_stem: str,
    sections: list[Section],
    words: list[int],
) -> None:
    guard = f"SAMPLES_CYK_KWS_{macro_name(header_path.stem)}_H_"
    count_macro = f"{macro_name(array_stem)}_WORDS"
    array_name = f"{array_stem}_words"

    with header_path.open("w", encoding="ascii") as f:
        f.write("// Auto-generated test vector image.\n")
        f.write("// Generated from: ")
        f.write(vmem_name)
        f.write("\n")
        f.write("#ifndef ")
        f.write(guard)
        f.write("\n#define ")
        f.write(guard)
        f.write("\n\n#include <stddef.h>\n#include <stdint.h>\n\n")
        f.write("/* Section layout (byte offsets):\n")
        for section in sections:
            f.write(
                f" * {section.name}: offset=0x{section.offset:08X} "
                f"size=0x{section.size:08X} dtype={section.dtype} shape={section.shape}\n"
            )
        f.write(" */\n")
        for section in sections:
            f.write(
                f"#define {macro_name(section.name)}_OFFSET 0x{section.offset:08X}u\n"
            )
            f.write(
                f"#define {macro_name(section.name)}_SIZE   0x{section.size:08X}u\n"
            )
        f.write("\n")
        f.write(f"#define {count_macro} ({len(words)}u)\n\n")
        f.write(f"static const uint32_t {array_name}[{count_macro}] = {{\n")
        for start in range(0, len(words), 4):
            chunk = words[start : start + 4]
            line = "  " + ", ".join(f"0x{word:08x}u" for word in chunk)
            if start + len(chunk) < len(words):
                line += ","
            f.write(line)
            f.write("\n")
        f.write("};\n\n")
        f.write("#endif  // ")
        f.write(guard)
        f.write("\n")


def main() -> int:
    base_dir = Path(__file__).resolve().parent
    npz_path = base_dir / "kws_test_vectors.npz"
    vmem_path = base_dir / "kws_test_vectors.vmem"
    header_path = base_dir / "kws_test_vectors.h"

    sections, blob = build_blob(npz_path)
    words = blob_to_words(blob)
    write_vmem(vmem_path, npz_path.name, sections, words)
    write_header(header_path, vmem_path.name, "kws_test_vectors", sections, words)

    print(f"wrote {vmem_path}")
    print(f"wrote {header_path}")
    print(f"sections={len(sections)} bytes={len(blob)} words={len(words)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
