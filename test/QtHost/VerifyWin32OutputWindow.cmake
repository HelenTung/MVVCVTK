cmake_minimum_required(VERSION 3.20)

execute_process(
    COMMAND "${probeExecutable}" "--vtk-win32-output-${probeMode}"
    RESULT_VARIABLE probeExit
    OUTPUT_VARIABLE probeOut
    ERROR_VARIABLE probeErr
    TIMEOUT 30
)
if(probeMode STREQUAL "custom")
    set(preserved 1)
else()
    set(preserved 0)
endif()
if(NOT probeExit STREQUAL "0"
    OR NOT probeOut MATCHES "VTK_WIN32_OUTPUT mode=${probeMode} native=0 hwnd=0 customPreserved=${preserved}")
    message(FATAL_ERROR "Win32 output probe failed (${probeExit})\n${probeOut}\n${probeErr}")
endif()
foreach(payload IN ITEMS "Win32 output probe error" "Win32 output probe warning" "Win32 output probe generic warning")
    string(FIND "${probeErr}" "${payload}" stderrHit)
    string(FIND "${probeOut}" "${payload}" stdoutHit)
    if(NOT stdoutHit EQUAL -1 OR (preserved AND NOT stderrHit EQUAL -1)
        OR (NOT preserved AND stderrHit EQUAL -1))
        message(FATAL_ERROR "Unexpected diagnostic destination for ${payload}\n${probeOut}\n${probeErr}")
    endif()
endforeach()
message(STATUS "${probeOut}")
if(NOT preserved)
    message(STATUS "Verified VTK error and both warnings on stderr:\n${probeErr}")
endif()
