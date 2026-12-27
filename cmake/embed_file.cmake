# cmake -DINPUT=<file> -DOUTPUT=<file.cpp> -DNAME=<symbol> [-DNAMESPACE=<ns>] [-DOVERRIDE=ON] -P embed_file.cmake
# Writes the bytes of INPUT as giant::NAMESPACE::NAME() (default: shaders).
if(NOT DEFINED NAMESPACE)
  set(NAMESPACE shaders)
endif()
file(READ ${INPUT} hex HEX)
string(LENGTH "${hex}" hex_length)
math(EXPR size "${hex_length} / 2")
# A shader too large for the software graphics card (WARP), which the Windows tests draw with: it loses
# its device on one of about 592,000 bytes, with no word why, hours into a run. Stopped here instead, at
# the build's start, with room to spare. Real cards take long to make such a pipeline too.
set(GIANT_SHADER_MOST_BYTES 524288)
if(NAMESPACE STREQUAL "shaders" AND size GREATER GIANT_SHADER_MOST_BYTES)
  message(FATAL_ERROR
    "shader ${NAME}: ${size} bytes, over the ${GIANT_SHADER_MOST_BYTES} one may have. The Windows tests' "
    "software graphics card is lost at about 592,000. Do not raise the limit: move a part that needs little "
    "from the rest into a pass of its own, as resolve.slang's cs_sun, cs_bounce and cs_far, whose results "
    "shading then reads (docs/architecture.md, \"Shader sizes\").")
endif()
if(size EQUAL 0)
  set(body "    return {};\n")
else()
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
  # Break the initialiser into lines of 32 bytes for compilers and diffs.
  # (CMake's regular expressions have no {n}: the 32 spelled out.)
  string(REPEAT "0x[0-9a-f][0-9a-f]," 32 row)
  string(REGEX REPLACE "(${row})" "\\1\n        " bytes "${bytes}")
  set(body "    static const std::uint8_t bytes[${size}] = {\n        ${bytes}\n    };\n")
  if(NAMESPACE STREQUAL "shaders" AND OVERRIDE)
    # For tuning a look on a PC with no build tools: with GIANT_SHADER_DIR
    # set, <dir>/<name>.bin (compiled by hand with slangc) stands in for the
    # built-in shader. Read once, the first time the shader is asked for
    # (pipelines are made at start-up), never mid-frame.
    string(APPEND body
      "    static const std::vector<std::uint8_t> other = [] {\n"
      "        std::vector<std::uint8_t> found;\n"
      "#if defined(_WIN32)\n"
      "        char* dir = nullptr; // (without the CRT's deprecated getenv)\n"
      "        std::size_t length = 0;\n"
      "        if (_dupenv_s(&dir, &length, \"GIANT_SHADER_DIR\") != 0) {\n"
      "            dir = nullptr;\n"
      "        }\n"
      "#else\n"
      "        const char* dir = std::getenv(\"GIANT_SHADER_DIR\");\n"
      "#endif\n"
      "        if (dir != nullptr && dir[0] != 0) {\n"
      "            std::ifstream file(std::string(dir) + \"/${NAME}.bin\", std::ios::binary);\n"
      "            if (file) {\n"
      "                found.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());\n"
      "            }\n"
      "            if (!found.empty()) {\n"
      "                std::fprintf(stderr, \"shader ${NAME}: NOT the built-in one, %zu bytes from GIANT_SHADER_DIR\\n\", found.size());\n"
      "            }\n"
      "        }\n"
      "#if defined(_WIN32)\n"
      "        std::free(dir);\n"
      "#endif\n"
      "        return found;\n"
      "    }();\n"
      "    if (!other.empty()) {\n        return {other.data(), other.size()};\n    }\n")
  endif()
  string(APPEND body "    return {bytes, sizeof(bytes)};\n")
endif()
file(WRITE ${OUTPUT}.tmp
  "// Generated from ${INPUT}; do not edit.\n"
  "#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <fstream>\n#include <iterator>\n#include <span>\n#include <string>\n#include <vector>\n\n"
  "namespace giant::${NAMESPACE} {\n\n"
  "std::span<const std::uint8_t> ${NAME}() {\n${body}}\n\n"
  "} // namespace giant::${NAMESPACE}\n")
file(COPY_FILE ${OUTPUT}.tmp ${OUTPUT} ONLY_IF_DIFFERENT)
file(REMOVE ${OUTPUT}.tmp)
