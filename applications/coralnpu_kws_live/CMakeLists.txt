# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(coralnpu_kws_live)

# Reuse the NPU firmware manifest from the offline KWS test app.
target_include_directories(app PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
	../coralnpu_kws
)
target_sources(app PRIVATE main.c)
