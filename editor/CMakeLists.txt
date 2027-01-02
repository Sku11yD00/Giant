# The editor's fonts and icons (third_party/CMakeLists.txt), built in as
# giant::editor::fonts::text() and the others (src/ui/editor_fonts.h), and
# their licences copied beside the editor (licenses/, packaged with it).
set(editor_font_sources)
foreach(font IN ITEMS text bold icons)
  string(TOUPPER ${font} upper)
  set(font_cpp ${CMAKE_CURRENT_BINARY_DIR}/editor_font_${font}.cpp)
  add_custom_command(
    OUTPUT ${font_cpp}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${GIANT_EDITOR_FONT_${upper}} -DOUTPUT=${font_cpp} -DNAME=${font}
            -DNAMESPACE=editor::fonts -P ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
    DEPENDS ${GIANT_EDITOR_FONT_${upper}} ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
    VERBATIM)
  list(APPEND editor_font_sources ${font_cpp})
endforeach()
add_library(giant_editor_fonts STATIC ${editor_font_sources})
set_target_properties(giant_editor_fonts PROPERTIES POSITION_INDEPENDENT_CODE ON)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/licenses)
configure_file(${GIANT_EDITOR_LICENSE_ROBOTO} ${CMAKE_CURRENT_BINARY_DIR}/licenses/Roboto-Apache-2.0.txt COPYONLY)
configure_file(${GIANT_EDITOR_LICENSE_LUCIDE} ${CMAKE_CURRENT_BINARY_DIR}/licenses/Lucide-ISC.txt COPYONLY)

