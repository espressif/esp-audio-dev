# Opt-in via ESP_CODEC_DEV_STRICT_WARNINGS (CMake variable in test_apps or
# environment variable in CI), so external consumers of esp_codec_dev are not
# forced to use these flags or have dependency headers marked as system headers.
#
# Applied after idf_component_register() so these follow IDF's default
# -Wno-error=* / -Wno-* options and any EXTRA_CFLAGS. Later GCC options win.
# Scoped to this target: the same flags on every IDF component fail the IDF build.
#
# -Wformat=2 and -Wformat-signedness check printf-style logs, including a
# uint32_t printed with %d and an int error code printed with %x.
# -Wunused-parameter, -Wsign-compare and -Wenum-conversion are enabled here
# and are part of every component and test-app build, including CI.
# IDF headers included by these sources are added as system includes of this
# target only. GCC still reports these warnings for this target's own files
# and does not report them for the IDF headers. Other targets keep their
# normal include directories, so IDF's own sources are unchanged.
# log and esp_common are kept as normal includes so GCC still checks
# ESP_LOG* and ESP_RETURN_ON_* format arguments on IDF versions that attach
# format(printf) attributes to log functions.
get_filename_component(ESP_CODEC_DEV_STRICT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

function(esp_codec_dev_strict_warnings target)
    target_compile_options(${target} PRIVATE
        -Wall -Wextra -Werror -Wformat=2 -Wformat-signedness -Wstrict-prototypes
        -Wunused-parameter -Wsign-compare -Wenum-conversion
        -Werror=unused-function -Werror=unused-variable
        -Werror=unused-but-set-variable -Werror=deprecated-declarations -Werror=extra
    )

    set(pending "${target}")
    set(seen "")
    set(system_incs "")
    while(pending)
        list(POP_FRONT pending current)
        if(current IN_LIST seen OR NOT TARGET "${current}")
            continue()
        endif()
        list(APPEND seen "${current}")

        get_target_property(aliased "${current}" ALIASED_TARGET)
        if(aliased)
            list(APPEND pending "${aliased}")
            continue()
        endif()

        # CMake 3.16 (IDF 5.4) rejects SOURCE_DIR and LINK_LIBRARIES on INTERFACE_LIBRARY.
        get_target_property(ttype "${current}" TYPE)
        set(props INTERFACE_LINK_LIBRARIES)
        set(is_ext TRUE)
        if(NOT ttype STREQUAL "INTERFACE_LIBRARY")
            list(APPEND props LINK_LIBRARIES)
            get_target_property(src_dir "${current}" SOURCE_DIR)
            if(src_dir)
                file(RELATIVE_PATH rel "${ESP_CODEC_DEV_STRICT_ROOT}" "${src_dir}")
                if(NOT rel MATCHES "^\\.\\./")
                    set(is_ext FALSE)
                endif()
            endif()
        endif()

        # Add dependency headers as SYSTEM on this target only (never modify IDF targets).
        # Keep log and esp_common out of SYSTEM so ESP_LOG* / ESP_RETURN_ON_* format checks stay active.
        if(is_ext AND NOT current STREQUAL target
           AND NOT current MATCHES "^(__idf_|idf::)?(log|esp_common)$")
            get_target_property(incs "${current}" INTERFACE_INCLUDE_DIRECTORIES)
            if(incs)
                list(APPEND system_incs ${incs})
            endif()
        endif()

        foreach(prop IN LISTS props)
            get_target_property(deps "${current}" "${prop}")
            if(deps)
                string(REGEX MATCHALL "[A-Za-z_][A-Za-z0-9_.:-]*" pieces "${deps}")
                list(APPEND pending ${pieces})
            endif()
        endforeach()
    endwhile()

    if(system_incs)
        list(REMOVE_DUPLICATES system_incs)
        target_include_directories(${target} SYSTEM PRIVATE ${system_incs})
    endif()
endfunction()
