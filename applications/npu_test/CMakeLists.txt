# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(npu_test)

target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
	../coralnpu_kws
)
target_sources(app PRIVATE main.c)
