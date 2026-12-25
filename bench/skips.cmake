# Tests that need a recording, a tool or a folder that is not in every checkout.
#
# A test that could not check anything ends with 77 (LS_SKIP in ls_test.h, bench/harness/py for Python) and
# is counted apart: "x passed, y skipped", with the reason. ls_left_out() keeps the name of a test that is
# not even built here, so it cannot go missing without a word.
set(LS_SKIP_PY ${CMAKE_CURRENT_LIST_DIR}/harness/py)

function(ls_left_out name)
    if(NOT TEST ${name})
        string(JOIN " " why ${ARGN})
        add_test(NAME ${name} COMMAND "${Python3_EXECUTABLE}" -B "${LS_SKIP_PY}/left_out.py" "${why}")
    endif()
endfunction()

# Where this PC keeps recordings and tools: KEY=path lines in $LS_TEST_INPUTS, or in test-inputs.txt beside
# the checkout. They become the environment of every test; a path that is not there is left out.
set(LS_TEST_INPUT_ENV "")
set(LS_TEST_INPUTS "$ENV{LS_TEST_INPUTS}")
if(NOT LS_TEST_INPUTS)
    get_filename_component(LS_TEST_INPUTS "${CMAKE_CURRENT_LIST_DIR}/../../test-inputs.txt" ABSOLUTE)
endif()
if(EXISTS "${LS_TEST_INPUTS}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LS_TEST_INPUTS}")
    file(STRINGS "${LS_TEST_INPUTS}" lines REGEX "^[A-Za-z_0-9]+=")
    foreach(line IN LISTS lines)
        string(REGEX MATCH "^([A-Za-z_0-9]+)=(.*)$" _ "${line}")
        if(EXISTS "${CMAKE_MATCH_2}" AND "$ENV{${CMAKE_MATCH_1}}" STREQUAL "")
            list(APPEND LS_TEST_INPUT_ENV "${CMAKE_MATCH_1}=set:${CMAKE_MATCH_2}")
            set(LS_INPUT_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
        elseif("$ENV{${CMAKE_MATCH_1}}" STREQUAL "")
            message(STATUS "test inputs: ${CMAKE_MATCH_1} is not at ${CMAKE_MATCH_2}")
        endif()
    endforeach()
endif()

# Last of all, once every test is registered.
function(ls_count_skips)
    get_property(tests DIRECTORY PROPERTY TESTS)
    set_tests_properties(${tests} PROPERTIES SKIP_RETURN_CODE 77)
    foreach(t IN LISTS tests)
        set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "PYTHONPATH=path_list_prepend:${LS_SKIP_PY}" ${LS_TEST_INPUT_ENV})
    endforeach()
endfunction()
