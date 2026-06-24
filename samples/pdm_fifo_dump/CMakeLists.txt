# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(pdm_fifo_dump)

target_sources(app PRIVATE pdm_fifo_dump.c)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
