# Enforces the single-rtcore-copy invariant.
#
# rtcore is an OBJECT library whose globals (the cvar registry, the logging
# singletons) must live in exactly one loaded module. runtime is that module.
# A linkable target that links runtime and also links an OBJECT library
# carrying rtcore objects ends up with two registries, which is what produced
# the duplicate cvar registrations and the codegen SIGSEGV on exit.

set(RUNTIME_CORE_OBJECT_LIBS rtcore rtfilesystem rtinput rtui rtaudio)

function(_runtime_collect_targets dir out_var)
    get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(subdir IN LISTS subdirs)
        _runtime_collect_targets("${subdir}" sub_targets)
        list(APPEND targets ${sub_targets})
    endforeach()
    set(${out_var} "${targets}" PARENT_SCOPE)
endfunction()

function(runtime_audit_core_linkage)
    _runtime_collect_targets("${CMAKE_CURRENT_SOURCE_DIR}" all_targets)

    set(violations "")
    foreach(target IN LISTS all_targets)
        if(target STREQUAL "runtime")
            continue()
        endif()

        get_target_property(type ${target} TYPE)
        if(NOT type MATCHES "^(EXECUTABLE|SHARED_LIBRARY|MODULE_LIBRARY)$")
            continue()
        endif()

        get_target_property(links ${target} LINK_LIBRARIES)
        if(NOT links OR NOT "runtime" IN_LIST links)
            continue()
        endif()

        foreach(lib IN LISTS RUNTIME_CORE_OBJECT_LIBS)
            if("${lib}" IN_LIST links)
                list(APPEND violations "  ${target} links runtime and ${lib}")
            endif()
        endforeach()
    endforeach()

    if(violations)
        list(JOIN violations "\n" detail)
        message(FATAL_ERROR
            "rtcore objects would be duplicated:\n${detail}\n"
            "runtime already contains them. Drop the direct link.")
    endif()
endfunction()

runtime_audit_core_linkage()
