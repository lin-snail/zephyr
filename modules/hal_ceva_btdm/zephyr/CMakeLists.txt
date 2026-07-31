# SPDX-License-Identifier: Apache-2.0
#
# CEVA RivieraWaves BT5.2 controller — Zephyr build glue.
#
# This module does NOT physically copy the CEVA source tree. It pulls files
# directly from the vendored drop at
#   ${CEVA_BT52_ROOT}/rw-btdm-blehost-sw-v11_0_3/src
# or, by default:
#   ${ZEPHYR_BASE}/../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src
#
# DECISION (PORTING_PLAN §15 item 5): we deliberately do NOT `git mv`
# the vendor C tree under controller/. Reasons:
#   * Preserves the canonical CEVA drop label `rw-btdm-blehost-sw-v11_0_3`,
#     so re-vendoring a new CEVA release is a clean side-by-side swap.
#   * Keeps file history readable -- a migration would touch ~hundreds of
#     unmodified vendor files and bury OT-side patches.
#   * controller/ remains as a thin OVERLAY for OT-specific deliverables
#     (autogen register headers, future per-IP patches) without claiming
#     to host the controller body itself.
# If a future repackaging mandate forces a move, the only required edit
# is CEVA_SRC_ROOT below.

if(NOT CONFIG_BT_CTLR_CEVA_BTDM)
  return()
endif()

zephyr_library_named(hal_ceva_btdm)

# ---------------------------------------------------------------------------
# Paths
# ---------------------------------------------------------------------------
set(HAL_DIR        ${CMAKE_CURRENT_LIST_DIR}/..)

if(DEFINED CEVA_BT52_ROOT)
  set(_CEVA_BT52_ROOT ${CEVA_BT52_ROOT})
elseif(DEFINED ENV{CEVA_BT52_ROOT})
  set(_CEVA_BT52_ROOT $ENV{CEVA_BT52_ROOT})
else()
  set(_CEVA_BT52_ROOT ${ZEPHYR_BASE}/../CEVA_BT5.2)
endif()

get_filename_component(_CEVA_BT52_ROOT ${_CEVA_BT52_ROOT} ABSOLUTE
  BASE_DIR ${ZEPHYR_BASE}
)

set(CEVA_SRC_ROOT  ${_CEVA_BT52_ROOT}/rw-btdm-blehost-sw-v11_0_3/src)
set(CEVA_HW_ROOT   ${_CEVA_BT52_ROOT}/rw-dm-hw-v11_00_03)
set(PORTING_DIR    ${HAL_DIR}/porting)
set(_ceva_autogen  ${HAL_DIR}/controller/include/autogen)
set(CEVA_BTDM_RF   ${CONFIG_BT_CTLR_CEVA_BTDM_RF})
string(REPLACE "\"" "" CEVA_BTDM_RF "${CEVA_BTDM_RF}")
if(CEVA_BTDM_RF STREQUAL "")
  set(CEVA_BTDM_RF btipt)
endif()

set(CEVA_BTIPT_IMAGE_DIR
  ${CEVA_HW_ROOT}/FPGA/gaia_bluegrip_btipt_btdm_0B13150D/sdcard/Images/BTDM_52_BTIPT_0B13150D
)
set(CEVA_BTIPT_PROG_MEM
  ${CEVA_BTIPT_IMAGE_DIR}/BTDM001T28_SPI.prog.mem
  CACHE FILEPATH "CEVA BTIPT T28ES3 Program RAM text image"
)
set(CEVA_BTIPT_DATA_MEM
  ${CEVA_BTIPT_IMAGE_DIR}/BTDM001T28_SPI.data.mem
  CACHE FILEPATH "CEVA BTIPT T28ES3 Data RAM text image"
)

include(${HAL_DIR}/cmake/sourcelist.cmake)

