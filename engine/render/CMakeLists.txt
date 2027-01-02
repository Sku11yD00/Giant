giant_module(render
  SOURCES
    src/renderer.cpp
    src/decals.cpp
    src/occluders.cpp
    src/light_occlusion.cpp
    src/lights.cpp
    src/ltc.cpp
    src/mirror.cpp
    src/local_shadows.cpp
    src/streaming.cpp
    src/skin_lod.cpp
    src/smaa.cpp
    src/frost_map.cpp
    src/voxel_scene.cpp
    src/instance_store.cpp
    src/terrain_paint.cpp
    src/particles.cpp
    src/hair.cpp
    src/shadow_pages.cpp
    src/voxel_light.cpp
    src/voxel_bodies.cpp
    src/voxel_lamps.cpp
    src/glow_lights.cpp
    src/voxel_ground.cpp
    src/bolt_shape.cpp
    src/exposure.cpp
    src/brdf.cpp
    src/sea_ice.cpp
    src/wet_soles.cpp
    src/water.cpp
    src/subsurface.cpp
    src/relief.cpp
    src/water_sim.cpp
    src/foliage.cpp
    src/graphics_quality.cpp
  DEPENDS core rhi geometry voxel
)
# Pictures built in (giant::render::embedded::water_foam_sea(), water_foam_river(), frost_ferns()): the
# foam's 512 x 512 samples each, the frost on glass's 1024 x 1024 (src/frost_map.h), the wet footprints' 256 x 512
# (giant/render/wet_soles.h), of one byte, rows
# from the top (data/README.md says where they are from).
foreach(picture water_foam_sea water_foam_river frost_ferns wet_sole_shoe wet_sole_boot wet_sole_bare)
  set(picture_cpp ${CMAKE_CURRENT_BINARY_DIR}/${picture}.cpp)
  add_custom_command(
    OUTPUT ${picture_cpp}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/data/${picture}.r8 -DOUTPUT=${picture_cpp} -DNAME=${picture}
            -DNAMESPACE=render::embedded -P ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/${picture}.r8 ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
    VERBATIM)
  target_sources(giant_render PRIVATE ${picture_cpp})
endforeach()

