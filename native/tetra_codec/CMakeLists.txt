# Static library "tetra_codec" if fetch.py has left the ETSI sources in etsi/; otherwise this defines nothing and TETRA has no voice.
#   add_subdirectory(tetra_codec)
#   if(TARGET tetra_codec)
#       target_link_libraries(<app> PRIVATE tetra_codec)       # brings the include path and HAVE_TETRA_CODEC
#   endif()
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/etsi/tetra_op.c" AND NOT TARGET tetra_codec)
    enable_language(C)
    add_library(tetra_codec STATIC "${CMAKE_CURRENT_LIST_DIR}/tetra_codec.c")
    target_include_directories(tetra_codec PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
    target_compile_definitions(tetra_codec PUBLIC HAVE_TETRA_CODEC=1)
    # -fwrapv: the reference operators detect overflows after they happen.  -w: code of 1996.
    target_compile_options(tetra_codec PRIVATE -O2 -fwrapv -fno-strict-aliasing -fvisibility=hidden -w)
    set_target_properties(tetra_codec PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 11)
endif()
