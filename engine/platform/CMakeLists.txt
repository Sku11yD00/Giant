giant_module(platform
  SOURCES
    src/audio_sdl.cpp
    src/crash_report.cpp
    src/gamepad_sdl.cpp
    src/line_reader.cpp
    src/line_writer.cpp
    src/process.cpp
    src/process_memory.cpp
    src/window_sdl.cpp
  DEPENDS core
)
target_link_libraries(giant_platform PRIVATE SDL3::SDL3-static)

giant_module_tests(platform
  SOURCES
    tests/test_audio_output.cpp
    tests/test_gamepad.cpp
    tests/test_line_reader.cpp
    tests/test_line_writer.cpp
    tests/test_process.cpp
    tests/test_process_memory.cpp
    tests/test_window.cpp
)
# The tests post synthetic OS events, so they see SDL directly.
if(GIANT_BUILD_TESTS)
  target_link_libraries(giant_platform_tests PRIVATE SDL3::SDL3-static)
  # Tests never need a real display.
  set_tests_properties(platform PROPERTIES ENVIRONMENT "SDL_VIDEO_DRIVER=dummy;SDL_AUDIO_DRIVER=dummy")
endif()