add_executable(giant_editor
  src/main.cpp
  src/animation_commands.cpp
  src/animation_state.cpp
  src/lip_shapes.cpp
  src/cloth_commands.cpp
  src/cloth_state.cpp
  src/rope_commands.cpp
  src/rope_state.cpp
  src/hair_commands.cpp
  src/hair_state.cpp
  src/pose_bakes.cpp
  src/pose_commands.cpp
  src/swing_commands.cpp
  src/swing_state.cpp
  src/nav_commands.cpp
  src/nav_state.cpp
  src/walker_commands.cpp
  src/walker_state.cpp
  src/link_clips.cpp
  src/follower_commands.cpp
  src/follower_state.cpp
  src/hand_commands.cpp
  src/hand_state.cpp
  src/kick_commands.cpp
  src/kick_state.cpp
  src/limb_commands.cpp
  src/limb_state.cpp
  src/order_state.cpp
  src/ride_commands.cpp
  src/key_binds.cpp
  src/player_keys.cpp
  src/key_bind_commands.cpp
  src/translations.cpp
  src/language_commands.cpp
  src/camera_rigs.cpp
  src/camera_rig_commands.cpp
  src/photo_mode.cpp
  src/photo_commands.cpp
  src/gamepad_commands.cpp
  src/trigger_state.cpp
  src/use_state.cpp
  src/use_commands.cpp
  src/checkpoint_state.cpp
  src/checkpoint_commands.cpp
  src/trigger_commands.cpp
  src/ride_state.cpp
  src/footfall_commands.cpp
  src/footfall_state.cpp src/footprint.cpp src/footprint_trail.cpp
  src/growth_commands.cpp
  src/growth_state.cpp
  src/growth_pulse.cpp
  src/ragdoll_commands.cpp
  src/ragdoll_state.cpp
  src/audio_commands.cpp
  src/audio_state.cpp
  src/game_saves.cpp
  src/save_commands.cpp
  src/run_commands.cpp
    src/game_rules_commands.cpp
  src/game_ui.cpp
  src/system_fonts.cpp
  src/game_ui_commands.cpp
  src/game_menus.cpp
  src/game_package.cpp
  src/hit_targets.cpp
  src/editor_commands.cpp
  src/editor_layout.cpp
  src/layout_commands.cpp
  src/viewport_commands.cpp
  src/asset_index.cpp
  src/asset_commands.cpp
  src/asset_file_commands.cpp
  src/find_anything.cpp
  src/find_commands.cpp
  src/asset_files.cpp
  src/unreal_import.cpp
  src/unreal_commands.cpp
  src/asset_notes.cpp
  src/details_cards.cpp
  src/grime_card.cpp
  src/panel_sections.cpp
  src/placed_things.cpp
  src/placed_kinds.cpp
  src/placed_commands.cpp
  src/asset_thumbnails.cpp
  src/viewport_pick.cpp
  src/nav_link_view.cpp
  src/large_photo.cpp
  src/grid_snap.cpp
  src/chat_bridge.cpp
  src/chat_commands.cpp
  src/script_commands.cpp
  src/live_snapshot.cpp
  src/snapshot_commands.cpp
  src/mods.cpp
  src/mods_commands.cpp
  src/frame_times.cpp
  src/mesh_library.cpp
  src/cluster_cache.cpp
  src/cc_character.cpp
  src/face_wrinkles.cpp
  src/broken_images.cpp
  src/blockout.cpp
  src/blockout_commands.cpp
  src/model_mesh.cpp
  src/model_commands.cpp
  src/ui/blockout_tool.cpp
  src/ui/living_tool.cpp
  src/ui/living_card.cpp
  src/ui/model_tool.cpp
  src/texture_library.cpp
  src/scene_commands.cpp
  src/scene_render.cpp
  src/terrain_commands.cpp
  src/scatter_commands.cpp
  src/scatter_biomes.cpp
  src/terrain_meshes.cpp
  src/ground_relief.cpp
  src/ground_scan.cpp
  src/terrain_brush_tool.cpp
  src/scatter_brush_tool.cpp
  src/path_draw_tool.cpp
  src/road_meshes.cpp
  src/road_picture.cpp
  src/road_scars.cpp
    src/road_wear.cpp
    src/road_props.cpp
    src/road_bodies.cpp
    src/road_dress.cpp
    src/road_bake.cpp
    src/road_edit.cpp
    src/ground_wait.cpp src/road_kinds.cpp
  src/scatter_graph_edit.cpp
  src/scatter_preview.cpp
  src/far_ground.cpp
  src/scatter_placer.cpp
  src/scatter_world.cpp
  src/foliage_mask_sync.cpp
  src/far_scatter.cpp
  src/weather_state.cpp
  src/weather_commands.cpp
  src/weather_zone_commands.cpp
  src/clock_state.cpp
  src/clock_commands.cpp
  src/water_commands.cpp
  src/water_place.cpp
  src/people_commands.cpp
  src/people_state.cpp
  src/people_figures.cpp
  src/people_routines.cpp
  src/people_senses.cpp
  src/people_list.cpp
  src/people_travel.cpp
  src/route_commands.cpp
  src/effects_commands.cpp
  src/prefab_commands.cpp
  src/effects_state.cpp
  src/particle_world.cpp
  src/scene_ground.cpp
  src/cutscene_commands.cpp
  src/profiler.cpp
  src/profiler_commands.cpp
  src/sound_commands.cpp
  src/look_zone_commands.cpp
  src/building_commands.cpp
  src/living_building.cpp
  src/cutscene_state.cpp
  src/cutscene_export.cpp
  src/cutscene_export_commands.cpp
  src/timeline_rows.cpp
  src/event_effects.cpp
  src/break_effects.cpp
  src/explosives.cpp
  src/smoke_state.cpp
  src/fire_state.cpp
  src/weather_effects.cpp
  src/weather_lens.cpp
  src/icicles.cpp
  src/water_falls.cpp src/water_surf.cpp
  src/water_shore.cpp
  src/water_rocks.cpp
  src/water_meshes.cpp
  src/water_wake.cpp
  src/river_below.cpp
  src/lakes_filling.cpp
  src/mesh_collision.cpp
  src/physics_state.cpp
  src/damage_marks.cpp src/destruction_quality.cpp src/wet_things.cpp src/water_drips.cpp src/water_movers.cpp
  src/physics_commands.cpp
  src/play_state.cpp
    src/play_rollback.cpp
  src/viewport_camera.cpp
  src/world_streaming.cpp
  src/live_cells.cpp
  src/ui/imgui_layer.cpp
  src/ui/start_screen.cpp
  src/ui/soft_ui.cpp
  src/ui/panels.cpp
  src/ui/road_cards.cpp
  src/ui/viewport_tools.cpp
  src/ui/scatter_graph_panel.cpp
  src/ui/scatter_panel.cpp
  src/ui/foliage_card.cpp
  src/ui/unreal_popup.cpp
  src/ui/timeline_panel.cpp
  src/ui/water_panel.cpp
  src/ui/water_things.cpp
  src/ui/destruction_panel.cpp
  src/ui/people_editors.cpp
  src/ui/run_sections.cpp
  src/ui/profiler_panel.cpp
  src/ui/weather_controls.cpp
  src/ui/weather_panel.cpp
  src/ui/weather_zone_things.cpp
  src/ui/building_panel.cpp
  src/ui/asset_browser.cpp
  src/ui/quick_find.cpp
  src/ui/theme.cpp
  src/ui/look.cpp
  src/ui/bars.cpp
  src/ui/setting_filter.cpp
  src/ui/setting_tips.cpp
  src/ui/cards.cpp
  src/ui/character_cards.cpp
  src/ui/animation_cards.cpp
  src/ui/leak_panel.cpp
  src/ui/command_form.cpp
  src/ui/file_menu.cpp
  src/ui/engine_sections.cpp
  src/ui/light_sections.cpp src/ui/game_sections.cpp
    src/ui/world_game.cpp
  src/ui/placed_view.cpp
  src/ui/scatter_items.cpp
  src/ui/dock_layout.cpp
  src/ui/entity_kinds.cpp
)
target_link_libraries(giant_editor PRIVATE giant_editor_fonts giant::core giant::platform giant::rhi giant::geometry giant::texture giant::render giant::world giant::sim giant::nav giant::audio giant::save giant::script
                      giant::ui giant::ai third_party::imgui third_party::imguizmo)
