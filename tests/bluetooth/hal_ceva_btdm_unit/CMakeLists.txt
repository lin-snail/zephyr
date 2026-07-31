# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(hal_ceva_btdm_unit)

set(HAL_DIR ${ZEPHYR_BASE}/modules/hal_ceva_btdm)

target_include_directories(app PRIVATE
  ${HAL_DIR}/porting/include
  src
)

target_sources(app PRIVATE
  src/test_eif.c
  src/test_eif_e2e.c
  src/test_h4_parser.c
  src/test_iso_e2e.c
  src/test_nvds.c
  ${HAL_DIR}/porting/ceva_port_eif.c
  ${HAL_DIR}/porting/ceva_port_nvds.c
  ${HAL_DIR}/porting/ceva_port_log.c
)
