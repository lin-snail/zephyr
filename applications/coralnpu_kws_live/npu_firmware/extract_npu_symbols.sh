#!/bin/bash
# Extract symbol addresses from NPU firmware ELF and generate C header.
# Usage: extract_npu_symbols.sh <elf_file> <output_header>

ELF="$1"
OUT="$2"

if [ -z "$ELF" ] || [ -z "$OUT" ]; then
    echo "Usage: $0 <elf_file> <output_header>"
    exit 1
fi

# Find nm tool
NM=""
for candidate in riscv64-unknown-elf-nm riscv32-unknown-elf-nm; do
    if command -v "$candidate" &>/dev/null; then
        NM="$candidate"
        break
    fi
done
if [ -z "$NM" ]; then
    # Try common paths
    for candidate in /home/user008/riscv-tools/bin/riscv64-unknown-elf-nm \
                     /opt/riscv/bin/riscv64-unknown-elf-nm; do
        if [ -x "$candidate" ]; then
            NM="$candidate"
            break
        fi
    done
fi
if [ -z "$NM" ]; then
    echo "ERROR: Cannot find RISC-V nm tool"
    exit 1
fi

# Extract addresses
get_addr() {
    local sym="$1"
    local line
    line=$("$NM" -S "$ELF" 2>/dev/null | grep " ${sym}$" | head -1)
    if [ -n "$line" ]; then
        echo "$line" | awk '{print $1}'
    fi
}

get_size() {
    local sym="$1"
    local line
    line=$("$NM" -S "$ELF" 2>/dev/null | grep " ${sym}$" | head -1)
    if [ -n "$line" ]; then
        echo "$line" | awk '{print $2}'
    fi
}

# Generate header
cat > "$OUT" << 'HEADER_EOF'
#ifndef NPU_FIRMWARE_SYMBOLS_H_
#define NPU_FIRMWARE_SYMBOLS_H_
/*
 * Auto-generated from NPU firmware ELF. Do not edit manually.
 * Re-run extract_npu_symbols.sh to regenerate.
 */

#include <stddef.h>
#include <stdint.h>

HEADER_EOF

# Extract and write each symbol
write_sym() {
    local name="$1"
    local addr
    local size
    addr=$(get_addr "$name")
    size=$(get_size "$name")
    if [ -n "$addr" ]; then
        printf "#define NPU_SYM_%-35s 0x%su\n" "${name}" "${addr}" >> "$OUT"
        if [ -n "$size" ] && [ "$size" != "00000000" ]; then
            printf "#define NPU_SYM_%-35s 0x%su\n" "${name}_SIZE" "${size}" >> "$OUT"
        fi
    fi
}

write_sym npu_log
write_sym npu_log_head
write_sym init_done
write_sym ring_ready
write_sym ring_status
write_sym ring_read_ptr
write_sym ring_write_ptr
write_sym ring_stride
write_sym inference_status
write_sym inference_output
write_sym inference_mode
write_sym inference_command
write_sym total_cycles
write_sym preproc_cycles
write_sym classify_cycles
write_sym pcm_input
write_sym ring_buffer

cat >> "$OUT" << 'HEADER_EOF'

#endif /* NPU_FIRMWARE_SYMBOLS_H_ */
HEADER_EOF

echo "Generated $OUT from $ELF"
