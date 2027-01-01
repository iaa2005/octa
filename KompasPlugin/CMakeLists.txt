# The library for KOMPAS-3D: octa.rtw next to the engine.
add_library(octa_kompas SHARED
	source/guard.cpp
	source/guard.h
	source/kompas_api.h
	source/kompas_model.cpp
	source/kompas_model.h
	source/main.cpp
	source/renderer.cpp
	source/renderer.h
	source/scene.cpp
	source/scene.h
	source/window.cpp
	source/window.h
	source/octa.def
	source/octa.rc)
target_include_directories(octa_kompas PRIVATE "${OCTA_KOMPAS_SDK}/lib")
target_link_libraries(octa_kompas PRIVATE spektra_engine d2d1 dwrite windowscodecs comdlg32)
target_compile_definitions(octa_kompas PRIVATE UNICODE _UNICODE NOMINMAX OCTA_VERSION="${PROJECT_VERSION}")
target_compile_options(octa_kompas PRIVATE /W4 /utf-8 /wd4996)
set_target_properties(octa_kompas PROPERTIES OUTPUT_NAME octa SUFFIX .rtw FOLDER Plugins)
