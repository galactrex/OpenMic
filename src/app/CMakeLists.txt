# OpenMic.exe: the app, and its own installer and uninstaller (elevated modes), in one file that
# carries OpenMicApo.dll as a resource.

# app.rc embeds this configuration's OpenMicApo.dll by full path.
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/apo_dll_path.h
     CONTENT "#define OM_APO_DLL_PATH \"$<TARGET_FILE:OpenMicApo>\"\n")

# The resource compiler does not report RCDATA inputs as dependencies, and OBJECT_DEPENDS takes
# no generator expressions (Ninja reads "$<TARGET_FILE:...>" as a file name). So a stamp that
# depends on the DLL itself is rebuilt with it, and the resource depends on the stamp.
set(om_apo_stamp ${CMAKE_CURRENT_BINARY_DIR}/apo_dll.stamp)
add_custom_command(OUTPUT ${om_apo_stamp}
                   COMMAND ${CMAKE_COMMAND} -E touch ${om_apo_stamp}
                   DEPENDS $<TARGET_FILE:OpenMicApo>
                   COMMENT "OpenMicApo.dll changed; re-embedding it in OpenMic.exe"
                   VERBATIM)
# The icon is an input of the same kind.
set_source_files_properties(app.rc PROPERTIES OBJECT_DEPENDS "${om_apo_stamp};${CMAKE_CURRENT_SOURCE_DIR}/openmic.ico")

add_executable(OpenMic WIN32 main.cpp window.cpp embedded.cpp app.rc OpenMic.manifest ${om_apo_stamp})
om_add_version(OpenMic OpenMic.exe VFT_APP ${OM_VERSION} "OpenMic")
target_include_directories(OpenMic PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(OpenMic PRIVATE ominstall omui omupdate omsound omsys shell32 user32 advapi32)
# The manifest declares asInvoker itself; the linker's generated UAC fragment would duplicate it.
target_link_options(OpenMic PRIVATE /MANIFESTUAC:NO)
# The elevated modes can run from wherever the exe was downloaded: its static imports (dwmapi,
# d2d1, dwrite ...) are resolved from System32 only (LOAD_LIBRARY_SEARCH_SYSTEM32), so a DLL planted
# next to it is never loaded with administrator rights.
target_link_options(OpenMic PRIVATE /DEPENDENTLOADFLAG:0x800)
set_target_properties(OpenMic PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
om_use_hybrid_crt(OpenMic)

add_dependencies(OpenMic OpenMicApo)
