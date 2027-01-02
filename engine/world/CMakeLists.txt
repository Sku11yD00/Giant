giant_module(world
  SOURCES
    src/scene.cpp
    src/clock.cpp
    src/terrain.cpp
    src/far_ground.cpp
  src/ground_damage.cpp
  src/crush_map.cpp
  src/terrain_brush.cpp
  src/height_map.cpp
  src/ground_recipe.cpp
  src/recipe_footprint.cpp
  src/recipe_channels.cpp
  src/recipe_water.cpp
  src/road_image.cpp
  src/road_props.cpp
  src/roads.cpp
  src/scatter.cpp
  src/scatter_graph.cpp
  src/dense_mask.cpp
  src/weather.cpp
  src/weather_zone.cpp
  src/wind.cpp
  src/water.cpp
  src/water_bed.cpp
  src/chop.cpp
  src/wake_field.cpp
  src/hydrology.cpp
  src/people.cpp
  src/routes.cpp
  src/effects.cpp
  src/prefab.cpp
  src/cutscene.cpp
  src/look_zone.cpp
  src/building.cpp
  src/building_set.cpp
  src/model.cpp
  src/soundscape.cpp
  src/mods.cpp
  DEPENDS core
)
# JSON stays private: the scene API is plain C++ types.
target_link_libraries(giant_world PRIVATE nlohmann_json::nlohmann_json)

giant_module_tests(world
  SOURCES
    tests/test_scene.cpp
    tests/test_terrain.cpp
    tests/test_ground_recipe.cpp
    tests/test_scatter.cpp
    tests/test_dense_mask.cpp
    tests/test_road_props.cpp
    tests/test_roads.cpp
    tests/test_crush_map.cpp
    tests/test_weather.cpp
    tests/test_weather_zone.cpp
    tests/test_clock.cpp
    tests/test_water.cpp
    tests/test_water_bed.cpp
    tests/test_chop.cpp
    tests/test_wake_field.cpp
    tests/test_hydrology.cpp
    tests/test_people.cpp
    tests/test_routes.cpp
    tests/test_effects.cpp
    tests/test_prefab.cpp
    tests/test_cutscene.cpp
    tests/test_mods.cpp
    tests/test_mod_worlds.cpp
)

# Optimized where every access is checked, as the sim module: the checks stay, and whatever reads the
# ground a sample at a time (walking maps above all) takes a fraction of the time.
if((GIANT_SANITIZE OR GIANT_SANITIZE_THREAD) AND NOT MSVC)
  target_compile_options(giant_world PRIVATE -O2)
endif()

# The ground recipe's noise must give the same heights on every machine: no fused multiply-adds
# (MSVC's /fp:precise does not fuse; the file turns it off there by pragma too).
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  set_source_files_properties(src/ground_recipe.cpp PROPERTIES COMPILE_OPTIONS "/clang:-ffp-contract=off")
elseif(NOT MSVC)
  set_source_files_properties(src/ground_recipe.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()
# (Its loops are the whole of its cost: GCC runs them several samples at a time only from -O3. In a debug build too,
# as the editor's walkers: with a sanitizer and nothing worked out ahead a step took 150 ms, its tests a quarter of an hour.)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set_source_files_properties(src/wake_field.cpp PROPERTIES COMPILE_OPTIONS "-O3")
elseif(NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" AND CMAKE_BUILD_TYPE STREQUAL "Debug")
  set_source_files_properties(src/wake_field.cpp PROPERTIES COMPILE_OPTIONS "-O2")
endif()
