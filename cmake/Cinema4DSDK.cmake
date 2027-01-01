# Builds the static libraries of the Cinema 4D 2024 C++ SDK and offers
#   spektra_add_c4d_module(<target> <module directory> <sources...>)
#
# SPEKTRA_C4D_SDK is sdk.zip from the Cinema 4D installation folder or an unpacked copy. The
# SDK is always unpacked or copied into the build tree, because its source processor writes
# generated code next to the framework sources.
if(NOT MSVC)
	message(FATAL_ERROR "The Cinema 4D plugin is currently built on Windows with MSVC only.")
endif()

set(C4D_ROOT "${CMAKE_BINARY_DIR}/c4dsdk")
if(NOT EXISTS "${C4D_ROOT}/frameworks/cinema.framework/source/c4d.h")
	if(IS_DIRECTORY "${SPEKTRA_C4D_SDK}")
		file(COPY "${SPEKTRA_C4D_SDK}/frameworks" DESTINATION "${C4D_ROOT}")
	else()
		message(STATUS "Unpacking ${SPEKTRA_C4D_SDK}")
		file(ARCHIVE_EXTRACT INPUT "${SPEKTRA_C4D_SDK}" DESTINATION "${C4D_ROOT}" PATTERNS "frameworks/*")
	endif()
endif()
if(NOT EXISTS "${C4D_ROOT}/frameworks/cinema.framework/source/c4d.h")
	message(FATAL_ERROR "SPEKTRA_C4D_SDK does not contain frameworks/cinema.framework")
endif()

set(C4D_SOURCE_PROCESSOR_DIR "${C4D_ROOT}/frameworks/settings/sourceprocessor")
# The SDK of 2024 brings its own Python, later ones use that of the computer.
if(EXISTS "${C4D_SOURCE_PROCESSOR_DIR}/Python37/python.exe")
	set(C4D_PYTHON "${C4D_SOURCE_PROCESSOR_DIR}/Python37/python.exe")
else()
	find_package(Python3 REQUIRED COMPONENTS Interpreter)
	set(C4D_PYTHON "${Python3_EXECUTABLE}")
endif()
set(C4D_SOURCE_PROCESSOR "${C4D_PYTHON}" "${C4D_SOURCE_PROCESSOR_DIR}/sourceprocessor.py")

function(_c4d_process directory)
	execute_process(COMMAND ${C4D_SOURCE_PROCESSOR} ${ARGN} "${directory}"
		RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output)
	if(NOT status EQUAL 0)
		message(FATAL_ERROR "Cinema 4D source processor failed for ${directory}:\n${output}")
	endif()
endfunction()

# Settings from frameworks/settings/*.props.
add_library(c4d_settings INTERFACE)
target_compile_features(c4d_settings INTERFACE cxx_std_17)
target_compile_definitions(c4d_settings INTERFACE
	MAXON_TARGET_WINDOWS MAXON_TARGET_64BIT _WINDOWS _WIN64 _CRT_SECURE_NO_WARNINGS _HAS_AUTO_PTR_ETC PSAPI_VERSION=1
	$<IF:$<CONFIG:Debug>,MAXON_TARGET_DEBUG;_DEBUG,MAXON_TARGET_RELEASE;NDEBUG>)
target_compile_options(c4d_settings INTERFACE /vmg /vms /bigobj /arch:AVX /GS- /MP /utf-8)

