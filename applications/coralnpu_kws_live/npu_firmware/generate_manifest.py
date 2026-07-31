#!/usr/bin/env python3
"""Generate kws_firmware_manifest.h from NPU firmware ELF."""

import sys
import struct
import shutil
from pathlib import Path

def read_elf_segments(elf_path):
    """Read ELF and extract loadable segments."""
    with open(elf_path, 'rb') as f:
        data = f.read()

    # ELF32 header
    if data[:4] != b'\x7fELF':
        raise ValueError("Not an ELF file")

    e_phoff = struct.unpack_from('<I', data, 28)[0]
    e_phentsize = struct.unpack_from('<H', data, 42)[0]
    e_phnum = struct.unpack_from('<H', data, 44)[0]

    segments = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = struct.unpack_from('<I', data, off)[0]
        p_offset = struct.unpack_from('<I', data, off + 4)[0]
        p_vaddr = struct.unpack_from('<I', data, off + 8)[0]
        p_filesz = struct.unpack_from('<I', data, off + 16)[0]
        p_memsz = struct.unpack_from('<I', data, off + 20)[0]

        if p_type == 1:  # PT_LOAD
            seg_data = data[p_offset:p_offset + p_filesz]
            segments.append({
                'vaddr': p_vaddr,
                'filesz': p_filesz,
                'memsz': p_memsz,
                'data': seg_data,
            })

    return segments

def read_elf_symbols(elf_path):
    """Read ELF symbol table and return dict of name -> (addr, size)."""
    import subprocess
    nm = shutil.which('riscv64-unknown-elf-nm') or shutil.which('riscv32-unknown-elf-nm')
    if nm is None:
        for candidate in (
            '/home/user008/riscv-tools/bin/riscv64-unknown-elf-nm',
            '/opt/riscv/bin/riscv64-unknown-elf-nm',
        ):
            if Path(candidate).is_file():
                nm = candidate
                break
    if nm is None:
        raise RuntimeError('Cannot find RISC-V nm tool')
    result = subprocess.run([nm, '-S', elf_path], capture_output=True, text=True)
    symbols = {}
    for line in result.stdout.strip().split('\n'):
        parts = line.split()
        if len(parts) >= 4:
            addr, size, typ, name = parts[0], parts[1], parts[2], parts[3]
            symbols[name] = (int(addr, 16), int(size, 16))
    return symbols

def generate_header(segments, symbols, output_path):
    """Generate the manifest header file."""
    lines = []
    lines.append('#ifndef KWS_NPU_FIRMWARE_MANIFEST_H_')
    lines.append('#define KWS_NPU_FIRMWARE_MANIFEST_H_')
    lines.append('')
    lines.append('#include <stddef.h>')
    lines.append('#include <stdint.h>')
    lines.append('')
    lines.append('struct noext_npu_load_segment {')
    lines.append('  uint32_t paddr; uint32_t filesz; uint32_t memsz; const uint8_t *data;')
    lines.append('};')
    lines.append('')
    lines.append(f'#define NOEXT_NPU_ENTRY_POINT 0x{0:08x}u')
    lines.append(f'#define NOEXT_NPU_LOAD_SEGMENT_COUNT {len(segments)}u')
    lines.append('')

    # Symbol addresses
    sym_map = {
        'pcm_input': 'NOEXT_NPU_INFERENCE_INPUT',
        'inference_output': 'NOEXT_NPU_INFERENCE_OUTPUT',
        'inference_status': 'NOEXT_NPU_INFERENCE_STATUS',
        'inference_mode': 'NOEXT_NPU_INFERENCE_MODE',
        'inference_command': 'NOEXT_NPU_INFERENCE_COMMAND',
        'preproc_cycles': 'NOEXT_NPU_PREPROC_CYCLES',
        'classify_cycles': 'NOEXT_NPU_CLASSIFY_CYCLES',
        'total_cycles': 'NOEXT_NPU_TOTAL_CYCLES',
        'ring_status': 'NOEXT_NPU_RING_STATUS',
        'ring_stride': 'NOEXT_NPU_RING_STRIDE',
        'ring_read_ptr': 'NOEXT_NPU_RING_READ_PTR',
        'ring_write_ptr': 'NOEXT_NPU_RING_WRITE_PTR',
        'ring_buffer': 'NOEXT_NPU_RING_BUFFER',
        'npu_log': 'NOEXT_NPU_LOG',
        'npu_log_head': 'NOEXT_NPU_LOG_HEAD',
        'init_done': 'NOEXT_NPU_INIT_DONE',
        'ring_ready': 'NOEXT_NPU_RING_READY',
    }

    for sym, macro in sym_map.items():
        if sym in symbols:
            addr, size = symbols[sym]
            lines.append(f'#define {macro}_ADDR  0x{addr:08x}u')
            if size > 0:
                lines.append(f'#define {macro}_SIZE  {size}u')

    # Ring buffer size
    if 'ring_buffer' in symbols:
        _, size = symbols['ring_buffer']
        lines.append(f'#define NOEXT_NPU_RING_BUFFER_SIZE  {size}u')

    lines.append('')

    # Segment data arrays
    for i, seg in enumerate(segments):
        var_name = f'noext_npu_segment_{i}_data'
        lines.append(f'static const uint8_t {var_name}[{seg["filesz"]}u] = {{')
        # Write hex bytes, 12 per line
        hex_bytes = seg['data']
        for j in range(0, len(hex_bytes), 12):
            chunk = hex_bytes[j:j+12]
            hex_str = ', '.join(f'0x{b:02x}' for b in chunk)
            if j + 12 < len(hex_bytes):
                hex_str += ','
            lines.append(f'    {hex_str}')
        lines.append('};')
        lines.append('')

    # Segment table
    lines.append(f'static const struct noext_npu_load_segment noext_npu_load_segments[{len(segments)}u] = {{')
    for i, seg in enumerate(segments):
        lines.append(f'  {{0x{seg["vaddr"]:08x}u, {seg["filesz"]}u, {seg["memsz"]}u, noext_npu_segment_{i}_data}},')
    lines.append('};')
    lines.append('')
    lines.append(f'#define NOEXT_NPU_LOAD_FILE_BYTES {sum(s["filesz"] for s in segments)}u')
    lines.append('')
    lines.append('#endif /* KWS_NPU_FIRMWARE_MANIFEST_H_ */')

    with open(output_path, 'w') as f:
        f.write('\n'.join(lines) + '\n')

def main():
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <elf_file> <output_header>")
        sys.exit(1)

    elf_path = sys.argv[1]
    output_path = sys.argv[2]

    print(f"Reading ELF: {elf_path}")
    segments = read_elf_segments(elf_path)
    print(f"Found {len(segments)} loadable segments")

    symbols = read_elf_symbols(elf_path)
    print(f"Found {len(symbols)} symbols")

    generate_header(segments, symbols, output_path)
    print(f"Generated: {output_path}")

if __name__ == '__main__':
    main()