# Convert the CEVA BTIPT text memories into the flash layout consumed by
# modules/rf/src/rf_btipt.c. The generated C is kept in the build tree so the
# vendored .mem files remain in the CEVA drop instead of being copied here.
if(CEVA_BTDM_RF STREQUAL "btipt" AND NOT CONFIG_BT_CTLR_CEVA_BTDM_PORTING_ONLY)
  if(NOT EXISTS ${CEVA_BTIPT_PROG_MEM} OR NOT EXISTS ${CEVA_BTIPT_DATA_MEM})
    message(FATAL_ERROR
      "CEVA BTIPT RF images not found. Expected ${CEVA_BTIPT_PROG_MEM} and "
      "${CEVA_BTIPT_DATA_MEM}. Set CEVA_BTIPT_PROG_MEM/CEVA_BTIPT_DATA_MEM "
      "or enable BT_CTLR_CEVA_BTDM_PORTING_ONLY for compile-only bring-up.")
  endif()

  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  set(_ceva_btipt_blob ${CMAKE_CURRENT_BINARY_DIR}/ceva_btipt_rf_blob.c)
  add_custom_command(
    OUTPUT ${_ceva_btipt_blob}
    COMMAND ${Python3_EXECUTABLE}
      ${HAL_DIR}/scripts/gen_btipt_rf_blob.py
      --prog ${CEVA_BTIPT_PROG_MEM}
      --data ${CEVA_BTIPT_DATA_MEM}
      --out ${_ceva_btipt_blob}
    DEPENDS
      ${HAL_DIR}/scripts/gen_btipt_rf_blob.py
      ${CEVA_BTIPT_PROG_MEM}
      ${CEVA_BTIPT_DATA_MEM}
    VERBATIM
  )
  zephyr_library_sources(${_ceva_btipt_blob})
  zephyr_library_compile_definitions(CEVA_BTDM_HAS_BTIPT_BLOB)
endif()

# ---------------------------------------------------------------------------
# Zephyr porting adapter (always built when this module is enabled)
# ---------------------------------------------------------------------------
zephyr_library_sources(
  ${PORTING_DIR}/ceva_port_init.c
  ${PORTING_DIR}/ceva_port_clkrst.c
  ${PORTING_DIR}/ceva_port_ke.c
  ${PORTING_DIR}/ceva_port_irq.c
  ${PORTING_DIR}/ceva_port_time.c
  ${PORTING_DIR}/ceva_port_mem.c
  ${PORTING_DIR}/ceva_port_rng.c
  ${PORTING_DIR}/ceva_port_log.c
  ${PORTING_DIR}/ceva_port_em.c
  ${PORTING_DIR}/ceva_port_eif.c
  ${PORTING_DIR}/ceva_port_platform.c
  ${PORTING_DIR}/ceva_port_rf_params.c
)

zephyr_library_sources_ifdef(CONFIG_CEVA_PORT_HCI_BYPASS_EIF
  ${PORTING_DIR}/ceva_port_hci.c
)

zephyr_library_sources_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_MMIO_TRACE
  ${PORTING_DIR}/ceva_port_trace.c
)

zephyr_library_sources_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_PORTING_ONLY
  ${PORTING_DIR}/ceva_port_stubs.c
)

zephyr_library_sources_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_NVDS
  ${PORTING_DIR}/ceva_port_nvds.c
)

zephyr_library_include_directories(
  ${PORTING_DIR}/include
)
zephyr_include_directories(${PORTING_DIR}/include)

# ---------------------------------------------------------------------------
# CEVA controller subset — pull in via per-module sourcelist.txt files.
# Each ceva_add_sourcelist() reads <dir>/sourcelist.txt and registers
# every non-comment entry as <dir>/src/<entry>.
#
# Skipped entirely when CONFIG_BT_CTLR_CEVA_BTDM_PORTING_ONLY=y; in that
# mode only the porting/ adapter is built and missing CEVA generated register
# headers (PORTING_PLAN §15 item 1) are no longer a build blocker.
# ---------------------------------------------------------------------------
if(NOT CONFIG_BT_CTLR_CEVA_BTDM_PORTING_ONLY)
if(NOT EXISTS ${CEVA_SRC_ROOT})
  message(FATAL_ERROR
    "CEVA BT5.2 software source tree not found at ${CEVA_SRC_ROOT}. "
    "Set -DCEVA_BT52_ROOT=/path/to/CEVA_BT5.2 or export CEVA_BT52_ROOT. "
    "For compile-only porting checks, enable CONFIG_BT_CTLR_CEVA_BTDM_PORTING_ONLY=y.")