function(c4d_add_framework name)
	set(root "${C4D_ROOT}/frameworks/${name}.framework")
	if(NOT EXISTS "${root}/generated/hxx")
		message(STATUS "Processing ${name}.framework")
		_c4d_process("${root}")
	endif()
	# Recent versions of MSVC reject "using decltype(...)::name", which the source processor
	# emits; the same through an alias is accepted.
	file(GLOB headers "${root}/generated/hxx/*.hxx")
	foreach(header IN LISTS headers)
		file(READ "${header}" text)
		string(REGEX REPLACE "using (decltype\\([^;\n]*\\))::([A-Za-z]+);" "using PrivateUsing_\\2 = \\1; using PrivateUsing_\\2::\\2;" patched "${text}")
		if(NOT patched STREQUAL text)
			file(WRITE "${header}" "${patched}")
		endif()
	endforeach()
	file(GLOB_RECURSE sources "${root}/source/*.cpp")
	list(FILTER sources EXCLUDE REGEX "java_helper\\.cpp$|/osx/|/linux/|/ios/|/android/")
	if(EXISTS "${root}/generated/hxx/register.cpp")
		list(APPEND sources "${root}/generated/hxx/register.cpp")
	endif()
	set(includes "${root}/source" "${root}/generated/hxx")
	foreach(directory IN ITEMS c4d_customgui c4d_gv c4d_libs description)
		if(EXISTS "${root}/source/${directory}")
			list(APPEND includes "${root}/source/${directory}")
		endif()
	endforeach()
	if(sources)
		add_library(c4d_${name} STATIC ${sources})
		set(scope PUBLIC)
		target_compile_options(c4d_${name} PRIVATE /W0)
		# Module ids are what the source processor writes into register.hxx for dependents.
		target_compile_definitions(c4d_${name} PRIVATE MAXON_API "MAXON_MODULE_ID=\"net.maxon.${name}.framework\"")
		set_target_properties(c4d_${name} PROPERTIES FOLDER "Cinema 4D SDK" CXX_STANDARD 17)
	else()
		add_library(c4d_${name} INTERFACE)
		set(scope INTERFACE)
	endif()
	target_include_directories(c4d_${name} SYSTEM ${scope} ${includes})
	target_link_libraries(c4d_${name} ${scope} c4d_settings ${ARGN})
endfunction()

c4d_add_framework(core)
c4d_add_framework(math c4d_core)
c4d_add_framework(modeling_geom c4d_core)
c4d_add_framework(mesh_misc c4d_core c4d_modeling_geom)
c4d_add_framework(image c4d_core)
c4d_add_framework(cinema c4d_mesh_misc c4d_math c4d_core c4d_image)
c4d_add_framework(command c4d_core)
c4d_add_framework(volume c4d_core c4d_command c4d_modeling_geom)
c4d_add_framework(misc c4d_core)
c4d_add_framework(asset c4d_core)
c4d_add_framework(graph c4d_core c4d_misc)
c4d_add_framework(nodes c4d_core c4d_graph c4d_asset)
c4d_add_framework(corenodes c4d_core c4d_misc)
c4d_add_framework(nodespace c4d_core c4d_nodes c4d_math)

# Projects marked C4D=true use the maxon API names without their namespace.
target_compile_definitions(c4d_cinema PUBLIC USE_API_MAXON)

function(spektra_add_c4d_module target directory)
	set(generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
	cmake_path(GET directory FILENAME folder)
	set(register "${generated}/${folder}/hxx/register.cpp")
	set(frameworks)
	set(process ${C4D_SOURCE_PROCESSOR} "--generatedroot=${generated}" "--frameworkroot=${C4D_ROOT}/frameworks" "${directory}")
	add_custom_command(OUTPUT "${register}"
		COMMAND ${process}
		DEPENDS ${ARGN} "${directory}/project/projectdefinition.txt"
		COMMENT "Running the Cinema 4D source processor" VERBATIM)
	add_library(${target} MODULE ${ARGN} "${register}")
	target_include_directories(${target} PRIVATE "${directory}/source" "${generated}/${folder}/hxx")
	target_link_libraries(${target} PRIVATE c4d_cinema c4d_volume c4d_nodespace c4d_corenodes)
	if(EXISTS "${directory}/source/compat.h")
		# Not for register.cpp, which defines the module before it includes anything.
		set(own ${ARGN})
		list(FILTER own INCLUDE REGEX "\\.cpp$")
		set_property(SOURCE ${own} APPEND PROPERTY COMPILE_OPTIONS "/FI${directory}/source/compat.h")
	endif()
	file(STRINGS "${directory}/project/projectdefinition.txt" module_id REGEX "^ModuleId=")
	string(REPLACE "ModuleId=" "" module_id "${module_id}")
	target_compile_definitions(${target} PRIVATE "MAXON_MODULE_ID=\"${module_id}\"")
	set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ".xdl64" CXX_STANDARD 17)
endfunction()
