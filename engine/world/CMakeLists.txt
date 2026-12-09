giant_module(world
  SOURCES
    src/scene.cpp
    src/clock.cpp
    src/terrain.cpp
    src/far_ground.cpp
  src/ground_damage.cpp
  src/terrain_brush.cpp
  src/height_map.cpp
  src/scatter.cpp
  src/weather.cpp
  src/wind.cpp
  src/water.cpp
  src/hydrology.cpp
  src/people.cpp
  src/routes.cpp
  src/effects.cpp
  src/mods.cpp
  DEPENDS core
)
# JSON stays private: the scene API is plain C++ types.
target_link_libraries(giant_world PRIVATE nlohmann_json::nlohmann_json)

giant_module_tests(world
  SOURCES
    tests/test_scene.cpp
    tests/test_terrain.cpp
    tests/test_scatter.cpp
    tests/test_weather.cpp
    tests/test_clock.cpp
    tests/test_water.cpp
    tests/test_hydrology.cpp
    tests/test_people.cpp
    tests/test_routes.cpp
    tests/test_effects.cpp
    tests/test_mods.cpp
    tests/test_mod_worlds.cpp
)
