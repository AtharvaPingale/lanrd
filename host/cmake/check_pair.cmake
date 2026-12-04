# ctest lanrd_host.pair: runs `lanrd-host pair` against a scratch data directory with nobody to
# pair and checks the printed URI and that nothing is saved (PLAN.md 6.1.1, D-068).
# Arguments: -DEXE=<lanrd-host> -DDIR=<dir>.

# Not the default 9002: a real lanrd-host on this PC may be listening there.
set(PORT 39811)
set(URI_REGEX "lanrd://pair[?]h=127[.]0[.]0[.]1&p=${PORT}&id=[0-9a-f]+&t=[A-Za-z0-9_-]+")

function(run_host out_rc out_uri)
    execute_process(COMMAND ${EXE} --data-dir ${DIR} ${ARGN}
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    string(REGEX MATCH "${URI_REGEX}" uri "${out}")
    set(${out_rc} ${rc} PARENT_SCOPE)
    set(${out_uri} "${uri}" PARENT_SCOPE)
endfunction()

file(REMOVE_RECURSE "${DIR}")
file(MAKE_DIRECTORY "${DIR}")
file(WRITE "${DIR}/config.json" "{\"control_port\": ${PORT}}")

# Nobody scans the code: it prints a URI, gives up after --wait seconds, and fails.
run_host(rc first pair --ip 127.0.0.1 --wait 1)
if(rc EQUAL 0)
    message(FATAL_ERROR "pair with nobody to pair should fail")
endif()
if(first STREQUAL "")
    message(FATAL_ERROR "pair printed no URI")
endif()
string(LENGTH "${first}" len)
# 13 (prefix) + 11 (h=127.0.0.1) + 8 (&p=39811) + 20 (&id=16 hex) + 46 (&t=43 chars)
if(NOT len EQUAL 98)
    message(FATAL_ERROR "unexpected URI length ${len}")
endif()
if(EXISTS "${DIR}/devices.bin")
    message(FATAL_ERROR "pair saved a phone although none was approved")
endif()

# Every run makes a new one-time token.
run_host(rc second pair --ip 127.0.0.1 --wait 1)
if(second STREQUAL first)
    message(FATAL_ERROR "a second pair should print a new token")
endif()

# A bad --ip fails before anything is listened on or printed.
run_host(rc uri pair --ip 999.1.1.1 --wait 1)
if(rc EQUAL 0 OR NOT uri STREQUAL "")
    message(FATAL_ERROR "pair --ip 999.1.1.1 should fail without a URI")
endif()

# `run` with nobody paired says so and fails.
execute_process(COMMAND ${EXE} --data-dir ${DIR} run
    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(rc EQUAL 0)
    message(FATAL_ERROR "run with no paired phone should fail")
endif()

file(REMOVE_RECURSE "${DIR}")
message(STATUS "pair OK")
