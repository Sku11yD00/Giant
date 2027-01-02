giant_module(geometry
  SOURCES
    src/alembic.cpp
    src/assembly.cpp
    src/chop.cpp
    src/clusters.cpp
    src/fracture.cpp
    src/roughen.cpp
    src/fbx.cpp
    src/gltf.cpp
    src/groom.cpp
    src/pose_bake.cpp
    src/shapes.cpp
    src/soft_parts.cpp
    src/tree.cpp
    src/vertex.cpp
  DEPENDS core anim
)
# Third-party code stays private: the geometry API is plain C++ types.
target_link_libraries(giant_geometry PRIVATE third_party::meshoptimizer third_party::cgltf third_party::ufbx)

# The same cut on every machine: no multiply and add rounded as one where a processor has it.
if(NOT MSVC)
  set_source_files_properties(src/fracture.cpp src/chop.cpp src/roughen.cpp PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
endif()

# Optimized where every access is checked, as the sim module: the checks stay, and cutting walls into pieces
# takes a fraction of the time.
if((GIANT_SANITIZE OR GIANT_SANITIZE_THREAD) AND NOT MSVC)
  target_compile_options(giant_geometry PRIVATE -O2)
endif()

giant_module_tests(geometry
  SHARDS 3
  SOURCES
    tests/test_alembic.cpp
    tests/test_assembly.cpp
    tests/test_breakable.cpp
    tests/test_chop.cpp
    tests/test_fbx.cpp
    tests/test_fracture.cpp
    tests/test_geometry.cpp
    tests/test_groom.cpp
    tests/test_pose_bake.cpp
    tests/test_tree.cpp
)
if(GIANT_BUILD_TESTS)
  # The cutter's stress tests under sanitizers on a slow CI runner (the whole suite once took over 120 s).
  foreach(shard RANGE 1 3)
    set_tests_properties(geometry_${shard} PROPERTIES TIMEOUT 900)
  endforeach()
endif()
