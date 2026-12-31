# Joins text files (INPUTS) into a byte array VARIABLE in OUTPUT. Byte arrays avoid the length
# limit of string literals.
set(bytes "")
foreach(input IN LISTS INPUTS)
	file(READ "${input}" text HEX)
	string(APPEND bytes "${text}0a")
endforeach()
string(REGEX REPLACE "(..)" "0x\\1," bytes "${bytes}")
string(REGEX REPLACE "((0x..,0x..,0x..,0x..,)(0x..,0x..,0x..,0x..,)(0x..,0x..,0x..,0x..,)(0x..,0x..,0x..,0x..,))" "\\1\n" bytes "${bytes}")
file(WRITE "${OUTPUT}" "#pragma once\ninline constexpr unsigned char ${VARIABLE}[] = {\n${bytes}\n};\n")
