#!/usr/bin/env python3
"""Generate NPU firmware manifest header from ELF + vmem."""
import argparse
from pathlib import Path
from elftools.elf.elffile import ELFFile

def parse_vmem(vmem_path):
    seg0, seg1 = bytearray(), bytearray()
    with vmem_path.open() as f:
        for raw_line in f:
            line = raw_line.strip()
            if not line or line.startswith("/*"): continue
            parts = line.split()
            if not parts[0].startswith("@"): continue
            base = int(parts[0][1:], 16) * 4
            for i, word in enumerate(parts[1:]):
                addr = base + i * 4
                chunk = int(word, 16).to_bytes(4, "little")
                (seg0 if addr < 0x100000 else seg1).extend(chunk)
    while seg0 and seg0[-1] == 0: seg0.pop()
    while seg1 and seg1[-1] == 0: seg1.pop()
    return bytes(seg0), bytes(seg1)

def get_elf_symbols(elf_path):
    symbols = {}
    with open(elf_path, "rb") as f:
        elf = ELFFile(f)
        for sym in elf.get_section_by_name(".symtab").iter_symbols():
            if sym.name and sym.entry["st_size"] > 0:
                symbols[sym.name] = {"addr": sym.entry["st_value"], "size": sym.entry["st_size"]}
    return symbols

def format_array(name, data):
    lines = [f"static const uint8_t {name}[{len(data)}u] = {{\n"]
    for i in range(0, len(data), 12):
        chunk = data[i:i+12]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",\n")
    lines.append("};\n")
    return "".join(lines)

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--vmem", type=Path, required=True)
    parser.add_argument("-o", "--output", type=Path, required=True)
    args = parser.parse_args()

    seg0, seg1 = parse_vmem(args.vmem)
    syms = get_elf_symbols(args.elf)
    sa = lambda n, d=0: syms.get(n, {}).get("addr", d)
    ss = lambda n, d=0: syms.get(n, {}).get("size", d)

    lines = [
        "#ifndef KWS_NPU_FIRMWARE_MANIFEST_H_\n",
        "#define KWS_NPU_FIRMWARE_MANIFEST_H_\n\n",
        "#include <stddef.h>\n#include <stdint.h>\n\n",
        "struct noext_npu_load_segment {\n",
        "  uint32_t paddr; uint32_t filesz; uint32_t memsz; const uint8_t *data;\n",
        "};\n\n",
        f"#define NOEXT_NPU_ENTRY_POINT 0x00000000u\n",
        f"#define NOEXT_NPU_LOAD_SEGMENT_COUNT 2u\n\n",
        f"#define NOEXT_NPU_INFERENCE_INPUT_ADDR  0x{sa('pcm_input'):08x}u\n",
        f"#define NOEXT_NPU_INFERENCE_INPUT_SIZE  {ss('pcm_input', 47040)}u\n",
        f"#define NOEXT_NPU_INFERENCE_OUTPUT_ADDR 0x{sa('inference_output'):08x}u\n",
        f"#define NOEXT_NPU_INFERENCE_OUTPUT_SIZE {ss('inference_output', 4)}u\n",
        f"#define NOEXT_NPU_INFERENCE_STATUS_ADDR 0x{sa('inference_status'):08x}u\n",
        f"#define NOEXT_NPU_INFERENCE_STATUS_SIZE 4u\n",
        f"#define NOEXT_NPU_INFERENCE_MODE_ADDR   0x{sa('inference_mode'):08x}u\n",
        f"#define NOEXT_NPU_INFERENCE_COMMAND_ADDR 0x{sa('inference_command'):08x}u\n",
        f"#define NOEXT_NPU_PREPROC_CYCLES_ADDR   0x{sa('preproc_cycles'):08x}u\n",
        f"#define NOEXT_NPU_CLASSIFY_CYCLES_ADDR  0x{sa('classify_cycles'):08x}u\n",
        f"#define NOEXT_NPU_TOTAL_CYCLES_ADDR     0x{sa('total_cycles'):08x}u\n",
        f"#define NOEXT_NPU_RING_STATUS_ADDR      0x{sa('ring_status'):08x}u\n",
        f"#define NOEXT_NPU_RING_STRIDE_ADDR      0x{sa('ring_stride'):08x}u\n",
        f"#define NOEXT_NPU_RING_READ_PTR_ADDR    0x{sa('ring_read_ptr'):08x}u\n",
        f"#define NOEXT_NPU_RING_WRITE_PTR_ADDR   0x{sa('ring_write_ptr'):08x}u\n",
        f"#define NOEXT_NPU_RING_BUFFER_ADDR      0x{sa('ring_buffer'):08x}u\n",
        f"#define NOEXT_NPU_RING_BUFFER_SIZE      {ss('ring_buffer', 40960)}u\n\n",
        format_array("noext_npu_segment_0_data", seg0), "\n",
        format_array("noext_npu_segment_1_data", seg1), "\n",
    ]
    total = len(seg0) + len(seg1)
    lines += [
        f"#define NOEXT_NPU_LOAD_FILE_BYTES {total}u\n",
        f"#define NOEXT_NPU_LOAD_MEMORY_BYTES {len(seg0) + 524288}u\n\n",
        f"static const struct noext_npu_load_segment noext_npu_load_segments[2u] = {{\n",
        f"  {{0x00000000u, {len(seg0)}u, {len(seg0)}u, noext_npu_segment_0_data}},\n",
        f"  {{0x00100000u, {len(seg1)}u, 524288u, noext_npu_segment_1_data}},\n",
        f"}};\n\n",
        f"#endif\n",
    ]
    args.output.write_text("".join(lines))
    print(f"Wrote {args.output}")
    print(f"  pcm_input:        0x{sa('pcm_input'):08x} ({ss('pcm_input')} B)")
    print(f"  inference_status: 0x{sa('inference_status'):08x}")
    print(f"  inference_mode:   0x{sa('inference_mode'):08x}")
    print(f"  inference_output: 0x{sa('inference_output'):08x}")
    print(f"  ring_buffer:      0x{sa('ring_buffer'):08x} ({ss('ring_buffer')} B)")
    print(f"  ring_status:      0x{sa('ring_status'):08x}")

if __name__ == "__main__":
    main()