# The main thread's stack: 8 MB as on Linux, not Windows' 1 MB. run() keeps the editor's whole state
# on it, and a GPU driver compiling a large shader on the calling thread (the software adapter does)
# recurses deep under Renderer::create: with 1 MB the editor died at start-up when the shading
# shader grew (soft shadow edges).
if(MSVC)
  target_link_options(giant_editor PRIVATE /STACK:8388608)
  # scene_commands.cpp makes more sections than a plain object file holds (C1128).
  target_compile_options(giant_editor PRIVATE /bigobj)
endif()
if(GIANT_DOTNET)
  add_dependencies(giant_editor giant_managed) # the C# API ships next to the editor
endif()
giant_apply_warnings(giant_editor)
giant_apply_sanitizers(giant_editor)
giant_d3d12_app(giant_editor) # Agility SDK runtime and WARP next to the exe

# Smoke test: open a hidden window, render 30 frames, exit cleanly.
if(GIANT_BUILD_TESTS)
  if(WIN32)
    # CI sets GIANT_REQUIRE_VALIDATION=ON after installing Graphics Tools, so
    # "no validation errors" cannot pass with the layer silently missing.
    if(GIANT_REQUIRE_VALIDATION)
      add_test(NAME editor_smoke COMMAND giant_editor --frames 30 --hidden --software --require-validation)
    else()
      add_test(NAME editor_smoke COMMAND giant_editor --frames 30 --hidden --software --debug-layer)
    endif()
  else()
    add_test(NAME editor_smoke COMMAND giant_editor --frames 30 --hidden --backend null)
    set_tests_properties(editor_smoke PROPERTIES ENVIRONMENT "SDL_VIDEO_DRIVER=dummy")
  endif()
  # (118 to 119 s on the slower Windows CI runners by 2026-12-25, on the software renderer with validation.)
  set_tests_properties(editor_smoke PROPERTIES TIMEOUT 300)

  # Drive the editor over MCP the way Claude Code does.
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_FOUND)
    if(WIN32)
      set(mcp_backend --software --debug-layer)
    else()
      set(mcp_backend --backend null)
    endif()
    add_test(NAME editor_mcp
      COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/mcp_smoke.py
              $<TARGET_FILE:giant_editor> --hidden ${mcp_backend})
    set(mcp_env "")
    if(NOT WIN32)
      list(APPEND mcp_env "SDL_VIDEO_DRIVER=dummy")
    endif()
    # The C# sample runs too, except under ThreadSanitizer (which cannot
    # follow .NET's threads). .NET handles its own segfaults under ASan.
    if(GIANT_DOTNET AND NOT GIANT_SANITIZE_THREAD)
      list(APPEND mcp_env
        "GIANT_SAMPLE_SCRIPTS=${CMAKE_BINARY_DIR}/managed/samples/HelloGiant/HelloGiant.dll"
        "ASAN_OPTIONS=handle_segv=0:allow_user_segv_handler=1:detect_leaks=0:use_sigaltstack=0")
    endif()
    set_tests_properties(editor_mcp PROPERTIES TIMEOUT 10800 ENVIRONMENT "${mcp_env}")
    # The program run as a game (--game <world>): its main menu, play, back to the menu, out.
    add_test(NAME editor_game
      COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/game_smoke.py
              $<TARGET_FILE:giant_editor> --hidden ${mcp_backend})
    set_tests_properties(editor_game PROPERTIES TIMEOUT 3000 ENVIRONMENT "${mcp_env}")
    # The example game, whole: played in the editor, exported, and the export played to its end.
    if(GIANT_DOTNET AND NOT GIANT_SANITIZE_THREAD)
      add_test(NAME editor_example_game
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/example_game_smoke.py
                $<TARGET_FILE:giant_editor> ${CMAKE_BINARY_DIR}/managed/examples/ThreeLanterns/ThreeLanterns.dll
                --hidden --backend null)
      set_tests_properties(editor_example_game PROPERTIES TIMEOUT 5400 ENVIRONMENT "${mcp_env}")
    endif()
    # The chat with Claude, end to end against a stand-in for its service (no key, no network).
    if(GIANT_DOTNET AND NOT GIANT_SANITIZE_THREAD)
      add_test(NAME editor_chat
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/chat_smoke.py
                $<TARGET_FILE:giant_editor> --hidden ${mcp_backend})
      set(chat_env "ASAN_OPTIONS=handle_segv=0:allow_user_segv_handler=1:detect_leaks=0:use_sigaltstack=0")
      if(NOT WIN32)
        list(APPEND chat_env "SDL_VIDEO_DRIVER=dummy")
      endif()
      set_tests_properties(editor_chat PROPERTIES TIMEOUT 900 ENVIRONMENT "${chat_env}")
    endif()
    # The gates' summaries of a flight (no editor).
    add_test(NAME gate_common COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/test_gate_common.py)
    # The Unreal exporter against a stand-in for Unreal's Python (no Unreal, no editor).
    add_test(NAME unreal_export COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/unreal/test_export_meshes.py)
    # The gates' person (a skinned glTF written from nothing): the file's own checks (no editor).
    add_test(NAME gate_person COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/test_gate_person.py)
    # The living-world gate's own arithmetic: the valley's plan and its checks of the people (no editor).
    add_test(NAME living_gate_checks COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/test_living_gate.py)
    # The game gate's own arithmetic: its checks of the package and of a loading (no editor).
    add_test(NAME game_gate_checks COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/test_game_gate.py)
    # The sample sandbox's own plan: the town, the keys and the screen (no editor).
    add_test(NAME sandbox_checks COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/test_sandbox.py)
    # The crowd gate's own arithmetic: the square's plan, its flight and its checks (no editor).
    add_test(NAME crowd_gate_checks COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/test_crowd_gate.py)
    # The forest gate's own arithmetic: its tree count, its flight and its checks (no editor).
    add_test(NAME forest_gate_checks COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/test_forest_gate.py)
    # The stomp gate's own arithmetic: its ground and its checks of the water (no editor).
    add_test(NAME stomp_gate_checks COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/test_stomp_gate.py)
    # The valley gate's own arithmetic: its height map, its recipe, its flight and its checks (no editor).
    add_test(NAME valley_gate_checks COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/test_valley_gate.py)
    # The N2 gate's scene and flight, on the null device (the software
    # renderer would take hours): everything but the speed. Optimised builds
    # only: a debug or sanitizer build takes most of an hour over it.
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
      add_test(NAME editor_n2_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/n2_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set(gate_env "")
      if(NOT WIN32)
        list(APPEND gate_env "SDL_VIDEO_DRIVER=dummy")
      endif()
      set_tests_properties(editor_n2_gate PROPERTIES TIMEOUT 900 ENVIRONMENT "${gate_env}")
      # The N3 gate: the storm over the edited valley, streamed from disk.
      add_test(NAME editor_n3_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/n3_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_n3_gate PROPERTIES TIMEOUT 1500 ENVIRONMENT "${gate_env}")
      # The night gate (lights part L5): the valley at night, lit by over a thousand lamps.
      add_test(NAME editor_night_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/night_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_night_gate PROPERTIES TIMEOUT 1800 ENVIRONMENT "${gate_env}")
      # The water gate (water plan W6): the valley with a lake, a river past the town and a coast.
      add_test(NAME editor_water_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/water_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_water_gate PROPERTIES TIMEOUT 1800 ENVIRONMENT "${gate_env}")
      # The stomp gate (living ground, piece 8): a river struck, the water that moves woken and the ground put back.
      add_test(NAME editor_stomp_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/stomp_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_stomp_gate PROPERTIES TIMEOUT 900 ENVIRONMENT "${gate_env}")
      add_test(NAME editor_effects_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/effects_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_effects_gate PROPERTIES TIMEOUT 1800 ENVIRONMENT "${gate_env}")
      # The characters gate (characters plan C9): a crowd walking the valley's town, struck down and up again.
      add_test(NAME editor_characters_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/characters_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_characters_gate PROPERTIES TIMEOUT 2400 ENVIRONMENT "${gate_env}")
      # The living-world gate (living-world plan LW8): the valley's people through their day, a shot, a save loaded.
      add_test(NAME editor_living_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/living_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_living_gate PROPERTIES TIMEOUT 2400 ENVIRONMENT "${gate_env}")
      # The crowd gate (crowds plan CR6): a market square's people drawn as figures, flown to, through and over.
      add_test(NAME editor_crowd_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/crowd_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_crowd_gate PROPERTIES TIMEOUT 1800 ENVIRONMENT "${gate_env}")
      # The forest gate: far more trees than can be drawn one by one, trees near and far tiles past the budget.
      add_test(NAME editor_forest_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/forest_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_forest_gate PROPERTIES TIMEOUT 1800 ENVIRONMENT "${gate_env}")
      # The valley gate (living ground): a valley made by the ground recipe alone, flown down its river.
      add_test(NAME editor_valley_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/valley_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set_tests_properties(editor_valley_gate PROPERTIES TIMEOUT 1200 ENVIRONMENT "${gate_env}")
      # The game gate (standalone game part 5): the valley packaged as a game, that game begun, run through, saved and taken up again.
      add_test(NAME editor_game_gate
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/game_gate.py
                $<TARGET_FILE:giant_editor> --hidden --backend null)
      set(game_gate_env "${gate_env}")
      if(NOT WIN32)
        list(APPEND game_gate_env "SDL_AUDIO_DRIVER=dummy")
      endif()
      set_tests_properties(editor_game_gate PROPERTIES TIMEOUT 2400 ENVIRONMENT "${game_gate_env}")
      # The sample sandbox (sandbox part 3): its town built, played, and every key pressed.
      add_test(NAME editor_sandbox
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/sandbox.py
                $<TARGET_FILE:giant_editor> --check --hidden --backend null)
      set_tests_properties(editor_sandbox PROPERTIES TIMEOUT 1800 ENVIRONMENT "${game_gate_env}")
      # The water sandbox: its valley built (falls, lake, boulders, the sea, a pond), played, and every key pressed.
      add_test(NAME editor_water_sandbox
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/water_sandbox.py
                $<TARGET_FILE:giant_editor> --check --hidden --backend null)
      set_tests_properties(editor_water_sandbox PROPERTIES TIMEOUT 1800 ENVIRONMENT "${game_gate_env}")
      # The weather sandbox: the town built, played, and every key pressed (weather, time, moon, the lift).
      add_test(NAME editor_weather_sandbox
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/weather_sandbox.py
                $<TARGET_FILE:giant_editor> --check --hidden --backend null)
      set_tests_properties(editor_weather_sandbox PROPERTIES TIMEOUT 1800 ENVIRONMENT "${game_gate_env}")
    endif()
  else()
    message(WARNING "Python 3 not found: the editor_mcp test is skipped")
  endif()
endif()

# The chat's conversation (C#), against a stand-in for Claude's service.
if(GIANT_BUILD_TESTS AND GIANT_DOTNET)
  add_test(NAME chat_conversation COMMAND ${GIANT_DOTNET} ${CMAKE_BINARY_DIR}/managed/tests/ChatTests/ChatTests.dll)
  set_tests_properties(chat_conversation PROPERTIES TIMEOUT 300)
endif()

# The editor's commands without a window or GPU.
if(GIANT_BUILD_TESTS)
  add_executable(giant_editor_tests tests/test_scene_commands.cpp tests/test_mesh_collision.cpp tests/test_kits.cpp tests/test_damage_marks.cpp tests/test_destruction_quality.cpp tests/test_prefabs.cpp tests/test_scene_cells.cpp
                 tests/test_world_streaming.cpp tests/test_terrain.cpp tests/test_ground_relief.cpp tests/test_far_ground.cpp tests/test_scatter.cpp tests/test_far_scatter.cpp tests/test_weather.cpp tests/test_clock.cpp tests/test_water.cpp tests/test_people.cpp tests/test_travel.cpp tests/test_routines.cpp tests/test_senses.cpp tests/test_people_list.cpp tests/test_behaviours.cpp tests/test_routes.cpp tests/test_effects.cpp tests/test_break_effects.cpp tests/test_explosives.cpp tests/test_smoke_state.cpp tests/test_fire_state.cpp tests/test_cutscenes.cpp tests/test_water_meshes.cpp tests/test_water_falls.cpp tests/test_water_surf.cpp tests/test_water_shore.cpp tests/test_water_rocks.cpp tests/test_live_water.cpp tests/test_water_wake.cpp tests/test_river_below.cpp tests/test_lakes_filling.cpp tests/test_water_slump.cpp tests/test_water_place.cpp tests/test_water_things.cpp
    tests/test_water_carve.cpp
    tests/test_ground_recipe_commands.cpp tests/test_roads.cpp tests/test_road_kinds.cpp tests/test_road_bodies.cpp
    tests/test_water_looks.cpp tests/test_water_movers.cpp tests/test_tree_meshes.cpp tests/test_physics.cpp tests/test_wet.cpp tests/test_water_drips.cpp tests/test_animation.cpp tests/test_cloth.cpp tests/test_rope.cpp tests/test_hair.cpp tests/test_pose_bakes.cpp tests/test_figures.cpp tests/test_swing.cpp tests/test_lamps.cpp tests/test_mirrors.cpp tests/test_nav.cpp tests/test_walkers.cpp tests/test_walker_size.cpp tests/test_footfalls.cpp tests/test_followers.cpp tests/test_hands.cpp tests/test_kicks.cpp tests/test_limbs.cpp tests/test_rides.cpp tests/test_key_binds.cpp tests/test_camera_rigs.cpp
    tests/test_photo_mode.cpp tests/test_nav_links.cpp tests/test_link_clips.cpp tests/test_unseen_frames.cpp tests/test_nav_link_view.cpp
    tests/test_gamepad_play.cpp tests/test_triggers.cpp tests/test_uses.cpp tests/test_checkpoints.cpp tests/test_play_view.cpp tests/test_growth.cpp tests/test_ragdolls.cpp tests/test_audio.cpp tests/test_game_saves.cpp tests/test_game_ui.cpp tests/test_game_menus.cpp tests/test_view_jump.cpp tests/test_game_package.cpp tests/test_textures.cpp tests/test_cluster_cache.cpp tests/test_cc_character.cpp tests/test_face_wrinkles.cpp tests/test_chat.cpp tests/test_script_commands.cpp tests/test_mods.cpp tests/test_mcp_pump.cpp tests/test_editor_layout.cpp tests/test_asset_drop.cpp tests/test_asset_files.cpp tests/test_unreal_import.cpp tests/test_find_anything.cpp tests/test_viewport_pick.cpp tests/test_asset_index.cpp tests/test_asset_thumbnails.cpp tests/test_asset_pictures.cpp tests/test_steady_passes.cpp tests/test_jiggle.cpp tests/test_scatter_graph_panel.cpp tests/test_grid_snap.cpp tests/test_building_sets.cpp tests/test_living_buildings.cpp tests/test_model_mesh.cpp tests/test_blockout.cpp
    tests/test_game_logic.cpp src/play_rollback.cpp
    tests/test_assembly_meshes.cpp
    tests/test_snapshots.cpp tests/test_timeline.cpp tests/test_cutscene_export.cpp
    tests/test_translations.cpp
    tests/test_player_keys.cpp
    tests/test_profiler.cpp
    tests/test_theme.cpp
    tests/test_start_screen.cpp
    tests/test_bars.cpp
    tests/test_weather_panel.cpp
    tests/test_weather_zone_things.cpp
    tests/test_cards.cpp
    tests/test_destruction_panel.cpp
    tests/test_people_editors.cpp
    tests/test_run_sections.cpp
    tests/test_animation_cards.cpp tests/test_game_sections.cpp
    tests/test_character_cards.cpp
    tests/test_placed_things.cpp
    tests/test_command_form.cpp
    tests/test_setting_tips.cpp
    tests/test_file_menu.cpp
    tests/test_dock_layout.cpp
    tests/test_entity_kinds.cpp
    tests/test_soundscape.cpp tests/test_look_zones.cpp tests/test_weather_lens.cpp tests/test_icicles.cpp tests/test_weather_zones.cpp
                 src/scene_commands.cpp src/terrain_commands.cpp src/terrain_meshes.cpp src/ground_relief.cpp src/ground_scan.cpp src/far_ground.cpp src/terrain_brush_tool.cpp src/viewport_camera.cpp
                 src/scatter_brush_tool.cpp src/path_draw_tool.cpp src/road_meshes.cpp src/road_picture.cpp src/road_scars.cpp
    src/road_wear.cpp src/road_props.cpp src/road_bodies.cpp src/road_dress.cpp src/road_bake.cpp src/road_edit.cpp src/ground_wait.cpp src/road_kinds.cpp src/scatter_graph_edit.cpp src/scatter_preview.cpp
                 src/scatter_placer.cpp
  src/scatter_world.cpp src/foliage_mask_sync.cpp src/far_scatter.cpp src/scatter_commands.cpp src/scatter_biomes.cpp src/weather_state.cpp src/weather_commands.cpp src/weather_zone_commands.cpp src/clock_state.cpp src/clock_commands.cpp src/water_commands.cpp src/people_commands.cpp src/people_state.cpp src/people_figures.cpp src/people_routines.cpp src/people_senses.cpp src/people_list.cpp src/people_travel.cpp src/route_commands.cpp src/effects_commands.cpp src/prefab_commands.cpp src/effects_state.cpp src/particle_world.cpp src/cutscene_commands.cpp src/cutscene_state.cpp src/cutscene_export.cpp src/cutscene_export_commands.cpp src/timeline_rows.cpp src/event_effects.cpp src/break_effects.cpp src/explosives.cpp src/smoke_state.cpp src/fire_state.cpp src/weather_effects.cpp src/weather_lens.cpp src/icicles.cpp src/water_falls.cpp src/water_surf.cpp src/water_shore.cpp src/water_rocks.cpp src/water_meshes.cpp src/water_wake.cpp src/river_below.cpp src/lakes_filling.cpp src/mesh_collision.cpp src/physics_state.cpp src/damage_marks.cpp src/destruction_quality.cpp src/wet_things.cpp src/water_drips.cpp src/water_movers.cpp src/physics_commands.cpp src/play_state.cpp src/scene_ground.cpp src/water_place.cpp
                 src/mesh_library.cpp src/cluster_cache.cpp src/cc_character.cpp src/face_wrinkles.cpp src/broken_images.cpp src/blockout.cpp src/blockout_commands.cpp src/model_mesh.cpp src/model_commands.cpp src/texture_library.cpp src/scene_render.cpp src/world_streaming.cpp src/live_cells.cpp src/frame_times.cpp
                 src/animation_state.cpp src/lip_shapes.cpp src/animation_commands.cpp src/hit_targets.cpp src/cloth_state.cpp src/rope_state.cpp src/rope_commands.cpp
                 src/cloth_commands.cpp src/hair_state.cpp src/hair_commands.cpp src/pose_bakes.cpp src/pose_commands.cpp src/swing_commands.cpp src/swing_state.cpp src/nav_commands.cpp src/nav_state.cpp src/walker_commands.cpp src/walker_state.cpp src/link_clips.cpp src/growth_state.cpp src/growth_commands.cpp src/footfall_state.cpp src/footprint.cpp src/footprint_trail.cpp src/footfall_commands.cpp src/follower_state.cpp src/hand_state.cpp src/hand_commands.cpp src/limb_state.cpp src/limb_commands.cpp src/ride_state.cpp src/order_state.cpp src/ride_commands.cpp src/key_binds.cpp src/player_keys.cpp src/key_bind_commands.cpp src/translations.cpp src/language_commands.cpp src/camera_rigs.cpp src/camera_rig_commands.cpp src/photo_mode.cpp src/photo_commands.cpp src/gamepad_commands.cpp src/trigger_state.cpp src/trigger_commands.cpp src/use_state.cpp src/use_commands.cpp src/checkpoint_state.cpp src/checkpoint_commands.cpp src/follower_commands.cpp src/ragdoll_commands.cpp src/ragdoll_state.cpp src/audio_commands.cpp src/audio_state.cpp src/kick_state.cpp src/kick_commands.cpp
                 src/game_saves.cpp src/save_commands.cpp src/run_commands.cpp src/game_ui.cpp src/system_fonts.cpp src/game_ui_commands.cpp src/game_menus.cpp src/game_package.cpp src/chat_commands.cpp src/script_commands.cpp src/mods.cpp src/mods_commands.cpp src/editor_layout.cpp src/layout_commands.cpp src/viewport_commands.cpp src/viewport_pick.cpp src/asset_index.cpp src/asset_commands.cpp src/asset_file_commands.cpp src/unreal_import.cpp src/unreal_commands.cpp src/find_anything.cpp src/find_commands.cpp src/asset_files.cpp src/asset_notes.cpp src/details_cards.cpp src/asset_thumbnails.cpp src/growth_pulse.cpp src/nav_link_view.cpp src/large_photo.cpp src/grid_snap.cpp
    src/game_rules_commands.cpp
                 src/grime_card.cpp src/ui/scatter_items.cpp
                 src/live_snapshot.cpp src/snapshot_commands.cpp
                 src/sound_commands.cpp
                 src/ui/dock_layout.cpp
                 src/panel_sections.cpp src/placed_things.cpp src/placed_kinds.cpp src/placed_commands.cpp src/ui/command_form.cpp src/ui/file_menu.cpp src/ui/engine_sections.cpp src/editor_commands.cpp
                 src/look_zone_commands.cpp src/building_commands.cpp src/living_building.cpp src/ui/living_card.cpp src/ui/animation_cards.cpp src/ui/leak_panel.cpp src/ui/water_things.cpp src/ui/light_sections.cpp src/ui/game_sections.cpp
    src/ui/world_game.cpp
                 src/profiler.cpp src/profiler_commands.cpp src/ui/theme.cpp src/ui/bars.cpp src/ui/setting_filter.cpp src/ui/setting_tips.cpp src/ui/weather_controls.cpp src/ui/weather_panel.cpp src/ui/weather_zone_things.cpp src/ui/cards.cpp src/ui/character_cards.cpp src/ui/destruction_panel.cpp src/ui/people_editors.cpp src/ui/run_sections.cpp src/ui/building_panel.cpp src/ui/look.cpp src/ui/entity_kinds.cpp src/ui/imgui_layer.cpp src/ui/start_screen.cpp src/ui/soft_ui.cpp src/ui/placed_view.cpp src/ui/road_cards.cpp)
  target_link_libraries(giant_editor_tests PRIVATE giant_editor_fonts giant::script giant::core giant::platform giant::rhi giant::geometry giant::texture
                        giant::render giant::world giant::sim giant::nav giant::audio giant::save giant::ui giant::ai giant::test_main third_party::imgui third_party::imguizmo SDL3::SDL3-static)
  target_include_directories(giant_editor_tests PRIVATE ${PROJECT_SOURCE_DIR}/engine/geometry/tests) # gltf_test_files.h
  giant_apply_warnings(giant_editor_tests)
  giant_apply_sanitizers(giant_editor_tests)
  if(MSVC)
    target_compile_options(giant_editor_tests PRIVATE /bigobj) # scene_commands.cpp, as in the editor
  endif()
  # (Crowds step thousands of walkers for minutes: optimized under the sanitizers, whose checks stay.)
  if((GIANT_SANITIZE OR GIANT_SANITIZE_THREAD) AND NOT MSVC)
    set_source_files_properties(src/walker_state.cpp src/nav_state.cpp src/link_clips.cpp PROPERTIES COMPILE_OPTIONS "-O2")
  endif()
  # In six parts, each with a time limit of its own (as one, a checked build was cut off at
  # 4200 s with 779 of 1120 tests done) and a folder of its own for the files the tests write,
  # so the parts can run side by side.
  foreach(shard RANGE 1 6)
    set(scratch ${CMAKE_CURRENT_BINARY_DIR}/test_files_${shard})
    file(MAKE_DIRECTORY ${scratch})
    add_test(NAME editor_commands_${shard} COMMAND giant_editor_tests --shard=${shard}/6)
    set_tests_properties(editor_commands_${shard} PROPERTIES
      TIMEOUT 3600 # (a hang limit)
      ENVIRONMENT "TMPDIR=${scratch};TMP=${scratch};TEMP=${scratch}")
  endforeach()
endif()