giant_shaders(render
  SHADERS
    shaders/cull.slang:cs_reset:compute:cull_reset_cs
    shaders/cull.slang:cs_prepare:compute:cull_prepare_cs
    shaders/cull.slang:cs_instances:compute:cull_instances_cs
    shaders/cull.slang:cs_traverse:compute:cull_traverse_cs
    shaders/cull.slang:cs_retest:compute:cull_retest_cs
    shaders/skin.slang:cs_skin:compute:skin_cs
    shaders/relief_build.slang:cs_step:compute:relief_step_cs
    shaders/relief_build.slang:cs_pick:compute:relief_pick_cs
    shaders/relief_build.slang:cs_need:compute:relief_need_cs
    shaders/relief_build.slang:cs_emit:compute:relief_emit_cs
    shaders/hzb.slang:cs_first:compute:hzb_first_cs
    shaders/hzb.slang:cs_first_samples:compute:hzb_first_samples_cs
    shaders/hzb.slang:cs_down:compute:hzb_down_cs
    shaders/raster.slang:ms_main:mesh:raster_ms
    shaders/raster.slang:vs_main:vertex:raster_vs
    shaders/raster.slang:vs_relief:vertex:raster_relief_vs
    shaders/raster.slang:ps_main:pixel:raster_ps
    shaders/raster.slang:ps_shadow:pixel:raster_shadow_ps
    shaders/raster.slang:ms_cut:mesh:raster_cut_ms
    shaders/raster.slang:vs_cut:vertex:raster_cut_vs
    shaders/raster.slang:ps_cut:pixel:raster_cut_ps
    shaders/raster.slang:ps_cut_samples:pixel:raster_cut_samples_ps
    shaders/raster.slang:ps_cut_samples8:pixel:raster_cut_samples8_ps
    shaders/raster.slang:ps_shadow_cut:pixel:raster_shadow_cut_ps
    shaders/shadow_clear.slang:cs_pages:compute:shadow_clear_pages_cs
    shaders/shadow_clear.slang:cs_words:compute:shadow_clear_words_cs
    shaders/lamp_bounds.slang:cs_faces:compute:lamp_bounds_faces_cs
    shaders/instance_store.slang:cs_rebase:compute:instance_store_rebase_cs
    shaders/resolve.slang:vs_main:vertex:resolve_vs
    shaders/resolve.slang:ps_main:pixel:resolve_ps
    shaders/resolve.slang:ps_direct:pixel:resolve_direct_ps
    shaders/resolve.slang:ps_people:pixel:resolve_people_ps
    shaders/resolve.slang:ps_people_direct:pixel:resolve_people_direct_ps
    shaders/resolve.slang:ps_people_spread:pixel:resolve_people_spread_ps
    shaders/resolve.slang:ps_people_direct_spread:pixel:resolve_people_direct_spread_ps
    shaders/resolve.slang:ps_glass:pixel:resolve_glass_ps
    shaders/resolve.slang:cs_bounce:compute:resolve_bounce_cs
    shaders/resolve.slang:cs_bounce_glass:compute:resolve_bounce_glass_cs
    shaders/resolve.slang:cs_sun:compute:resolve_sun_cs
    shaders/resolve.slang:cs_sun_open:compute:resolve_sun_open_cs
    shaders/resolve.slang:cs_sun_view:compute:resolve_sun_view_cs
    shaders/resolve.slang:cs_far:compute:resolve_far_cs
    shaders/resolve.slang:cs_edge_reset:compute:resolve_edge_reset_cs
    shaders/resolve.slang:cs_edge_args:compute:resolve_edge_args_cs
    shaders/resolve.slang:cs_edges:compute:resolve_edges_cs
    shaders/resolve.slang:ps_spread:pixel:resolve_spread_ps
    shaders/resolve.slang:ps_direct_spread:pixel:resolve_direct_spread_ps
    shaders/resolve.slang:ps_mirror:pixel:resolve_mirror_ps
    shaders/reflect.slang:vs_main:vertex:reflect_vs
    shaders/reflect.slang:ps_main:pixel:reflect_ps
    shaders/water.slang:vs_copy:vertex:water_copy_vs
    shaders/water.slang:ps_copy:pixel:water_copy_ps
    shaders/water.slang:vs_main:vertex:water_vs
    shaders/water.slang:ps_main:pixel:water_ps
    shaders/water.slang:ps_over:pixel:water_over_ps
    shaders/water.slang:ps_line:pixel:water_line_ps
    shaders/water_sim.slang:cs_carry:compute:water_sim_carry_cs
    shaders/water_sim.slang:cs_accelerate:compute:water_sim_accelerate_cs
    shaders/water_sim.slang:cs_flux:compute:water_sim_flux_cs
    shaders/water_sim.slang:cs_share:compute:water_sim_share_cs
    shaders/water_sim.slang:cs_scale:compute:water_sim_scale_cs
    shaders/water_sim.slang:cs_apply:compute:water_sim_apply_cs
    shaders/water_sim.slang:cs_sources:compute:water_sim_sources_cs
    shaders/water_sim.slang:cs_lift:compute:water_sim_lift_cs
    shaders/water_sim.slang:cs_lift_end:compute:water_sim_lift_end_cs
    shaders/water_sim_mesh.slang:cs_mesh:compute:water_sim_mesh_cs
    shaders/particles.slang:cs_prepare:compute:particles_prepare_cs
    shaders/particles.slang:vs_main:vertex:particles_vs
    shaders/particles.slang:ps_main:pixel:particles_ps
    shaders/particles.slang:vs_full:vertex:particles_full_vs
    shaders/particles.slang:ps_composite:pixel:particles_composite_ps
    shaders/hair.slang:cs_pose:compute:hair_pose_cs
    shaders/hair.slang:cs_light:compute:hair_light_cs
    shaders/hair.slang:vs_shadow:vertex:hair_shadow_vs
    shaders/hair.slang:ps_shadow_front:pixel:hair_shadow_front_ps
    shaders/hair.slang:ps_shadow_sums:pixel:hair_shadow_sums_ps
    shaders/hair.slang:vs_ribbon:vertex:hair_ribbon_vs
    shaders/hair.slang:ps_front:pixel:hair_front_ps
    shaders/hair.slang:ps_main:pixel:hair_ps
    shaders/hair.slang:vs_full:vertex:hair_full_vs
    shaders/hair.slang:ps_composite:pixel:hair_composite_ps
    shaders/hair.slang:ps_depth:pixel:hair_depth_ps
    shaders/smaa.slang:vs_main:vertex:smaa_vs
    shaders/smaa.slang:ps_edges:pixel:smaa_edges_ps
    shaders/smaa.slang:ps_weights:pixel:smaa_weights_ps
    shaders/smaa.slang:ps_blend:pixel:smaa_blend_ps
    shaders/samples.slang:vs_main:vertex:samples_vs
    shaders/samples.slang:ps_main:pixel:samples_ps
    shaders/samples.slang:ps_main8:pixel:samples8_ps
    shaders/shrink.slang:vs_main:vertex:shrink_vs
    shaders/shrink.slang:ps_main:pixel:shrink_ps
    shaders/voxels.slang:vs_main:vertex:voxels_vs
    shaders/voxels.slang:ps_main:pixel:voxels_ps
    shaders/voxel_light.slang:cs_clear:compute:light_clear_cs
    shaders/voxel_light.slang:cs_light:compute:light_voxels_cs
    shaders/sky.slang:cs_sky_view:compute:sky_view_cs
    shaders/sky.slang:cs_cloud_map:compute:cloud_map_cs
    shaders/sky.slang:cs_high_cloud_map:compute:high_cloud_map_cs
    shaders/sky.slang:cs_cloud_shadow:compute:cloud_shadow_cs
    shaders/sky.slang:cs_cloud_stir:compute:cloud_stir_cs
    shaders/sky.slang:cs_weather_cover:compute:weather_cover_cs
    shaders/sky.slang:cs_weather_cover_guide:compute:weather_cover_guide_cs
    shaders/sky.slang:cs_clouds:compute:clouds_cs
    shaders/sky.slang:cs_cloud_filter:compute:cloud_filter_cs
    shaders/sky.slang:cs_sky_multi:compute:sky_multi_cs
    shaders/sky.slang:cs_sky_aerial:compute:sky_aerial_cs
    shaders/sky.slang:cs_zone_fog:compute:zone_fog_cs
    shaders/sky.slang:cs_aurora:compute:aurora_cs
    shaders/fog_light.slang:cs_fog_light:compute:fog_light_cs
    shaders/air_shelter.slang:cs_air_shelter:compute:air_shelter_cs
    shaders/sky.slang:cs_sky_ambient:compute:sky_ambient_cs
    shaders/ao.slang:cs_gtao:compute:ao_gtao_cs
    shaders/ao.slang:cs_denoise:compute:ao_denoise_cs
    shaders/ao.slang:cs_contact:compute:ao_contact_cs
    shaders/near_light.slang:cs_gather:compute:near_gather_cs
    shaders/near_light.slang:cs_denoise:compute:near_denoise_cs
    shaders/near_light.slang:vs_main:vertex:near_vs
    shaders/near_light.slang:ps_add:pixel:near_add_ps
    shaders/occluders.slang:cs_occlusion:compute:occlusion_cs
    shaders/terrain.slang:cs_terrain:compute:terrain_cs
    shaders/foliage.slang:cs_grow:compute:foliage_grow_cs
    shaders/foliage.slang:cs_shade:compute:foliage_shade_cs
    shaders/assembly.slang:cs_emit:compute:assembly_emit_cs
    shaders/subsurface.slang:cs_spread:compute:subsurface_cs
    shaders/post.slang:cs_histogram_clear:compute:histogram_clear_cs
    shaders/post.slang:cs_histogram:compute:histogram_cs
    shaders/post.slang:cs_bloom_down:compute:bloom_down_cs
    shaders/post.slang:cs_dof:compute:dof_cs
    shaders/post.slang:cs_local_grid:compute:local_grid_cs
    shaders/post.slang:cs_local_blur:compute:local_blur_cs
    shaders/post.slang:cs_bloom_up:compute:bloom_up_cs
    shaders/post.slang:vs_main:vertex:post_vs
    shaders/post.slang:ps_main:pixel:post_ps
)
# SMAA's precomputed area and search tables (headers only).
target_link_libraries(giant_render PRIVATE third_party::smaa third_party::ltc)

