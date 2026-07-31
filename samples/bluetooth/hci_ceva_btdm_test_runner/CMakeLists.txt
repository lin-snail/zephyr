# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(hci_ceva_btdm_test_runner)

target_sources(app PRIVATE
	src/main.cpp
	src/ceva_sidechannel.cpp
	src/ceva_test_runner.cpp
)

target_include_directories(app PRIVATE ${ZEPHYR_BASE}/subsys/bluetooth/host)
zephyr_compile_definitions(UART_OPENTITAN_TXFULL_SPIN_LIMIT=100000)

# The Zephyr BT convenience macros (BT_LE_ADV_PARAM, BT_LE_CONN_PARAM, ...)
# expand to compound literals whose address is taken as a call argument. That
# is a GNU C extension; in C++ the current toolchain rejects it as "taking
# address of temporary array". The temporary lives for the full call
# expression, so the pattern is safe here -- downgrade the hard error.
target_compile_options(app PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fpermissive>)

zephyr_linker_sources(DATA_SECTIONS flash_word_align.ld)
