# spektra_add_shader(<target> <file.slang> <c++ variable> [<variant> <definitions...>])
#
# Compiles every [shader(...)] entry point of a Slang file into one SPIR-V module, checks it
# with spirv-val, and embeds it as <name>.spv.h in the include path of the target. A variant
# is appended to the name of the header.
#
# The same sources are intended for the CUDA/OptiX backend: slangc accepts "-target ptx" once
# a CUDA toolkit is available.
find_program(SPEKTRA_SLANGC slangc HINTS ENV VULKAN_SDK PATH_SUFFIXES Bin bin REQUIRED)
find_program(SPEKTRA_SPIRV_VAL spirv-val HINTS ENV VULKAN_SDK PATH_SUFFIXES Bin bin REQUIRED)

function(spektra_add_shader target source variable)
	cmake_path(ABSOLUTE_PATH source OUTPUT_VARIABLE input)
	cmake_path(GET source STEM name)
	set(definitions)
	if(ARGC GREATER 3)
		string(APPEND name "${ARGV3}")
		list(SUBLIST ARGV 4 -1 definitions)
		list(TRANSFORM definitions PREPEND "-D")
	endif()
	set(directory "${CMAKE_CURRENT_BINARY_DIR}/shaders")
	set(module "${directory}/${name}.spv")
	set(header "${directory}/${name}.spv.h")
	file(MAKE_DIRECTORY "${directory}")
	# Every shared include is a dependency; the shader set is small enough to rebuild together.
	file(GLOB includes CONFIGURE_DEPENDS
		"${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.slang" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.h")
	add_custom_command(
		OUTPUT "${module}" "${header}"
		COMMAND "${SPEKTRA_SLANGC}" "${input}" -target spirv -profile spirv_1_5 -O3
			-fvk-use-entrypoint-name -matrix-layout-row-major -warnings-disable 41012 ${definitions} -o "${module}"
		COMMAND "${SPEKTRA_SPIRV_VAL}" --target-env vulkan1.3 --scalar-block-layout "${module}"
		COMMAND "${CMAKE_COMMAND}" -DINPUT=${module} -DOUTPUT=${header} -DVARIABLE=${variable}
			-P "${PROJECT_SOURCE_DIR}/cmake/EmbedSpirv.cmake"
		DEPENDS ${includes} "${PROJECT_SOURCE_DIR}/cmake/EmbedSpirv.cmake"
		COMMENT "Compiling ${name}.slang"
		VERBATIM)
	target_sources(${target} PRIVATE "${input}" "${header}")
	set_source_files_properties("${input}" PROPERTIES HEADER_FILE_ONLY ON)
	target_include_directories(${target} PRIVATE "${directory}")
endfunction()

# spektra_embed_slang(<target> <header> <c++ variable> <files...>)
#
# Concatenates Slang sources into a constexpr byte array.
function(spektra_embed_slang target header variable)
	set(output "${CMAKE_CURRENT_BINARY_DIR}/shaders/${header}")
	list(TRANSFORM ARGN PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
	add_custom_command(OUTPUT "${output}"
		COMMAND "${CMAKE_COMMAND}" "-DINPUTS=${ARGN}" -DOUTPUT=${output} -DVARIABLE=${variable}
			-P "${PROJECT_SOURCE_DIR}/cmake/EmbedText.cmake"
		DEPENDS ${ARGN} "${PROJECT_SOURCE_DIR}/cmake/EmbedText.cmake"
		VERBATIM)
	target_sources(${target} PRIVATE "${output}")
endfunction()
