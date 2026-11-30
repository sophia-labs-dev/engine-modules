function(check_probe executable mode expected_exit)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "ASAN_OPTIONS=detect_leaks=1"
            "LSAN_OPTIONS=exitcode=23:use_stacks=0:use_registers=0"
            "${executable}" "${mode}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE diagnostic
        TIMEOUT 10)
    if(result STREQUAL "77")
        message("LSAN_PROBE_UNAVAILABLE: Fontconfig is not installed")
        set(probe_unavailable TRUE PARENT_SCOPE)
        return()
    endif()
    if(NOT result STREQUAL "${expected_exit}" OR NOT diagnostic MATCHES "external allocation created")
        message(FATAL_ERROR "${executable} ${mode}: expected ${expected_exit}, got ${result}\n${output}${diagnostic}")
    endif()
    if(NOT diagnostic MATCHES "detected memory leaks" OR NOT diagnostic MATCHES "libfontconfig\\.so")
        message(FATAL_ERROR "Fontconfig allocations must remain visible:\n${diagnostic}")
    endif()
    if(mode STREQUAL "application" AND NOT diagnostic MATCHES "Direct leak of 113 byte\\(s\\) in 1 object\\(s\\)")
        message(FATAL_ERROR "Application leak was not reported:\n${diagnostic}")
    endif()
    if(executable STREQUAL DEFAULT_PROBE)
        if(NOT diagnostic MATCHES "default suppressions: \\[leak:libwindow-decorations-gtk-module\\.so")
            message(FATAL_ERROR "Backend suppression hook was not retained:\n${diagnostic}")
        endif()
    elseif(NOT diagnostic MATCHES "default suppressions: \\[\\]")
        message(FATAL_ERROR "Application suppression override was not selected:\n${diagnostic}")
    endif()
    message(STATUS "${mode}: expected exit ${expected_exit} confirmed")
endfunction()

check_probe("${DEFAULT_PROBE}" external 23)
if(probe_unavailable)
    return()
endif()
check_probe("${DEFAULT_PROBE}" application 23)
check_probe("${OVERRIDE_PROBE}" external 23)
