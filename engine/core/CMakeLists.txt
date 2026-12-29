giant_module(core
  SOURCES
    src/assert.cpp
    src/free_later.cpp
    src/jobs.cpp
    src/log.cpp
    src/log_history.cpp
    src/math.cpp
    src/image.cpp
    src/png.cpp
    src/text_files.cpp
    src/thread_time.cpp
    src/wind.cpp
    src/shallow_water.cpp
    src/ground_slump.cpp
    src/ground_carve.cpp
)

find_package(Threads REQUIRED)
target_link_libraries(giant_core PUBLIC Threads::Threads)

giant_module_tests(core
  SOURCES
    tests/test_assert_log.cpp
    tests/test_image.cpp
    tests/test_jobs.cpp
    tests/test_log_history.cpp
    tests/test_math.cpp
    tests/test_png.cpp
    tests/test_text_files.cpp
    tests/test_thread_time.cpp
    tests/test_wind.cpp
    tests/test_shallow_water.cpp
    tests/test_ground_slump.cpp
    tests/test_ground_carve.cpp
)

# A program that logs one line and returns, hundreds of times: each ends as it says, none in a crash.
if(GIANT_BUILD_TESTS)
  add_executable(giant_core_tests_log_exit tests/log_exit.cpp)
  target_link_libraries(giant_core_tests_log_exit PRIVATE giant::core)
  giant_apply_warnings(giant_core_tests_log_exit)
  giant_apply_sanitizers(giant_core_tests_log_exit)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_FOUND)
    add_test(NAME log_exit COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/repeat_run.py
             --runs 400 --seconds 90 --expect 1 --show $<TARGET_FILE:giant_core_tests_log_exit>)
    set_tests_properties(log_exit PROPERTIES TIMEOUT 170)
  endif()
endif()
