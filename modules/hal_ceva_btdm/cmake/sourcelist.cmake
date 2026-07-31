# SPDX-License-Identifier: Apache-2.0
#
# Helpers that translate CEVA's per-module `sourcelist.txt` files (which list
# one .c filename per line, optionally with `#` comments) into Zephyr
# zephyr_library_sources() calls, and that collect all candidate include
# directories (api/ inc/ import/) under a CEVA module root.

# Read <dir>/sourcelist.txt and add each entry as <dir>/src/<file>.
function(ceva_add_sourcelist dir)
  set(_list_file ${dir}/sourcelist.txt)
  if(NOT EXISTS ${_list_file})
    message(STATUS "[hal_ceva_btdm] no sourcelist.txt under ${dir} -- skipped")
    return()
  endif()

  file(STRINGS ${_list_file} _lines)
  set(_added 0)
  foreach(_l ${_lines})
    string(STRIP "${_l}" _l)
    if(_l STREQUAL "")
      continue()
    endif()
    string(SUBSTRING "${_l}" 0 1 _c0)
    if(_c0 STREQUAL "#")
      continue()
    endif()

    # Caller-provided exclusions. The vendor sourcelist.txt files carry SCons-style
    # `#if env[...]` guards that this parser does not interpret, so some optional
    # (e.g. MESH-only) files are listed unconditionally. CEVA_EXCLUDE_SOURCES lets
    # the caller drop such files for build variants where they cannot compile.
    if(_l IN_LIST CEVA_EXCLUDE_SOURCES)
      continue()
    endif()

    if(DEFINED CEVA_BTDM_RF)
      string(REPLACE "\${RF}" "${CEVA_BTDM_RF}" _l "${_l}")
    endif()

    set(_path ${dir}/src/${_l})
    if(NOT EXISTS ${_path})
      set(_path ${dir}/${_l})
    endif()
    if(EXISTS ${_path})
      zephyr_library_sources(${_path})
      math(EXPR _added "${_added}+1")
    else()
      message(WARNING "[hal_ceva_btdm] sourcelist entry not found: ${_path}")
    endif()
  endforeach()
  message(STATUS "[hal_ceva_btdm] ${_added} source(s) added from ${_list_file}")
endfunction()

# Collect api/, inc/, import/, and src/ subdirectories for the given CEVA module roots.
# Result is appended to the variable named by `out_var`.
function(ceva_collect_include_dirs out_var)
  set(_acc "${${out_var}}")
  foreach(_root ${ARGN})
    foreach(_sub api inc import inc_al src)
      set(_d ${_root}/${_sub})
      if(IS_DIRECTORY ${_d})
        list(APPEND _acc ${_d})
      endif()
    endforeach()
    # Also capture any nested */api */inc one level deep (e.g. ip/ble/ll/llm/api).
    if(IS_DIRECTORY ${_root})
      file(GLOB _children RELATIVE ${_root} ${_root}/*)
      foreach(_c ${_children})
        if(IS_DIRECTORY ${_root}/${_c})
          foreach(_sub api inc import src)
            set(_d ${_root}/${_c}/${_sub})
            if(IS_DIRECTORY ${_d})
              list(APPEND _acc ${_d})
            endif()
          endforeach()
        endif()
      endforeach()
    endif()
  endforeach()
  list(REMOVE_DUPLICATES _acc)
  set(${out_var} "${_acc}" PARENT_SCOPE)
endfunction()
