cmake_minimum_required(VERSION 3.25)
project(Octa VERSION 0.4.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

option(SPEKTRA_BUILD_TESTS "Build the render tests and command line tools" ON)
set(SPEKTRA_C4D_SDK "" CACHE PATH
	"Cinema 4D 2024 C++ SDK: sdk.zip from the installation folder or an unpacked copy. Empty skips the plugin.")

set(OCTA_KOMPAS_SDK "" CACHE PATH
	"SDK folder of an installed KOMPAS-3D. Empty skips its library.")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

if(NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
	set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

# The engine and the KOMPAS-3D library carry their own C++ runtime: an older one on the computer makes them fail.
if(MSVC)
	set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_subdirectory(CoreEngine)

if(SPEKTRA_BUILD_TESTS)
	enable_testing()
	add_subdirectory(Tests)
endif()

if(SPEKTRA_C4D_SDK)
	# Cinema 4D brings the shared runtime, possibly from before constexpr mutexes.
	set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
	add_compile_definitions(_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR)
	add_subdirectory(C4DPlugin)
endif()

if(OCTA_KOMPAS_SDK)
	set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
	add_subdirectory(KompasPlugin)
endif()
