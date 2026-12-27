# OpenMicApo.dll, loaded by audiodg. om_test_apo.dll is the same sources built for the test
# harness only (OM_APO_TEST): Local\ mapping names, a data folder in the build tree, and a
# Debug allocation counter. Both land next to the test executables, which load them from there.
function(om_add_apo target)
    add_library(${target} SHARED module.cpp apo_object.cpp inner_apo.cpp apo.def)
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
    # _CRT_RAND_S: rand_s for the owner token.
    target_compile_definitions(${target} PRIVATE _CRT_RAND_S)
    target_link_libraries(${target} PRIVATE omsys omdsp omcommon audiobaseprocessingobject audiomediatypecrt ole32)
    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
    om_use_hybrid_crt(${target})
endfunction()

om_add_apo(OpenMicApo)
# The filter has a version of its own, raised only when its code changes, and /Brepro leaves build times
# out: the same code then gives the same bytes, so an update that does not touch the filter does not
# restart Windows Audio.
om_add_version(OpenMicApo OpenMicApo.dll VFT_DLL 1.0.1 "OpenMic audio filter")
target_link_options(OpenMicApo PRIVATE "$<$<CONFIG:Release>:/Brepro>")
om_add_apo(om_test_apo)
target_compile_definitions(om_test_apo PRIVATE OM_APO_TEST OM_APO_TEST_DATA_DIR="${OM_APO_TEST_DATA_DIR}")
