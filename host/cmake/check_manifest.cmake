# Extracts the manifest embedded in lanrd-host.exe and checks the settings PLAN.md requires
# (PerMonitorV2 DPI awareness, section 6.1.7). Run as a ctest: cmake -DMT=... -DEXE=... -DOUT=... -P
foreach(var MT EXE OUT)
    if(NOT DEFINED ${var} OR "${${var}}" STREQUAL "")
        message(FATAL_ERROR "check_manifest.cmake: ${var} is not set")
    endif()
endforeach()

file(REMOVE "${OUT}")
execute_process(
    COMMAND "${MT}" -nologo "-inputresource:${EXE};#1" "-out:${OUT}"
    RESULT_VARIABLE mt_result
    OUTPUT_VARIABLE mt_output
    ERROR_VARIABLE mt_output)
if(NOT mt_result EQUAL 0 OR NOT EXISTS "${OUT}")
    message(FATAL_ERROR "No manifest embedded in ${EXE} (mt exit ${mt_result}): ${mt_output}")
endif()

file(READ "${OUT}" manifest)
foreach(required
        "<dpiAwareness xmlns=\"http://schemas.microsoft.com/SMI/2016/WindowsSettings\">PerMonitorV2</dpiAwareness>"
        "<activeCodePage xmlns=\"http://schemas.microsoft.com/SMI/2019/WindowsSettings\">UTF-8</activeCodePage>"
        "requestedExecutionLevel level=\"asInvoker\"")
    string(FIND "${manifest}" "${required}" pos)
    if(pos EQUAL -1)
        message(FATAL_ERROR "Embedded manifest is missing: ${required}\n--- manifest ---\n${manifest}")
    endif()
endforeach()
message(STATUS "Embedded manifest OK")
