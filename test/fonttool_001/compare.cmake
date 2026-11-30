# Runs FONTTOOL on BDF, as the checked-in font was made, and fails unless what it
# writes is EXPECTED, byte for byte
execute_process(COMMAND ${FONTTOOL} -r 32-126 -o ${OUT} ${BDF}
    RESULT_VARIABLE _status ERROR_VARIABLE _error)
if(NOT _status EQUAL 0)
    message(FATAL_ERROR "fonttool exited with ${_status}: ${_error}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files ${OUT} ${EXPECTED} RESULT_VARIABLE _differ)
if(NOT _differ EQUAL 0)
    message(FATAL_ERROR "fonttool's output differs from ${EXPECTED}: regenerate it")
endif()
