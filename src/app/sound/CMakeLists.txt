# omsound: the Auto button's own recording and playback. Windows only, shared mode.
add_library(omsound STATIC
    sound.cpp
)
target_include_directories(omsound PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_definitions(omsound PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(omsound PUBLIC ole32)
