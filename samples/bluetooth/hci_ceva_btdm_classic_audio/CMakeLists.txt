# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(hci_ceva_btdm_classic_audio)

set(HFP_AG_DIR ${ZEPHYR_BASE}/samples/bluetooth/classic/handsfree_ag)

target_sources(app PRIVATE
	${HFP_AG_DIR}/src/main.c
	${HFP_AG_DIR}/src/pcm.c
	${HFP_AG_DIR}/src/codec.c
)
target_include_directories(app PRIVATE ${HFP_AG_DIR}/src)
zephyr_library_include_directories(${ZEPHYR_BASE}/samples/bluetooth)
