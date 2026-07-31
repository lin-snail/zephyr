# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(irq_pdm)

target_sources(app PRIVATE irq_pdm.c)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
