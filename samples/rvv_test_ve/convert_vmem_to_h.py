#!/usr/bin/env python3
# Convert a .vmem (srecord-style) file to a .h header for Zephyr CoralNPU tests.

import re
import sys
import os
from collections import OrderedDict

def parse_vmem(filepath):
    """Parse a .vmem file and return dict of {address: [word, ...]}."""
    data = OrderedDict()
    with open(filepath) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('/*') or line.startswith('//') or line.startswith('#'):
                continue
            # Match @ADDR WORD WORD ...
            m = re.match(r'@([0-9A-Fa-f]+)\s+(.*)', line)
            if not m:
                continue
            addr = int(m.group(1), 16)
            words_str = m.group(2).strip()
            words = [int(w, 16) for w in words_str.split()]
            for i, w in enumerate(words):
                data[addr + i] = w
    return data

def find_segments(data, zero_gap_threshold=64):
    """Split data into segments at large zero-filled gaps.

    A segment is a contiguous range of non-zero words, optionally with
    small zero gaps inside.  When a run of >= zero_gap_threshold
    consecutive zero words is found, a new segment starts.
    """
    if not data:
        return []
    addrs = sorted(data.keys())

    # Trim leading/trailing zeros
    while addrs and data.get(addrs[0], 0) == 0:
        addrs.pop(0)
    while addrs and data.get(addrs[-1], 0) == 0:
        addrs.pop()
    if not addrs:
        return []

    segments = []
    seg_start = addrs[0]
    zero_run = 0
    prev = seg_start

    for a in addrs[1:]:
        if data.get(a, 0) == 0:
            zero_run += 1
        else:
            if zero_run >= zero_gap_threshold:
                # End current segment at prev (last non-zero before gap)
                segments.append((seg_start, prev))
                seg_start = a
            zero_run = 0
            prev = a

    # Don't forget the last segment
    if prev >= seg_start:
        segments.append((seg_start, prev))
    return segments

def gen_header(data, segments, output_path, basename, source_vmem_name):
    """Generate .h file."""
    # Compute total word count per segment
    seg_info = []
    for saddr, eaddr in segments:
        words = [data.get(a, 0) for a in range(saddr, eaddr + 1)]
        seg_info.append((saddr, eaddr, words))

    entry_point = segments[0][0] if segments else 0

    guard = basename.upper().replace('.', '_') + '_H_'
    struct_prefix = basename.lower().replace('.', '_').replace('-', '_')

    with open(output_path, 'w') as f:
        f.write('// SPDX-License-Identifier: Apache-2.0\n')
        f.write('//\n')
        f.write(f'// CoralNPU RVV `{basename}` firmware image.\n')
        f.write(f'// Generated from {source_vmem_name}.\n')
        f.write('\n')
        f.write(f'#ifndef {guard}\n')
        f.write(f'#define {guard}\n')
        f.write('\n')
        f.write('#include <stddef.h>\n')
        f.write('#include <stdint.h>\n')
        f.write('\n')
        f.write(f'struct {struct_prefix}_load_segment {{\n')
        f.write('\tuint32_t paddr;\n')
        f.write('\tuint32_t word_count;\n')
        f.write('\tconst uint32_t *data;\n')
        f.write('};\n')
        f.write('\n')
        f.write(f'#define {basename.upper()}_ENTRY_POINT            0x{entry_point:08x}u\n')

        total_segments = len(seg_info)
        # Generate word count macros
        for i, (saddr, eaddr, words) in enumerate(seg_info):
            nwords = eaddr - saddr + 1
            label = f'SEG{i}' if total_segments > 1 else 'IMEM'
            f.write(f'#define {basename.upper()}_{label}_WORDS             {nwords}u\n')

        f.write(f'#define {basename.upper()}_LOAD_SEGMENT_COUNT     {total_segments}u\n')

        # Status/progress addresses
        f.write(f'#define {basename.upper()}_PROGRESS_ADDR          0x001000f0u\n')
        f.write(f'#define {basename.upper()}_STATUS_ADDR            0x001000f4u\n')
        f.write('\n')

        # Data arrays
        for i, (saddr, eaddr, words) in enumerate(seg_info):
            nwords = eaddr - saddr + 1
            label = f'seg{i}' if total_segments > 1 else 'imem'
            macro_label = f'SEG{i}' if total_segments > 1 else 'IMEM'
            f.write(f'static const uint32_t {struct_prefix}_{label}[{basename.upper()}_{macro_label}_WORDS] = {{\n')
            for j in range(0, len(words), 8):
                chunk = words[j:j+8]
                line = '\t' + ', '.join(f'0x{w:08x}u' for w in chunk)
                if j + 8 < len(words):
                    line += ','
                else:
                    line += ','
                f.write(line + '\n')
            f.write('};\n')
            f.write('\n')

        # Segment table
        f.write(f'static const struct {struct_prefix}_load_segment {struct_prefix}_segments[{basename.upper()}_LOAD_SEGMENT_COUNT] = {{\n')
        for i, (saddr, eaddr, words) in enumerate(seg_info):
            label = f'seg{i}' if total_segments > 1 else 'imem'
            macro_label = f'SEG{i}' if total_segments > 1 else 'IMEM'
            f.write(f'\t{{ 0x{saddr:08x}u, {basename.upper()}_{macro_label}_WORDS, {struct_prefix}_{label} }},\n')
        f.write('};\n')
        f.write('\n')
        f.write(f'static const char {struct_prefix}_source_vmem[] =\n')
        f.write(f'\t"{source_vmem_name}";\n')
        f.write('\n')
        f.write(f'#endif  // {guard}\n')

    print(f'Generated: {output_path}')
    for i, (saddr, eaddr, words) in enumerate(seg_info):
        print(f'  Segment {i}: 0x{saddr:08x} - 0x{eaddr:08x} ({len(words)} words)')

def main():
    if len(sys.argv) < 2:
        print('Usage: convert_vmem_to_h.py <input.vmem> [output.h]')
        sys.exit(1)

    vmem_path = sys.argv[0] if len(sys.argv) >= 1 else sys.argv[0]
    # Actually use sys.argv properly
    vmem_path = sys.argv[1]
    output_path = sys.argv[2] if len(sys.argv) > 2 else vmem_path.replace('.vmem', '.h')

    basename = os.path.splitext(os.path.basename(output_path))[0]
    source_vmem_name = os.path.relpath(vmem_path, os.path.dirname(output_path) or '.')

    data = parse_vmem(vmem_path)
    print(f'Parsed {len(data)} words from {vmem_path}')

    segments = find_segments(data)
    print(f'Found {len(segments)} segment(s)')

    gen_header(data, segments, output_path, basename, source_vmem_name)

if __name__ == '__main__':
    main()
