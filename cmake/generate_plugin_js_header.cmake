if(NOT RESOURCE_DIR OR NOT OUTPUT_FILE)
  message(FATAL_ERROR "generate_plugin_js_header.cmake requires RESOURCE_DIR and OUTPUT_FILE")
endif()
set(bootstrap_file "${RESOURCE_DIR}/host_bootstrap.js")
if(NOT EXISTS "${bootstrap_file}")
  message(FATAL_ERROR "Missing host bootstrap resource: ${bootstrap_file}")
endif()
file(READ "${bootstrap_file}" bootstrap_src)
file(WRITE "${OUTPUT_FILE}"
  "// Generated from resources/plugins - do not edit\n"
  "#pragma once\n\n"
  "static const char* const kBootstrap = R\"PIJS(${bootstrap_src})PIJS\";\n\n")
set(modules_dir "${RESOURCE_DIR}/modules")
file(GLOB plugin_module_files RELATIVE "${modules_dir}" "${modules_dir}/*.js")
list(SORT plugin_module_files)
if(NOT plugin_module_files)
  message(FATAL_ERROR "No plugin module JS resources found in ${modules_dir}")
endif()
foreach(rel IN LISTS plugin_module_files)
  get_filename_component(stem "${rel}" NAME_WE)
  file(READ "${modules_dir}/${rel}" src)
  file(APPEND "${OUTPUT_FILE}"
    "static const char* const k${stem} = R\"PIJS(${src})PIJS\";\n\n")
endforeach()
