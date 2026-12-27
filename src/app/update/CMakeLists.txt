# omupdate: finding, proving and staging a new OpenMic.exe. bcrypt: SHA-256 and ECDSA; winhttp: the
# two requests to GitHub.
add_library(omupdate STATIC
    release.cpp
    updater.cpp
    handover.cpp
)
target_include_directories(omupdate PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_definitions(omupdate PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(omupdate PUBLIC bcrypt winhttp user32)
