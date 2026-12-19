# omcommon: portable code shared by the APO DLL and the app (no windows.h).
add_library(omcommon STATIC
    backup_file.cpp
    settings_file.cpp
)
target_include_directories(omcommon PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(omcommon PUBLIC omdsp)
