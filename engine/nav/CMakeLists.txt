giant_module(nav
  SOURCES
    src/nav.cpp
    src/solids.cpp
    src/follow.cpp
    src/route.cpp
  DEPENDS core world
)

giant_module_tests(nav
  SOURCES
    tests/test_nav.cpp
    tests/test_floors.cpp
    tests/test_solids.cpp
    tests/test_follow.cpp
    tests/test_route.cpp
)

# Optimized where every access is checked, as ropes are (see the sim module): the checks stay, and crowds'
# stress tests take a fraction of the time.
if((GIANT_SANITIZE OR GIANT_SANITIZE_THREAD) AND NOT MSVC)
  target_compile_options(giant_nav PRIVATE -O2)
endif()
if(GIANT_BUILD_TESTS)
  # (Crowds of 150 gathering, every access checked, on a slow runner.)
  set_tests_properties(nav PROPERTIES TIMEOUT 1800)
endif()
