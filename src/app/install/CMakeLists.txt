# ominstall: the installer's registry access and mic classification. Always built (it has unit
# tests); the OpenMic exe that uses it is behind OM_BUILD_APP.
add_library(ominstall STATIC
    endpoints.cpp
    installer.cpp
    registry.cpp
    services.cpp
    shortcuts.cpp
    snapshot.cpp
)
# src/ as the include root, so headers are included as "app/install/...".
target_include_directories(ominstall PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_definitions(ominstall PUBLIC UNICODE _UNICODE)
# Build hygiene for this library's own sources; consumers choose their own windows.h trimming.
target_compile_definitions(ominstall PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
# advapi32: registry and service control; ole32: COM, StringFromGUID2, PropVariantClear,
# CoTaskMemFree; bcrypt: SHA-256 for snapshot files; shell32: SHGetKnownFolderPath.
target_link_libraries(ominstall PUBLIC omcommon advapi32 ole32 bcrypt shell32)
# ntdll: NtCreateFile, so the installer opens and creates ProgramData folders relative to an
# already checked parent handle (Win32 has no relative open); RtlNtStatusToDosError for its errors.
target_link_libraries(ominstall PUBLIC ntdll)
# omsys: dataDir() and the data folder's ACL. PRIVATE, so its windows.h trimming stays out of
# consumers' compile flags (the library itself is still linked).
target_link_libraries(ominstall PRIVATE omsys)
