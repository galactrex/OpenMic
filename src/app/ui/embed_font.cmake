# cmake -DIN=<font.ttf> -DOUT=<file.cpp> -P embed_font.cmake
# Writes the font as a byte array so the UI library carries its own font: the app and the tests
# load the very same bytes from memory, and nothing depends on a resource script or a file path.
file(READ "${IN}" hex HEX)
string(LENGTH "${hex}" hexLength)
math(EXPR size "${hexLength} / 2")
# 32 bytes per line keeps the generated source readable and far below any compiler line limit.
string(REPEAT "[0-9a-f]" 64 chunk)
string(REGEX REPLACE "(${chunk})" "\\1\n" hex "${hex}")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
file(WRITE "${OUT}.tmp"
"// Generated from ${IN} by src/app/ui/embed_font.cmake. Do not edit.\n"
"#include <cstddef>\n"
"namespace om::ui::detail {\n"
"extern const unsigned char kCommissionerData[${size}] = {\n${hex}\n};\n"
"extern const std::size_t kCommissionerSize = ${size};\n"
"}  // namespace om::ui::detail\n")
file(COPY_FILE "${OUT}.tmp" "${OUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUT}.tmp")