endif()
ceva_add_sourcelist(${CEVA_SRC_ROOT}/modules/ke)
ceva_add_sourcelist(${CEVA_SRC_ROOT}/modules/rwip)
ceva_add_sourcelist(${CEVA_SRC_ROOT}/modules/common)
ceva_add_sourcelist(${CEVA_SRC_ROOT}/modules/dbg)

# aes_s1/k1/k2/k3/k4 are MESH-only AES crypto-toolbox files (guarded by
# `#if env['MESH']` in aes/sourcelist.txt, which ceva_add_sourcelist does not
# interpret). Their struct aes_cmac_env definition only exists under CFG_BLE, so
# in a BR/EDR-only build (CONFIG_BT_CTLR_CEVA_BTDM_BLE=n -> CFG_BLE off) they fail
# to compile. Nothing in the BR/EDR path references them, so drop them there.
if(NOT CONFIG_BT_CTLR_CEVA_BTDM_BLE)
  list(APPEND CEVA_EXCLUDE_SOURCES aes_s1.c aes_k1.c aes_k2.c aes_k3.c aes_k4.c)
endif()
ceva_add_sourcelist(${CEVA_SRC_ROOT}/modules/aes)
list(REMOVE_ITEM CEVA_EXCLUDE_SOURCES aes_s1.c aes_k1.c aes_k2.c aes_k3.c aes_k4.c)
ceva_add_sourcelist(${CEVA_SRC_ROOT}/modules/ecc_p256)
ceva_add_sourcelist(${CEVA_SRC_ROOT}/modules/rf)
ceva_add_sourcelist(${CEVA_SRC_ROOT}/modules/h4tl)

ceva_add_sourcelist(${CEVA_SRC_ROOT}/ip/hci)
ceva_add_sourcelist(${CEVA_SRC_ROOT}/ip/em)
ceva_add_sourcelist(${CEVA_SRC_ROOT}/ip/sch)
ceva_add_sourcelist(${CEVA_SRC_ROOT}/ip/ahi)

if(CONFIG_BT_CTLR_CEVA_BTDM_BLE)
  ceva_add_sourcelist(${CEVA_SRC_ROOT}/ip/ble/ll)
  if(CONFIG_BT_CTLR_CEVA_BTDM_CIS OR CONFIG_BT_CTLR_CEVA_BTDM_BIS)
    ceva_add_sourcelist(${CEVA_SRC_ROOT}/ip/ble/iso/data_path)
    if(CONFIG_BT_CTLR_CEVA_BTDM_ISOOHCI)
      ceva_add_sourcelist(${CEVA_SRC_ROOT}/ip/ble/iso/data_path/isoohci)
      set_source_files_properties(
        ${CEVA_SRC_ROOT}/ip/ble/iso/data_path/isoohci/src/isoohci_in.c
        PROPERTIES COMPILE_DEFINITIONS "EM_BLE_ISO_BUF_NB=BLE_ISO_BUF_NB"
      )
    endif()
    if(CONFIG_BT_CTLR_CEVA_BTDM_ISOGEN)
      ceva_add_sourcelist(${CEVA_SRC_ROOT}/ip/ble/iso/data_path/isogen)
    endif()
  endif()
endif()

