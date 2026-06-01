#!/usr/bin/env python3

from __future__ import annotations

import argparse
import re
from pathlib import Path


HEADER_GUARD = "NOEXT_NPU_NOEXT_NPU_FIRMWARE_MANIFEST_H"
SEGMENT1_MEMSZ = 524288


def trim_trailing_zeros(data: list[int]) -> list[int]:
    end = len(data)

    while end > 0 and data[end - 1] == 0:
        end -= 1

    return data[:end]


def parse_vmem(vmem_path: Path) -> tuple[list[int], list[int]]:
    seg0: list[int] = []
    seg1: list[int] = []

    with vmem_path.open() as f:
        for raw_line in f:
            line = raw_line.strip()
            if not line or line.startswith("/*"):
                continue
            parts = line.split()
            if not parts[0].startswith("@"):
                continue

            base = int(parts[0][1:], 16) * 4
            for i, word in enumerate(parts[1:]):
                addr = base + i * 4
                value = int(word, 16)
                chunk = value.to_bytes(4, "little")
                target = seg0 if addr < 0x00100000 else seg1
                target.extend(chunk)

    return trim_trailing_zeros(seg0), trim_trailing_zeros(seg1)


def extract_prefix(reference_text: str) -> str:
    marker = "// Generated from "
    start = reference_text.index(marker)
    return reference_text[:start]


def format_array(name: str, data: list[int]) -> str:
    lines = [f"static const uint8_t {name}[{len(data)}u] = {{\n"]
    for i in range(0, len(data), 12):
        chunk = data[i : i + 12]
        rendered = ", ".join(f"0x{b:02x}" for b in chunk)
        lines.append(f"    {rendered},\n")
    lines.append("};\n")
    return "".join(lines)


def generate_manifest(reference_text: str, source_vmem: str, seg0: list[int], seg1: list[int]) -> str:
    prefix = extract_prefix(reference_text)
    seg0_filesz = len(seg0)
    seg1_filesz = len(seg1)
    total_filesz = seg0_filesz + seg1_filesz
    total_memsz = seg0_filesz + SEGMENT1_MEMSZ

    parts = [
        prefix,
        f"// Generated from {source_vmem}.\n",
        "// IMEM uses the populated bytes from 0x00000000 upward.\n",
        "// DTCM keeps the original runtime layout and zero-fills the remaining scratch area.\n\n",
        format_array("noext_npu_segment_0_data", seg0),
        "\n",
        format_array("noext_npu_segment_1_data", seg1),
        "\n",
        f"#define NOEXT_NPU_LOAD_FILE_BYTES {total_filesz}u\n",
        f"#define NOEXT_NPU_LOAD_MEMORY_BYTES {total_memsz}u\n",
        f"static const uint32_t noext_npu_load_file_bytes = {total_filesz}u;\n",
        f"static const uint32_t noext_npu_load_memory_bytes = {total_memsz}u;\n\n",
        "static const struct noext_npu_load_segment noext_npu_load_segments[2u] = {\n",
        f"  {{0x00000000u, {seg0_filesz}u, {seg0_filesz}u, noext_npu_segment_0_data}},\n",
        f"  {{0x00100000u, {seg1_filesz}u, {SEGMENT1_MEMSZ}u, noext_npu_segment_1_data}},\n",
        "};\n\n",
        f'static const char noext_npu_source_vmem[] = "{source_vmem}";\n\n',
        f"#endif  /* {HEADER_GUARD} */\n",
    ]
    return "".join(parts)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--vmem", type=Path, required=True)
    parser.add_argument("--reference", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--source-vmem", required=True)
    args = parser.parse_args()

    seg0, seg1 = parse_vmem(args.vmem)
    if not seg0:
        raise SystemExit("No IMEM data found in VMEM")
    if not seg1:
        raise SystemExit("No DTCM data found in VMEM")

    reference_text = args.reference.read_text()
    output_text = generate_manifest(reference_text, args.source_vmem, seg0, seg1)
    args.output.write_text(output_text)


if __name__ == "__main__":
    main()
