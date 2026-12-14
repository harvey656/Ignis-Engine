# cmake -DIN=<file> -DOUT=<file.cpp> -DSYMBOL=<name> -P IgnisEmbed.cmake: writes a .cpp holding IN's bytes as
#   extern const unsigned char SYMBOL[];  extern const size_t SYMBOL_size;
file(READ ${IN} hex HEX)
string(LENGTH "${hex}" nhex)
math(EXPR size "${nhex} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
string(REGEX REPLACE "((0x[0-9a-f][0-9a-f],){32})" "\\1\n" bytes "${bytes}")   # 32 bytes a line
file(WRITE ${OUT}.tmp "// Generated from ${IN} by cmake/IgnisEmbed.cmake. Do not edit.\n#include <cstddef>\n"
  "extern const unsigned char ${SYMBOL}[];\nextern const size_t ${SYMBOL}_size;\n"
  "alignas(4) const unsigned char ${SYMBOL}[] = {\n${bytes}};\nconst size_t ${SYMBOL}_size = ${size};\n")
file(RENAME ${OUT}.tmp ${OUT})