if(CONFIG_BT_CTLR_CEVA_BTDM_BR_EDR)
  set(_ceva_btcore_headers
    ${_ceva_autogen}/reg_btcore.h
    ${_ceva_autogen}/reg_btcore_esco.h
    ${_ceva_autogen}/reg_btcore_audio.h
  )
  foreach(_ceva_btcore_header IN LISTS _ceva_btcore_headers)
    if(NOT EXISTS ${_ceva_btcore_header})
      message(FATAL_ERROR
        "CEVA BR/EDR support requires generated BT core register header "
        "${_ceva_btcore_header}, but it is not present. Generate the BTCORE, "
        "ESCO, and AUDIO sheets from the CEVA BT core register description "
        "before enabling CONFIG_BT_CTLR_CEVA_BTDM_BR_EDR=y.")
    endif()
  endforeach()
  ceva_add_sourcelist(${CEVA_SRC_ROOT}/ip/bt)
endif()
endif() # NOT CONFIG_BT_CTLR_CEVA_BTDM_PORTING_ONLY

# ---------------------------------------------------------------------------
# CEVA include search paths — every kept module's api/ inc/ import/.
# ---------------------------------------------------------------------------
ceva_collect_include_dirs(_ceva_includes
  ${CEVA_SRC_ROOT}/modules/ke
  ${CEVA_SRC_ROOT}/modules/rwip
  ${CEVA_SRC_ROOT}/modules/common
  ${CEVA_SRC_ROOT}/modules/dbg
  ${CEVA_SRC_ROOT}/modules/aes
  ${CEVA_SRC_ROOT}/modules/ecc_p256
  ${CEVA_SRC_ROOT}/modules/rf
  ${CEVA_SRC_ROOT}/modules/nvds
  ${CEVA_SRC_ROOT}/modules/h4tl
  ${CEVA_SRC_ROOT}/ip/hci
  ${CEVA_SRC_ROOT}/ip/em
  ${CEVA_SRC_ROOT}/ip/sch
  ${CEVA_SRC_ROOT}/ip/ahi
  ${CEVA_SRC_ROOT}/ip/ble/ll
  ${CEVA_SRC_ROOT}/ip/ble/iso/data_path
  ${CEVA_SRC_ROOT}/ip/ble/iso/data_path/isoohci
  ${CEVA_SRC_ROOT}/ip/bt
)
list(APPEND _ceva_includes
  ${CEVA_SRC_ROOT}/plf/bluegrip/src/arch
  ${CEVA_SRC_ROOT}/plf/bluegrip/src/arch/compiler/riscv32-gcc
  ${CEVA_SRC_ROOT}/plf/bluegrip/src/arch/ll/riscv32-gcc
  ${CEVA_SRC_ROOT}/plf/bluegrip/src/driver/plf
  ${CEVA_SRC_ROOT}/plf/bluegrip/src/driver/led
  ${CEVA_SRC_ROOT}/plf/bluegrip/src/driver/lcd
  ${CEVA_SRC_ROOT}/plf/bluegrip/src/driver/flash
  ${CEVA_SRC_ROOT}/plf/bluegrip/src/driver/dma
  ${CEVA_SRC_ROOT}/plf/bluegrip/src/data_path
  ${CEVA_SRC_ROOT}/ip/ble/iso/data_path
)
list(REMOVE_DUPLICATES _ceva_includes)
zephyr_library_include_directories(${_ceva_includes})

# ---------------------------------------------------------------------------
# Vendor-generated register description headers (`_reg_em_*.h`,
# `reg_blecore.h`, `reg_ipcore.h`, `reg_btcore*.h`, etc). These are not plain
# C source from the CEVA drop; they are generator outputs checked in here.
# See modules/hal_ceva_btdm/controller/include/autogen/README.md for how
# to populate. When present we add them to the include path; when absent
# we fail loudly so the missing dependency is obvious.
# ---------------------------------------------------------------------------
if(EXISTS ${_ceva_autogen}/_reg_em_et.h)
  zephyr_library_include_directories(${_ceva_autogen})
elseif(CONFIG_BT_CTLR_CEVA_BTDM_PORTING_ONLY)
  message(STATUS
    "ceva_btdm: autogen headers absent under ${_ceva_autogen} -- "
    "OK because BT_CTLR_CEVA_BTDM_PORTING_ONLY=y (controller TUs skipped).")
