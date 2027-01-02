giant_module(sim
  SOURCES
    src/cloth.cpp
    src/dust.cpp
    src/forest.cpp
    src/hair.cpp
    src/hit_shapes.cpp
    src/ballistics.cpp
    src/hull_contact.cpp
    src/physics.cpp
    src/place_grid.cpp
    src/rope.cpp
    src/scene_physics.cpp
    src/stress.cpp
    src/break_events.cpp
    src/smoke.cpp
    src/swing.cpp
  DEPENDS core world
)
# Jolt stays private: the physics API is plain C++ types.
target_link_libraries(giant_sim PRIVATE third_party::jolt)

giant_module_tests(sim
  SOURCES
    tests/test_breakage.cpp
    tests/test_joined.cpp
    tests/test_cloth.cpp
    tests/test_character.cpp
    tests/test_dust.cpp
    tests/test_forest.cpp
    tests/test_hull_contact.cpp
    tests/test_hair.cpp
    tests/test_hit_shapes.cpp
    tests/test_mesh_shapes.cpp
    tests/test_ballistics.cpp
    tests/test_physics.cpp
    tests/test_physics_drawn.cpp
    tests/test_ragdoll.cpp
    tests/test_rope.cpp
    tests/test_scene_physics.cpp
    tests/test_stress.cpp
    tests/test_break_events.cpp
    tests/test_smoke.cpp
    tests/test_swing.cpp
    tests/test_water_physics.cpp
  SHARDS 6
)
# The simulation and its tests are optimized where every access is checked (the sanitizer builds): the checks
# stay, and the long stress tests take two minutes there instead of fifteen.
if((GIANT_SANITIZE OR GIANT_SANITIZE_THREAD) AND NOT MSVC)
  target_compile_options(giant_sim PRIVATE -O2 -ffp-contract=off) # (as Jolt itself: third_party/CMakeLists.txt)
  if(GIANT_BUILD_TESTS)
    target_compile_options(giant_sim_tests PRIVATE -O2)
  endif()
endif()
if(GIANT_BUILD_TESTS)
  # Jolt in an unoptimized MSVC build is slow, and a slow CI runner takes two to three times as long
  # as most: a share is given what the whole suite once was.
  foreach(shard RANGE 1 6)
    set_tests_properties(sim_${shard} PROPERTIES TIMEOUT 3600)
  endforeach()
endif()
