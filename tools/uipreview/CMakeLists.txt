# The UI preview (see UiPreview.cpp): the plugin's own sources with a stand-in for ZHMModSDK. What the UI
# never calls stays unresolved on purpose: this program is only ever run by hand.
file(GLOB_RECURSE PREVIEW_PLUGIN_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/plugin/Src/*.cpp)
list(FILTER PREVIEW_PLUGIN_FILES EXCLUDE REGEX "SteamLink.cpp$")
set(PREVIEW_FONTS ${CMAKE_SOURCE_DIR}/ref/ZHMModSDK/ZHMModSDK/Src/Rendering/Renderers/Fonts)
add_executable(uipreview EXCLUDE_FROM_ALL UiPreview.cpp ${PREVIEW_PLUGIN_FILES}
    ${PREVIEW_FONTS}/RobotoLight.gen.cpp ${PREVIEW_FONTS}/RobotoRegular.gen.cpp ${PREVIEW_FONTS}/RobotoMedium.gen.cpp
    ${PREVIEW_FONTS}/RobotoBold.gen.cpp ${PREVIEW_FONTS}/RobotoBlack.gen.cpp ${PREVIEW_FONTS}/MaterialIconsRegular.gen.cpp)
target_include_directories(uipreview PRIVATE ${CMAKE_SOURCE_DIR}/plugin/Src ${DIRECTX_HEADERS_DIR}/include ${DIRECTX_HEADERS_DIR}/include/directx
    $<TARGET_PROPERTY:ZHMModSDK,INTERFACE_INCLUDE_DIRECTORIES>)
target_compile_definitions(uipreview PRIVATE LOADER_EXPORTS SPDLOG_FMT_EXTERNAL COOP_UI_PREVIEW COOP_DEFAULT_RELAY="relay.example.net")
target_link_libraries(uipreview PRIVATE imgui implot fmt coop_core version)
target_link_directories(uipreview PRIVATE $<TARGET_PROPERTY:ZHMModSDK,INTERFACE_LINK_DIRECTORIES>)
target_link_options(uipreview PRIVATE /FORCE:UNRESOLVED /INCREMENTAL:NO)
