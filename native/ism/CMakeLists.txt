# Static library "ism": the decoder of ISM sensors (rtl_433 behind the interface of core/decoder.h).
#   add_subdirectory(ism)
#   target_link_libraries(<app> PRIVATE ism)        # brings the include path of ism.h
# It uses Resampler and lowpassTaps of core/dsp.cpp, that the application must compile.  No -ffast-math here.
if(NOT TARGET ism)
    enable_language(C)
    set(RTL433 "${CMAKE_CURRENT_LIST_DIR}/../third_party/rtl_433")
    file(GLOB RTL433_SRC CONFIGURE_DEPENDS "${RTL433}/src/*.c" "${RTL433}/src/devices/*.c")
    list(FILTER RTL433_SRC EXCLUDE REGEX "/(ikea_sparsnas|secplus_v1)\\.c$")        # rtl433_glue.c includes them
    add_library(ism STATIC "${CMAKE_CURRENT_LIST_DIR}/ism.cpp" "${CMAKE_CURRENT_LIST_DIR}/rtl433_glue.c" ${RTL433_SRC})
    # both projects have a decoder.h: the C files must only see the one of rtl_433
    target_include_directories(ism PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_CURRENT_LIST_DIR}/../core>" PRIVATE "${RTL433}/include")
    target_compile_definitions(ism PRIVATE NDEBUG)
    target_compile_options(ism PRIVATE -O2 -fwrapv -fvisibility=hidden -ffunction-sections -fdata-sections
        $<$<COMPILE_LANGUAGE:C>:-w> "$<$<COMPILE_LANGUAGE:C>:SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/rtl433_compat.h>"
        $<$<COMPILE_LANGUAGE:CXX>:-Wall> $<$<COMPILE_LANGUAGE:CXX>:-Wextra>)
    set_target_properties(ism PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 11 CXX_STANDARD 17)
endif()
