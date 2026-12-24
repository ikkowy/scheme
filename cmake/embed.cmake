# Turns the file INPUT into a C source file OUTPUT that defines the byte
# array NAME and its size NAME_size.

file(READ "${INPUT}" hex HEX)
string(LENGTH "${hex}" length)
math(EXPR size "${length} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
string(REPEAT "0x..," 12 line)
string(REGEX REPLACE "(${line})" "\\1\n    " bytes "${bytes}")
file(WRITE "${OUTPUT}"
    "/* Generated from ${INPUT}. */\n\n"
    "#include \"builtins.h\"\n\n"
    "const unsigned char ${NAME}[] = {\n    ${bytes}\n};\n\n"
    "const size_t ${NAME}_size = ${size};\n")
