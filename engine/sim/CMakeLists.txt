giant_module(sim
  SOURCES
    src/cloth.cpp
    src/dust.cpp
    src/forest.cpp
    src/hair.cpp
    src/hit_shapes.cpp
    src/ballistics.cpp
    src/physics.cpp
    src/rope.cpp
    src/scene_physics.cpp
    src/swing.cpp
  DEPENDS core world
)
# Jolt stays private: the physics API is plain C++ types.
target_link_libraries(giant_sim PRIVATE third_party::jolt)

giant_module_tests(sim
  SHARDS 3
  SOURCES
    tests/test_breakage.cpp
    tests/test_cloth.cpp
    tests/test_character.cpp
    tests/test_dust.cpp
    tests/test_forest.cpp
    tests/test_hair.cpp
    tests/test_hit_shapes.cpp
    tests/test_ballistics.cpp
    tests/test_physics.cpp
    tests/test_physics_drawn.cpp
    tests/test_ragdoll.cpp
    tests/test_rope.cpp
    tests/test_scene_physics.cpp
    tests/test_swing.cpp
    tests/test_water_physics.cpp
)
if(GIANT_BUILD_TESTS)
  # Jolt in an unoptimized MSVC build is slow: the whole test takes ~200 s on
  # a CI Windows runner and three times that on a slow one (it passed 600 s
  # twice with every case passing, each time on a runner where every other
  # test took two to three times as long too).
  # 2026-12-25: twice cut off at 1800 s on a slow Linux runner (GCC, sanitizers on) in the last of its
  # rope tests, every test passing (a usual runner takes 300 to 1200 s): three shares, each well
  # clear of the limit, which stays one for a hang.
  foreach(shard RANGE 1 3)
    set_tests_properties(sim_${shard} PROPERTIES TIMEOUT 1800)
  endforeach()
endif()
