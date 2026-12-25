cmake_minimum_required(VERSION 3.22)
project(androidsdr C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_EXTENSIONS OFF)            # as in the tests on the PC; with them `unix` is a macro
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(NATIVE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../native)
set(TP ${NATIVE}/third_party)

add_library(usb STATIC
    ${TP}/libusb/core.c ${TP}/libusb/descriptor.c ${TP}/libusb/hotplug.c ${TP}/libusb/io.c ${TP}/libusb/strerror.c ${TP}/libusb/sync.c
    ${TP}/libusb/os/events_posix.c ${TP}/libusb/os/threads_posix.c ${TP}/libusb/os/linux_usbfs.c ${TP}/libusb/os/linux_netlink.c)
target_include_directories(usb PUBLIC ${TP}/libusb PRIVATE ${TP}/libusb/os ${TP}/libusb/android)
target_compile_options(usb PRIVATE -O2 -w)

add_library(rtlsdr STATIC
    ${TP}/rtl-sdr/src/librtlsdr.c ${TP}/rtl-sdr/src/tuner_e4k.c ${TP}/rtl-sdr/src/tuner_fc0012.c ${TP}/rtl-sdr/src/tuner_fc0013.c
    ${TP}/rtl-sdr/src/tuner_fc2580.c ${TP}/rtl-sdr/src/tuner_r82xx.c)
target_include_directories(rtlsdr PUBLIC ${TP}/rtl-sdr/include)
target_compile_definitions(rtlsdr PRIVATE DETACH_KERNEL_DRIVER=1)
target_compile_options(rtlsdr PRIVATE -O2 -w -include ${CMAKE_CURRENT_SOURCE_DIR}/rtl_log.h)
target_link_libraries(rtlsdr PUBLIC usb log)

add_library(hackrf STATIC ${TP}/hackrf/hackrf.c)
target_include_directories(hackrf PUBLIC ${TP}/hackrf)
target_compile_options(hackrf PRIVATE -O2 -w)
target_link_libraries(hackrf PUBLIC usb)

add_library(mbe STATIC ${TP}/mbelib/ambe3600x2450.c ${TP}/mbelib/ecc.c ${TP}/mbelib/mbelib.c)
target_include_directories(mbe PUBLIC ${TP}/mbelib)
target_compile_options(mbe PRIVATE -O2 -w -Drand=mbe_noise)        # core/dmr_voice.cpp

# The ETSI speech codec cannot be distributed: it is never linked here, even if fetch.py has left it for the tests. The phone downloads and compiles it.
add_library(tetra_codec STATIC ${NATIVE}/tetra_codec/codec_run.cpp ${TP}/tinycc/libtcc.c)
target_include_directories(tetra_codec PUBLIC ${NATIVE}/tetra_codec PRIVATE ${TP}/tinycc)
target_compile_definitions(tetra_codec PRIVATE TETRA_CODEC_DIR="${NATIVE}/tetra_codec")
target_compile_options(tetra_codec PRIVATE -O2 -w)
set_source_files_properties(${NATIVE}/tetra_codec/codec_run.cpp PROPERTIES OBJECT_DEPENDS "${NATIVE}/tetra_codec/tetra_codec.c;${NATIVE}/tetra_codec/tetra_codec.h")

add_subdirectory(${NATIVE}/ism ${CMAKE_CURRENT_BINARY_DIR}/ism)

# The DSP is optimised in debug builds too: at -O0 it would not keep up with the dongle.
set(CORE)
foreach(part dsp rds engine rewind demo_source file_source sweep scanner adsb ais dmr tetra lora antenna aprs sonde sat)
    file(GLOB found CONFIGURE_DEPENDS ${NATIVE}/core/${part}.cpp ${NATIVE}/core/${part}_*.cpp)
    list(APPEND CORE ${found})
endforeach()
add_library(androidsdr SHARED ${CORE} rtl_source.cpp hackrf_source.cpp audio_out.cpp jni.cpp)
target_include_directories(androidsdr PRIVATE ${NATIVE}/core)
target_compile_options(androidsdr PRIVATE -O3 -ffast-math -Wall -Wextra)
target_compile_definitions(androidsdr PRIVATE HAVE_TETRA_CODEC=1)
target_link_libraries(androidsdr PRIVATE rtlsdr hackrf mbe ism tetra_codec aaudio log)
target_link_options(androidsdr PRIVATE -Wl,-z,max-page-size=16384)
