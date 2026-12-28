cmake_minimum_required(VERSION 3.25)
project(OpenMic CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static CRT (/MT, /MTd) for all configs.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# The public source release ships without tests/, so the tests and dev tools default off there.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/om_test_main.cpp")
    set(om_have_tests ON)
else()
    set(om_have_tests OFF)
endif()
option(OM_BUILD_TESTS "Build unit tests" ${om_have_tests})
option(OM_BUILD_APP "Build the OpenMic app" ON)

if(NOT MSVC)
    message(FATAL_ERROR "OpenMic builds with MSVC only")
endif()
add_compile_options(/W4 /WX /permissive- /utf-8)

# om_use_hybrid_crt(<target>): Release links the Universal CRT from Windows (ucrtbase.dll, part of
# Windows 10 and 11) and keeps vcruntime static, so there is still no redistributable to install and
# the static UCRT (about 120 KB) stays out of the binary. Debug keeps the fully static /MTd CRT,
# which the APO's allocation-hook test relies on.
function(om_use_hybrid_crt target)
    target_link_options(${target} PRIVATE "$<$<CONFIG:Release>:/NODEFAULTLIB:libucrt.lib>"
                                          "$<$<CONFIG:Release>:/DEFAULTLIB:ucrt.lib>")
endfunction()

# The version lives in one place, kVersion in strings.h; the files' version details read it from there.
set(om_version_source ${CMAKE_CURRENT_SOURCE_DIR}/src/app/ui/strings.h)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${om_version_source})
file(STRINGS ${om_version_source} om_version_line REGEX "kVersion\\[\\] = L\"[0-9]+\\.[0-9]+\\.[0-9]+\"")
if(NOT om_version_line MATCHES "([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    message(FATAL_ERROR "No kVersion like 1.2.3 in ${om_version_source}")
endif()
set(OM_VERSION "${CMAKE_MATCH_0}")

# om_add_version(<target> <file name> <VFT_APP|VFT_DLL> <version> <description>): the name, version and
# publisher Windows shows for the built file.
function(om_add_version om_target om_file_name om_file_type om_version om_description)
    string(REPLACE "." "," om_version_commas "${om_version},0")
    set(rc ${CMAKE_CURRENT_BINARY_DIR}/${om_target}_version.rc)
    configure_file(${PROJECT_SOURCE_DIR}/src/version.rc.in ${rc} @ONLY)
    target_sources(${om_target} PRIVATE ${rc})
endfunction()

# The test build of the APO keeps its settings here instead of under ProgramData.
set(OM_APO_TEST_DATA_DIR "${PROJECT_BINARY_DIR}/apo_test_data")

add_subdirectory(src/dsp)
add_subdirectory(src/common)
add_subdirectory(src/sys)
add_subdirectory(src/apo)
add_subdirectory(src/app/ui)
add_subdirectory(src/app/install)
add_subdirectory(src/app/update)
add_subdirectory(src/app/tune)
add_subdirectory(src/app/sound)
if(OM_BUILD_APP)
    add_subdirectory(src/app)   # OpenMic.exe
endif()

# Engine-gate tool (plan Task 12), not shipped: build/<preset>/om_link_probe.exe. Built whatever
# OM_BUILD_TESTS says when tests/ is present, because dev-install.ps1 uses it to write the mic's
# settings file.
if(om_have_tests)
    add_executable(om_link_probe tests/tools/omlinkprobe.cpp)
    target_include_directories(om_link_probe PRIVATE ${PROJECT_SOURCE_DIR}/tests/tools)
    target_link_libraries(om_link_probe PRIVATE omsys)
endif()

if(OM_BUILD_TESTS)
    enable_testing()

    # om_add_test(<target> <sources...>): builds a test exe with the in-repo harness
    # and registers it with CTest. Link extra libraries with target_link_libraries().
    function(om_add_test target)
        add_executable(${target} ${ARGN} ${PROJECT_SOURCE_DIR}/tests/om_test_main.cpp)
        target_include_directories(${target} PRIVATE ${PROJECT_SOURCE_DIR}/tests)
        add_test(NAME ${target} COMMAND ${target})
    endfunction()

    om_add_test(om_tests_smoke tests/smoke.cpp)
    om_add_test(om_tests_dsp tests/dsp/test_presets.cpp tests/dsp/test_biquad.cpp tests/dsp/test_eq.cpp tests/dsp/test_gate.cpp tests/dsp/test_deesser.cpp tests/dsp/test_compressor.cpp tests/dsp/test_limiter.cpp tests/dsp/test_fft.cpp)
    target_link_libraries(om_tests_dsp PRIVATE omdsp)
    om_add_test(om_tests_chain tests/dsp/test_chain.cpp tests/dsp/test_chain_golden.cpp)
    target_link_libraries(om_tests_chain PRIVATE omdsp)
    om_add_test(om_tests_common tests/common/test_shared_block.cpp tests/common/test_settings_file.cpp tests/common/test_backup_file.cpp)
    target_link_libraries(om_tests_common PRIVATE omcommon)
    om_add_test(om_tests_sys tests/sys/test_paths.cpp tests/sys/test_acl.cpp tests/sys/test_shared_map.cpp tests/sys/test_data_file.cpp)
    target_link_libraries(om_tests_sys PRIVATE omsys)
    # A stand-in vendor APO for the chaining tests (tests/apo/test_vendor_apo.h). Never registered:
    # the tests hand its class factories to CoRegisterClassObject for their own process.
    add_library(om_test_vendor_apo SHARED tests/apo/test_vendor_apo.cpp tests/apo/test_vendor_apo.def)
    target_compile_definitions(om_test_vendor_apo PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    target_link_libraries(om_test_vendor_apo PRIVATE audiobaseprocessingobject audiomediatypecrt ole32)
    set_target_properties(om_test_vendor_apo PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})

    # Loads OpenMicApo.dll, om_test_apo.dll and om_test_vendor_apo.dll from its own folder (all are
    # built next to it).
    om_add_test(om_tests_apo tests/apo/test_apo_harness.cpp tests/apo/test_inner_apo.cpp)
    target_link_libraries(om_tests_apo PRIVATE omsys audiomediatypecrt ole32)
    target_compile_definitions(om_tests_apo PRIVATE NOMINMAX UNICODE _UNICODE
        OM_APO_TEST_DATA_DIR="${OM_APO_TEST_DATA_DIR}")
    add_dependencies(om_tests_apo OpenMicApo om_test_apo om_test_vendor_apo)
    om_add_test(om_tests_ui tests/ui/test_font.cpp tests/ui/test_titlebar.cpp tests/ui/test_topbar.cpp tests/ui/test_gfx.cpp tests/ui/test_text_style.cpp
        tests/ui/test_render_still.cpp tests/ui/test_link.cpp tests/ui/test_waterfall.cpp tests/ui/test_model.cpp tests/ui/test_input.cpp tests/ui/test_live.cpp tests/ui/test_flow.cpp tests/ui/test_instance.cpp tests/ui/test_uia.cpp tests/ui/test_autoflow.cpp tests/ui/test_hold.cpp)
    target_link_libraries(om_tests_ui PRIVATE omui)
    # The still test reads the committed concept stills and fixture from the source tree and writes
    # its renders (and failing-tile reports) under the build tree.
    target_compile_definitions(om_tests_ui PRIVATE OM_SOURCE_DIR=L"${PROJECT_SOURCE_DIR}"
        OM_STILL_OUT_DIR=L"${PROJECT_BINARY_DIR}/stills")
    # A title-bar regression can drop into DefWindowProc's modal caption-button loop and wait for
    # a mouse release that never comes; fail instead of hanging the suite.
    set_tests_properties(om_tests_ui PROPERTIES TIMEOUT 60)
    om_add_test(om_tests_install tests/install/test_registry.cpp tests/install/test_endpoints.cpp tests/install/test_snapshot.cpp
        tests/install/test_installer.cpp tests/install/test_mics.cpp tests/install/test_uninstall.cpp)
    # omsys: the tests' SecurityDescriptor helper and the data folder ACL constant.
    target_link_libraries(om_tests_install PRIVATE ominstall omsys)
    target_compile_definitions(om_tests_install PRIVATE OM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

    om_add_test(om_tests_update tests/update/test_release.cpp tests/update/test_updater.cpp tests/update/test_handover.cpp)
    target_link_libraries(om_tests_update PRIVATE omupdate)

    om_add_test(om_tests_tune tests/tune/test_tune.cpp tests/tune/test_listen.cpp)
    target_link_libraries(om_tests_tune PRIVATE omtune)

    om_add_test(om_tests_sound tests/sound/test_sound.cpp)
    target_link_libraries(om_tests_sound PRIVATE omsound)

    # The probe's logic against an in-process Local\ block; main() is compiled out.
    om_add_test(om_tests_linkprobe tests/tools/test_linkprobe.cpp tests/tools/omlinkprobe.cpp)
    target_link_libraries(om_tests_linkprobe PRIVATE omsys)
    target_include_directories(om_tests_linkprobe PRIVATE ${PROJECT_SOURCE_DIR}/tests/tools)
    target_compile_definitions(om_tests_linkprobe PRIVATE OM_LINKPROBE_NO_MAIN)

    # omcaptest's analysis on synthetic signals (Task 25); the WASAPI tool itself is below.
    om_add_test(om_tests_captest tests/tools/test_omcaptest.cpp tests/tools/omcaptest_core.cpp)
    target_link_libraries(om_tests_captest PRIVATE omdsp)
    target_include_directories(om_tests_captest PRIVATE ${PROJECT_SOURCE_DIR}/tests/tools)

    # Dev tool, not shipped: build/<preset>/omcaptest.exe (Task 25), shared-mode capture report.
    add_executable(omcaptest tests/tools/omcaptest.cpp tests/tools/omcaptest_core.cpp)
    target_include_directories(omcaptest PRIVATE ${PROJECT_SOURCE_DIR}/tests/tools)
    target_compile_definitions(omcaptest PRIVATE NOMINMAX UNICODE _UNICODE)
    target_link_libraries(omcaptest PRIVATE omdsp ole32)

    # Dev tool, not a CTest test and not shipped: renders the first screen offscreen to a PNG.
    # build/<preset>/om_render_still.exe <out.png> --size WxH --scale S --fixture <dir>
    add_executable(om_render_still tests/tools/omrenderstill.cpp)
    target_link_libraries(om_render_still PRIVATE omui)

    # Benchmark, not a CTest test: build/<preset>/om_bench_dsp.exe
    add_executable(om_bench_dsp tests/dsp/bench_biquad.cpp tests/dsp/bench_chain.cpp)
    target_link_libraries(om_bench_dsp PRIVATE omdsp)
endif()
