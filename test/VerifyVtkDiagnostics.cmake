cmake_minimum_required(VERSION 3.20)

execute_process(
    COMMAND "${probeExecutable}" "${probeArgument}"
    RESULT_VARIABLE probeExit
    OUTPUT_VARIABLE probeOut
    ERROR_VARIABLE probeErr
    TIMEOUT 30
)
if(NOT probeExit STREQUAL "1" OR NOT probeErr MATCHES "${probeCounts}[\r\n]")
    message(FATAL_ERROR "Unexpected diagnostic gate result ${probeExit}\n${probeOut}\n${probeErr}")
endif()
foreach(payload IN LISTS probePayloads)
    string(FIND "${probeErr}" "${payload}" hit)
    if(hit EQUAL -1)
        message(FATAL_ERROR "Diagnostic payload missing: ${payload}\n${probeErr}")
    endif()
endforeach()

if(DEFINED gapPassPattern)
    if(NOT probeOut MATCHES "${gapPassPattern}")
        message(FATAL_ERROR "The warning probe must also match the real Gap success pattern\n${probeOut}")
    endif()
    # Reuse the production test's patterns. The probe emits its success
    # marker plus one warning, so both ordinary CTest and Gap must fail.
    file(MAKE_DIRECTORY "${probeDirectory}")
    file(WRITE "${probeDirectory}/CTestTestfile.cmake"
        "add_test(WarningOnly [==[${probeExecutable}]==] ${probeArgument})\n"
        "add_test(WarningWithDefxPass [==[${probeExecutable}]==] ${probeArgument})\n"
        "set_tests_properties(WarningWithDefxPass PROPERTIES "
        "PASS_REGULAR_EXPRESSION [==[${gapPassPattern}]==] "
        "FAIL_REGULAR_EXPRESSION [==[${gapFailPattern}]==])\n"
    )
    execute_process(
        COMMAND "${ctestExecutable}" --test-dir "${probeDirectory}" --output-on-failure
        RESULT_VARIABLE ctestExit
        OUTPUT_VARIABLE ctestOut
        ERROR_VARIABLE ctestErr
        TIMEOUT 40
    )
    if(NOT ctestExit STREQUAL "8" OR NOT ctestOut MATCHES "0% tests passed, 2 tests failed out of 2"
        OR NOT ctestOut MATCHES "Error regular expression found")
        message(FATAL_ERROR "Warning failed to reach both CTest gates (${ctestExit})\n${ctestOut}\n${ctestErr}")
    endif()
    message(STATUS "Single warning failed ordinary CTest and the DefX PASS/FAIL regex combination as expected")
endif()
message(STATUS "Verified exit ${probeExit} with ${probeCounts}")