# The high clouds' three kinds (tools/make_cirrus_textures.py makes them from pictures), built in:
# giant::render::assets::cirrus_wispy() and so on.
foreach(kind wispy streaky round)
  set(cirrus_cpp ${CMAKE_CURRENT_BINARY_DIR}/cirrus_${kind}.cpp)
  add_custom_command(
    OUTPUT ${cirrus_cpp}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/assets/cirrus_${kind}.bc4 -DOUTPUT=${cirrus_cpp}
            -DNAME=cirrus_${kind} -DNAMESPACE=render::assets -P ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/cirrus_${kind}.bc4 ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
    VERBATIM)
  target_sources(giant_render PRIVATE ${cirrus_cpp})
endforeach()

# What grime lays on walls (tools/make_wear_textures.py makes them from pictures): assets::wear_snow() and so on.
foreach(kind snow streaks algae)
  set(wear_cpp ${CMAKE_CURRENT_BINARY_DIR}/wear_${kind}.cpp)
  add_custom_command(
    OUTPUT ${wear_cpp}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/assets/wear_${kind}.bc4 -DOUTPUT=${wear_cpp}
            -DNAME=wear_${kind} -DNAMESPACE=render::assets -P ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/wear_${kind}.bc4 ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
    VERBATIM)
  target_sources(giant_render PRIVATE ${wear_cpp})
