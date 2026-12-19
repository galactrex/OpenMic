# omsys: Windows helpers shared by the APO DLL and the app (paths, ACLs, the shared mapping).
add_library(omsys STATIC
    acl.cpp
    data_file.cpp
    paths.cpp
    shared_map.cpp
)
target_include_directories(omsys PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_definitions(omsys PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
# advapi32: SDDL and security APIs; shell32: SHGetKnownFolderPath; ole32: CoTaskMemFree.
target_link_libraries(omsys PUBLIC omcommon advapi32 shell32 ole32)
