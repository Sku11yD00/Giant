giant_module(anim
  SOURCES
    src/skeleton.cpp
    src/player.cpp
    src/motion.cpp
    src/matcher.cpp
    src/reach.cpp
    src/kick.cpp
    src/body_roles.cpp
    src/body_retarget.cpp
  DEPENDS core
)

giant_module_tests(anim
  SOURCES
    tests/test_anim.cpp
    tests/test_motion.cpp
    tests/test_matcher.cpp
    tests/test_reach.cpp
    tests/test_kick.cpp
    tests/test_body_retarget.cpp
)
