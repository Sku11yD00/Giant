giant_module(script
  SOURCES
    src/script_host.cpp
  DEPENDS core
)
if(NOT WIN32)
  target_link_libraries(giant_script PRIVATE ${CMAKE_DL_LIBS})
endif()

# The C# side: the engine's API (Giant.Scripting), the sample scripts, the
# scripts these tests load, and the editor's chat (Giant.Chat, in its own
# folder with the libraries it brings: no part of a game) with its tests,
# built with the .NET SDK into build/managed.
if(GIANT_DOTNET)
  set(managed ${CMAKE_BINARY_DIR}/managed)
  set(dotnet_build ${GIANT_DOTNET} build --nologo -v quiet -c Release
      --artifacts-path ${CMAKE_BINARY_DIR}/managed-obj)
  add_custom_target(giant_managed ALL
    COMMAND ${dotnet_build} -o ${managed}
            ${PROJECT_SOURCE_DIR}/scripts/Giant.Scripting/Giant.Scripting.csproj
    COMMAND ${dotnet_build} -o ${managed}/samples/HelloGiant
            ${PROJECT_SOURCE_DIR}/scripts/samples/HelloGiant/HelloGiant.csproj
    COMMAND ${dotnet_build} -o ${managed}/examples/ThreeLanterns
            ${PROJECT_SOURCE_DIR}/examples/three_lanterns/ThreeLanterns.csproj
    COMMAND ${dotnet_build} -o ${managed}/tests/ScriptTests
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/managed/ScriptTests/ScriptTests.csproj
    COMMAND ${dotnet_build} -o ${managed}/tests/ReloadTests1
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/managed/ReloadTests/ReloadTests.csproj
    COMMAND ${GIANT_DOTNET} build --nologo -v quiet -c Release --artifacts-path ${CMAKE_BINARY_DIR}/managed-obj-second
            -p:DefineConstants=SECOND -o ${managed}/tests/ReloadTests2
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/managed/ReloadTests/ReloadTests.csproj
    COMMAND ${dotnet_build} -o ${managed}/tests/PinTests
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/managed/PinTests/PinTests.csproj
    COMMAND ${dotnet_build} -o ${managed}/chat
            ${PROJECT_SOURCE_DIR}/scripts/Giant.Chat/Giant.Chat.csproj
    COMMAND ${dotnet_build} -o ${managed}/tests/ChatTests
            ${PROJECT_SOURCE_DIR}/editor/tests/managed/ChatTests/ChatTests.csproj
    COMMENT "Building the C# API and scripts"
    VERBATIM
  )
endif()

giant_module_tests(script
  SOURCES
    tests/test_script_host.cpp
)
if(GIANT_BUILD_TESTS)
  if(GIANT_DOTNET)
    add_dependencies(giant_script_tests giant_managed)
    target_compile_definitions(giant_script_tests PRIVATE
      GIANT_TEST_MANAGED_DIR="${CMAKE_BINARY_DIR}/managed")
  endif()
  if(GIANT_SANITIZE_THREAD)
    target_compile_definitions(giant_script_tests PRIVATE GIANT_SKIP_DOTNET_RUNTIME_TESTS=1)
  endif()
  # .NET handles its own segfaults (null references) and its GC confuses the
  # leak checker; ThreadSanitizer cannot follow .NET's threads at all, so the
  # runtime tests are skipped there (see the test file).
  set_tests_properties(script PROPERTIES ENVIRONMENT
    "ASAN_OPTIONS=handle_segv=0:allow_user_segv_handler=1:detect_leaks=0:use_sigaltstack=0")
endif()
