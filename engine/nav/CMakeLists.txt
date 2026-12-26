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
    tests/test_solids.cpp
    tests/test_follow.cpp
    tests/test_route.cpp
)
