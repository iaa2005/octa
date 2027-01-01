include(Cinema4DSDK)

spektra_add_c4d_module(spektra "${CMAKE_CURRENT_SOURCE_DIR}"
	source/main.cpp
	source/code_editor.cpp
	source/code_editor.h
	source/collect.cpp
	source/collect.h
	source/engine_loader.cpp
	source/engine_loader.h
	source/gpu_monitor.cpp
	source/gpu_monitor.h
	source/library.cpp
	source/library.h
	source/live_viewer.cpp
	source/live_viewer.h
	source/material_sync.cpp
	source/material_sync.h
	source/node_editor.cpp
	source/node_editor.h
	source/node_editor_graph.cpp
	source/node_editor_graph.h
	source/node_materials.cpp
	source/node_materials.h
	source/node_preview.cpp
	source/node_preview.h
	source/node_space.cpp
	source/node_space.h
	source/node_table.cpp
	source/node_table.h
	source/octane_document.cpp
	source/octane_document.h
	source/octane_editor.cpp
	source/octane_editor.h
	source/octane_export.cpp
	source/octane_export.h
	source/octane_import.cpp
	source/octane_import.h
	source/plugin_ids.h
	source/preview_thread.h
	source/relief_worker.cpp
	source/render_options.cpp
	source/render_options.h
	source/render_videopost.cpp
	source/render_videopost.h
	source/scene_sync.cpp
	source/scene_sync.h
	source/sync_utils.h
	source/tags.cpp
	source/tags.h
	source/vectron.cpp
	source/vectron.h
	source/viewer_create.cpp
	source/viewer_create.h
	source/viewer_icons.cpp
	source/viewer_icons.h
	source/viewer_settings.cpp
	source/viewer_settings.h)

target_include_directories(spektra PRIVATE res res/description)
# The engine sits next to the plugin, outside the DLL search path, so main.cpp loads it by
# full path before the first delayed import is resolved.
target_link_libraries(spektra PRIVATE spektra_engine delayimp pdh)
target_link_options(spektra PRIVATE /DELAYLOAD:spektra_engine.dll)
target_compile_options(spektra PRIVATE /W3)

# Ready-to-use plugin folder: <build>/plugin/<config>/spektra
set(package "${CMAKE_BINARY_DIR}/plugin/$<CONFIG>/spektra")
set_target_properties(spektra PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${package}")
add_custom_command(TARGET spektra POST_BUILD
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:spektra_engine>" "${SPEKTRA_SLANG_RUNTIME}" "${package}"
	COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/res" "${package}/res"
	COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/library" "${package}/library"
	COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/help" "${package}/help"
	VERBATIM)
