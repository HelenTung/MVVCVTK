foreach(requiredVariable IN ITEMS DEPENDENCY_FILES)
    if(NOT DEFINED ${requiredVariable})
        message(FATAL_ERROR "Missing ${requiredVariable}.")
    endif()
endforeach()

string(REPLACE "," ";" dependencyFiles "${DEPENDENCY_FILES}")
if(NOT dependencyFiles)
    message(FATAL_ERROR "No API dependency files were provided.")
endif()

set(spiHits)
set(scannedFiles 0)
foreach(dependencyFile IN LISTS dependencyFiles)
    if(NOT EXISTS "${dependencyFile}")
        message(FATAL_ERROR
            "MSVC source dependency output is missing: ${dependencyFile}"
        )
    endif()
    math(EXPR scannedFiles "${scannedFiles} + 1")
    file(READ "${dependencyFile}" dependencyJson)
    string(
        JSON includeCount
        ERROR_VARIABLE dependencyError
        LENGTH "${dependencyJson}" Data Includes
    )
    if(dependencyError)
        message(FATAL_ERROR
            "Invalid MSVC source dependency JSON: ${dependencyError}"
        )
    endif()
    if(includeCount GREATER 0)
        math(EXPR lastInclude "${includeCount} - 1")
        foreach(includeIndex RANGE 0 ${lastInclude})
            string(
                JSON includePath
                GET "${dependencyJson}" Data Includes ${includeIndex}
            )
            string(REPLACE "\\" "/" normalizedInclude "${includePath}")
            string(TOLOWER "${normalizedInclude}" comparisonInclude)
            string(FIND "${comparisonInclude}" "mvvcvtk/spi/" spiIndex)
            if(NOT spiIndex EQUAL -1)
                list(APPEND spiHits "${dependencyFile}: ${includePath}")
            endif()
        endforeach()
    endif()
endforeach()

list(LENGTH spiHits hitCount)
if(hitCount GREATER 0)
    list(JOIN spiHits "\n  " hitText)
    message(FATAL_ERROR
        "API-only consumers include MVVCVTK/SPI headers (${hitCount} hits):\n  ${hitText}"
    )
endif()
message(STATUS
    "API-only dependency scan: 0 MVVCVTK/SPI/ includes across ${scannedFiles} translation units."
)
