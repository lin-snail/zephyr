/*
 * OpenTitan's DPI ELF loader (hw/dv/verilator/cpp/dpi_memutil.cc) requires
 * every PT_LOAD segment's LMA to be aligned to its memory region's word
 * width (8 bytes for flash0). Zephyr's riscv linker.ld places the fixed
 * 4-byte `.last_section` marker immediately after the data segment with no
 * alignment guarantee on its start address; whether that lands on an 8-byte
 * boundary depends on the total size of everything before it. Force it
 * explicitly here instead of relying on chance (this image, with the full BT
 * host + GATT + CONFIG_CPP, is large enough that it stopped landing aligned
 * by luck the way the smaller CEVA BTDM samples did).
 *
 * `_DATA_SECTION_NAME` ("datas") is followed by several more small
 * AT>ROMABLE_REGION sections (device_states, k_mem_slab_area, k_sem_area,
 * etc. — see the "Section to Segment mapping" in `readelf -l`) that get
 * merged into the same PT_LOAD segment; a bare `. = ALIGN(8);` injected via
 * the DATA_SECTIONS group lands after all of those, but outside any open
 * output section it only touches a floating location counter with no AT>
 * tracking, so it never reaches the flash (LMA) cursor. Define our own tiny
 * section with explicit RAM/ROM region linkage instead, so the alignment
 * directive actually advances both the VMA and the AT>-tracked LMA.
 */
SECTION_DATA_PROLOGUE(ceva_flash_word_align,,)
{
	. = ALIGN(8);
} GROUP_DATA_LINK_IN(RAMABLE_REGION, ROMABLE_REGION)
