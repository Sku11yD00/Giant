giant_module(audio
  SOURCES
    src/lipsync.cpp
    src/mixer.cpp
    src/propagation.cpp
    src/sounds.cpp
    src/shot.cpp
  DEPENDS core
)
target_link_libraries(giant_audio PRIVATE nlohmann_json::nlohmann_json)

giant_module_tests(audio
  SOURCES
    tests/test_audio.cpp
    tests/test_lipsync.cpp
)
