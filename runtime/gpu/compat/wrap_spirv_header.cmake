# B4S: turns glslc -mfmt=c output ({0x07230203,...}) into the header glslangValidator --vn writes.
# cmake -DINPUT=<glslc output> -DOUTPUT=<header> -DSYMBOL=<array name> -P wrap_spirv_header.cmake
file(READ "${INPUT}" WORDS)
file(WRITE "${OUTPUT}" "#pragma once\n#include <cstdint>\nconst uint32_t ${SYMBOL}[] = ${WORDS};\n")
file(REMOVE "${INPUT}")
