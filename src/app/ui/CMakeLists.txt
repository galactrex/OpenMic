# omui: the concept B UI core shared by the app and the UI tests: design tokens, the embedded
# Commissioner font, Direct2D/DirectWrite graphics, the custom title bar, the first screen's parts
# (layout, top row, voice menu, voiceprint, meters, chain) and the offscreen still renderer. Windows only.
set(OM_FONT_FILE ${PROJECT_SOURCE_DIR}/third_party/commissioner/Commissioner-OM.ttf)
set(OM_FONT_CPP ${CMAKE_CURRENT_BINARY_DIR}/commissioner_data.cpp)
add_custom_command(
    OUTPUT ${OM_FONT_CPP}
    COMMAND ${CMAKE_COMMAND} -DIN=${OM_FONT_FILE} -DOUT=${OM_FONT_CPP} -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_font.cmake
    DEPENDS ${OM_FONT_FILE} ${CMAKE_CURRENT_SOURCE_DIR}/embed_font.cmake
    COMMENT "Embedding Commissioner-OM.ttf"
    VERBATIM)

add_library(omui STATIC
    autoflow.cpp
    autoscreen.cpp
    chainrow.cpp
    draw_util.cpp
    flow.cpp
    font.cpp
    overlay.cpp
    gfx.cpp
    input.cpp
    instance.cpp
    layout.cpp
    marks.cpp
    link.cpp
    live.cpp
    meters.cpp
    model.cpp
    still.cpp
    titlebar.cpp
    topbar.cpp
    uia.cpp
    voiceprint.cpp
    ${OM_FONT_CPP}
)
target_include_directories(omui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_definitions(omui PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
# d3d11/dxgi: device and flip-model swap chain; d2d1/dwrite: drawing and text; dwmapi: corners;
# shell32: SHAppBarMessage (auto-hide taskbar edges); windowscodecs/ole32: PNG stills through WIC;
# dxguid: built-in Direct2D effect CLSIDs (Gaussian blur); omdsp: the EQ curve and the presets the screen shows;
# omsys: the live link's shared-memory mapping.
target_link_libraries(omui PUBLIC omdsp omsys omtune d3d11 dxgi d2d1 dwrite dwmapi user32 shell32 windowscodecs ole32 oleaut32 uiautomationcore dxguid)
