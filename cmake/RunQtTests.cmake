# Some Windows Qt builds send their default logger to the debugger even when
# CTest supplies stdout. Always keep a file and forward it into CTest's result.
file(REMOVE "${TEST_LOG}")
execute_process(COMMAND "${TEST_EXECUTABLE}" ${TEST_FUNCTIONS} -o "${TEST_LOG},txt"
    RESULT_VARIABLE result)
if(EXISTS "${TEST_LOG}")
    file(READ "${TEST_LOG}" output)
    message("${output}")
endif()
if(NOT "${result}" STREQUAL "0")
    message(FATAL_ERROR "Qt tests exited with ${result}")
endif()
