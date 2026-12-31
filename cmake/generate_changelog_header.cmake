if(NOT CHANGELOG_FILE OR NOT OUTPUT_FILE OR NOT PI_VERSION)
  message(FATAL_ERROR "generate_changelog_header.cmake requires CHANGELOG_FILE, OUTPUT_FILE, PI_VERSION")
endif()
file(READ "${CHANGELOG_FILE}" PI_CHANGELOG_CONTENT)
file(WRITE "${OUTPUT_FILE}"
  "// Generated from CHANGELOG.md - do not edit\n"
  "#pragma once\n"
  "namespace pi::runtime::detail {\n"
  "inline constexpr const char* kPiCppVersion = \"${PI_VERSION}\";\n"
  "inline constexpr const char* kEmbeddedChangelog = R\"PICHANGELOG(\n")
file(APPEND "${OUTPUT_FILE}" "${PI_CHANGELOG_CONTENT}")
file(APPEND "${OUTPUT_FILE}"
  "\n)PICHANGELOG\";\n"
  "}  // namespace pi::runtime::detail\n")