else()
  message(WARNING
    "CEVA register-autogen headers missing under ${_ceva_autogen} -- "
    "the controller TUs will fail to preprocess. See "
    "${_ceva_autogen}/README.md for instructions. Build will continue "
    "only if no controller source is selected (e.g. when only the "
    "porting layer + BRINGUP_LOOPBACK driver path is being exercised).")
endif()

# ---------------------------------------------------------------------------
# Compile flags
# ---------------------------------------------------------------------------
# CEVA code triggers many warnings on a strict Zephyr build; downgrade.
zephyr_library_compile_options(
  -Wno-unused
  -Wno-unused-parameter
  -Wno-unused-variable
  -Wno-unused-function
  -Wno-implicit-function-declaration
  -Wno-pointer-sign
  -Wno-sign-compare
  -Wno-strict-aliasing
  -Wno-incompatible-pointer-types
  -Wno-int-conversion
  -Wno-format
  -Wno-missing-braces
  -Wno-old-style-declaration
)

# ---------------------------------------------------------------------------
# CFG_* preprocessor toggles consumed throughout the CEVA stack.
# ---------------------------------------------------------------------------
zephyr_library_compile_definitions(
  CFG_EMB                 # Build the embedded controller side
  CFG_STATIC              # Static memory layout
  CFG_HCITL               # H4TL/HCI parser, backed by the fake EIF port
  CFG_ACT=${CONFIG_BT_CTLR_CEVA_BTDM_ACT}
  CFG_RAL=${CONFIG_BT_CTLR_CEVA_BTDM_RAL}
)

zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_ISOGEN CFG_ISOGEN)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_ISOOHCI CFG_ISOOHCI)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_CIS
  CFG_ISO_CON=${CONFIG_BT_CTLR_CEVA_BTDM_ISO_CON}
)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_BIS
  CFG_ISO_CON=${CONFIG_BT_CTLR_CEVA_BTDM_ISO_CON}
)

zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_BR_EDR
  CFG_CON_ACL=${CONFIG_BT_CTLR_CEVA_BTDM_BT_ACL}
  CFG_CON_SCO=${CONFIG_BT_CTLR_CEVA_BTDM_BT_SCO}
)

zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_BLE          CFG_BLE)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_BR_EDR       CFG_BT)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_PERIPHERAL   CFG_PERIPHERAL)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_CENTRAL      CFG_CENTRAL)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_BROADCASTER  CFG_BROADCASTER)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_OBSERVER     CFG_OBSERVER)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_CIS          CFG_CIS)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_BIS          CFG_BIS)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_LE_PWR_CTRL  CFG_LE_PWR_CTRL)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_AOD          CFG_AOD)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_AOA          CFG_AOA)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_NVDS         CFG_NVDS)
zephyr_library_compile_definitions_ifdef(CONFIG_BT_CTLR_CEVA_BTDM_DBG          CFG_DBG)

if(CEVA_BTDM_RF STREQUAL "ripple")
  zephyr_library_compile_definitions(CFG_RF_RIPPLE)
elseif(CEVA_BTDM_RF STREQUAL "atlas")
  zephyr_library_compile_definitions(CFG_RF_ATLAS)
elseif(CEVA_BTDM_RF STREQUAL "icytrx_v2")
  zephyr_library_compile_definitions(CFG_RF_ATLAS)
elseif(CEVA_BTDM_RF STREQUAL "thetis")
  zephyr_library_compile_definitions(CFG_RF_THETIS)
elseif(CEVA_BTDM_RF STREQUAL "btipt")
  zephyr_library_compile_definitions(CFG_RF_BTIPT)
elseif(CEVA_BTDM_RF STREQUAL "calypso")
  zephyr_library_compile_definitions(CFG_RF_CALYPSO)
elseif(CEVA_BTDM_RF STREQUAL "extrc")
  zephyr_library_compile_definitions(CFG_RF_EXTRC)
else()
  message(FATAL_ERROR "Unsupported CEVA_BTDM_RF='${CEVA_BTDM_RF}'")
endif()
