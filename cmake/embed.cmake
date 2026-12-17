# Turns a binary file into a C array: cmake -DIN=file -DOUT=file.c -DNAME=symbol -P embed.cmake
file(READ "${IN}" hex HEX)
string(LENGTH "${hex}" len)
math(EXPR size "${len} / 2")
# 32 bytes per line, then "0x.." for every byte
string(REGEX REPLACE "([0-9a-f]{64})" "\\1\n" hex "${hex}")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
file(WRITE "${OUT}"
  "/* Generated from ${IN} by cmake/embed.cmake. */\n"
  "const unsigned char ${NAME}[] = {\n${hex}\n};\n"
  "const unsigned int ${NAME}_size = ${size};\n")
