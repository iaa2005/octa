cmake_minimum_required(VERSION 3.25)
project(Octa VERSION 0.3.0 LANGUAGES CXX)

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

add_subdirectory(CoreEngine)

if(SPEKTRA_BUILD_TESTS)
	enable_testing()
	add_subdirectory(Tests)
endif()

if(SPEKTRA_C4D_SDK)
	add_subdirectory(C4DPlugin)
endif()

if(OCTA_KOMPAS_SDK)
	add_subdirectory(KompasPlugin)
endif()
