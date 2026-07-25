# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(coralnpu_kws_testwav)

# Select the WAV at configure time:
#   west build ... -- -DKWS_WAV_FILE=/path/to/audio.wav
set(KWS_WAV_FILE "test1.wav" CACHE FILEPATH
    "16 kHz, mono, 16-bit PCM WAV file embedded in the application")
get_filename_component(KWS_WAV_FILE_ABS "${KWS_WAV_FILE}" ABSOLUTE
                       BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
if(NOT EXISTS "${KWS_WAV_FILE_ABS}")
  message(FATAL_ERROR "KWS_WAV_FILE does not exist: ${KWS_WAV_FILE_ABS}")
endif()

get_filename_component(KWS_WAV_NAME "${KWS_WAV_FILE_ABS}" NAME)
set(gen_dir "${ZEPHYR_BINARY_DIR}/include/generated")
configure_file(wav_config.h.in "${gen_dir}/wav_config.h" @ONLY)
generate_inc_file_for_target(app "${KWS_WAV_FILE_ABS}"
                             "${gen_dir}/selected_audio.wav.inc")

# Use exactly the same NPU firmware manifest as coralnpu_kws_live.
target_include_directories(app PRIVATE
  "${gen_dir}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../coralnpu_kws"
)
target_sources(app PRIVATE main.c)