endforeach()

giant_module_tests(render
  SHARDS 4
  SOURCES
    tests/test_render.cpp
    tests/test_water_render.cpp
    tests/test_decals.cpp
    tests/test_occluders.cpp
    tests/test_particles.cpp
    tests/test_hair_render.cpp
    tests/test_light_occlusion.cpp
    tests/test_lights.cpp
    tests/test_mirror.cpp
    tests/test_frost_map.cpp
    tests/test_local_shadows.cpp
    tests/test_streaming.cpp
    tests/test_streaming_stress.cpp
    tests/test_voxel_scene.cpp
    tests/test_shadow_pages.cpp
    tests/test_voxel_light.cpp
    tests/test_voxel_bodies.cpp
    tests/test_voxel_lamps.cpp
    tests/test_glow_lights.cpp
    tests/test_voxel_ground.cpp
    tests/test_instance_store.cpp
    tests/test_foliage.cpp
    tests/test_skin.cpp
    tests/test_exposure.cpp
    tests/test_aurora_map.cpp
    tests/test_sky_zones.cpp
    tests/test_bolt_shape.cpp
    tests/test_brdf.cpp
    tests/test_subsurface.cpp
    tests/test_relief.cpp
    tests/test_terminator.cpp
    tests/test_water_sim.cpp
    tests/test_graphics_quality.cpp
)
if(GIANT_BUILD_TESTS)
  # The streaming tests check the module's own streamer directly.
  target_include_directories(giant_render_tests PRIVATE src)
  # The software adapter's pixel tests take ~215 s of a debug build's ~295 s
  # on a CI Windows runner (2026-11), and more on a slow one: well past the
  # default 120 s, and no test of its own is slow (the slowest takes ~10 s).
  # By 2026-11-29 the suite took 340 to 540 s there by the runner (the same
  # commit), and twice ran past 600 s with every test passing and the
  # slowest at 19 s: the limit is for a hang, so it is well clear of that.
  # 2026-12-06: main took ~1020 s there, and the soft-edge tent (a larger shading shader
  # for the software adapter to compile in every D3D12 test) ran past 1500 s with every
  # test passing (each D3D12 test ~22 s): still a hang limit, well clear of that.
  # 2026-12-09: ~1770 s on main there (each D3D12 test 40 to 60 s since the leaf shading and the
  # far woods' march grew the shading shader again), and on a slow runner (the unchanged sim
  # suite took 709 s for its usual 352) it was cut off at 2400 s two thirds through, every test
  # passing. Still a hang limit: twice clear of a slow runner's time.
  # 2026-12-19: every test passing, the suite was cut off at 6000 s there three quarters through
  # (the D3D12 tests 90 to 140 s each). It runs as four shares now (render_1 to render_4, every
  # fourth test each: about 2200 s a share), each under the limit, in a CI job of their own.
  foreach(shard RANGE 1 4)
    set_tests_properties(render_${shard} PROPERTIES TIMEOUT 6000)
  endforeach()
  # The main thread's stack: 8 MB, as the editor has (editor/CMakeLists.txt), not Windows' 1 MB.
  # The software adapter compiles a shader on the calling thread, recursing deep under
  # Renderer::create: with 1 MB the first D3D12 test died there (a fault, no message) when the
  # shading shader grew again (a giant's second, wider shadow search).
  if(MSVC)
    target_link_options(giant_render_tests PRIVATE /STACK:8388608)
  endif()
endif()
if(GIANT_BUILD_TESTS AND GIANT_REQUIRE_VALIDATION)
  target_compile_definitions(giant_render_tests PRIVATE GIANT_REQUIRE_VALIDATION=1)
endif()
