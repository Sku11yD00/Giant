# Architecture

Five layers. Each layer only uses the layers below it.

```
game        C# scripts, levels, materials, scatter graphs, weather presets
editor      panels, play-in-editor, undo; uses everything below
ai          command layer, MCP server, rule checks
gameplay    game rules: items, inventories, weapon parts, crafting, loot (docs/game-plan.md)
sim nav audio save world  giants, destruction, NPCs, animation | walkable ground, paths | sound through the world | game save slots | cells, streaming, landscape, scatter, weather
render      virtual geometry, voxel world, GI, materials, hair, clouds
rhi geometry voxel  thin graphics layer (D3D12 first) | meshes, import, cluster LOD (CPU only) | voxel bricks, clipmap
platform    windows, input, files (SDL3 underneath)
core        jobs, memory, double-precision math, logging, reflection, text formats
```

## Allowed module dependencies

This table is the source of truth for `tools/check_architecture.py`.

| Module | May include |
| --- | --- |
| core | (nothing) |
| platform | core |
| rhi | core |
| texture | core, rhi |
| anim | core |
| geometry | core, anim |
| voxel | core |
| render | core, rhi, geometry, voxel |
| world | core, voxel |
| sim | core, world |
| nav | core, world |
| audio | core |
| save | core |
| ui | core, rhi |
| gameplay | core, world, sim |
| script | core, world, sim |
| ai | core, platform, rhi, anim, geometry, render, world, sim, script |
| editor | everything |

`rhi` never includes `platform`: a swap chain takes the native window handle
as plain data, so the graphics layer works headless and in tests.

`render` reads world state through plain data handed to it each frame (cells,
instances, weather values, voxel edits); it never includes `world` or `sim`.
This keeps the renderer replaceable.

## Graphics layer

`rhi` (engine/rhi/include/giant/rhi/rhi.h) is a thin, bindless layer. The
rest of the engine reaches the GPU only through it, so a Vulkan backend can
follow without touching the renderer.

- **Handles.** Buffers, textures and pipelines are `Handle<Tag>{index,
  generation}` into device pools. A destroyed slot bumps its generation, so
  a stale handle stops resolving instead of reaching whatever is created
  there next. Zero is "none".
- **Bindless.** Shader model 6.6: every shader-visible resource has a
  descriptor index in one heap (`ResourceDescriptorHeap` in shaders), and
  draws pass indices in up to 128 bytes of push constants (register b0).
  One global root signature, so pipelines need no binding setup. Four fixed
  samplers. Shaders include `giant/bindless.slang` (engine/rhi/shaders) and
  never touch the heaps directly.
- **Vertex pulling.** No vertex buffers or input layouts: vertex shaders read
  what they need from buffers by `SV_VertexID`. Index buffers stay (32-bit).
- **The log's console.** `log_message` runs its sinks on the thread that logs
  and queues the line for stderr; one thread of the log's own writes them
  (`core/src/log.cpp`). A console nobody reads (a window with text selected,
  a shell's redirect) once held the frame for 85 to 2500 ms behind a single
  info line; now only an error waits for its line to be written, by itself.
  Past 4096 lines or 1 MiB waiting, lines are counted and left out. A crash
  writes what is queued if the writer is not in the way.
- **Frames.** `begin_frame(swap_chain or null)` returns the frame's command
  list; `end_frame` submits (and presents). Two frames in flight live on the
  device. Destroying anything is deferred until the GPU is done with it, so it
  is safe mid-frame. (The CPU side of a removed mesh, its vertices, streaming
  bytes and voxel cache, hundreds of megabytes for a detailed one, is let go
  of by `free_later` (`giant/core/free_later.h`) on one deferred thread:
  freed on the frame's thread, two dozen relief tiles dropped at once were a
  140 ms frame.) Per-frame transient memory (`allocate`, `upload`) holds
  constants, instance lists, streamed geometry and UI geometry; each slot
  makes 32 MiB of it at init (the default streaming budget), so a streaming
  burst does not create upload buffers mid-frame.
- **Uploads (N2 part 1).** A buffer or texture created with initial data
  inside a frame never waits for the GPU: the data goes into the frame
  slot's staging memory (persistent, mapped upload-heap chunks of 8 MiB,
  four per slot made at init, bump-allocated and reused once that slot's
  fence is reached; a burst past them adds chunks, kept until unused for
  120 frames; buffer data is split across chunks, so only a texture larger
  than a chunk needs one of its own) and is copied by the frame's upload list,
  submitted on its own just before the frame's list on the same queue.
  Outside a frame, before any frame has run (load time), the copy is
  waited for. Between frames once frames run (what an update before
  `begin_frame` makes: a character's skinned copy, a cloth's mesh, an
  imported mesh), a buffer's data is staged in chunks of 1 MiB the
  copies share (people coming near make a hundred small buffers in one
  update: one allocation, not one each; larger data has a chunk of its
  own) and copied by the next frame's upload list, first, so the main
  thread does not wait for the GPU while it is busy with the frame before
  (D3D12 `m_deferred`; this wait was the living gate's slow frames, 9 ms
  whenever people came near, as read from the code: the gate on a real
  GPU is the proof). The chunks are held until that frame, and none may
  begin for a long while (a minimised window, a broken swap chain), so
  at most 256 copies and 64 MiB are held: past that (a world opened or
  many meshes imported by a command) a copy is waited for as at load
  time. An immediate submit before that frame (a read-back, a waited
  write) submits the held copies first, on their own, so what is done to
  a buffer keeps its order and the buffers are back in their common state
  for what follows; a buffer destroyed before its copy is not copied
  into. The chunks count in `DeviceCounts` (created, allocations,
  released), not in `upload_bytes`. A texture made with its contents
  between frames is still waited for (only the textures `wait` command
  and load time do that; streamed textures upload inside the frame).
  `FrameStats::upload_bytes` counts what a frame staged; the caller keeps
  it within its budget.
- **Texture formats, mips and layers (photoreal part 3a-1).** Besides the
  plain colour, float and depth formats, textures can be block compressed
  (`bc1_unorm`/`bc1_srgb` RGB, `bc4_unorm` one channel, `bc5_unorm` two
  channels for normal maps, `bc7_unorm`/`bc7_srgb` RGBA; 4x4 blocks of 8 or
  16 bytes), sampled only, sized in multiples of 4 and made with their
  contents (cooked offline). `TextureDesc::mips` (up to the full chain) and
  `layers` (up to 2048) are for sampled textures. `TextureDesc::array`
  makes a texture read as a `Texture2DArray` (`read_texture_array` in
  bindless.slang) whatever its layer count, so a one-layer array keeps its
  shader type; more than one layer needs it. A texture is at most 4 GiB.
  Contents run layer after layer, each mip after mip from the largest, rows
  of texels (or of blocks) packed tight (`texture_bytes`, `level_bytes`,
  the D3D12/DDS subresource order); every subresource is copied in one go.
  `texture_desc_problem` and `texture_contents_problem` cover every rule,
  so a corrupt cooked file is refused, never asserted: both devices log the
  reason and return an invalid handle. Compressed textures are made whole
  for now; mip streaming (part 3b) adds partial uploads and a min-mip
  clamp at the same descriptor. `read_texture` reads the first layer's
  largest level of uncompressed textures only (empty for compressed ones).
- **Texture read-backs without a wait (`TextureReadbacks`).** `read_texture`
  waits for the GPU (tests, screenshots). Frames read one after another
  (a video export's) go through a ring instead: `create` makes its readback
  buffers (1 to 8, each `readback_bytes`: rows `readback_row_pitch` apart,
  D3D12's 256-byte pitch alignment) when the work starts; `begin` records,
  in the frame's command list, `CommandList::copy_to_readback` into a free
  slot (the texture moved to copy_source and back to its state after the
  copy, the readback buffer always in COPY_DEST; D3D12 `CopyTextureRegion`
  to a placed footprint at offset 0) and gives a ticket only when the copy
  was recorded (never for a multisampled texture); `try_finish` looks at `Device::frames_finished` (the
  frames whose fence passed: on D3D12 every frame older than the two frame
  slots is done, a slot's once its fence is reached; never a wait) and,
  once the ticket's frame is done, copies the rows out of the persistently
  mapped buffer (after `Device::invalidate_readback`: on D3D12 a counted
  Map of the range read and an Unmap, so the CPU sees the GPU's writes)
  without the pitch and frees the slot; `finish` waits
  (`Device::wait_for_frame`) for tools and the end of work, never a game
  frame. `release` hands the buffers to the device, which keeps them until
  the GPU is done with them, so a release with copies in flight is safe and
  does not wait. On D3D12 a frame is sent only once the one before it is
  done, so a copy is readable when the next frame has ended. The null
  device copies as recorded, finishes a frame as it ends, and has a test
  hook (`hold_gpu_for_polls`) that holds `frames_finished` back for a
  number of looks, as a GPU behind would.
- **Small buffers share heaps.** A buffer that is its own allocation (a
  committed resource) is new video memory: Windows finds, zeroes and maps
  it, and unmaps it when it goes, on the GPU's timeline, and the queue
  waits behind that work. Streaming makes and drops thousands of small
  buffers (terrain tiles, meshes), so on D3D12 a gpu-memory buffer up to
  4 MiB made with all its contents is placed in one of a few 64 MiB heaps
  instead (four made at init and a fifth kept spare, 320 MiB, more when
  they fill, none given back; the spare is made ahead on a thread of its
  own, src/spare.h, and the next as soon as it is taken, because making one
  in the frame whose buffer found the others full held that frame for
  milliseconds; a buffer that finds them full before the spare is ready is
  committed, and once a heap cannot be made none is tried again), a range
  of 64 KiB units each (src/heap_ranges.h; a tiny buffer
  takes a whole unit, as a committed one does). The heaps are not zeroed
  and their ranges are reused, so a buffer made without its contents stays
  committed (it comes zeroed). Larger buffers and textures are committed
  too; if a heap cannot be made, small buffers are committed from then on.
  `Device::counts()` keeps running totals of resources created, new memory
  allocations and resources released, and `FrameStats::wait_ms` is
  begin_frame's wait for the GPU; the editor keeps both per frame and the
  gates print them for the two frames before each hitch (begin_frame
  waits for the frame two back).
- **GPU timing (N2 part 1).** `CommandList::begin_timing(name)` /
  `end_timing()` (nestable, up to 32 per frame) put timestamps around GPU
  work; `Device::gpu_timings()` and `gpu_frame_ms()` give the newest
  finished frame's times, read once its fence is reached, never waited for.
  The renderer times streaming, culling, raster, HZB, shading and
  anti-aliasing; the editor adds its UI.
- **States.** Each resource's state is tracked; `barrier()` moves it to what
  the next use needs, and render passes move their own targets. Buffers fall
  back to `common` after each frame, as D3D12 decays them. A buffer that is
  only ever read after it is made (a mesh's clusters, groups and nodes) needs
  no barrier at all: D3D12 promotes a buffer in `common` to a read state on
  its first use, for free, and it decays again when the submission ends. The
  renderer used to record one for each of every drawn mesh's three buffers,
  thousands a frame, which was its largest fixed cost on the main thread (2.5
  to 2.9 ms a frame measured with a valley's terrain tiles drawn); it records
  none now. A buffer that is also written in a frame keeps its barriers.
- **Conventions.** Reverse-Z depth (1 near, 0 at infinity, GREATER passes),
  counter-clockwise front faces, back faces culled. Colour targets are sRGB
  (`rgba8_srgb`); UI draws through a UNORM view so its gamma-space colours
  show as picked.
- **Backends.** D3D12 on the DirectX 12 Agility SDK (shipped in a `D3D12`
  folder next to the exe), and a null backend that validates every call the
  way the debug layer would (plus stale handles and pass/pipeline mismatches)
  and emulates memory, clears and copies, so tests read results back without
  a GPU. Windows CI runs every GPU test on WARP with the validation layer and
  fails on any validation error.
- **Shaders** are Slang, compiled at build time by `giant_shaders()`
  (cmake/GiantShaders.cmake) to DXIL and embedded in the module; one Linux
  CI job compiles them too, to catch errors there. For tuning a look on a
  PC with no build tools, the environment variable `GIANT_SHADER_DIR` names
  a folder whose `<name>.bin` (compiled by hand with the same slangc line)
  stands in for the built-in shader of that name, read once as pipelines
  are made at start-up (cmake/embed_file.cmake; a line on stderr for each says so; the build
  option `GIANT_SHADER_OVERRIDE`, on by default, off for a shipping build,
  leaves the code out).

The renderer (`render`) sits on top: plain per-frame data in (camera,
lighting, instances), an image out. Since N1 part 3 it draws clusters
chosen on the GPU into a visibility buffer, then shades it (see Geometry).

## Geometry

`geometry` holds meshes as plain data and everything done to them on the
CPU: glTF/GLB import (cgltf), FBX import (ufbx), and cluster LOD (meshoptimizer and its
`clusterlod.h`). It knows nothing about the GPU, so tools, tests and later
an offline cooker can use it without a device.

- **Clusters.** A mesh becomes clusters of up to 128 triangles and 128
  vertices. Groups of about 16 clusters are simplified to half their
  triangles with their outer border locked, then cut again; level by level
  until one group is left. Each group stores the error (metres) and bounds
  of its simplified replacement; errors only grow towards coarse levels.
- **The cut.** A cluster is drawn when its group's replacement would show
  more than `lod_error_pixels` of error and its own detail would not (or it
  is original). A spatial tree per level skips whole regions that are
  precise enough. Locked borders mean neighbours from different levels meet
  without cracks, so detail changes cluster by cluster, with no popping of
  whole objects.
- **GPU culling (N1 part 3, `shaders/cull.slang`).** The cut runs on the
  GPU, per instance: instances are tested against the view and the depth of
  the last frame, then the LOD trees are walked one level per dispatch
  through queues of (instance, node) items, with dispatch sizes written on
  the GPU (indirect arguments). Chosen clusters are tested against the view
  and the depth too, and appended to the visible list. The queues hold four
  items an instance at least (2^19 to 2^23 items, 8 bytes each) and the
  visible list 2^20 clusters; when the counters read back say either
  overflowed (geometry not drawn that frame) it is made twice as large for
  the next (up to 2^23 and 2^22).
- **Two-pass occlusion.** Pass 0 tests against a depth pyramid (HZB, the
  farthest depth per texel, `shaders/hzb.slang`) built from the last frame,
  reprojected with the camera's movement. What it hides is kept aside and
  tested again in pass 1 against the HZB of what pass 0 just drew, so
  nothing visible is lost when the camera or objects move. The HZB of the
  finished frame is kept for the next. An instance is tested by the box round
  its mesh's vertices, its sides turned straight into the view
  (`instance_occluded`: `MeshEntry::box_center`/`box_half`, grown by wind,
  relief and growing, where it overlaps the sphere; a laid road's nearest
  depth counted a quarter nearer, as raster draws it), not by
  its bounding sphere alone: a desk, slab or wall piece is round only in
  its sphere, which for a 1.4 m by 5 cm desk top reached 1.2 m down through
  the 30 cm floor it stood on into the room under it, so the skyscraper
  probe drew 55-90% of what it drew on one storey from the storeys above
  and below. Skinned meshes (a pose moves them off the bind box) and
  clusters keep their spheres.
- **Visibility buffer.** One raster pipeline draws every visible cluster:
  mesh shaders (one group per cluster, 128 threads) where the GPU has them,
  else a vertex shader that pulls 384 vertices per cluster instance. The
  pixel shader writes only (visible-list index + 1, triangle) into an
  rg32_uint target. A full-screen pass (`shaders/resolve.slang`) then
  rebuilds each pixel's triangle, works out barycentrics against the camera
  ray, and shades: one material evaluation per pixel, however dense the
  geometry.
- **Counters.** The GPU counts clusters, triangles and occluded work; the
  counts are copied to a readback ring and reach `RenderStats` a frame or
  two late (`from_gpu`). Full lists set an overflow flag (logged once).
  Slots and layouts shared by C++ and shaders live in `src/gpu_layout.h`.
- **Vertices (photoreal part 3a-2).** A mesh vertex
  (`geometry::Vertex`) holds its position, normal, uv (TEXCOORD_0: (0, 0)
  the image's top-left, v down) and a tangent frame as glTF defines it: the
  tangent along +u and a bitangent sign, the bitangent `sign *
  cross(normal, tangent)` pointing up the image. `generate_tangents` makes
  frames from the uvs the MikkTSpace way (per-corner directions weighted by
  angle, summed per vertex, made perpendicular to the normal), splitting a
  vertex whose triangles disagree on the sign (a mirrored uv seam); the
  glTF importer keeps a file's own TANGENT and makes the rest, and the
  built-in shapes have uvs and tangents. The GPU reads 32 bytes a vertex
  (`geometry::PackedVertex`): position floats, normal and tangent as
  octahedral snorm16 pairs (the sign in the tangent's lowest y bit), uv
  floats, and the way it grows (below); `cluster_normal`, `cluster_tangent`,
  `cluster_uv` and `cluster_grow` in common.slang read them. Simplification weighs normals and, lightly, uvs,
  and only drops vertices, so every level keeps the originals' uvs and
  tangents. Skinning poses the tangent with the normal and keeps it
  perpendicular; the uv stays put.
- **Cooked textures (photoreal part 3a-3a, `engine/texture`).** Material
  textures are cooked offline: `decode_image` reads PNG, JPEG, TGA or BMP
  (stb_image), `make_mips` filters a full chain the way each kind's data
  means, and `cook` block compresses it (rgbcx, bc7enc), spread over the
  job system when given one. Colour is filtered in linear light and
  weighted by alpha, so cut-out edges keep their colour; BC7 sRGB, or BC1
  sRGB (`small`) at half the size without alpha. Normal maps (green up;
  `flip_green` for DirectX ones) average their vectors and renormalise;
  BC5 keeps x and y. Roughness and metallic (from a glTF metallic-roughness
  image) go to BC5, kept apart because they rarely move together (BC7 would
  smear hard metal edges into the roughness). Roughness is filtered as GGX
  alpha squared and, given the material's normal map, widened by the normal
  spread each level averages away (Toksvig), so bumpy surfaces turn rough
  with distance instead of sparkling. Masks (any one channel, such as
  glTF occlusion) are BC4. The top level is resized to sides that are
  multiples of 4 within `max_size`. A `.gtex` file (version 3) is a 64-byte
  header (kind, format, size, mips, layers, contents length, and a hash of
  header, level table and contents), a table of each level's compressed
  length, then each level as its own zstd frame (level 9, with a checksum):
  up to about half the size of the blocks (1.9x smaller on 2K PBR
  materials, 1.1-1.2x on noise-like ones;
  the spike that measured it found neural compression would need frame
  blending, so it is not used). `read_file` gives `create_texture` the
  contents in rhi's layout, and `read_file_levels` reads and decompresses
  only the levels streaming asks for.
  Smaller mips need not be multiples of 4, so a texture streamed from one
  of its levels (part 3b) starts only at a level whose sides are whole
  blocks (`render::coarsest_first_mip`).
- **Material textures (photoreal part 3a-3b).** `Renderer::add_texture`
  takes a cooked texture (any sampled single-layer format, mips and all)
  and returns a `TextureId`: a slot and its generation, so an id kept after
  `remove_texture` stops resolving (frames in flight finish with the
  texture). A `Material` names up to four, combined as glTF combines its
  maps (in the cooker's channels): base colour (sRGB, multiplies
  `base_color`; alpha unused yet), normal (x, y in R, G; green up; z
  rebuilt), roughness and metallic (R, G; multiply theirs) and occlusion
  (R; dims the ambient light and everything reflected, never the sun). An
  unknown or removed id counts as none, and so does one in the wrong colour
  space (base colour sRGB, the rest linear; logged once). gpu::Material is
  48 bytes: the plain values and four read descriptors. Shading samples them
  anisotropically (wrapping) with `SampleGrad`, the footprint from ray
  differentials: the rays of the pixels right of and below this one, met
  with the triangle's plane, give the uv's change per pixel (at most the
  whole texture, for grazing views), so mips are right on the visibility
  buffer, which has no screen derivatives. Pixels of untextured materials
  skip all of it. The normal map bends the shading normal in the
  interpolated tangent frame (a mirroring instance flips the bitangent);
  specular anti-aliasing measures the bent normal, while shadow lookups,
  bounce light and reflection cones start from the surface's own normal so
  bumps do not shift them. Far-field voxels keep the plain colours.
- **Texture streaming (photoreal part 3b-1).** A renderer texture keeps
  its whole description and holds its levels from a first mip down, as a
  texture of its own (`texture_from_mip`), so its descriptor and sampling
  are unchanged: uvs cover the same image at less detail.
  `add_texture(desc, contents, first_mip)` makes one from a level;
  `stream_texture(id, first_mip, levels)` brings finer ones and
  `trim_texture` drops them. `render()` makes the changes, oldest first,
  before the material table takes descriptors: a finer change makes a
  texture from the target level, copies the levels it has into it on the
  GPU (`rhi::Device::copy_texture_levels`) and uploads the new levels rows
  of blocks at a time (`write_texture`) under
  `RendererDesc::texture_stream_bytes_per_frame` (8 MiB, at least a row a
  frame), swapping it in when whole; a coarser one copies the levels kept
  into a smaller texture and swaps at once. At most
  `texture_changes_per_frame` (8) textures are made a frame. Both rhi
  calls are recorded with the frame's uploads, so nothing waits, and
  block-compressed textures may now be made empty. Which detail is needed
  comes from the GPU: shading takes one pixel in 16 a frame (a 4x4
  pattern stepping each frame) and, for its material, keeps the largest
  ceil(-log2 footprint) + 1 (the uv step over the pixel, anisotropic
  filtering allowed 16 texels along the long axis) in a u32 per material
  (`InterlockedMax` after a plain read), for the first 65536 materials
  (past them a textured material counts as needing the finest level). It
  is read back two frames later; each texture keeps the finest level its
  materials needed in this and the last window of 32 frames
  (`texture_residency`: `wanted_mip`, or not seen). The streaming policy
  (what to bring, what to drop, under what memory) is the caller's: the
  editor's is next.
- **Texture streaming policy (photoreal part 3b-2).** The editor's
  `TextureLibrary` puts a cooked texture up from its tail, the finest
  level with sides up to `tail_size` (256), so a scene of new 4096 maps
  costs a few hundred KiB each at first. Every `update()` it reads each
  ready texture's residency and keeps it at least at its tail and at most
  as sharp as its materials wanted lately. Finer levels are read on a
  worker (at most `max_level_reads`, 4, at once, the furthest behind
  first) from the texture's `.gtex` (those levels alone, `read_file_levels`), or from the
  cooked levels kept in memory when there is no cache, and handed to
  `stream_texture`; a read whose file changed or went makes it cook again
  (it draws what it has meanwhile), and no read starts while a newer
  version is on its way (its cook may replace the file). Levels sharper
  than wanted are trimmed after `trim_after_updates` (120, about 2 s, so a
  glance away does not reload them), or at once, most bytes first, while
  all textures hold more than `gpu_budget_bytes` (1 GiB); still over, the
  biggest lose their finest level even if wanted. The budget counts each
  texture at the level it is heading for (reads and renderer uploads under
  way included, trims under way at their target), and a finer read is cut
  back to what fits, so levels on their way are neither trimmed again nor
  trimmed twice. A new version of a drawn
  texture (a reload) goes up as sharp as the one it replaces. `finish()`
  (`get_textures` with `wait`) uploads new cooks whole and puts every
  streamed texture up whole at once (read on the main thread; tests and
  screenshots only), kept so at least `trim_after_updates` (unless over
  the budget). The upload budget charges what goes up: tails, or a
  reload's sharper levels.
  Feedback comes from the `lit` and `lighting` views only, so in other
  debug views textures fall back to their tails after a while, and a
  screenshot straight after a camera move shows what had streamed so far
  (`get_textures` `wait` first for full detail). Textures whose sides stop
  halving into multiples of 4 (e.g. 4092: 2046 is not) cannot start at a
  finer level, so their tails are larger (up to the whole texture);
  power-of-two maps stream fully. `get_textures` reports `first_mip`,
  `tail_mip`, `wanted_mip`, `reading`, `bytes` (on the GPU now) and
  `full_bytes`. Tests set `wanted_override`, as the null device gives no
  feedback.
- **Split-sum BRDF (photoreal part 4a).** Ambient specular uses the
  split-sum table (`src/brdf.h`): for n.v and roughness, (a, b) with
  f0 * a + b the light a GGX surface (resolve's height-correlated Smith
  and Schlick Fresnel) keeps from a white surround in one bounce, 32x32
  points made on the CPU by sampling GGX's visible normals (Heitz 2018;
  512 samples a point, within 0.002 of converged; some 50 ms, once a
  process) and read bilinear from a buffer (`ResolveExtras::dfg`; columns
  linear in n.v, so at silhouettes below n.v 0.03 it is off by up to
  0.07). The light lost to bounces between
  microfacets is put back (Fdez-Aguera 2019) as light from all round, and
  the sun's highlight is scaled by 1 + f0 (1 / Ess - 1) (Filament), so a
  rough white metal is as bright as a smooth one (a WARP furnace test).
  Diffuse ambient takes what the specular leaves. Reflections (voxel
  cones and the screen's) are weighted by the single-bounce part times a
  specular occlusion from the material's occlusion (Lagarde 2014, fed
  alpha, roughness squared), in
  place of the old hand-tuned Fresnel and roughness dimming.
- **Ambient occlusion (photoreal part 4b).** `ao.slang`, between the
  raster passes and shading in lit views (`RenderSettings::
  ambient_occlusion`, default on; `ambient_occlusion_radius` metres,
  default 1): GTAO (Jimenez 2016) at half size from this frame's depth.
  Each half-size pixel takes the full-size pixel 2i, its view point and a
  normal from depth (the flatter neighbour on each axis), and integrates
  the cosine-weighted visibility between the horizons of two slices, six
  steps a side out to the radius as seen on screen (at most 96 pixels,
  fading towards it; samples between pixels take depth interpolated, as
  it is linear across a plane, so open ground does not occlude itself),
  plus the bent normal. The slices turn by a fixed
  4x4 pattern; `cs_denoise` averages each 4x4 block round a pixel (all 16
  angles) weighted by depth (allowing for the slope seen there, so
  grazing ground still averages), then clamps, so there is no history and
  nothing smears.
  Output rgba16_float: visibility, view depth, bent normal (octahedral,
  view space). Resolve takes the four half-size texels round each pixel,
  bilinear and weighted by depth (again allowing for the surface's slope),
  multiplies the material's occlusion by
  the visibility (so it dims ambient diffuse, GI's bounce and, through the
  specular occlusion, reflections) and leans the normal the ambient
  light is looked up along towards the bent normal as much as the place
  is occluded (none on open ground). Timed as
  "ambient occlusion"; `RenderStats::ambient_occlusion`; MCP
  `set_render_settings`. The sun is left alone (its shadows are the
  shadow pages' and the contact shadows').
- **Contact shadows (photoreal part 4c).** `ao.slang`'s `cs_contact`,
  a compute pass of its own at full size after ambient occlusion, lit
  views (`RenderSettings::contact_shadows`, default on;
  `contact_shadow_length` metres, default 0.3, 0.05 to 2): for each
  pixel whose surface (its normal from depth) faces the sun, up to 12
  steps (one each 4 pixels the ray crosses, at least 2) march from the
  point, lifted off the surface by 1.5 pixels' size, towards the sun in
  view space, never further than 48 pixels' size or behind the camera's
  near side, starting at a 4x4 pattern's jitter. A step is in shadow
  where the depth there is nearer than the ray by more than a bias
  (growing with distance) and by less than a thickness (0.1 m plus 1% of
  the distance, so things far in front do not shade what is behind
  them). The shadow fades over the march's last quarter and by the
  screen's edges; off screen and sky samples do not shade. The result
  (r32_float, the sun let through) is read by shading where the sun
  still lights the pixel after its shadow pages and cloud shadow. Kept
  out of the shading pass: a march inside that large shader more than
  doubled the software renderer's frame time (the Windows CI gates). No history; timed as
  "contact shadows"; `RenderStats::contact_shadows`; MCP
  `set_render_settings`.
- **Terrain layers (photoreal part 5a).** A material with
  `Material::terrain` is shaded from `FrameInput::terrain_layers` (up to
  8; `gpu::Material` grew to 64 bytes for its flags). A full-size compute
  pass (`terrain.slang`, timed as "terrain", only in lit views with layers
  given) rebuilds the triangle from the visibility buffer where a material
  is terrain and writes the colour, roughness and shading normal to two
  rgba16_float targets; resolve only loads them (the same code inside
  resolve's pixel shader doubled WARP frame time for every pixel, terrain
  or not). The pass stacks the layers like paint: the first covers everywhere, each later one where its slope
  band (degrees from level, of the surface normal) and height band
  (metres above y = 0) hold, soft over `slope_blend` and `height_blend`
  at their edges. Each layer's colour, roughness and textures (base
  colour, normal map, roughness) are mapped by world position every
  `tiling` metres: from above, and from the sides where the ground is
  steep (triplanar, weights |n|^4 with small ones dropped, so level
  ground takes one sample a texture). The CPU passes each layer's
  frac(camera / tiling) so the uvs stay exact far from the origin, and the
  footprint for filtering comes from the neighbouring pixels' rays met
  with the surface's plane. Normal maps bend the normal along each
  plane's axes (summed, as UDN). A value noise over 32 m and 128 m cells
  (period 4096 m, from the camera's x and z modulo it) varies the
  brightness by about 18% against the textures' repeats. Against the
  grid of repeats that shows over far ground, a layer's images go
  sizes up with distance (`far_tiling`, 5 times by default, 2 to 16; 1,
  or under 1.5: off): the next size (`far_tiling` times larger, and that
  many times again after it: two sizes up at most) fades in from where
  a repeat is 64 pixels across to where it is 32, counted in the pixels
  of a picture 1080 high (the same ground at 1080p and 4K: with a 4 m
  tiling and a 60 degree view from about 68 m to 135 m), a pixel
  counting up to twice as large where the ground is seen at a grazing
  angle (the root of its footprint's stretch: level ground squeezes the
  repeats into rows well before a hillside shows them). From above a
  larger size is turned about y (37 and 71 degrees) so its grid runs
  along neither the small one's nor the height field's, and its normal
  map bends the light less (0.6 and 0.35: lumps metres wide would have
  no shadows to match). Most pixels still take one sample a texture, the
  fading bands two (a facing hillside can be a third in a band: coarse
  mip levels). The CPU passes frac(camera / size) for the two larger
  sizes, plain and turned (gpu::TerrainLayer is 144 bytes). Nearer, where
  a layer's own size still shows, the same stone a repeat on gave rows of
  stones over level ground. There the ground from above lies in patches
  (`world::terrain_patch`): four value noises of about 0.7 to 1.2
  repeats a cell (period 4096 m) each cut it into irregular patches, and
  a layer's images lie turned a quarter or not, moved about half a
  repeat or not, moved again by a quarter or not, turned a half or not
  from one patch to the next: sixteen places and four directions, so no
  stone is in line with its copies (with the first two rules alone one
  big stone an image still showed as a grid a repeat apart from a low
  eye at 5 to 20 m). A pixel inside a patch takes one sample a texture
  as before; over the patches' thin edges (0.01 of the noise either side
  of its middle, about 6 cm at 2 m tiling, its last hundredths counted
  as one way: about a tenth of the ground; at 0.02 it was a fifth, and
  a scan of fine detail looked softer near the eye, with doubled spots) two ways are mixed, four where
  two edges cross (a third rule's edge there is whole: four ways at most).
  They are not mixed evenly: each way's share is weighed by how high its
  image stands there (its brightness against its average, as a layer's
  edge is; `terrain_patch_shares`, the same on both sides and tested on
  the CPU's), so over most of an edge the higher stone covers the other
  and two different stones are not seen through each other (with an
  even mix a scan of big flat stones showed half see-through ones along
  the edges; a height counts fully mid-edge and not at all where
  its way ends, and the step from one way to the next widens there,
  so a stone that reaches over a patch's rim fades out and is not cut
  off on a line). Where an
  edge is under 12 pixels wide the plain shares come back, all of them
  under 4: no hard line to crawl far off. A layer with a relief image shares its
  edges by its true heights: the relief's height image goes to the GPU
  as a one-channel texture (`render::TerrainLayer::height_texture`,
  wanted at 1024 texels a side: enough to tell stones apart, a sixteenth
  of a 4096 image's memory; read only over an edge seen close: one more
  sample a way there, none elsewhere), read between the image's own low
  and high (`ReliefImage::low`, `high`: its heights but for the darkest
  and brightest fiftieth of its texels, since a scan's heights fill a
  part of the range only; never under 16 grey levels apart, so flat sand
  is not stretched into stones; `GroundRelief::height_ranges` hands them
  to the renderer's layers). The texture is handed over once it is whole
  and that sharp, and the relief's image read: until then the edges go
  by brightness, and change hands once. So dark stones that stand high
  are not covered by bright sand that lies low (by brightness they
  were). Whether the relief is drawn or switched off (`set_terrain_relief`)
  makes no difference to it. The relief's mesh shares an edge out by the
  same rule only where it can show it (`world::terrain_patch_sharp`: an
  edge four vertices wide and more; at the usual detail an edge is
  narrower than one triangle, and picking there would stand as teeth
  along every edge), else by the plain shares: within an edge a stone's
  colour then lies on the mixed heights of both ways. A layer without a
  relief image goes by its colour image's brightness as before. The relief (GroundRelief's `relief_at`) reads its
  image by the same patches, so inside a patch a stone's colour stays on its bump, and its tiles are made again when a layer's far
  tiling goes on or off; a layer's edge against the one under it is
  sharpened by the image as it lies there; the
  rule's numbers are pinned by a test on the CPU side and kept the same
  in terrain.slang. A layer's `patches` (on by default; only with far tiling on) turns
  them off for a pattern with a direction, which a quarter turn would
  break: wind ripples in snow or sand, paving. A layer with
  relief keeps its own size to 64 m (`render::TerrainLayer::far_from`:
  the tiles by the camera, where its stones are more than a pixel or two;
  all in by 80 m); layers' height-blended edges keep the layer's
  own tiling. Fixed loops,
  unrolled. Layer textures have no streaming feedback yet: they are
  always wanted at their finest. Shadows, AO and probes keep the surface
  normal. Painted splats and height-blended edges come in 5c.
- **Terrain layers in worlds (photoreal part 5b).** `world::TerrainMaterial::layers`
  (`world::TerrainLayer`: colour, roughness, `MaterialMaps` without
  metallic and opacity, tiling, slope and height bands) save with scenes
  and in world.json's terrain settings. A scan's separate grey
  `roughness` and `occlusion` images are taken as they ship:
  `TextureLibrary::request_ground` cooks them into the one
  roughness_metal texture (BC5: roughness, and occlusion where the metal
  would be: the ground is not metal), so terrain.slang reads both with
  the sample it took for roughness (`gpu::TerrainLayer::textures[3]` bit
  0 says the second channel is occlusion). The pass's normal target now
  holds the normal folded onto a square (octahedral about +y, two
  channels), the layers' occlusion and the far grass's light. In resolve
  the occlusion joins the material occlusion as the darker of it and the
  screen's ambient occlusion (where relief stands both know the same
  hollows): less of the sky's, bounced and reflected light between a
  scan's stones; and it shades the sun where it comes in low over a
  hollow (micro shadows from occlusion, Chan 2018, at 0.7; the darker of
  it and the contact shadow). Far grass, snow and standing water cover
  it; the larger far tiling sizes keep less of its pattern (0.5, 0.25) and
  the image's average for the rest (one read of its coarsest level a
  layer), so far ground takes the sky's light and a low sun's micro
  shadows as the layer's own size would out there. The editor's `scene_frame` makes the
  ground's material a terrain one when there are layers (terrain tiles and
  far ground chunks alike, so the layers reach the horizon) and hands the
  layers to the renderer each frame, their images cooked and streamed by
  the TextureLibrary like any material's (kept in use beside the drawn
  materials'). The far voxel world past the meshes keeps the terrain
  material's own `base_color`. MCP `set_terrain_layers` (undoable, replaces
  them all), `get_terrain` lists them; the scene panel edits them.
  `set_terrain_layer_scan` makes a layer from a scan's folder
  (`editor/src/ground_scan.*`: the images found by their names' last word,
  the metres a repeat covers and the relief's height read from the json
  beside them), so a scan lies at its true size without numbers looked up
  by hand: a scan laid at twice its size is half as sharp, and a relief
  several times too high tears its stones' sides into streaks. The walk
  is on the main thread like the other commands' file checks, and bounded:
  two folders down, 4096 entries, eight jsons of a megabyte at most. A
  folder of several scans is refused, never mixed into one layer.
- **Painted terrain layers (photoreal part 5c-1).** `world::Terrain` keeps
  a tile's paint apart from its heights: `k_paint_channels` (8) bytes a
  height sample, the weights of layers 1 to 7 (the last byte spare), with
  its own versions and change list (`take_paint_changes`), so painting
  rebuilds no meshes, physics or scatter. Saved as hex rows under the
  tile's `"paint"` in scenes and in cell files beside `"heights"` (paint
  with no tile is refused); all zero is no paint. `world::apply_paint` is
  the brush (towards 255 or 0 by strength times the brush falloff, rounded
  away from where it is so light dabs arrive). Streaming treats paint like
  heights: a cell whose paint version is not its file's is unsaved and
  stays loaded. MCP `paint_terrain` (undoable, drag merging as
  `sculpt_terrain`, sharing its stroke code), `get_terrain` reports
  weights; the viewport brush has paint and erase ops with a layer.
- **Painted layers drawn (photoreal part 5c-2).** `Renderer::set_terrain_paint`
  (grid by `set_terrain_paint_grid`) keeps each tile's weights in one pool
  buffer, a block a tile (`TerrainPaintStore`: grows by copying on the GPU,
  uploads whole tiles under `terrain_paint_bytes_per_frame`, at least one a
  frame; a tile waiting draws its old weights). Each frame a small table
  (open addressing, at most half full) maps tiles to blocks; terrain.slang
  reads the four samples around a pixel (across tile edges) and a layer's
  coverage is the larger of its bands and its paint. A layer with a colour
  image has its edge sharpened by the image's brightness against its
  average (its coarsest level) as a height, so stones show through sand
  before the sand ends. The editor's `TerrainPaintSync` hands over only
  tiles whose paint changed (all for a new terrain or spacing).
- **Two-sided leaves (photoreal part 6a).** `Material::two_sided` draws a
  surface from both sides: when a frame has any, the visibility raster runs
  twice, the second time with a pipeline that culls nothing, and each pass
  keeps only the clusters whose material matches it (read from the frame's
  material table; shadows draw everything). Resolve turns a back face's
  normals towards the eye. `Material::translucency` (0 to 1) lets the sun
  through a thin surface: lit from behind, its base colour shines by the
  sun's light where the back side is unshadowed (clouds included).
- **Cut-outs (photoreal part 6b).** `Material::alpha_cutoff` (with a base
  colour texture) cuts a surface away where the texture's alpha is under
  it. The visibility raster has a pipeline per material kind (one- or
  two-sided, solid or cut out), each a draw of the frame's clusters that
  skips other kinds; only the cut-out ones (ms_cut/vs_cut/ps_cut) carry uvs
  and discard, so solid surfaces keep early depth. Sun shadows draw cut-outs
  in a second draw with the same alpha test (a cut-out material coming,
  going or changing redraws every shadow page). The texture cooker scales each
  smaller colour level's alpha so as much of it stays over 0.5 as of the top
  level's, so leaves do not thin away with distance (.gtex version 2).
  The editor sends a material as two-sided or cut out only while something
  uses it. Known gap: each kind's draw still walks every visible cluster
  (culling could split them by kind).
- **Far vegetation matching near (photoreal part 6c-1).** The voxel world
  cannot sample textures, so a material carries what it needs from its
  base colour texture: `Material::base_color_average` (the texture's mean
  colour in linear light, of every texel for an opaque material, of the
  texels its cutoff leaves for a cut-out; the voxel world multiplies it by
  base_color) and `Material::coverage` (the share of the texture its
  alpha_cutoff leaves). Both count only while the material has a base
  colour texture. The editor measures the texture on a worker when it
  cooks or loads (`texture::summarize_color`, on the finest level within
  512 texels: mean colour and coverage at 17 alpha steps; exact at any
  cutoff up to 512, exact at 0.5 and close near it above, where the
  measured mip's alpha was scaled to keep 0.5's coverage) and, once the
  texture is drawn, reads both at the material's cutoff (until then:
  white, solid). `voxel::BrickBuilder` thins cut-outs: each cut-out
  triangle adds its coverage times its area inside the brick (clipped to
  it, shared among the voxels it touches there, at most a diagonal slice
  of one) over the voxel's face, and a voxel only cut-outs touch fills
  when that reaches a threshold dithered per voxel and seeded by the
  brick's key (a rebuild comes out the same). A sparse card leaves a
  sparse field, a dense clump a solid one; a thin stand-in over solid
  ground falls back to the ground's own voxel; a brick thinned to nothing
  takes no pool room. Colour and facing count by coverage. The voxel world
  compares material rows itself each update (a row's values change under
  unchanged cells as textures arrive) and rebuilds what uses a changed
  one, a share of its instances a frame as any change (more than an
  eighth of the instances taken in in one frame rebuild everything, as
  any bulk change does).
- **Canopy normals (photoreal part 6c-2).** `Material::canopy` (0 to 1,
  saved with world materials, MCP `canopy` on entities, kit pieces and
  scatter items) bends the shading normal towards the direction out from
  the instance's bounding sphere's centre (resolve.slang, after the
  two-sided flip and the normal map), so a crown of leaf cards lights as
  one rounded mass: bright towards the sun, falling off around it, and
  glowing through (translucency) on the far side; the bent normal is
  pulled back where it would face away from the viewer (no grazing
  sparkle on a crown's edge). Shadows, GI lookups and contact shadows keep
  the surface's own normal; the middle is the crown's at rest (a swaying
  crown's light shifts a little). The voxel world bends each triangle's
  facing the same way (its side facing out, bent towards the direction
  through its centroid: `BrickBuilder`'s `facing`; exact for leaf-sized
  triangles, coarse for big ones), so far crowns and the bounce light off
  them match; this also stops a two-sided card's opposite faces
  cancelling to +Y. It works per
  instance, so a tree's leaves want their own mesh (entity, kit piece or
  scatter item) apart from the trunk.
- **Day and night (lights part L1).** `world::Clock` (`clock.h`; saved in
  scenes and world.json only when set) holds the time of day, the day of
  the year, latitude, a north offset and a speed. When on, `sky_bodies`
  places the sun (a circular orbit, equinox on day 80, local solar time:
  good to about a degree), the moon (on the ecliptic at its phase's angle
  from the sun, new on day 1, twelve times a 365-day year so its phase
  carries over the year's end) and the sky's own
  (equatorial) frame; `clock_lighting` puts Lighting's light where the
  sun is, or, once the sun is 6 degrees under the horizon, where the moon
  is (k_moon_light of the sun's intensity, by the share of its disc lit,
  fading in to 12 degrees under so the handover shows no jump: the sun's
  light fades out from the horizon to 2 under, `world::sun_share`), so
  shadows follow whichever leads. The sky's sun above the air
  (`Sky::sun_top`) lasts longer, `world::twilight_share`: all of it to 4
  degrees under and none from 6, so the dusk's sky is lit (the sky's
  model darkens it as the earth's shadow climbs) where it used to be
  drawn black from 2 degrees under.
  `ambient_scale` (the day sky's light from the sun's and moon's heights
  plus k_star_light) scales the sky and ground light (`weather_light`'s
  and `scene_lighting`'s `daylight`), and the sky ambient pass takes the
  flat night colours while the moon leads. Under the horizon the sun's
  share of it falls by an even ratio a degree, down to as much as the
  stars' at `k_dusk_ends` (3 degrees under, where the sky ambient pass
  starts to go over to the flat colours: by then they are the night's
  own, and about what the sky's model has fallen to, so the hand-over
  neither jumps nor brightens); the moon's share starts a degree before
  it rises. At night the sky is drawn no darker than half that flat sky
  light along the horizon, falling to an eighth overhead (`sky_night`
  and `k_night_glow` in sky_common.slang; a third under clouds), so the
  land under the horizon, lit by it, is the darker of the two and the
  stars still stand out. The renderer's `Sky` gets
  `stars` (their brightness, out from 4 to 12 degrees under), `celestial`
  (world to the sky's frame) and `moon` / `moon_sun`: `sky_background`
  draws a fixed hashed star field in the sky's frame (about 7000 above the
  horizon, each kept in one grid cell and a pixel or so wide by
  `pixel_angle`, at most a quarter cell, no twinkle; brighter under a moon
  up, an estimate to check by eye), a faint Milky Way band and the moon's
  disc at its true size, shaded by its phase without limb darkening
  (Lommel-Seeliger) and as bright at any phase (`moon_lit`: its light
  already carries the share lit), with a faint earthshine; clouds draw
  over them. The editor's `ClockState`
  (`clock_state.h`) is view state: it shows the scene's clock and play
  moves the time on (game seconds times speed); set_time (even to the
  scene's own values) and close_game show the scene's clock at once, game
  saves keep the time reached. Stars only draw
  with a weather's sky (the flat sky stays flat, only darker). Not yet:
  the twilight glow once the moon leads, the moon's own orbit tilt, the
  planets. (Each 0.25 degree step of the sun redraws its shadow pages,
  the old ones standing in meanwhile: "Sun shadows", part L1b.)
- **Textures from files (photoreal part 3a-3c).** `world::Material::maps`
  names image files (base colour, normal, glTF metallic-roughness, glTF
  occlusion; `normal_green_down` for DirectX normal maps; and, as FBX
  exporters and Character Creator write them, a grey `roughness` and a
  grey `metallic` image of one each, cooked into the one texture where
  there is no packed image (the metalness image read at the roughness
  one's texels when their sizes differ), and a grey `opacity` image that
  becomes the colour map's alpha: no texture more on the GPU), saved under
  `"material": {"maps": ...}` on entities, kit pieces and scatter items,
  only when set. The editor's `TextureLibrary` cooks each (file, slot) the
  first time a drawn material asks for it, at most two at once (one a
  worker, so only two hold their images; their rows of blocks are encoded
  on the library's own pool of deferred workers, half the machine's
  threads, `JobSystem::Pace::deferred`: a step behind the frame's threads), at most 4096 texels a side; roughness is
  cooked with the material's normal map (Toksvig). Results are kept in
  `giant_cache/textures/<key>-<files>.gtex` under the working folder: the
  first hash names the key, the second the files' sizes and change times,
  so an edited file cooks again and its older file is deleted. Finished
  textures upload once a frame under a 16 MiB budget (at least one; since
  part 3b-2 only their tails).
  `SceneFrame` dedupes materials on their values and texture refs, asks for
  textures on built-in shapes and on meshes whose file has uvs (once per
  material a call), fills in renderer ids as they become ready without
  rebuilding cells, and tells the library which textures drawn materials
  use; one unused for 600 updates (about 10 s) leaves the GPU and comes
  back from the cache when used again. Until ready a material draws its
  plain values. Closing drops cooks not yet begun. MCP: `maps` on entities
  and scatter items, `get_textures`, `reload_textures`.
- **glTF materials (photoreal part 3a-3c-2).** The importer reads the
  materials the shown meshes use (`ImportResult::materials`, most triangles
  first): metallic-roughness factors (emissive times
  `KHR_materials_emissive_strength`) and the images of the four maps, each
  a file beside the glTF (a relative URI, decoded, refused if it could
  leave the folder: `..`, absolute, backslash, colon, scheme) or bytes
  inside it (a buffer view or a base64 data URI). Specular-glossiness
  materials read as non-metals (roughness 1 - glossiness, diffuse image).
  Triangles drawn with no material count for the default one. A mesh is
  one material in the renderer (its raster pipeline, shadows, cut-outs
  and wind go by the instance's material), so a file that uses two to
  thirty-two materials is drawn in **parts**: the importer keeps each
  triangle's material (`ImportResult::triangle_materials`),
  `geometry::part_of` takes one material's triangles out as a mesh of
  its own (a skinned one with its weights and every morph target by
  name), and `MeshLibrary::Mesh::parts` holds one cluster mesh per
  material, most triangles first (glTF's default material's triangles are
  a part named "" with the default look; a name already had by a part
  before it gets a number, "steel (2)", so every part's name is its own),
  each with that material's look and maps. An entity or a placed kit's piece draws one instance per
  part: the first with the entity's own look (which it took from that
  part when given the file), the rest with the file's base colour,
  roughness, metal, glow and maps under the entity's wind and surface
  settings (sway, flutter, two sides, translucency, cut-out, canopy:
  what files do not say, so the whole thing sways as one). An entity
  may give any part but the first a look of its own
  (`world::Entity::parts`, a `PartLook` by the part's name: saved with
  the scene, set by the `parts` argument of `create_entity` and
  `set_entity`): that part then draws with it whole (its colour, maps,
  skin or eye, sides and cut-out), still bending as the entity does, so
  one character file is skin, cloth, eyes and hair cards at once. Names
  the file lacks do nothing (kept, for when the file has them again). A
  kit's pieces take no such looks yet, and a character's hair still
  takes its scalp from the whole file (every part the head joint holds):
  give `hair.top` a share that clears the eyes. A scene saved
  before parts keeps the look its entities stored then (the busiest
  material, perhaps without maps) on the first part until its maps are
  set, or it is given another mesh and then this one again (the same
  file given again keeps the look it has). An animated one
  has a posed copy per part (`AnimationState::Animated::part_copies`,
  shared between characters part by part), all given the one pose and
  drawn once all are ready; everything else about a character (its
  skeleton, capsules, hair's scalp, ragdoll) still reads the whole mesh,
  which is kept beside the parts (so such a file is clustered twice at
  import, and a character in three parts is three skinned meshes of the
  renderer's count, beside the file's three sources). Parts are simplified apart, but where two meet
  (`geometry::part_seams`: corners at a place another part uses too)
  both keep every corner at every level of detail, locked as terrain
  tiles' edges are, so they never crack apart; a long seam therefore
  holds its triangles far away, and a file whose materials are woven
  through each other (a checkerboard) hardly thins at all: the import
  warns of any part of 4096 triangles or more with a quarter of its
  corners on seams. A character in parts uploads a copy of every part
  in the frame it starts animating (all or none), which then counts
  against the frame's budget of copies for the next. Scatter items and the pieces of scattered kits
  draw the whole mesh with one look (a scattered piece that took the
  first part's maps from the file draws them only where the whole look
  keeps them), as does a file with more than
  thirty-two materials: for those `MeshLibrary` keeps the one with the
  most triangles as the file's look (none if the default has more), with
  its maps only when it covers at least three quarters of the triangles. Images inside the file are named
  `"<mesh path>#image<N>"` and never copied out: texture workers read
  them through `geometry::read_gltf_image`, and the cache keys them by the
  glTF file's size and time (and a .gltf's buffer files'), so worlds stay
  portable. A metallic-roughness map that is left out makes the material
  a non-metal (glTF's metallic factor defaults to 1). An entity or scatter
  item given the mesh takes it under the look fields given (also when its
  mesh changes). Not read yet: other uv sets (dropped with a warning),
  texture transforms, alpha, emissive maps, WebP/KTX2 images.
- **Streaming (N1 part 4, `src/streaming.h`).** Cluster metadata (clusters,
  groups, LOD tree) stays on the GPU for every mesh, but the geometry
  (vertices, triangles) lives group by group in one fixed GPU pool
  (`RendererDesc::geometry_pool_bytes`, 256 MiB by default). A per-mesh
  residency table says where each group is, or that it is not loaded.
  Culling treats a missing group as precise enough, so the coarser clusters
  made from it draw instead, and asks for it; it also marks the loaded groups
  it used. The CPU loads what was asked for within a per-frame budget,
  parents before children (so the cut stays whole), and makes room by
  evicting the least recently used groups that have no loaded children. The
  coarsest level of every mesh loads first (within the same budget, meshes
  in the order added, except that a mesh the pool cannot hold yet does not
  block the rest; detail waits while any of it waits) and is never evicted;
  a mesh draws once all of it is in. Geometry comes from a CPU
  copy for now; world streaming (cells, from disk) will feed the same path.
- **Kits and shared materials (N1 part 5).** A kit is a named group of
  pieces (meshes, shapes, decals) kept in the scene; kit entities place it
  any number of times, and changing the kit changes every placement. The
  editor expands placements into instances each frame and gives equal
  materials one entry in a per-frame material table, which instances
  reference by index. An instance is 64 bytes (its 3x4 matrix, mesh,
  material and largest scale; the normal matrix is worked out in the
  shader). Draw calls do not grow with instances, meshes or materials:
  everything goes through the same raster and shading passes.
- **Decals (N1 part 5, `src/decals.h`, `shaders/decals.slang`).** A decal
  is a box that stamps a material onto whatever lies inside it, from its
  local +Y. The CPU projects each box to the screen and lists it in every
  16-pixel tile it covers; the shading pass tests only its tile's decals,
  in order, and blends their colour, roughness, metallic and emissive over
  the surface before lighting. Masks are shapes for now (disc, rectangle,
  ring, seeded splat and cracks), anti-aliased to the pixel's footprint;
  image stamps arrive with textures. Surfaces facing away from the stamp
  take none of it, and the box's top and bottom fade out. A `wet` decal
  (water plan W5f) wets every surface inside its box whichever way it
  faces, as rain does: darker where it is porous, glossier, its top edge
  (the waterline) soft. A disc, rectangle or splat with a `depth` (roads
  piece 4; metres, carried in the shape word's high 16 bits as whole
  centimetres) is a hole seen into by parallax: from the pixel's point on
  the surface, the view ray is stepped through the hole's height profile,
  its shape's distance inside over `softness` (small: a pothole's steep
  walls; large: a crater's bowl; never under a pixel, so the lip stays
  smooth), eased. The ray is followed to the floor's depth or to where it
  leaves the stamp, whichever is nearer, so a pothole seen low across a
  road still shows its far wall; one step a pixel of that run on screen,
  2 to 12 of them, then 4 halvings; where the whole run is under a pixel
  (a far or shallow hole) there is no parallax, only the lip's darkening
  and bent normal. Where the ray meets the
  walls or floor the decal's colour shows, darker deeper (down to 35%, as
  a hole's floor sees little sky), and the surface's own normal (its
  slope and normal map kept) is bent by the profile's slope there, so the
  sun lights its far wall and leaves its near one dark. A mirror's view
  marches along the mirror's ray. Only the pixel's shading changes: the
  surface's outline, its shadows, what stands on it and the voxel world
  do not (nothing falls in), the floor is not shadowed by its walls, and
  the steps can miss a splat rim lobe thinner than a step. Its cost is up
  to 20 shape lookups a pixel (the stamp's own edge, 12 steps, 4
  halvings, the landing and 2 for the slope), only on pixels inside a hole stamp seen from
  above; a splat's rim phase is taken once per decal.
- **Local lights (lights part L2a, `src/lights.h`, `shaders/lights.slang`).**
  `FrameInput::lights` takes lamps: points, and spots shining down a cone
  (inner and outer half angles, a smooth edge between). Light at distance
  d is colour x intensity / d^2 in the sun's relative units, eased to
  nothing at `range` by a windowed falloff (`(1 - (d/range)^4)^2`), with
  the source's radius added to d^2 so close surfaces never flare, and its
  highlights widened by that radius (Karis 2013). Rects (`LightKind::rect`:
  a window, a TV, a softbox) are panels `width` x `height` facing
  `direction`, `intensity` straight out of the face (so seen from far they
  light as a point light of it, Lambert: none behind); surfaces are lit by
  the whole face with linearly transformed cosines (Heitz et al. 2016):
  the four corners carried into the space where the GGX lobe is a cosine
  and integrated edge by edge in closed form, the horizon clipped by
  Hill's sphere fit, the lobe's transform and Fresnel split from the LTC
  table (`src/ltc.h`, 64 x 64, three.js's copy of the fits, MIT; 128 KiB
  after the BRDF table in the same buffer). Diffuse uses the same
  integral with no transform. A rect's shadow is a point light's cube
  from its middle; hair, water, particles, fog and the voxel light take it
  as a point with a Lambert lobe (`light_cone`). Like
  decals, they are binned on the CPU each frame (never late): the view is
  cut into 16 x 9 screen tiles by 24 depth slices spaced evenly in log
  depth from 0.5 m to 4096 m, each light's bounding sphere (a spot's is
  the sphere round its cone) lists it in the clusters it may touch,
  nearest lights first, at most 4096 lights a frame and 256 a cluster
  (`RenderStats::light_overflow`: the furthest were left out). Far
  lamps are merged first (lights part L5, a lamp LOD found by the night
  gate: a far town's thousand lamps fell in a few clusters, over their 256,
  and each pixel there would walk 256 lights): a lamp past 256 m whose
  sphere's radius is at most half a cell about a 32nd of its distance across
  (a power of two metres: 8 m at 256 m, 32 m at 1 to 2 km) is summed with
  the others in its cell into one point light at their power-weighted
  centre, reaching as far as they all do, its source as wide as they are
  spread, as bright as to light the ground 1.5 m under them as much as
  they all did (a spot as the point light sending as much light down its
  cone, its soft edge counted as shading counts it); a cell
  of one lamp keeps it as it is. Far lamps are grouped by distance alone,
  in view or not, and the group then tested for view, so turning the view
  never changes a group (only crossing a cell size's distance does).
  A merged group whose lamps are packed together (none further from their
  middle than 0.15 of the smallest's range: a chandelier's bulbs, a rack
  of candles), large enough to see (its reach at least a 128th of its
  distance) and with a lamp that casts shadows casts one shadow from its
  middle (shadows part 2). The group's light is then put at the plain mean
  of its lamps' places, not their power-weighted centre, so a flickering
  flame moves neither the light nor its shadow and nothing is drawn again
  for it; its id is made of its lamps' smallest shadow id, so its tiles are
  kept while that lamp is in the group, however far the camera goes;
  nothing nearer the middle than its lamps casts (their fittings: and so a
  wall they hang right on may not, as before when they cast nothing). At
  256 m the group goes from each casting lamp's own shadow to the one
  (both kept, so going back and forth draws nothing again). A group
  spread wider casts none, as a shadow from the wrong place is worse: a
  casting lamp sharing its cell with another further off than that (past
  1 km for the gate's lanterns and street lights, 512 m for its 6 m
  window lamps) loses its shadow even when fewer than 128 nearer ones
  cast; one alone in its cell keeps it. The voxel world's lamps (below) are never merged here.
  `RenderStats::light_lamps` counts the lamps the shaded lights stand
  for, `lights_merged` the merged ones. Shading
  finds its pixel's cluster and lights the surface with each light listed
  there, GGX and Lambert as for the sun. Lit views only, not the far
  field (which takes them from the voxel world instead, below);
  `RenderSettings::local_lights` turns them off. Lights without a shadow
  id light through walls.
  Lamps hidden behind walls (lights part L6, `src/light_occlusion.h`,
  found by `tools/skyscraper_cull_probe.py`: from a 40-storey tower's
  corridor 164 lamps were shaded where one storey has 15, and past the
  128 that cast the rest lit through walls and slabs). After the
  frame's last HZB build its levels from the first at most 128 texels
  across (43 KiB at 1600 x 900) are copied to a readback ring with the
  camera that drew them; binning takes the newest the GPU has finished
  (`k_frames_in_flight` old, at most 8) and leaves out a light, or a
  merged group, whose bounding sphere lay wholly behind what that frame
  drew, tested as the GPU's `occluded` does (the sphere's rectangle,
  2 x 2 texels at its level, its nearest point farther than the
  farthest depth there). Every surface the light reaches is inside the
  sphere, and the air it lights in front of the wall is not in it, so
  such a light lights no pixel that shows: it is not shaded, listed or
  given shadow tiles (its tiles stay kept by id). The copy's age is
  allowed for: the sphere is widened by how far the camera has gone
  since and 0.25 m, and, when hidden so, again by the parallax of what
  hid it (the camera's way times the sphere's distance over the
  farthest drawn there: round a wall's edge near the eye a moving
  camera hides nothing); a sphere not wholly inside that frame's view,
  or reaching its near plane, is never hidden; a camera gone over 4 m
  tests nothing. Left: what moves in front of a lamp with the camera
  still (a door opening) shows it a copy's age late, on the pixels the
  move uncovered. A hidden lamp that casts keeps its shadow tiles
  (`LocalShadows::plan`'s `hidden`: given up after those of lamps out
  of view, before any wanted one's, and not forgotten while hidden), so
  coming into sight it is shadowed at once rather than lit through its
  walls until its faces are drawn again. Glass, water, hair and particles are drawn after and
  in front of the HZB, so a lamp behind a window is never hidden by
  it. Mirrors' bins and the voxel world's lamps (bounce light) are not
  tested. `RenderSettings::light_occlusion` (default on; with GPU and
  occlusion culling, the lit view); `RenderStats::lights_hidden`.
  Lamps' lit boxes (lights part L7, `LocalShadows::bound`,
  `shaders/lamp_bounds.slang`): a lamp's sphere crosses the walls and
  slabs of the room it is in (the tower's 9 m office lamps reached two
  storeys up and down and into the next rooms), so L6 hid few of them
  inside. Each lamp shadow face drawn is measured on the GPU (one group
  a face): the box of all points its taps could call lit (each texel's
  ray out to what it holds there, `* 1.0005`, or the range where it holds
  nothing, over the texel and its neighbours, as `light_shadow` reads
  them bilinearly), read back through a ring like L6's. Once all of a
  lamp's faces are read, drawn from where it is now, it has a lit box
  (the faces' boxes, each a texel and a half wider at its far end, 5 cm
  more, and round the lamp to its shadow's near distance; within its
  sphere): no point outside it is lit. Binning then places it by that
  box, tests it for view and hides it by it (`light_hidden_box`, the box
  in the snapshot's view, widened as the sphere is), and shading is told
  it (`gpu::Light::boxed`, `light_boxed_in`: resolve, water and the
  extras light nothing outside it), so a lamp without its shadow this
  frame (past the 128, no room, a face not drawn yet) no longer leaks
  through the walls round its room either. Casters changed near it (the
  sun pages' changed boxes, posed skins, plants to parts: gathered
  before binning every frame, `note_changes`, sway margin in) grow the
  box by all they may have shadowed (from the lamp through their
  corners out to its reach; all its reach when it is in or beside them),
  marked with the faces that see them, until those are drawn and read
  again after the change; a reading arriving late gets the changes
  logged since its plan (8 plans kept). All changed, the casters'
  cut-outs changed, sun shadows off (nothing tracks changes) or lit
  boxes off: every box dropped and the readings already on their way
  refused; the lamp moved, turned or changed: no box until drawn again.
  Boxes are kept by shadow id after a lamp gives its tiles up (forgotten
  after 3,600 frames unasked), so lamps hidden in their rooms stay
  hidden; far lamp groups' are not kept. Mirrors bin by them too. Off
  with `light_occlusion` (turned back on, the faces of every lamp still
  holding tiles are drawn again, a few a frame, for readings to come).
  Fog's lamp glow and hair are not clipped (fog takes the lamp's nearest
  point on the ray, hair its middle).
  Lamps without a tile are measured too (`LocalShadows::measure`): a
  lamp casting no shadows (the editor gives it its id as a room id,
  `LocalLight::room_id`, so its light keeps to its room; unshadowed
  within) and a casting one with none to be had (past the 128, no room).
  After the plan, those binned whose box is unknown, or grown by changes
  (only the faces that see them), have those faces drawn on small tiles
  of their own past the shadow tiles (24 a frame, whole lamps, nearest
  first; 1.5 MiB more atlas; a lamp casting none from 30 cm out, its
  own shade left out), measured and read as the rest, and shade
  nothing. A lamp is not measured again before its reading is due (8
  plans), and one that moved meanwhile waits twice as long each time (to
  256: a swinging lantern's box never fits). The tower's dark room beside
  lit ones: lamps without shadows lit it as much as ten times its own
  floor at night (0.0077 against 0.0009, the eye held).
  A lit box is hidden texel by texel (the tower's PC run: the boxes were
  known, 100 to 140 binned by them, yet 0 to 4 hidden; a room's box over
  the ceiling is nearer than the ceiling's far end, so one nearest point
  against the farthest drawn over its whole rectangle never hid it). From
  the finest level spanning it in 2 x 2, each texel's pyramid from half
  the near plane out to its farthest drawn is tried against the box (the
  pyramid's six faces, then the box's three axes); a texel it misses
  hides its part, one it meets is tried finer, and meeting one of the
  finest copied shows the lamp. Boxed lamps are tried nearest first, at
  most 4,096 texels a box and 40,000 a binning (under a millisecond);
  past them shown, counted as `lamp_boxes.untried`. The copied levels
  start at most 256 across (was 128: 256 x 128 at 1440p, whose pyramid
  is 2048 x 1024): near the horizon a coarse texel over the ceiling
  reaches higher above it than the slab is thick. When the view now looks
  nowhere that frame's did not, with no nearer near plane
  (`light_view_within`), the box's part off that frame's view, or behind
  its eye (the room above or below spans the camera), is off this view
  too and is cut away (behind the eye: the box round its part ahead).
  The box is widened 2 cm (it is measured). The camera moved since the
  copy: a ray from it to the box crosses the surface drawn round its way
  wherever that runs on unbroken, but may slip past an edge (a door's
  jamb before the room beyond, the sky past a roof). So round each texel,
  as far as the nearest there swings (gone over its distance; the
  nearest of the first level's texels under each, a second pyramid made
  on the CPU, `DepthSnapshot::nearest`), on the level where that is one
  texel either way: the farthest there past twice the nearest is an edge
  and the texel is unsure (tried finer, or shown). With the reading's own
  margin a 30 cm slab leaves about 12 cm over the ceiling: the rooms over
  and under are hidden standing and walking (3.5 and 7 cm since the
  copy), not running (10 cm: shown, never wrong, only not saved).
  In the world (lights part L2b), any entity can carry a `world::Lamp`
  (saved with it, only when set; kept while off) and so can a kit piece,
  lighting every placement. The editor's scene frame turns each into a
  render light where its entity or piece is drawn (the offset scaled and
  turned with it, a spot down its -Y), kept per cell beside its decals and
  moved in place with swinging lanterns, walkers and physics poses; hidden
  entities give none, a kit placement may carry its own beside its
  pieces', and a breakable kit's loose piece keeps its lamp lit where it
  lies. Scatter items carry none.
  Shadows (lights part L3, `src/local_shadows.h`): a light with a
  `shadow_id` (a lamp with `shadows` on; the editor hashes its entity and
  which of its lamps, so the id stays the same frame to frame) casts them
  from depth tiles of 256 x 256 in one atlas buffer
  (`RendererDesc::local_shadow_tiles`, 192 by default: 48 MiB), a spot one
  tile, a point light six (a cube round it, each face a little over 90
  degrees so filtering at its edge stays inside it). A light far enough
  from the camera (shadows part 2) takes tiles of 128 x 128, a quarter the
  room (the atlas is handed out in quarter tiles, large ones from its
  bottom and small ones from its top so the small do not split the room
  the large need; `gpu::LightShadow::size`). Far enough is where a texel
  of a small tile, on what the light shows half its range away, covers no
  more than `RenderSettings::local_shadow_small_texels` pixels of the view
  (1: about 7.5 of a point light's ranges away at 1080 lines and 60
  degrees, 4.3 at 90 degrees, twice as far at 2160 lines or with a wide
  spot; 0: never): about a pixel there, up to twice that at the edge of
  its reach, and the texel and a half shading stands off the surface is
  twice a large tile's, so it is the look a large tile has at half the
  distance, not finer. A light changes size a quarter either side of that
  line, not at it, and is shaded from the tiles it had until every face is
  drawn at the new size (it holds both meanwhile). When the lights that
  cast want more than the atlas holds, the furthest take small tiles so
  more have a shadow, but the nearest (up to a quarter of the atlas: 8
  point lights) keep large ones; what then does not fit goes without, the
  furthest first: a nearer light with no room takes the tiles of lights
  not wanted this frame, then of the furthest wanted ones (which are
  unshadowed until drawn again, if they find room). So the default 48 MiB
  holds 8 near point lights and 96 far ones, or 128 far ones, where it
  held 32 (`RenderStats::local_shadow_small` and `local_shadow_no_room`
  count the lights on small tiles and those left without). Depth is near /
  distance along the face's axis, larger nearer, written by the sun's
  shadow raster pipelines (`RasterPush::local_size` switches them to a
  tile, `InterlockedMax`). A light's faces drawn in a frame share one GPU
  culling (the box round its reach, open at the top; a lone face its own
  four sides and its reach: a face's planes are its four sides and a far
  plane at the light's range, not a near one, as the sides keep to what
  is in front and the projection clips what is nearer than `near`), each
  face rasterising what that found into its tile (the mesh shaders drop
  the clusters outside the face): the culling is a chain of small dependent dispatches and was
  most of the cost (the night gate's street: 24 faces each culling the
  whole world to the horizon, 2.6 ms on an RTX 5090).
  Tiles are kept by id frame to frame: a face is drawn again only when its
  light changes (cone, near: unshadowed until drawn; range alone: what was
  drawn stands in), moves (the
  faces drawn from within 1% of its range, or 1 cm, keep shading
  meanwhile, so a swinging lantern over the budget keeps a shadow), or a
  caster near it comes, goes or moves (the sun pages' changed boxes and
  posed skinned meshes', tested against every kept light, in view or not,
  and only the faces that see the box: a sign swinging beside a lantern
  redraws the one face looking at it; the old depths stand in). At most
  `RenderSettings::local_shadow_faces_per_frame` faces (24) are drawn a
  frame, for at most 128 lights: faces with nothing to shade with first,
  then those whose old depths stand in, each drawn longest ago first (a
  large tile's wait counted twice: when there are more than the budget, a
  near light's faces come round twice as often as a far one's), so
  lights changing every frame share the budget and all their faces come
  round; lights not wanted
  for 600 frames give their tiles back, and when tiles run out the oldest
  not wanted this frame give theirs. Shading picks the face (a point
  light's by its major axis), moves the point off the surface by a texel
  and a half along the surface normal and filters four taps bilinearly.
  They go with sun shadows (lit views, GPU culling). No contact shadows
  for local lights yet, and foliage swaying in the wind casts the pose
  it had when the face was last drawn (faces are not redrawn for swaying
  alone; a caster's changed box is grown by 2 m for what sways when
  picking the faces that see it).
  In the voxel world (lights part L4, `src/voxel_lamps.h`): each voxel
  has a lamp word beside its light word (a second buffer the size of the
  light pool, 128 MiB for 32768 bricks, made with it). When a
  brick is lit (`voxel_light.slang`), the CPU lists the lamps whose sphere
  touches it (a 32 m grid; at most 8, the brightest there first; a brick
  of 2 m voxels or more with more lamps takes those in each eighth of it
  merged into one, summed at their centre, so a far town lights it
  whole) and each
  filled voxel adds each one's light, over pi as light words hold it,
  with a march through the voxel world towards it for its shadow (the
  lamp's own fitting, within a couple of voxels of it, left out). Coarse
  voxels, far bigger than a lamp's reach, take its light over the voxel
  (the reach from its nearest point, at least half a voxel away, the
  normal wrapped as the lamp gets inside it, a voxel its reach only
  grazes taking as much less), so a town's lamps light the
  coarse ground kilometres off. The lamp word is what a voxel sends on:
  bounce (cones), voxel reflections, the voxel view and the far field
  (distant towns glow at night), never what pixels beside it take as
  indirect light (the lamps light those themselves). Lamp light changes
  reach the voxels as bricks are lit again in turn.
- **Anti-aliasing (N1 part 6, `src/smaa.h`, `shaders/smaa.slang`).** No
  temporal anti-aliasing: nothing uses earlier frames, so the image is as
  sharp moving as standing still. Edges: SMAA 1x (High preset, no diagonal
  search) runs after shading in three full-screen passes (edges from luma,
  blend weights from SMAA's area and search tables, then the blend into the
  target); `RenderStats::post_draws` counts them. It is skipped in debug
  views. Shading's image is finished (screen reflections, then exposure,
  bloom and tone mapping in `post.slang`) into its own sRGB image first. Specular: in the
  shading pass, the change in normal across each 2x2 pixel quad (same
  instance only) widens the GGX roughness (Kaplanyan-Hoffman style, capped),
  so highlights on tight curves stay stable instead of flickering.
- **Supersampling (optional).** What still shimmers in a far forest as
  the camera moves, with growing on, is every edge: a pixel looks at the
  scene at one point, so an edge that slides a fifth of a pixel flips one
  pixel in five outright (measured on the valley at 0.25 m a frame: some
  3% of the far forest's pixels changed by more than 30 of 255 each frame,
  the same with shadows, wind, LOD changes and growing each switched off,
  and none with the camera still). SMAA smooths a finished frame and
  cannot hold such an edge steady, and no frames are blended (rule 2).
  `RenderSettings::supersampling` (1 to 2; 1, off, as it comes) draws the
  whole frame that many times the target's size each way and averages it
  down at the end (`shrink.slang`: a box over the texels each target
  pixel covers, by the share covered, in linear light), so a pixel is the
  mean of several looks (four at 2; up to nine unevenly weighted texels
  at scales between) and an edge crossing it changes it in steps (half
  the pixel at a time at 2, up to two thirds at 1.5): less shimmer, not
  none, and not yet measured on the valley. It costs GPU time with the
  pixels drawn (four times at 2), so it is an extra for cards with room,
  not the answer for most: that is multisampling, below.
  What goes by pixels on screen stays by the target's (`Frame::grow.z`,
  `shown_pixels`, the frame's pixels down one of the target's): the LOD
  error, hair's strands, the sun's shadow level for the scene, water and
  particles, the caps on ambient occlusion's, contact shadows' and
  skin light's reach, and how thin rain and snow are drawn. A shadow's own LOD is by its texels as before.
  Texture detail and growing follow the larger frame, and bloom's six
  halvings start from it, so its glow is narrower on screen (left open).
  The view keeps the target's shape (the two sides round apart). A
  side that would pass 16384 holds both sides to the most that fits.
  Where the larger frame cannot be made (no memory) the frame is drawn at
  the target's size, and no larger frame as big is tried until the
  setting changes.
- **Multisampling.** The answer to that shimmer for every card
  (`RenderSettings::multisampling`, on as it comes): the visibility buffer
  and depth are drawn with four samples a pixel, or eight (`TextureDesc::samples`,
  the raster pipelines' four-sample twins; the pixel shader still runs
  once a pixel and writes two ids), and only the pixels an edge crosses
  are shaded more than once.
  `samples.slang` sorts each pixel's samples into surfaces: samples are
  of one surface when they show the same triangle, or the same instance
  at depths that run on (a sample's depth within half a percent of where
  the other's slope across the screen puts it, so ground at a low angle
  is one surface; without this a mesh's inner triangle edges would make
  every pixel of a dense mesh an edge). The surface with the most
  samples is the pixel's own: its triangle and the mean of its samples'
  depths go to the one-sample visibility buffer and depth that every
  later pass reads, so ambient occlusion, contact shadows, water,
  particles, hair and the screen's reflections work as before, on the
  pixel's main surface. The other surfaces, the ones with
  the most samples first, go into a word a pixel (`m_sample_groups`),
  and `resolve.slang` shades each of them once more, along one of its
  samples, and mixes them all as their samples stand to each other
  (`multisampling_surfaces`, 2 to 4, says how many of a pixel's surfaces
  are listed and shaded, its own with them: 3 as it comes, so a third
  surface, the inside of a far crown mostly, is shaded too and a fourth
  left out; in one loop over the pixel's surfaces so that the shading
  is in the shader once), each lit one weighed by 1 over 1 + its exposed brightness so
  that one bright sample does not leave the edge jagged (giving way to
  the plain mean where something is many times white, a lamp, so that
  bloom gets a small bright thing's whole light wherever it sits in the
  pixel); where part of the pixel is the plain background or a debug
  colour, the lit part is exposed and tone mapped there. A pixel's
  other surfaces take the screen's one-a-pixel images (ambient
  occlusion, contact shadows, characters' occlusion) only where they
  lie right by the own surface (a crease), trace no voxel
  reflection cone and ask for no texture detail, and look their sun
  shadow up without the soft edge; one that is the own surface going on
  (right by it, facing as it does and in its plane to three pixels: the
  seam of two ground meshes or two pieces of one floor, not a step or a
  crate's top over the floor; never hair) takes the own surface's shadow for its own
  (`SunLent`), or a soft shadow crossing the seam showed it as a line
  one pixel thin; the ground behind an edge gets
  its layers from `terrain.slang`, which fills the pixel's texel for it
  when the pixel's own surface is not ground. Cut-out materials keep a
  share of the samples by how far their alpha is over the cutoff against
  how fast it changes across the pixel (`ps_cut_samples`; which samples,
  by the triangle's place in its cluster), so a leaf's edge inside its card is smoothed like
  the card's own. The depth pyramid takes the farthest of every sample.
  Leaves made as triangles of their own (a two-sided material with
  `canopy`: "Trees made from rules") are sorted apart, for by the rule
  above each leaf is a surface and a crown's every pixel an edge of
  three (and hair on cards with them, layer on layer of cut-out cards:
  "Hair on cards"): samples of one such instance within 2% in depth of its first
  are one surface (shown by the triangle most of them see, at its
  depth), a pixel whose own surface is a leaf lists one other at
  most, and one whose own surface is no leaf lists one leaf among its
  others at most. `resolve.slang` shades such a leaf cheaply as well: its shadow
  is looked up once, on its side towards the sun (its lit face, or
  where it faces away the sun through it, by the leaf's own face and
  not the crown's bent normal), without the soft edge; and the pixel's
  other leaves take the own leaf's bounce light, wherever they are (an
  edge's share). A crown as one closed mesh with `canopy` is shaded
  as before, soft shadows and all. (Under a wood at 4K on the
  owner's machine the first try shaded for 28 ms: three shadings a
  pixel, each with two soft shadow lookups and a bounce lookup.)
  Limits, left open: creases and inner edges of one instance, and
  water's, particles' and hair's own edges, are left to SMAA; what is
  behind an edge is shaded without the passes that come after shading,
  so a thing standing in front of water has a pixel's rim of the dry bed
  mixed in (likewise smoke or hair behind an edge is missing from that
  share); ground behind a ground edge (a crest against a farther slope)
  is shaded with the crest's layers, since there is one terrain texel a
  pixel (more often with three or four surfaces shaded: two grounds
  behind one crown's edge); skin on an edge pixel keeps its light where it lands (not
  spread); a mirror-like surface behind an edge shows the sky's and the
  ground's colours in that share, not its reflection (no voxel cone, no
  screen reflection there), a pixel's rim round things standing on a
  polished floor; sky seen through gaps in a crown takes the clouds as the
  half-size cloud image has them for the crown's pixel.
  Eight samples (`multisampling_samples` 8; 4 as it comes): the same
  with eight-sample twins of the raster pipelines, of the sorting pass
  and of the cut-out's coverage (shares in eighths; each made for its
  count, so four samples cost what they did), and the depth pyramid's
  start told the count. An edge then fades in by eighths: with four, a trunk a pixel
  wide against bright ground still changed by a quarter of their
  difference from one frame to the next, which showed (the owner's
  probes, 2026-11-27). The word a pixel is the same for both
  (`sample_groups.slang`): four bits for the own surface's samples, six
  for each other surface listed.
  Memory: 48 bytes a pixel for the four-sample targets and 4 for the
  word (108 MB at 1920 x 1080, 192 MB at 2560 x 1440), 96 and 4 with
  eight (207 MB and 369 MB); times the square of supersampling. Where
  eight cannot be made the frame is drawn with four, and where four
  cannot, without multisampling. Cost, measured on an RTX 5090 at
  2560 x 1440 on the valley's far tree line (the owner's probes,
  2026-11-27; not on a mainstream card): 2.55 ms a frame without, 3.30
  with four samples and two surfaces (shading 1.58 to 2.18, the raster
  passes 0.08 to 0.13, the sorting pass 0.05), 3.56 with three surfaces,
  3.76 with four. The other surfaces' shading has no reflection cone,
  but all else: shadows, bounce light, lamps, fog, and the far field's
  march for sky and far samples. The probe of 2026-11-28
  (the same card, size and place): 2.53 without; four samples 3.27 with
  two surfaces and 3.65 with three; eight samples 3.62 with two, 3.89
  with three, 4.08 with four. In its pictures, of the far tree line's
  pixels, those whose brightness jumps by more than 60 of 255 from
  frame to frame as the camera moves: 2.69% without, 0.93% with four
  samples and two surfaces, 0.52% with three, 0.70% with eight and two,
  0.42% with eight and three, 0.37% with eight and four (eight halves
  an edge's step; fewer pixels cross the mark, not half as many). So
  the defaults: four samples and three surfaces, 1.1 ms over none on
  that card: a third surface took more flicker away than four more
  samples, for the same time there and half the memory. On a mainstream
  card (RTX 3060 class) none of this is measured: a third surface is
  all shading, eight samples mostly raster and memory, so the balance
  may differ there. A known gap in the frame budget below, which has no
  line for it yet.
- **Growing (nothing thinner than a pixel).** A trunk, railing or mast
  thinner than a pixel covers a pixel's centre in one frame and falls
  between two in the next, so far forests blinked as the camera moved, and
  their shadows with them (seen on the valley's 0.35 m trunks past some
  400 m); with no frames blended (rule 2) nothing hid it, and SMAA cannot
  bring back what was never drawn. So every mesh vertex is drawn a little
  further out across the screen: `RenderSettings::grow_pixels` (0.5; 0
  turns it off) pixels in the view, the same share of a texel in each
  level of the sun's shadow pages, nothing in a lamp's shadows. The
  thinnest thing is then a pixel (a texel) wide and is on one in every
  frame; a far thing is about a pixel fatter on screen for it (up to two
  at the sharpest edges, or where an instance is scaled unevenly: the way
  is turned as a normal is, so the thinnest axis never grows less).
  - *By how much* is the vertex's own (`common.slang`'s `grow_by`):
    `Frame::grow.x` metres (a shadow level's half texel) plus `grow.y`
    for each metre it is in front of the eye (half a pixel there; less
    than nothing behind it, so the amount is linear across a triangle
    that crosses the eye's plane). Two vertices at one place so move
    alike whatever they belong to: the parts of a mesh, two pieces laid
    edge to edge.
  - *Which way* is the mesh's (`geometry::grow_directions`, made by
    `build_clusters` into `ClusterMesh::grow`, the vertex's last 4
    bytes): the direction midway between the normals of every vertex at
    its place, as far as moves each of their faces out by one (a cube's
    corner: its diagonal, by root three; at most 2), so faces that meet
    at a hard edge stay joined, at every level of detail, and normals
    that cancel (a leaf card's two faces) do not grow. A mesh drawn in
    parts (one a material, or a baked figure's) counts the whole mesh's
    normals at each place (`geometry::Growing::with`), so a hard edge
    between two parts does not open. Places are compared bit for bit.
  - *Only the place on the screen moves* (`raster.slang`'s
    `clip_position`, after the wind): clip x and y are the grown
    point's, depth and w the vertex's own. The move is linear in the
    place, so a flat face's every point moves by its own depth's half
    pixel, however large the face and wherever its corners are (behind
    the eye too): a floor is drawn where it was but for a pixel and does
    not rise under what stands on it, and a grown thing is no nearer the
    eye. Shading finds its triangle where it is, and `on_triangle` keeps
    the half pixel round it on it. In the sun's pages a level's half
    texel does not depend on the camera, so cached pages stay right.
    Culling's spheres are wider by the furthest a vertex in them is drawn
    from its place (`grow_reach`, `cull.slang`), a caster dirties the
    shadow pages up to `ShadowPages::k_grown_texels` past its box, and
    changing the setting draws the sun's pages again.
  - Skinned meshes do not grow (their normals turn with the pose; a
    crowd's baked figures, rigid meshes, do, so a far figure's limbs hold
    a pixel), nor does the ground (`geometry::Growing{false}`: nothing
    thin, and what lies just over a slope must not sink into it).
  - Known limits: a face the sun grazes, slid half a texel across the
    light at its own depth, is in effect that much (times the square of
    the sine of its angle to the sun) nearer the sun, which uses up a
    third of the 1.5 texels shading stands off a surface by: by reckoning
    its own shadow could first show on a face within some 6 degrees of
    edge-on to the sun (3 before; not seen, not measured); a vertex part
    way along another triangle's edge (a T) moves by its own half pixel
    and the edge by its ends', which can part them by under a pixel; a far
    trunk is drawn a pixel wide in full colour where
    a fifth of a pixel of it would have tinted the ground behind, so far
    woods read a little darker under the crowns; gaps under two pixels
    between thin things (a far railing's) close or blink in their turn; a
    thing just over a pixel wide still steps between one pixel and two as
    it moves; a thin shadow changes width where shading changes shadow
    level; two separate single-sheet pieces meeting at an outside corner
    each grow their own way and leave a notch under a pixel there (closed
    pieces overlap instead, and sheets in one plane move alike); a
    plank's middle axis grows less than its
    thinnest under uneven scale; cut-out cards (leaves) move along their
    normal and are not widened.
- **CPU path.** `gpu_culling = false` chooses the cut on the CPU (frustum
  only) and feeds the same raster and shading passes; tests use it for
  exact counts.

### Trees made from rules

`geometry::make_tree(kind, seed)` (`tree.h`) makes a whole tree as
triangles: the trunk, limbs, branches and twigs as tapering tubes (the
`wood` mesh) and every leaf as four triangles of its own (the `leaves`
mesh). There are no cards cut out by a texture's alpha, because those
shimmer without temporal anti-aliasing. A broadleaf is about 12 m and
some 200,000 triangles (most of them leaves), a conifer about 16 m
and some 225,000 to 235,000. The same kind and seed give the same tree on every machine.

- **Far levels of leaves.** A mesh of separate leaves has nothing to
  collapse as a surface, so its far levels would keep every leaf or go
  bald. `build_piece_clusters(mesh, piece_triangles)` instead merges
  the leaves two by two, nearest together, each pair into one leaf at
  their middle with the area of both, so a crown keeps its cover in
  half the triangles a level. The wood goes through `build_clusters`
  as any mesh does.
- **Names.** The editor's `MeshLibrary` loads a tree by name, as it
  does a file: `@tree/<broadleaf|conifer>/<seed>/<wood|leaves>`
  (`MeshLibrary::k_tree_prefix`). The wood comes with a bark look, the
  leaves with a two-sided, translucent look marked `canopy` and
  `flutter`, so wind moves them and the voxel world takes them as
  leafy. A name that does not fit is refused with the format in the
  error. A kit's pieces name the two meshes, so a scatter layer plants
  such trees as it does any kit.
- **From afar.** A crown of leaves made as triangles shades itself,
  leaf over leaf with dark between; one voxel of it, or a far tile's
  lit top, does not. So where such a material (two-sided, with
  `canopy`) stands in as voxels, and where a kit with such a piece is
  a far tile, the colour is `render::leaves_from_afar` of the leaves'
  own: darker and deeper, by what the trees drawn measured beside
  their tiles. In a kit's far colour the pieces that are not leaves
  count a tenth (a wood of such trees is not half bark). A crown's
  voxel with such leaves in it is their colour alone, whatever wood's
  triangles are in it too, and one of wood alone takes the colour of
  the leaves in its brick.
- **Looking and timing.** `tools/trees_probe.py` plants a grove of
  five such trees as kits at a spacing given, looks from four places
  (under, at the edge, over, far) and prints the frame's times and the
  GPU's passes for each, with a screenshot.

### Plant assemblies (like Unreal's Nanite assemblies)

A tree made whole stores every leaf once per tree kind and seed. An
**assembly** (`geometry/assembly.h`) stores a plant as a few part meshes
(a trunk, three branchlet variants with their twigs and leaves) and a
list of placements (part, position, rotation, scale) that repeat them,
up to 65,536 placements and 256 parts. A broadleaf stores ~12,000 leaf
triangles but draws ~245,000; a conifer ~500,000.

- **Far mesh.** `assembly_far_mesh` places every part, then simplifies
  wood with meshoptimizer and merges leaves pairwise along a Morton
  curve with the same error measure as `build_piece_clusters`, under
  `far_error` (default 5 cm: parts swap in about 90 m off at 4K). The far
  mesh is a normal cluster mesh: culling, LOD, shadows and the voxel
  world see it like any other.
- **Parts near the camera.** `Renderer::set_assembly(far, parts,
  far_error)` ties placements to the far mesh. Each frame the CPU
  (`pick_assemblies`) takes the drawn plants whose far mesh would show
  its error (more than the LOD threshold in pixels, within
  `assembly_reach`; once in parts, until under 0.8 of it), nearest first
  within the room, and `assembly.slang` writes their parts as instances
  into the generated room of the instance store, ahead of GPU foliage.
  Their far instance gets its not-drawn bit. The view's frustum is left
  out of the choice, so turning round changes nothing; shadows and
  mirrors see the parts, and a plant that changes between parts and far
  mesh dirties the sun pages and lamp tiles under it. The room
  (`RendererDesc::assembly_instances`, 2^18 at most) grows in powers of
  two to the most parts asked for. Stats: `assemblies.{plants, parts,
  wanted}`; past the room the farthest stay far meshes.
- **Far error and scale.** Each part is simplified within `far_error`
  over its largest placement's scale, so centimetre parts placed at
  0.01 or parts placed at 100x stay within it once placed.
- **Files.** `.assembly` text: `assembly 1`, `far_error x`, `part <name>
  <mesh.glb|fbx> [material]`, `place <part> x y z qx qy qz qw sx sy sz`.
  The editor loads `plant.assembly` (or `plant.assembly|material`) and
  `@assembly/<broadleaf|conifer>/<seed>/<wood|leaves>` procedural ones.
  Plants exported from Unreal packs stay on the user's machine.
- **Files' leaves.** A material group whose material's name has the word
  leaf, leaves, foliage, needle(s), frond(s) or petal(s) is drawn as the
  engine's own leaves are: from both sides, with light through it and
  `canopy` 0.5, which makes its samples layers to the shading (a pixel of
  leaf over leaf shaded once or twice, not three times). Without it a
  wood of a pack's maple cost 31 of 47 ms in shading from above at 4K.
  A file can say it itself, whatever its materials are called: a glTF
  material's extras `"giant_leaves": true`, with `"giant_through"` (0 to
  1) as the share of light that comes through. `tools/unreal/
  export_meshes.py` writes both for a material of Unreal's foliage or
  subsurface shading (the pack's subsurface colour against its base
  tint), and the pack's base tint as the glTF base colour factor. The
  editor's `create_kit` with `from_file` then makes a ready kit of such
  an export: a piece for each material the assembly's parts name.
  `tools/unreal/giant_export.py <project>.uproject <content path>` is
  the one command for it: it finds the project's engine, runs the export
  without a window (the project is only read) and prints the `create_kit`
  line for each mesh.
- **Big meshes prepared once**: building a mesh's cluster hierarchy
  takes a few seconds per million triangles, and an exported tree's
  trunk is built three times over (whole, and its two cut pieces), about
  20 seconds in all for a pack's maple. `ClusterCache` (editor/src/
  cluster_cache.h) keeps each hierarchy of 50,000 triangles or more in
  `giant_cache/clusters`, named by a hash of every vertex, index and
  lock, how leaves merge and `geometry::k_cluster_build_version`, so the
  next session reads it back and an export made anew builds anew. A
  file is written beside and renamed, checked by a sum and by its own
  numbers when read (a spoiled one is built again), and the folder holds
  8 GB, the longest unread going first. Change what `build_clusters`
  gives for the same triangles and that version moves on. A part's
  far form (`simplify_part`, through `assembly_far_mesh`'s `simplify`)
  is kept the same way. A choppable tree's two cut trunks are prepared
  on threads of their own (`ClusterCache::prepare`) while the whole
  trunk is on the main one, so a first import takes about one trunk's
  time, not three; a slow import's log line says its seconds step by
  step (file, cut, far mesh, clusters, assembly parts, upload).
- **Files' parts** must sit beside the `.assembly` file or in a folder
  under it (no absolute paths, nothing up out of it).
- **Frame budget.** Importing an assembly builds its far mesh on the
  thread that asks (~1 s for a procedural broadleaf's leaves in a dev
  build): load them while the scene comes in, and use a few seeds per
  kind (each seed is its own meshes). The last tree grown is kept for
  its wood and leaves.
- **Limits.** Parts sway about their own base; the voxel world holds
  only the far mesh; a file's material group draws with its first
  part's look.

## World cells (N3 part 1)

The world is cut into square cells on the ground, 64 m a side
(`world::k_cell_size`, `world::cell_of`); an entity belongs to the cell its
position is in. Work goes by cell, so a change to one entity costs its
cell's work, not the world's:

- **The scene says what changed.** `world::Scene` hands out entities to
  change only through `modify` (reading is `find`, const), and logs the ids
  added, removed and modified; `take_changes` hands the log over. A new,
  copied or assigned scene, `clear`, or a log grown past the scene's size
  says "all". Kits and lighting are not logged (compared instead).
- **The editor keeps the frame by cell** (`editor/src/scene_render.h`).
  Each cell keeps its instances and decals; a frame rebuilds only the
  cells whose entities changed, or that place a kit that changed, and
  copies them into place. A new scene, an imported mesh, or a material
  losing its last user (the table is made again, so it holds only what is
  drawn) rebuild everything. Each cell keeps its place in the instance
  list from frame to frame (N3 part 3b): a cell that goes leaves a hole
  (instances with no mesh, which nothing draws, sent as a cell of its
  own, in pieces of at most 1024, each keeping its place and version
  until a cell takes it, so the renderer looks at it once; joined with
  the holes beside it to find
  room), a new cell takes the first hole it fits or the end (an empty
  cell sits at 0), and a cell that outgrows its place moves, with a
  quarter more room. So cells coming and going (streaming) leave the
  others where they are. When holes no cell has pass half the list (and
  4096), or push the list past `render::k_max_instances` when laying it
  out again would not, and on a new scene, the list is laid out afresh, end to end, by
  z then x (within a cell by id). `FrameInput::cells` covers the list
  end to end: each cell's (and hole's) place, size and version (new on
  every rebuild).
- **The renderer looks only at cells that changed.** The voxel world and
  sun shadows each keep a copy of the instances to find what moved; they
  compare only the cells not exactly as when they last looked (place,
  size and version, `src/cells.h`), so cells joining, leaving or moving
  cost only themselves. Otherwise (no cells, or fewer instances than
  before: the list laid out afresh) they compare everything, as before.
  A cell whose ground alone changed (its terrain or far ground tile mesh,
  rebuilt in place by the editor) says so: `CellRange::prev_version` and
  `changed_first`/`changed_count` name the part that changed, and one
  seen at `prev_version` is compared over that part only, not its
  thousands of scatter instances. Meshes coming and going (tiles stream
  all the time) make the voxel world and shadows look again only at the
  instances of meshes that went or changed bounds, found from a packed
  list of each copy's mesh.
  In the voxel world a big changed cell (512 instances or more) a good
  part of which differs from the copies (4 of 16 spread over it: a
  streamed cell come, or gone to holes) is taken in whole
  (`VoxelScene::Bulk`, `take_bulk`), not looked at one by one: the run
  leaves the grid at once, is copied in chunks under the frame's share
  (the copying shared with the loading screen's spare workers when none
  of them has a build: waiting on them never runs one), and the bricks
  under where it was and where it is are built as two boxes of one
  region. A flight over a dense wood hands thousands of instances on a
  frame, which one look each could not keep up with; a cell placed
  again as it was is still looked at, one by one, and builds nothing.
  `VoxelStats::bulk` counts what waits.
  `RenderStats::cells` and `cells_changed` count them (holes included).
  Each frame's own passes over the instances go by cell too: the
  renderer keeps a look at each cell by its place in the frame
  (`Renderer::CellLook`: the box about its instances' spheres and about
  their places, its meshes with their bounds and its materials, 64 of
  each at most, which material each instance has, and which have no
  mesh), made again only when the cell's version or size changes or one
  of its meshes is made again with other bounds. (At most four of each
  until a block of towers, a dozen materials a cell, had its 300,000
  pieces read one by one every frame.) A cell changed only in part, by
  `CellRange::prev_version` (a ground tile made finer or coarser as the
  camera moves, a piece that moves), has its look made new from what
  changed alone (`Renderer::renew_look`, `RenderStats::cells_renewed`),
  while each stays of the kind it was and within the box of the cell's
  places; else the whole cell is looked over. A cell with glass in it
  past or across the far field's distance goes one by one. A cell whose
  look cannot be used (more than 64 meshes or materials: never; a mesh not ready: until the mesh table changes) is
  remembered as such and looked at one by one, not looked at again each
  frame. A cell wholly within the far field's
  distance whose meshes are all ready and none skinned is drawn whole,
  its instances not looked at one by one; one wholly past it (none of
  its instances always a mesh or moving, its spheres and places all
  finite) asks each instance only whether the voxel world holds it; the rest are looked at
  one by one as before. The shadows' casters, the swaying instances
  (none in a cell past the wind's distance or of materials that do not
  sway), glass and the mesh table then pass over the cells drawn whole
  by their looks, and the sun shadows pass over unchanged casters eight
  at a time. With the scatter's budget full (half a million instances)
  this took the main thread's three passes from about 47, 15 and 8 ms
  to 35, 12 and 4 on the build machine's slow core (measured side by
  side, the null device). `RenderStats::cells_whole` and `cells_past`
  count the cells drawn whole and wholly past. A cell's always-mesh
  instances (its ground tile, most often) are kept apart in its look,
  out of its box, so a cell past the distance whose ground is drawn may
  still be the voxel world's; and such a cell is asked of the voxel world
  once, the bricks under all of its instances together
  (`VoxelScene::holds_all`, `cells_held`), and one by one only when that
  fails. From 650 m up over the forest gate's forest this took
  "render/instances" from about 63 ms to 30 on the build machine's slow
  core (null device; before, every cell held a ground tile and so went
  one by one). A cell across the distance (with the forest's 64 m cells and a far
  field 300 to 600 m off, a ring of about 50 cells and a quarter of
  its trees are) is looked at by square: its look keeps its
  instances' square of a 4 x 4 grid over its places and each square's
  box round its spheres (`CellLook::squares`); a square within the
  distance has its instances drawn, one past it is asked of the voxel
  world once (`VoxelScene::holds_these`: each held as it is, the bricks
  under them all together) and only the instances of squares across it
  one by one (`cells_split`). (Runs of the instances in their order
  were tried first: a cell's placements are not in place order, so
  each run's box was the whole cell.)
- **Instances stay on the GPU (N3 part 2, `src/instance_store.h`).** One
  buffer keeps every instance, in frame order, from frame to frame; a frame
  uploads only the cells not as before (all of them for a fresh layout,
  a smaller material table, or without cells; a bigger table only when an
  instance was past the old one), and of those only the instances with a
  mesh (holes, a cell's room to grow or a place a cell left, are never
  drawn, so never read: runs of 64 or more are not sent). A store that
  outgrows its buffer (instances past half again its room, or anchor slots
  past its cells' room) copies what it held into the bigger one on the GPU
  and moves each copied instance's anchor offset with the anchors
  (`instance_store.slang` cs_rebase): filling a 15 km2 forest in flight
  used to upload some 900,000 instances in one frame, an 18 ms hitch on
  an RTX 5090 PC. Uploads go up in 1 MiB pieces, inside the device's
  4 MiB transient chunks. Translations are kept from each
  cell's anchor (its first instance when uploaded; each cell keeps its
  anchor slot while it stays as it is, and new ones take free slots),
  which keeps them precise in float however big the world; each frame writes the anchors
  relative to the camera (16 bytes a cell) and a bit per instance saying
  whether it is drawn (its mesh ready, not left to the far field), and
  `load_instance` adds the instance's anchor back. Culling walks every
  instance and skips the unset ones; instances are addressed by their
  place in the frame everywhere. Per frame that is a bit per instance
  instead of 64 bytes.
- **Worlds stream by cell (N3 part 3, `editor/src/world_streaming.h`).** A
  world is a folder: `world.json` (`world::WorldIndex`: lighting, kits, the player start, key binds,
  the meshes its cells use, which cells have a file, the next id) and
  `cells/<x>_<z>.cell.json`, one per cell with entities or a terrain tile
  (`world::save_cell`: sorted by id, so an unchanged cell saves the same
  text; terrain in streamed worlds is under Terrain, below). Cells with any
  part within `load_radius` of the camera are read and parsed on a worker
  thread, nearest first, a few at a time; the main thread adds whole
  parsed cells to the scene up to `entities_per_frame` a frame and never
  waits on disk. Every `unload_every` frames, loaded cells past
  `load_radius + unload_margin` are let go, but only when what the scene
  holds of the cell is, entity for entity, what its file held (kept in
  memory while loaded): a cell with unsaved edits stays loaded until
  `save_world`. A cell holding a giant goes by her size as well: as save
  writes a cell it asks how far each entity is seen from
  (`WorldStreaming::seen_from`; the editor answers for characters, the
  entities of a skinned file: `k_seen_heights` = 100 times the size of
  the file's rest pose as drawn, a sphere's width, at the entity's largest
  scale: about 9 pixels tall at 1080p), and a cell
  whose farthest is over `k_seen_far_least` (1024 m, so a character over
  about 10 m) is listed in world.json (`seen_far`: `[x, z, metres]`, at
  most 65536). Such a cell loads while the camera is within that many
  metres of it and unloads past that plus the margin, whatever the load
  radius; it costs one map lookup per far cell considered and nothing for
  worlds with none. An entity whose file is not imported when the cell is
  saved keeps what the cell had, and so does every cell when nothing
  answers (a tool saving a world). A world saved before this, or a file
  imported again at another size, gets its entries the next time the
  giant's cell is loaded and the world saved. Known limits: only
  characters are answered for (a still tower that tall is gone past the
  load radius, as before); only her own cell comes, so past the far
  ground (`far_radius_2`) she stands on one tile; and she appears at that
  distance without a fade. A giant a game moves or grows needs no
  entry: her cell differs from its file, so it stays loaded. An
  entity moved (or put back by an undo) into a cell still on disk makes
  that cell load at once, and an entity id already in the scene is
  skipped when its cell loads (the scene's copy is newer). Saving writes
  only cells whose entities changed, through a temporary file and a
  rename, after `world.json` (with a next id past every id about to be
  written, and every cell about to have a file: a listed file that is
  missing loads as an empty cell); a cell on disk that the scene has
  entities in is merged with its file. An id met in a cell's file that
  the scene holds elsewhere, and was not read from that cell, is a clash
  (two files share it, or a new entity took it): the file's entity gets a
  new id, so neither is lost. Streaming runs only while the scene is the
  world's (`new_scene`, `load_scene` or undoing `open_world` pause it;
  undoing them resumes it). What streaming knows of the world's scene is
  kept with each copy of it an undo step holds (`WorldStreaming::memo`),
  taken when the undo or redo leaves that scene (unless a script replaced
  it since: a script's scene is never kept), so the copy put back is the
  scene as it was left, cells loaded since included. Which cells have a
  file stays as it is now; a cell whose file was written since the memo
  was taken is read again and merged, and the ids saved since are never
  handed out again. An entity's cell of origin is kept when its cell
  unloads, so an entity a redo puts back is never copied from the file it
  was saved to since (this costs about 40 bytes per entity met since the
  world opened: a later part bounds it), and a save writes again, without
  it, the file on disk of a cell an entity has left. Ids any of the
  world's scenes has handed out are never handed out again by another
  undo side. A save keeps the bookkeeping true to each file as it writes
  it, so one cut short by an error loses nothing either; a
  scene replaced any other way stops streaming. Opening another world is
  refused while the open one has unsaved edits, or its scene is replaced
  (it may be in the undo history), unless they are given up. The main thread does no work
  per frame that grows with the world: the cells to read are worked out
  again only when the camera enters another cell or a cell goes back on
  disk, and counts and the loaded cells are kept as they change. Loaded
  cells also keep their file's entities in memory (twice the entity
  memory of what is loaded). A material falling out of use no longer
  rebuilds every cell: unused entries stay in the table until they
  outnumber the used ones (and 256).
- **Known limits, next parts.** The CPU decides by cell which instances
  are drawn and which cast shadows, but the cells about the far field's
  distance are still looked at one by one, and every drawn instance is
  still written to the frame's list. Streamed
  out cells are gone from the voxel far field too (cells need saved voxel
  stand-ins for that, later). While many cells stream in at once (more
  than an eighth of the scene taken in in a frame, or over 4096 64 m squares of
  changes waiting) the voxel world still rebuilds every window; holes cost a few bytes per
  instance a frame in the loops that walk every instance. Meshes are imported when a world opens (the
  index lists them), not as cells stream. Unloading a cell is one
  `Scene::remove_many`, a pass over the scene's entities, and the unload
  look walks the loaded cells. Undoing an edit to a cell that was saved
  and unloaded since does nothing. A world cannot yet be saved to another folder, and its kits cannot
  be deleted while some cells are not loaded. Decals overlapping across a cell border draw in cell
  order, not the outliner's.

## Terrain (N3 part 4)

The ground is a height field (`world::Terrain`, `engine/world/include/giant/world/terrain.h`),
cut into tiles, one per world cell, kept in `Scene::terrain`:

- **Samples.** A tile holds `samples()` x `samples()` heights (8 to 128 a
  side, a power of two: 8 m to 0.5 m apart; 64, 1 m, by default; set only
  while there are no tiles), the first at its cell's corner. The surface's
  last row and column come from the neighbours; `Terrain::sample(i, j)`
  takes a height by whole-world sample number, from its tile or, when that
  tile is missing, from the sample before it on x, z or both. Tiles
  sharing an edge always see the same heights and normals along it; a
  tile touching another only at a corner, with neither tile between them,
  keeps its own corner (no spike, and no edge to crack along). `height_at(x, z)` is the surface exactly as the finest
  mesh draws it (two triangles a square, split on the (0, 0)-(1, 1)
  diagonal).
- **Changes.** The terrain logs the tiles set, changed (`modify`) and
  removed, as the scene logs entities (`take_changes`; a new, copied or
  assigned terrain is "all").
- **Meshes** (`editor/src/terrain_meshes.h`). Each frame `TerrainMeshes`
  takes the changes and queues the changed tiles and their eight
  neighbours (a tile's mesh reaches one sample into them). It looks at a
  few queued tiles a frame (8 x `builds_per_frame`): a snapshot of the
  heights the mesh is made from (the tile's rows copied, the ring around
  them looked up), hashed; a tile whose snapshot matches what it draws
  (a neighbour whose shared edge did not change, or a whole terrain
  copied by an undo) is not built. The rest are built on two worker
  threads (`builds_per_frame` started, `builds_in_flight` at once): the
  job makes the triangles and normals and runs `geometry::build_clusters`
  with the tile's edge vertices locked (`meshopt_SimplifyVertex_Lock`),
  so every level of detail keeps the edge and tiles drawn at different
  detail meet without cracks. With skirts (the editor's tiles and far
  ground chunks) only every (samples / 8)th edge vertex is locked, corners
  included: far levels thin the edges too, and where neighbours drawn at
  different levels meet, the sliver between them (a few times the sum of
  their errors on smooth ground, more on very rough ground) falls on the
  skirts. A skirt's bottom has
  corners only under the locked tops (at the span's lowest top less the
  skirt depth), all locked. The wall hangs from twins of the edge tops (the
  top's place and normal, another uv) and faces out of the tile (a crack
  shows the higher tile's wall from the lower one's side); each span's
  outline (its tops, then the two bottoms) is cut into triangles by ear
  clipping, so no wall triangle stands above the edge where it dips or
  climbs (a fan from the first top stood up out of a river bed's hollow,
  and its sun shadow drew a dark line along the tile edge). The ground's
  edge and the wall fold along one seam, its tops marked
  `geometry::k_vertex_seam` (meshopt's Protect: clusterlod simplifies in
  permissive mode): the simplifier only slides tops along the edge, and
  the wall follows its edge, upright under it, but never folds away (nor
  does the ground dip into it on rough terrain); a span with a hole at
  an edge sample keeps a quad under each step with ground, its tops
  locked. Sloppy simplification is off for any mesh with locked vertices
  (it dropped triangles between locked corners). Locking every edge
  vertex kept a 64-sample tile at 1,280 triangles at its farthest (1,024
  of them skirt; ~2.3 million for the tiles in a 1,536 m load radius);
  now about 160. Ground relief tiles still lock every edge vertex. Finished meshes are uploaded a few a frame
  (`uploads_per_frame`, and for at most `upload_ms_per_frame` after the
  first: handing one to the renderer makes its tables and buffers on this
  thread, 0.3 to 0.5 ms a tile, and eight arriving together were the
  slowest phase of a frame at travel speed; one is always taken, so they
  always come in. Up to `k_most_arrived` (32) built meshes wait their turn
  without holding a build's place, so the workers build on meanwhile) and replace the old one only once
  `Renderer::mesh_ready` says they can draw, so a tile never blinks out.
  A tile changed while it builds is built again with the newest heights.
  The renderer hands a removed mesh's id (and its streaming group
  numbers) to the next mesh added, so rebuilt tiles do not grow the mesh
  table every frame walks; callers stop drawing an id when they remove
  it.
- **Relief** (`editor/src/ground_relief.h`). A layer's `relief_map` and
  `relief` (metres) make stones in its images stand up, as real
  triangles and not in the pixel shader, so every pass (the view, each
  eye of a headset, shadows, voxels) sees them without knowing.
  `GroundRelief` reads the images on a worker (`ReliefImage`: heights
  from the red, with averaged smaller levels so a mesh reads the level
  its vertices can show) and builds the camera's tile and the eight
  about it (`reach`) as dense tile surfaces (`relief_surface`: the
  tile's own triangles split `detail` times each way, 6 by default: a
  vertex every 11 cm on 1 m samples, about 300,000 triangles), each
  vertex lifted by `relief_at`: every layer's image about mid grey times
  its relief, by how much of the layer shows there (the stack
  `terrain.slang` draws: slope and height bands or paint, the larger,
  each covering those under it, `world::terrain_band`; without the
  edge sharpening by brightness). The lift is a function of the place in
  the world, so neighbouring relief tiles meet, and the edge vertices are
  locked at every level of detail as a tile's are; a tile with relief
  meets one without behind the skirts. Normals stay the smooth ground's:
  the layers' normal maps shade the stones as before, and the mesh gives
  their outline, their shadows and their parallax (relief shaded twice
  would be too strong). A build is `relief_clusters` and
  `Renderer::prepare_mesh` (the clusters packed and the mesh's tables
  made: all that handing a mesh to the renderer costs but the
  bookkeeping, which `add_mesh(prepared)` does in the frame) on four
  workers of relief's own; the frame only takes what they finished when
  their lock is free (`try_lock`), so a build never holds a frame up.
  The cluster build is single-threaded and about two seconds a million
  triangles (a tile at detail 6 took 0.57 s of one worker, at detail 16,
  2.1 million triangles, 4.2 s), so `relief_clusters` cuts a surface of
  400,000 triangles and more (detail 8 and up at 64 samples: under it
  four whole tiles at once are quicker than one in quarters) into four
  quarters, builds them at once on a second pool of three workers a step
  behind the frame's threads (`JobSystem::Pace::deferred`; its own pool,
  so a tile's job waiting for its quarters never runs another whole tile)
  (the vertices on the cuts locked, as the tile's edges are, so the
  quarters meet at every level) and joins them with
  `geometry::merge_clusters` (vertices, clusters and groups one after
  another, groups in increasing depth again, one tree over all): 0.17 s
  and 1.15 s on four cores, for a coarsest level of some thousand
  triangles more a tile. The setting's detail is only for the ground by
  the camera (`relief_detail_at`: whole within 24 m of the tile, half
  within 88 m, a quarter beyond, never under 6 or the setting if that is
  less: 0.2 m of relief at 64 m is a pixel or two, which detail 6
  draws), so at detail 16 and reach 2 a handful of tiles are 2.1 million
  triangles and the rest 0.3 to 0.5 million, not all 25. A tile is built
  again when the camera's distance asks for more and drawn as it was
  until that is ready; it is never built again for less (walking back
  and forth builds nothing), and one finer than a lowered setting is
  dropped. `relief_memory(detail, reach, samples)` is what the settings
  may hold (150 bytes a triangle); `set_terrain_relief` refuses settings
  that would take over a quarter of the machine's memory and names the
  most detail that fits. One tile at a time in play, four behind a
  loading screen, which waits for them; handed to the renderer one a
  frame and drawn in the tile's place (`TerrainMeshes::draw_instead`)
  once it can draw, so nothing blinks. A tile comes into reach a whole
  tile away (64 m), where 0.2 m of relief is a pixel or two; one built
  late (after fast travel) changes where it stands. A tile out of reach
  keeps its relief while the camera is within 80 m of it (`keep`) and is
  dropped at once when what it was made from changes; one in reach whose
  ground or paint changed draws its own mesh (which follows a brush at
  once) until its relief is built again, and a build made from what has
  changed since is thrown away. None is built while the camera moves
  faster than 25 m/s over the ground or is more than 120 m above it
  (`max_speed`, `max_height`: ground flown over is not looked at
  closely, and every tile built costs its voxels and shadows again; a
  camera put more than 64 m off in one frame, a cut or a respawn, is
  not flight and does not count towards the speed); a
  loading screen builds whatever. `set_terrain_relief` turns it off or
  sets `detail` and `reach` (a machine's settings, not the world's). A
  relief image keeps its levels of 1024 texels a side and less (finer
  than the mesh at any tiling worth its relief). Each tile is keyed
  by the versions of its heights and its neighbours', its paint and the
  layers' relief settings, so nothing is hashed or copied in a frame
  that builds nothing. Cost: the triangles are streamed and culled as
  any dense mesh's (the geometry pool's budget is unchanged); about
  45 MB of memory a tile here, 400 to 550 MB with nine to twelve near.
  Not measured on a GPU. Physics, walking, scatter and the far ground
  use the ground's own heights (the relief is level on average).
- **Drawing.** `scene_frame` puts each built tile first in its cell, at
  the cell's corner, with the terrain's material and
  `render::Instance::always_mesh`: the far field never stands in for it
  (the CPU never leaves it to the voxels, its voxels are not stand-ins,
  and the resolve pass does not skip stand-in voxels around it, so far
  trees on a tile still show). It is in the voxel world like any mesh, so
  it casts shadows and takes part in GI and reflections. `always_mesh`
  travels to the GPU in the top bit of `gpu::Instance::material`.
- **Saved as text** with the scene (`"terrain"`: `samples`, `material`,
  `tiles` of `cell` and `heights`, one string of numbers per row in the
  shortest form that reads back exactly).
- **In streamed worlds (N3 part 4b).** A cell's file holds its tile too
  (`"heights"`, rows of text as in a scene), so a tile loads and unloads
  with its cell: a cell is let go only when its entities and its tile are
  exactly what its file holds. That check is one compare: every tile has a
  version (`Terrain::version`, new on each set or modify, unique across
  terrains, kept by copies and put back by undo), and a loaded cell keeps
  the version its file's tile had in the scene, so no second copy of the
  heights is kept and nothing compares them. A tile weighs samples^2 / 64
  entities against `entities_per_frame` (64 at 64 samples), and at most
  `unloads_per_frame` cells (128) go in one frame, the rest in the frames
  after. A tile gone is not drawn from the update that sees it go (it
  is let go: `drawn` is false and the far ground takes its place), and
  its mesh is freed in its turn from a list of its own, at most
  `drops_per_frame` (64) a frame; one back before then is drawn again
  as it was. Freeing those meshes, looking at queued tiles (a copy and
  a hash of the tile's heights each, up to 64 a frame) and starting
  builds share `start_ms_per_frame`: 0.5 ms in play at 120 frames a
  second, 4% of a longer frame up to 2 ms (`start_ms_for`), no limit
  behind a loading screen or round a view that jumped. Meshes are freed
  for half of it, then tiles looked at until it is up; the clock is
  read after each, and the first mesh freed and the first look always
  come. The scan of the queue ends with the time. Before, 64 looks or
  64 meshes freed landing in one frame were the slowest part of a frame
  in a flight on an RTX 5090 PC (`terrain/starts`, 4 to 5 ms). A tile new
  to `TerrainMeshes` waits `settle_frames` (6) with its neighbours before
  it is built, so a burst of tiles (a world opening) builds each once
  (changes to tiles already there do not wait). Flying, a tile at the
  edge of the loaded area is still built again when the next row arrives
  and when a neighbour unloads (its edge reaches into them): about 2.8
  builds per tile. `world.json` holds the terrain's `samples` and
  `material` and which cells' files hold a tile (`terrain.cells`). A tile made or put back by an undo in a cell still on
  disk makes the cell load at once, and the scene's tile wins over the
  file's; saving such a cell keeps the file's entities (and its tile, if
  the scene has none there). All tiles are one spacing: while any file
  holds a tile, `create_terrain` takes the world's spacing and refuses
  another, streaming gives an empty terrain the world's spacing back (an
  undo can take it away), a file whose tile is another spacing fails to
  load alone, and a save that would mix spacings is refused.
- **Far ground (N3 part 4c).** Past the loaded cells the ground is drawn
  from coarse copies of the terrain (`engine/world/include/giant/world/far_ground.h`,
  `editor/src/far_ground.h`), a quadtree of branching 8: level 1 chunks
  are 512 m (8 x 8 cells) with 32 x 32 heights 16 m apart, level 2 chunks
  4096 m (8 x 8 level-1 chunks) with heights 128 m apart. A chunk's heights
  are the finer level's at its own sample points (no averaging, so levels
  agree where they share a point); NaN where there is no ground (a cell
  with a tile has all 16 of its samples, one without none). Each level is
  a `world::Terrain` of 512 m or 4096 m tiles that may hold NaN, with its
  own `TerrainMeshes`, so chunks mesh like tiles (triangles with a corner
  where there is no ground are left out). Files: `ground/1/<x>_<z>.ground.json`
  and `ground/2/...` (format `giant-ground`, 32 rows of numbers, `-` for
  none), written by `save_world` after the cell files over every cell whose
  tile changed: the chunk's old heights where nothing changed, the tiles
  (the scene's, or read from their cells' files when the chunk had no file
  yet) elsewhere; a chunk left with no ground loses its file, and the save
  hands what it wrote to the far ground at once. The editor reads chunks
  on a worker within `far_radius_1` (8192 m) and `far_radius_2` (32768 m)
  of the camera, adds `chunks_per_frame` (16) a level a frame and lets go
  of ones past the radius plus a margin (512 m, 4096 m). What draws:
  a level-2 chunk draws its mesh unless every level-1 chunk in it can
  stand in (its mesh is drawn, every cell of it with ground has its full
  tile drawn, or it has no file); a level-1 chunk under no drawing parent
  draws its cells' full tiles when all of them are drawn, else its mesh,
  else what tiles it has; a full tile draws only where its level-1 chunk
  says so. The choice is worked out only for chunks whose inputs changed
  that frame (a tile's or chunk's mesh came, went or was replaced; a
  chunk was added or let go). Chunks draw from the cell at their corner
  (always_mesh, the terrain's material). Every tile and chunk hangs a wall
  from its edges (`TerrainMeshes::skirt_depth`: 8 m full tiles, 64 m level
  1, 256 m level 2, seen from both sides) that fills the gaps where tiles
  of different spacing meet. Cells with ground load and unload by their
  level-1 chunk's distance, so a chunk near the camera has all of its
  tiles; a chunk with an unsaved tile keeps all of its tiles loaded, so
  near edits always draw in full (the chunk files are the saved ground).
- **A game's ground in the far ground (water piece 7b).** A loaded game's
  ground (the craters a save holds: `GameSaves::apply_ground`) is given to
  `FarGround::set_game_ground` cell by cell, whether its tile is in the
  scene or still waited for. The far ground keeps each cell's 4 x 4
  level-1 samples and shows them over the chunk's own (level 2: the one
  corner in four cells that is a level-2 point), only where the world has
  ground, from the next update; a chunk shown changed keeps its heights as
  its file has them (`m_file`), so a read, a world save or
  `clear_game_ground` (the game closed) puts the right ground back. A
  crater is seen from afar before its tile streams in, and where its chunk
  draws its mesh. Chunks are shown changed once a load's cells have stopped
  coming for 4 updates (cells come 8 a frame: a chunk would be meshed, and
  the far trees round it made, many times over), and a chunk with none of
  the game's cells is neither walked nor copied. After a world save
  `GameSaves` drops the cells whose tile is in and no longer the game's (its
  author changed it since). Known: a tile streaming in while many still
  wait to be pressed (8 a frame) can show its ground as authored for a few
  frames between the far crater and the pressed one. Not shown: craters narrower than the 16 m between a
  chunk's samples (they show when their full tile draws), lakes left in
  them (water is drawn only for the scene's own), and what the simulation
  dents after the load (its tile is in and keeps its chunk's tiles drawn
  in full, as an edit's).
- **Known limits, next parts.** The far ground shows edits only once
  saved (a chunk far enough to draw coarse shows its file). Level 2 takes
  only every other cell's corner, so ground narrower than 128 m (a lone
  tile) may not show at all at that distance, and a level-2 chunk whose
  points make no square draws nothing (its children do as they can).
  `far_radius_1` is taken as at least `load_radius` + 5800 m (a level-2
  chunk's diagonal), so a level-2 chunk never draws over the full tiles
  by the camera. A chunk file that cannot be read stands in for nothing
  (its full tiles draw where loaded), and a cell whose file failed is not
  waited for. The coarse ground stops one of its own samples short (16 m,
  128 m) at the edge of the ground, where the tiles' walls hang. A save
  cut short owes its chunks to the next save, kept in `world.json`
  (`terrain.far_owed`, `far_owed_2`: written before the cells, cleared by
  the save that writes them), so a crash or reopen does not lose them. Every tile gets the 8 m edge walls, streamed world or not.
  A world saved before part 4c has no chunks until its tiles
  are saved again. Every loaded
  tile is a full mesh in memory (CPU copy and cluster data: about 0.4 MB
  a 1 m tile, 1.2 MB at 128 samples; the default radius loads about 1,800
  cells, more now that ground loads by whole 512 m chunks), and a command may make at most 16.7M heights, the terrain hold
  67M (16,384 tiles of 64 samples, 4,096 of 128). Locked tile edges keep
  every level's edge, so a tile never drops below about 4 x samples
  triangles (256 at 64 samples) however far. An undo step holds copies of the tiles a command changed
  (before and after), and a scene swap's undo side the whole terrain. One
  material for all of it (changing it rebuilds every cell with ground,
  once); painted layers come later (erosion is a ground recipe step). Like lighting, a changed
  terrain material does not count as an unsaved cell.
- **Terrain editor (N3 part 5).** Brushes (`engine/world/include/giant/world/terrain_brush.h`):
  a round brush of a radius, full strength inside `radius * (1 - falloff)`
  and easing (smoothstep) to nothing at the rim, dabbed at least every
  quarter radius along a stroke. Raise and lower add metres; flatten moves
  towards a height and smooth towards each sample's 3 x 3 average (read
  from a copy taken before the dab, across tile edges), both by up to the
  strength (0 to 1). Each sample belongs to one tile, so a dab over a tile
  edge changes both tiles' own samples and their meshes stay joined. Only
  tiles that exist change, and a tile no height of changes is left as it
  is (no new version, no undo step). Smooth reads only the tiles there
  are. A dab works each tile out from the ground as it was and writes
  them all at the end, so a dab over eight tiles and more is spread over
  the terrain meshes' workers and the calling thread (`apply_brush` and
  `apply_paint` with `jobs`: the same heights on any number of threads),
  a row of samples at a time within the brush's circle, with no root
  where the brush is whole. The big edits' other work is spread the same
  way from 64 tiles: the copies of the tiles for undo (`snapshot`,
  `put_back`), the range of heights answered, a height map's samples
  (`import_height_map`, and a big RAW file's own) and new hills
  (`hills_row`: a row of `hills_height` for a fraction of the work, the
  lattice looked up once a lattice square). On four cores: a 2 km dab 180
  ms to 50 (smooth 260 to 100), a 1 km paint dab 60 to 18, 4 km of hills
  570 to 280, an 8192 map over 4 km 600 to 350. `sculpt_terrain` refuses a call over 4096 cells, 65536 dabs or 16.7
  million heights reached (dabs times each one's square), so one call is a
  bounded hitch; ground saved in an open world but not loaded is left as it
  is (`cells_not_loaded`; the loaded tile's edge can then meet it in a
  slope, as smooth reads no heights there). One undo step of a drag (its calls merged:
  `CommandContext::merging`) holds each tile once: as it was before the
  drag first changed it, and, taken when undone, as it was after (for
  redo). The viewport brush (`editor/src/terrain_brush_tool.h`) casts a ray
  from the camera through the pointer, marches it over the ground (half
  the sample spacing near, steps growing a 500th of the distance) and
  refines the hit, and sends one `sculpt_terrain` a frame while the left
  button is held (only when it moved a quarter radius, or 30 times a second
  held still, so the frame rate does not set the speed; no ray is cast
  until the pointer or camera moves or a dab is due), in one merge group:
  the stroke is one undo step. A move of over 4 radii is bisected along
  the pointer's path (up to 6 more rays), keeping the half least like
  smooth ground: its gap against the pixels between times the ground a
  pixel covers at its ends (distance x pixel angle / cosine to the ground,
  floored at 1e-5;
  their geometric mean is exact for flat ground at a grazing angle). A
  fast drag over far ground stays one line; a gap of over 4 radii and 4
  times what smooth ground would give (the pointer over a ridge), or a
  jump since the camera moved, starts the line again where it lands. The panel
  keeps the radius to 128 samples (`BrushSettings::max_radius`), and
  flatten goes to the ground where the stroke began unless a height is
  given. Far ground (past the loaded tiles) cannot be sculpted. Height maps
  (`engine/world/include/giant/world/height_map.h`): 16-bit RAW (.r16,
  .raw; square, little-endian) and PGM (P5 or P2, 8 or 16 bit), up to
  16384 a side, sampled bilinearly into tiles at the terrain's spacing; a
  `to` on a cell's edge also sets the first samples of a tile past it.
  **Memory, and far tiles from fewer samples.** A tile built from every
  sample holds about 270 bytes a height sample (1.1 MB a tile of 64: its
  mesh twice over, as clusters for the voxels and laid out to stream to
  the GPU, plus heights and physics), so the 16,384 tiles the limits
  allow were 18 GB, which ran a 16 GB machine out of memory in the
  landscape stress test. `TerrainMeshes::coarse_far` (on; the editor
  tells it the camera each frame) gives a tile over 128 m from the
  camera a vertex at every 2nd, 4th or 8th sample only
  (`TileHeights::stride`): the coarsest whose surface stays within
  0.0003 of its distance of the samples it skips (`tile_deviation`,
  measured when a tile's heights are looked at: 0.6 of a pixel at 4K,
  0.3 at 1080p), so level ground far off is 128 triangles and a stomped
  tile stays fine until its crater is under a pixel deep; and every 2nd
  or 4th, however rough, once its vertices would be closer than 0.002
  of the distance (`k_coarse_spacing`: 1 m ground from 1 km and 2 km),
  which bounds any ground at under 4 GB (`terrain_memory`,
  `get_terrain`'s `memory_mb`; the full 8 km of hills measured 1.3 GB
  and 10 s to build). Normals are each sample's own at any stride, so
  tiles of different strides are lit alike and a tile built again does
  not change its shading. Each frame the tiles round the camera and 256
  of the rest are looked over; one to build finer or coarser waits in a
  list of its own (`m_finer`, `m_coarser`), two a frame into the build
  queue while that is short (every fourth a coarser one, so memory is
  given back even in flight), and its upload waits behind those of
  changed ground: a stomp or a brush is never behind more than a few.
  A tile gets coarser only at 0.6 of the error bound, 0.9 of the
  spacing's distance and 1.25 of the 128 m, so one on a line is not
  built back and forth. The new mesh is handed over with
  `Renderer::replace_mesh`: the same surface under another id, so the
  voxel world keeps its bricks (`VoxelScene::stands_for`) and the sun's
  shadow pages are not drawn again (`ShadowPages::stands_for`); what
  either builds next is from the new mesh. Tiles of different strides
  share every vertex the coarser has along their edge and meet on their
  skirts, as tiles drawn at different levels of detail do; a tile's
  skirt is as deep as its edges are steep (`TileDeviation::edge`, 8 m
  at least; without skirts all stay fine). A tile with a hole keeps
  every sample. Meshes are made ready for the renderer on the workers
  (`Renderer::prepare_mesh`), not in the frame that takes them. Relief,
  physics, scatter and foliage read the heights, not the meshes. The
  commands that add tiles refuse ground whose bound would take over
  half the machine's RAM (`EditorState::machine_memory`,
  `platform::physical_memory`) and say how many tiles fit. An open
  world keeps the tiles within its load radius only (1,536 m: some
  1,800 tiles), its far ones coarse too.
- **Scatter (N3 part 6).** Rules for strewing things over the ground
  (`engine/world/include/giant/world/scatter.h`; the layer types are scene
  data in `scene.h`, saved with scenes and in world.json). A layer's points
  come from a global grid of `spacing` squares, one point a square jittered
  inside it (no two closer than spacing x (1 - jitter)), each square's
  numbers from a hash of the seed and the square, so a point is the same
  whichever cell asks and cells share none. Points are kept by density, a
  value-noise clump mask, the area, an outline (even-odd polygon), and the
  ground's height and slope (normal from heights a sample either side);
  each gets an item by weight, a turn about up, a scale, and a tilt
  towards the normal (`align`). Avoid rules (Terrain3D Scatter's overlap
  rules) drop a layer's points within a distance of an earlier layer's:
  for each rule the cell gathers that layer's points within its distance
  round it (at most 32 m, so they come from the neighbours' tiles it
  reads anyway) into a grid of bins that distance wide (or the avoided
  layer's spacing, if wider: a tiny distance makes no huge grid), and each
  candidate looks at the 3x3 bins round it in each grid. An avoided layer
  must come earlier and avoid nothing itself (`check_scatter_layers`), so
  the order of placing never matters and no rule chains; one rule a
  layer, a distance at most 4 of the avoided layer's spacings, so a
  candidate looks at about 150 points a rule at worst (8 rules). A hidden
  layer is still avoided (hiding one moves nothing else). The rules read
  the avoided layer's points as its rules place them, so where a cell is
  cut short by the instance budget, the ground round its dropped points
  stays bare.
  **Scatter graphs (PCG piece 1).** A layer may carry a `graph`
  (`engine/world/include/giant/world/scatter_graph.h`), like Unreal's PCG:
  up to 64 nodes wired by id, each listed after the nodes it reads, so the
  list is already in the order they run and no cycle can be written.
  `sample` makes points from the same global hashed grid as a layer's
  rules; filters (`keep`, `density`, `height`, `slope`, `area`,
  `outline`), `noise`, `transform`, `prune`, `subtract`, `avoid_layer`,
  `items` and `merge` pass them on; the `output` node's (default: the
  last) are the layer's placements, through the same `for_placements` as
  a layer of rules, so the placer, the far canopy, trees that fall and
  avoid rules all take them unchanged. A point carries its own hash, and
  every random choice mixes it with the node's id and seed (inserting a
  node changes no other node's choices). Seams: `scatter_graph_reach`
  walks back from the output adding each `prune` distance (to its input)
  and `subtract` distance (to its second input), so each node is worked
  out over the cell grown by what the nodes after it look at, and a point
  near the edge sees every neighbour any cell would; prune drops a point
  with any stronger one in reach (not greedy, so no chain runs across the
  world). The reach plus `avoid_layer` distances is held to 48 m (inside
  the 9 tiles the placer copies) and the candidates of all sample nodes,
  reach included, to 2^19 a cell. Ground is read at most once a point,
  only when a node or the output needs it. Graph layers and rule layers
  may avoid each other under the same rules (an avoided layer avoids
  nothing; its spacing is its graph's finest sample). Saved as JSON with
  only each op's fields, read strictly. `inspect_scatter_graph` runs one
  cell on the main thread with per-node counts and times (a tool, never
  in a frame).
  **World-aware nodes (PCG piece 2).** `distance_to`, `along` and
  `around` read the world: lakes and the water's rivers and seas, the
  ground recipe's rivers and paths (their Catmull-Rom splines, the same
  `recipe_path_spline` the recipe carves) and people's places.
  `scatter_feature_inputs` copies from the scene only the kinds some graph
  names (nothing when none does). The editor's `ScatterWorld`
  (`editor/src/scatter_world.h`, owned by the placer, read by far scatter)
  asks each frame whether that world changed (`scatter_world_changed`, no
  copy, a lake's level ignored so a stomp's filling lake costs nothing)
  and, when it did, copies it and makes `ScatterFeatures` on its own
  worker (lines as samples about a metre apart with half-widths and
  boxes, a global 32 m square index, places indexed the same, lakes cut
  into 8 m rows for an inside test), swapping them in when made. Each
  swap marks the 64 m cells within `scatter_world_reach` of what changed
  with its serial (the reach the layers have at the swap, if they reach
  further than when the making started); a cell's (or far group's) key
  takes `stamp()`, the newest mark on the cells its box overlaps, so only
  cells near a change are placed again (all when the kinds looked at
  change or a change covers more than 2^16 cells). The placer looks at
  the marked cells within its radius, or at all of them when it missed
  more than the 256 changes kept (only changed keys are placed again).
  Workers only read the features, through a `shared_ptr<const>`.
  `distance_to` ring-searches fine bins of the stretches near the cell and
  measures from the edge (negative inside; deep inside a lake is -inf, so
  `min` -256 holds it); the sea's water is where the ground is under it.
  `along` walks only the stretches whose box nears the cell and puts point
  k at (k + 0.5 + jitter) x spacing metres down the line, so a row is the
  same whichever cell asks; `around` rings each place of a tag. `along`
  and `around` stop at 2^16 points a node, and the caps count them so.
  Limits: until new features swap in, cells keep the old ones (a frame or
  more); a lake's level change alone does not re-place; the marks are
  kept for the session (at most 2^20 cells, then all change once).

  **Scatter brush (PCG piece 4a).** `brush_scatter` paints or erases
  by hand on top of the rules: a stroke becomes dabs (circles every half
  radius). A layer's `erase` dabs leave out its points inside them, in
  `for_points` and after a graph's output, so layers avoiding it see
  the gap; a graph's `paint` node samples like `sample` but only inside
  its own `dabs`. When only dabs changed, `world::brushed_areas` gives
  the 64 m cells the changed dabs touch (one box round them past 64 cells),
  and the placer marks the cells near those (grown by
  `k_max_scatter_brush_reach`, 48 m: the graph reach, which
  `check_scatter_layers` also holds an avoider's distance plus the
  avoided graph's reach to) through `ScatterWorld::mark`, the same
  stamps a world change uses, so a stroke re-places a few cells, never
  the layer; far scatter re-makes its groups there by the same stamp.
  Dabs are binned by `DabsNear` so a point tests only the few of its
  square, and undo keeps the dabs a stroke added, not the layers.
  **Subgraphs and biome presets (PCG piece 4b).** The scene keeps a
  library of named graphs (`Scene::scatter_graphs`, `world::ScatterSubgraph`,
  saved as `scatter_graphs` in scenes and world.json). A `subgraph` node runs
  one on its inputs, which the library graph's `input` nodes (`index`) stand
  for; its `items` nodes index the running layer's items, its `avoid_layer`
  nodes the scene's layers, and it has no `paint` nodes (brushes paint only a
  layer's own graph). `placed_layers(layers, graphs)` expands each layer's
  graph (`expand_scatter_graph`): a call's nodes go in its place with ids
  `<call>/<id>`, then a one-input merge with the call's own id (an `input`
  node becomes one too), so wires only gain prefixes and the layer's own ids
  and output stay; a one-input merge hands its points on without a copy.
  Calls nest at most 4 deep, never recursively, and a layer's expanded graph
  holds at most 256 nodes (64 a graph as written); the reach, point and pair
  caps are checked over the expanded graph (`check_scatter_layer` with the
  library), and a library graph alone is checked run on sample stand-ins for
  its inputs with 64 items. Everything downstream (evaluation, reach, the
  world nodes' kinds, `ScatterWorld`, `brushed_areas`) reads only the expanded
  layers. `same_placed_layers(layers, graphs, placed)` walks the expansion
  against the placed graph without allocating (`expands_to`), so a library
  edit changing what some layer runs is a change of the layers (and the
  placer, as for any change of a layer, places the scatter again: it does
  not re-place layer by layer), while an edit to a graph no layer runs
  changes nothing and is skipped; `brushed_areas` compares expanded graphs,
  so such an edit is never taken for brush strokes. When the point cap adds
  up a graph's nodes, a one-input merge nothing else reads (the ends of a
  call) is not counted again: it hands its input's points on as they are. `set_scatter_subgraph` refuses removing or renaming a
  graph while anything runs it. `add_scatter_biome` builds forest, meadow,
  riverbank and rocky-slope layer sets from C++ data (graphs as JSON text)
  for the items the user gives by role: grass and flowers dense, trees,
  bushes, rocks and reeds graphs sharing library graphs `biome/...` (ground
  slope, noise thinning, distance to water), added when missing so a user
  edits the rule once. Its `area` and `outline` go in as nodes after each
  graph's first points (`points`); dense layers take them as their own
  `area` and `outline` and keep out of water (grass masks, below). Reeds and shore stones are made `along` the
  water's lines rather than sampled everywhere and filtered. The trailside
  preset (roads piece 6: rocks, roots, sticks, pebbles) is made `along` the
  recipe's paths alone, all out from a path's edge (none on a road's
  asphalt, none across a narrow trail): stones 0.5 m out, roots 0.1 m,
  pebbles 0.25 m, sticks 1.2 m (clear of the stones), each kept by chance:
  about 0.7 a metre of path, so a cell crossed by 200 m of paths holds the
  160 a cell biomes are sized for, and a village's close grid of paths
  about twice that; a path drawn or moved is followed live (the scatter
  world's paths made again on a worker, the cells near them placed again).
  While simulating, the placer crushes scatter under deep dents
  (`ScatterPlacer::crush`, from PhysicsState::take_dents): a point where
  the dents (added up, `dent_offset`) pressed the ground down at least
  `crush_depth` (0.25 m) times its scale is left out of its cell (trees
  are not: they fall; nor kits, buildings and fences), and the rest is placed again on the dented ground
  (its tile changed), so a rock under a footprint sinks with it and one
  under a crater is gone. The run's dents (up to 16,384, two hours of
  footprints; past that a run's dents crush nothing more, as dropping old
  ones would bring back what they crushed) are kept, each crushing cell's
  placement checks those reaching it (their turn worked out once, a point
  tested only against dents whose reach holds it); a stop, a new
  run or another scene clears them and the cells are placed whole again.
  Crushed items leave no debris yet. Spacings keep a
  whole biome near 160 instances a cell on average (half a million within
  the placer's 2 km); a biome whose dense items would pass the 16 foliage
  kinds is refused rather than having kinds dropped. Nodes have no cell size of their own: points come
  from world-space jittered grids, so a cell's size only batches the work.
  **Scatter graph panel (PCG piece 5).** The editor's "Scatter graph" panel
  (World menu, closed by default; `editor/src/ui/scatter_graph_panel.cpp`,
  drawing only) shows a layer's graph, or a library graph, as boxes on a
  canvas drawn with ImGui's draw lists (no node-editor library): pan by
  dragging the background or with the middle button, zoom with the wheel,
  drag from an output pin to an input pin to wire, right click for the
  add-node menu (every op) or a node's menu (set as output, delete), and the
  picked node's fields at the side. The edits are plain functions on a copy
  of the graph (`scatter_graph_edit.h`: a wire puts the nodes back in an
  order where each follows what it reads, refusing a loop; deleting a node
  rewires its readers to its first input, a merge reading each node once, and refuses
  to leave a node short of inputs or a subtract taking a node from itself),
  sent whole through `set_scatter_layer` or `set_scatter_subgraph`, so they
  are undoable, seen over MCP and checked there; a refusal is shown above
  the canvas. A graph's output left empty means its last node; since adding
  a node appends it and a wire may reorder the nodes, the panel first pins
  such an output to the node it is (`graph.output` set), and deleting the
  output hands it to that node's first input (refused for one reading
  nothing). Nodes that do not lead to the output are dimmed. Commands are
  queued while the panel draws and run after, so it draws from the scene's
  graph without a copy a frame; a value dragged in the inspector is edited
  on a copy of the node and sent at most 10 times a second and on release,
  under one merge group. A node's
  `x`/`y` (`ScatterNode::has_xy`) are editor-only: saved when set, compared
  by `==` (so world.json knows it is unsaved) but not by
  `same_placed_graph`, which `same_placed_layers` and `brushed_areas` use,
  so moving a node places nothing again; nodes never placed by hand are laid
  out by depth, and the first drag fixes them all where they are drawn. A
  "biome" button runs `add_scatter_biome` with one item a role picked from
  the built-in shapes, the scene's kits and the imported meshes. **Live
  preview**: while the panel shows a picked node, `ScatterPreview`
  (`scatter_preview.h`) works out on its own worker
  `world::scatter_node_points` (the node's points as if it were the
  output: the graph cut after it) for the 3x3 cells round the camera, from
  copies of the layer and the layers it reads (its avoid rules' and
  avoid_layer nodes', placed) and the 5x5 tiles of ground round them, at
  most 24576 points (each cell thinned as it is made, then the cap shared
  by count with one at least a cell), with each node's count in the
  camera's cell (`inspect_scatter_graph`, which works the graph out once
  more for that cell) shown on its box; it starts again only when nothing
  is in flight and the commands' change count, the ground, the scatter
  world's serial, the node or the camera's cell changed, and for the same
  node at most 10 times a second, so a frame never waits and a slider
  dragged costs one job at a time. A result carries its layer and node,
  and is shown only for them. The points are drawn as small squares on
  ImGui's background list (`ViewProjector`, the inverse of `camera_ray`),
  at most 8192 of them, projected again only when the camera, the window
  or the result changed. **Brush**: with the panel's
  brush on (`EditorState::scatter_brush`, view state; turning it on turns
  the terrain brush off and the other way), `ScatterBrushTool`
  (`scatter_brush_tool.h`) casts the pointer's ray only when the pointer,
  camera or ground moved, draws its circle on the ground, and on a
  left-drag over the viewport keeps points half a radius apart
  (`ScatterStroke`; the last point met is kept when the drag ends) and
  sends them as `brush_scatter` strokes at most 8 a second (or 64 points),
  each led by the last point sent, all under one merge group: a drag is
  one undo step and re-places only the cells near each batch. Leaving the
  ground mid-drag ends the run there; the next point starts a new one (no
  line across the gap). The brush belongs to the panel: closing it, or
  leaving it hidden behind another tab for a few frames, turns the brush
  off (the Scatter panel's "Brush" button is an on/off toggle that brings
  the panel up), and renaming the paint node it paints carries it along. `EditorState::mouse_tool_active()` (either brush) makes the
  viewport's click picking and move handles stand aside. No keys are
  taken. Limits: a library graph's preview shows it inside the first layer
  that runs it directly (none: no preview); an outline node's points are
  edited by command, not on the canvas.
  **Dense GPU foliage (PCG piece 3).** A layer marked `dense` is not
  placed per cell: each visible item becomes a `render::FoliageKind`
  (`SceneFrame::foliage`, its material held one user a kind), and the
  renderer grows it every frame round the camera. `foliage.slang`'s
  `cs_grow` runs a thread per point of the kind's world-fixed grid within
  its reach (`spacing` apart, at most 1024 a side), takes it by integer
  hashes of (seed, i, j) alone (density, value-noise clumps, a fade over
  the last third of the reach that grows the kept ones by 1/sqrt of the
  keep share, at most twice), reads the ground's height and normal from
  the heights store and the crush store, tests the main view's frustum,
  and appends a 64-byte instance with an atomic counter into room the
  `InstanceStore` keeps after the scene's instances (anchored at the
  camera, their not-drawn bits set until the shader clears them), so
  culling, raster, shading and wind take them like any other instance.
  A mirror's view (a lake's planar reflection) culls them too: grown for
  the main view's frustum, which holds most of what water mirrors (the far
  bank's grass and bushes stand over their reflection on screen); shadow
  views do not (their cache keeps pages it could not keep up to date).
  `render/src/foliage.h` is its CPU twin, tested. The ground reaches the
  GPU through two `GroundTileStore`s (the terrain paint store,
  generalised: 4-byte samples, hash table of tiles): heights on the
  terrain's grid, and crush texels 0.25 m apart. `world::CrushMap`
  (`world/crush_map.h`) is fed by `PhysicsState::dent` (craters and
  footfalls): a texel holds the clock tick it stands up again at (ticks
  of 0.25 s, wrapping at 65535; 90 s to stand) and a gone bit where the
  dent lowered the ground 0.12 m or more; `stand` lets tiles go once all
  is up and none gone; stopping the simulation clears it. A press works
  only on the texels within the dent's reach (each row's runs, from the
  dent's ellipse: bent, bent flat, torn; a new tile's flat and torn runs
  are filled, no texel read), a tile each on the physics' workers when
  the dent is big: a giant's crater (200 m: 5.8 million texels in its
  square) was 65 ms of one frame on the main thread, found by
  `tools/landscape_stress_probe.py` (which tries to break the ground:
  the most tiles, flights, stomp storms, the biggest brushes, cliffs,
  textured layers with relief), and is 7 ms on three workers (20 ms
  alone). The editor's
  `FoliageGroundSync` sends the tiles within the largest reach (plus a
  tile) of the camera when their version changes, the crushed ones
  (`PhysicsState::take_crushed`) among them, and drops tiles two tiles
  behind. A kind's two-sided material is shaded as blades
  (`gpu::k_material_blades`, set by the renderer): at multisampled edges
  blades of one material and any instances within 6% in depth are one
  surface (`samples.slang`), and a blade takes the leaves' one shadow
  lookup on its side towards the sun (soft-edged on a pixel's own
  surface, like the ground beside it) and no screen reflection
  (`resolve.slang`); without it a field's every pixel was an edge of
  three blades, shaded three times over (5 to 10 ms at 4K on the owner's
  5090). Blades still get ambient occlusion from the screen, and
  contact shadows on faces towards the sun.
  **Grass masks (dense layers: area, outline, erase, water).** A dense
  layer takes an `area`, an `outline` and erased dabs (`brush_scatter`
  erase, restore and clear; never paint) like any other, and
  `keep_out_of_water` (default on) keeps it off ground under a lake, a
  river or the sea, in a scene that has visible water: with none it is no
  rule at all (no bit, no tiles, no work; a layer only kept out of water
  grows unmasked). Under water means the ground under the surface of a
  body that covers the texel's centre, as `water_at` has it: inside a
  lake's shore (the even-odd crossing test), within half a river's width
  of the nearest of its stretches that reaches the point (its level taken
  along it), or anywhere for the sea; where bodies overlap the highest
  surface counts, the same test physics and the water's look use, so
  recipe rivers and the higher lakes are kept out too, which the biome
  presets' `height_min` over the lowest lake never did. `cs_grow` cannot
  afford polygons and dab lists a point, so the CPU bakes them
  (`world/dense_mask.h`): a third `GroundTileStore` beside heights and
  crush holds per ground tile 128 x 128 texels (0.5 m on 64 m tiles) of a
  u16, bit b set where the masked layer of bit b may grow (the visible
  masked dense layers with items, at most 16: as many as kinds can be
  drawn; `FoliageKind::mask`). Bits are kept by layer name
  (`DenseMaskBits`, which the sync owns and `SceneFrame::mask_bits` reads):
  hiding or emptying a layer leaves the others' bits, so the tiles' old
  texels stay right for them while they are made again, and a bit let go
  is given again only once no tile shows it. Layers with none of those
  rules have no bit and never read it. A masked kind tests its bit after the
  frustum test (so only points in view pay: one table probe and one load,
  like the crush) and grows nothing on a tile without a mask; a 32 KB
  tile, about 5.4 MB for the 13 x 13 tiles the widest reach keeps. The
  three foliage stores share `foliage_ground_bytes_per_frame`, heights
  first (each still sends one tile a frame).
  `editor/src/foliage_mask_sync.h`'s `FoliageMaskSync` keeps the tiles
  FoliageGroundSync keeps while some drawn layer is masked: each frame
  `same_dense_mask` asks, without allocating, whether the rules (or the
  water's shapes and levels, not its looks) changed; a stroke going on
  (dabs added at the end) only adds its new dabs (`extend_dense_mask`, in
  place when no making reads the mask; the water is shared between masks);
  otherwise `dense_mask_changes` gives the areas to make again (a changed
  dab's circle, a body's old and new bounds) or none for everywhere (an
  area, outline, bit or the sea changed). A lake whose level alone moved
  skips the tiles over both levels, or under both and wholly inside its
  shore (`dense_mask_keeps_tile`). A tile is made again when its ground,
  or the tiles past it its last texels blend into, change only if some
  body's bounds reach it (or there is a sea): a crater dent far from water
  costs nothing. Tiles are made on its own worker 8 at a time, tiles with
  no mask yet first (a masked kind grows nothing there), then nearest,
  from a copy of the rules and of the ground they read (only where water
  reaches), and handed over when done: a stroke remakes one or two tiles a
  fraction of a millisecond each, off the frame; until a tile's new mask
  is in it shows the old one. `dense_mask_tile` reads the ground from the
  tile's samples directly (as `height_at` would), skips a body whose
  surface is under all the tile's ground, compares heights alone (or fills
  the tile) where a lake's shore holds the whole tile or for the sea, and
  otherwise crosses each row with only the shore edges reaching the tile
  and bins rivers' stretches near it; it is tested texel for texel against
  `dense_mask_allows` (lakes holding a tile, crossing it, missing it, the
  sea), the GPU's rule against `foliage_point`'s `mask`, and on WARP
  (`render: d3d12 a masked foliage kind ...`: none without tiles, all bits
  as unmasked, half the tile bits about half). Limits: a texel's centre
  stands for it (a dab under 0.25 m may miss every centre); water anywhere
  in the scene masks layers kept out of it on every tile (tiles far from
  it are made once, all set).
  **Far grass (`RenderSettings::far_grass`).** Grown foliage ends at its
  reach, and the ground past it would show bare: in the terrain pass
  (terrain.slang's `far_grass`, reading this frame's `FoliageGrow` table
  copied to a buffer, as the pass's push constants are full) ground past
  the first two thirds of each kind's reach takes the kind's colour from
  afar (its material colour times its base texture's average over the
  texels its alpha cutoff keeps, `Material::base_color_average`, baked on
  the CPU) by how much of the ground its leaf hides: the leaf a square
  metre as the grass shade weighs it (density x mesh radius x top x mean
  squared scale / spacing squared, unthinned), with the same clump noise,
  height, slope and mask the GPU grows it by, hidden as 1 - exp(-leaf /
  view cosine) (looking along the ground hides more), ramping in over the
  last third of the reach. Kinds together hide 1 - (1 - w1)(1 - w2)...,
  coloured by their shares; the hidden ground's bumps flatten and a
  clump-sized brightness noise keeps it from one flat sheet. The colour is
  darkened to 0.15 (a meadow from afar shades itself: the blades with
  their shade read about that on the PC): 0.5 as colour and 0.3 as light,
  written to the terrain normal's fourth channel, by which shading dims
  the sun and sky there, so the ground's grey shine dims with it (it was
  1.7x the blades' on the PC, and no colour's to darken), but only as the
  blades' own ground shade (`grass_shade`, over the reach's last twelfth
  and the shade grid's edge) fades out, so the two never stack. The soil
  still seen between the far blades is in their shade: it keeps as much
  light as it is seen, never under a fifth. Masks are
  read once a pixel (all masked kinds share the texel). A kind held by an
  area, outline or erased dabs fades out over 48 m past its reach (its
  mask tiles end a tile past it); one kept out of water alone counts on to
  the horizon where no tile is (so far riverbeds take its colour). Only
  on terrain ground and while GPU foliage grows; ground with no layers is
  shaded in the terrain pass as one layer of its plain look whenever a
  visible dense layer has items (the editor's `ground_layered`), so far
  grass shows there too.
  **Grass shade (`RenderSettings::grass_shade`).** Grown foliage casts no
  shadow of its own (the shadow cache plans from CPU instances, and a page
  a blade would cost what a field cannot pay), so the light a field of
  blades takes from the ground and from its own lower blades goes by how
  much leaf stands there (`render/src/foliage.h`, the CPU twin):
  `foliage.slang`'s `cs_shade`, after the kinds grow, fills a 256 x 256
  grid of 0.5 m texels (128 m) about the camera, its edges fixed in the
  world so it does not swim, with each blade kind's expected leaf a
  square metre (its chance to grow there, with clumps, bands, mask and
  crush, times a clump's leaf: as wide as its mesh's bounds and as tall
  as its top, half filled, its size squared on average, over its spacing
  squared; over the last third of its reach as the blades there are
  thinned and grown, keep x grow^2, which holds until the growth is at
  its most), how tall they stand (bent ones lower, grown ones taller) and
  the ground's height: one thread a texel, a loop of kinds (texels past
  every shading kind's reach written empty at once; crush and mask looked
  up once a texel), faded out over the grid's last 8 m so a reach past
  its 64 m ends smoothly; 1 MB, made at load. Not made when
  `grass_shade` is 0. Shading (`grass_through` in
  `shading_extras.slang`) reads it bilinearly (the top weighted by the
  leaf) for every lit pixel within the reach: a point `above` metres over
  the ground there has leaf x (1 - above / top) over it (and under the
  ground, fading out a top's height down, so cellars under a meadow are
  not in it), and takes exp(-0.5 x that / the sun's height, no lower than 0.15)
  of the sun (Beer-Lambert through leaves turned every way) and exp(-0.7
  x that) of the sky and bounce light, times `grass_shade` (0 to 4,
  default 1). So the ground in a meadow and the roots of its blades are
  darker than their tips, more under a low sun, and a crushed patch is
  lighter; feet and rocks standing in the grass are shaded as deep as
  they stand. Only blades shade (`FoliageGrow::shade`: a kind whose
  material is `k_material_blades`): pebbles and twigs lie on the ground.
  It is smooth: no blade casts its own shape (contact shadows and ambient
  occlusion add those near the camera, on top). A clump's leaf is taken
  from its bounds' radius, so a tall thin tuft counts wider than it is:
  `grass_shade` tunes it. Expected leaf matches the clumps `foliage_point`
  grows within 6% (0.4% near, 4% across the last third: tests), and on
  WARP the floor between blade cubes takes 66 to 80% of the sun (73%
  expected) while their tops keep it all. Voxel bounce light still sees a
  meadow's ground in full sun. Limits: generated foliage casts no sun shadow onto other things (the shadow
  cache plans from CPU instances), mirrors see only what the main view
  grew, at most 16 kinds and `RendererDesc::foliage_instances` (524,288,
  32 MiB; the editor's `--foliage-instances` launch option sets it, never
  mid-game, and `last_frame.foliage.room` reports it) a frame
  (`last_frame.foliage.wanted` past `grown` says how many were left out;
  `tools/grass_stress_probe.py` measures a four-layer meadow at several
  rooms), and crush follows the terrain only on 64 m tiles.
  `scatter_cell` reads only the cell's tile and its neighbours', so the
  editor's `ScatterPlacer` (`editor/src/scatter_placer.h`) copies those 9
  tiles to a worker job (2 workers) and swaps a cell's points in whole
  (within `instances_per_frame`, one cell at least). Only cells within
  `radius` (2048 m) of the camera are placed, nearest first; a cell draws
  at most 16384 instances (a frame swaps in one whole, about 1.5 ms;
  otherwise `instances_per_frame` is 4096, since every part of the
  renderer looks at each placement the frame it arrives; a cell whose
  layers come to more is thinned evenly over all of them and all its
  ground by a stable hash of each point's place, `ScatterPlacer::thin_to`,
  never its later layers or rows dropped whole; a layer's `draw_distance`
  leaves it out of cells whose centre is farther, the cell's key taking
  which layers are, so only cells crossing one as the camera moves are
  placed again) and
  all cells together `max_instances` (524288; a kit item counts its
  pieces, and a kit's piece count is part of every cell's key). A cell
  arriving over the budget takes room from farther cells, cells out of
  range go before any arrive, and cells cut short try again when room
  frees. A placement that comes back drawing just what the cell draws (the
same points, kits and items of the layers they name: another layer was
edited) changes nothing and is not handed on, so an edit draws again only
the cells it changed; placements overtaken by a newer one are dropped
before the frame's budget, and an edit's cells (brush strokes, moved
paths) go to the front of the queue, nearest first. The scene's instance list reserves room for scatter once, so it
  never doubles in a frame. A cell is placed again when its
  tile or a neighbour's changes (TerrainMeshes::last_changes) or the layers
  change (compared each frame), and keyed by the layers and those 9 tile
  versions, so an unchanged cell is never placed twice. Placements are not
  saved and not entities: `scene_frame` draws them after the cell's
  entities (items' meshes and materials looked up once a cell, kits
  expanded), so they stream with the ground, reach the voxel world and far
  field like any instance, and a kit change rebuilds scattered cells. At
  most 2^18 points a cell (`cells_cut_short`).
  **Far scatter (combined far tiles).** Past the placer's radius a
  cell's placements are never made: `world::scatter_canopy` sums what
  the same rules would place there by 8 m square (`world::Canopy`: the
  ground under them, how high they reach, the share of the square they
  cover seen from above, their colour; no point kept; a thing wider
  than a square is shared among those it lies over, things under a
  metre high leave no trace). What each item is from afar
  (`world::ScatterShape`) the editor works out from its mesh (a small
  one's vertices, a large one's cluster bounds, once a mesh), its
  material's colour times its texture's average (nothing new is made
  until every average is read, or ten seconds passed), and a crown's coverage
  (`ScatterShapeMaker`). `FarScatter` (`editor/src/far_scatter.h`)
  looks after the cells from the placer's radius to its own (8192 m;
  also cells within the placer's radius that its budget left out), in groups of
  8 x 8 (a level-1 far ground chunk): a sweep looks at 32 groups a
  frame, a group is made on one worker thread from a copy of the ground
  under it (the far ground's level-1 chunks in a streamed world, else
  the scene's tiles, one such copy a frame, else level-2 chunks) when
  the layers, the shapes or that ground changed, the nearest waiting
  group first, and handed to the renderer whole (about 128 cells a
  frame; a canopy made again the same is not sent again). Cells in a
  ring 96 m inside the placer's radius have theirs made ahead and kept
  in the editor, and the groups about that radius are looked at every
  frame: the frame the placer lets a cell go its tile is handed over,
  and the frame it places one the tile goes, so the voxels there are
  built once from one to the other. The renderer keeps each as a far
  tile (`render::FarTile`, `Renderer::set_far_tiles`), packed to 8
  bytes a square (about 0.6 KB a cell with anything on it: 30 MB at the
  default radius, 130 MB at the largest) and filed by the same groups,
  so what looks for the tiles over a wide box (a find job, a slice a
  frame; a coarse brick) looks at the groups, not at each tile, and a group's
  changes wait as one region. Its voxel world builds the bricks under
  a tile again on its workers, each column a block of stand-in voxels
  (`voxel::BrickBuilder::add_block`: a voxel is whole from a cover of
  `k_wood_closed` (0.5) up, a closed canopy; a thin wood's (from a
  quarter of `k_wood_whole`, 0.35) is
  filled too and keeps its share of the far field's crowns, three
  quarters at most
  (`voxel::cut_keep`, quarters in a cut voxel's lowest red and blue
  bits, its red and blue then 4 bits each, rounded alike whatever is
  kept): the march carves crowns only in that share of their squares, each
  narrower by 0.85 times the root of that share (at full width they met
  as a carpet),
  and under its crowns' band and between them it is no wood at all, so
  a thin wood is tree tops with the ground between them, not a field of
  4 m squares (pale green blocks on the owner's PC, 2026-12-17, where a
  scene's scatter reach was 600 m), in voxels under `k_thin_voxel`
  (32 m: some 2 to 2.9 km out, crowns still some 7 pixels wide at 4K;
  past that, gaps would sparkle: there a thin wood's voxel is a lower
  slab, by its share kept, coloured towards its ground's, not a whole
  wood standing nor whole columns), and not where what is over the
  voxel is not known yet (a brick streaming in: whole meanwhile, not a
  gap); a thin wood passed through leaves a thick wood behind it its
  walls of leaves; cones take a thin wood as fog by its share kept
  (`voxel_opacity`); its crowns, standing apart with their sides seen,
  are shaded as a drawn tree's are: darker down their sides
  (`k_thin_foot`), the sun less there (`k_thin_shade`), less sheen
  (`k_thin_sheen`; with a thick wood's shading they were 1.6 times as
  light as the trees drawn beside them, the owner's PC 2026-12-18); a
  ray coming into a thin wood's voxel under its band, going down,
  passes with none of the lookups over and under it; thinner still,
  a voxel is filled when the cover reaches a quarter of `k_wood_whole`
  times the dithered threshold of its column, the same all the way up
  it, keeping a quarter of its crowns;
  voxels filled and left out one by one, up the wood too, showed from
  afar as a checker of light and dark cubes and steps; its colour taken darker,
  `far_canopy_shade`: 0.83, 15% more or less in patches over 48 m
  (a far wood keeps half the sky and sun its voxels' flat faces would
  mirror, `k_wood_sheen`: with all of it a dark wood's tiles were grey
  and pale beside its trees drawn, with none dark and flat),
  and a voxel that a tree's leaves standing in fill most of
  (`BrickBuilder::set_canopy`: a material with `canopy` or `flutter`)
  is a far wood's too where it is at least `k_crown_voxel` (4 m) wide,
  as the far field's are (finer ones keep their own light: they light
  what is drawn near them, a trunk under its own canopy; the far
  field's march begins at the finest level whose half window reaches
  its start, so the finer levels' corners along the world's diagonals
  never show beside the crowns), whole, its colour `k_leaf_voxel_shade` darker,
  so the trees past the far field's start are shaded as the woods and
  not as squares of their own, for
  the crowns' sides, shade and gaps a flat top loses, so a far wood is
  not a light sheet beside the trees drawn nearer). A voxel only columns fill
  is a cut voxel (`voxel::pack_cut_voxel`, a whole one too, so a far
  wood's voxels are known as such): a slab of it from the
  columns' lowest bottom, as thick as they are on average by cover (so
  on a slope it lies on the low side's ground), down to the voxel's
  floor where its own ground is in it too (still met), in sixteenths of
  its height; water over half the voxel wins over it, and a sliver
  under a sixteenth where a column goes on into the next voxel is left
  to that one. It is packed in a normal code nothing else makes (first
  octahedral byte 0, the second the slab; it faces up). Every march
  (`voxel_march.slang`: the far field, sun and bounce rays) hits a cut
  voxel only where the ray meets its slab, and cones take it as fog
  that thick (`voxel_fill`). At a wood's top the march carves its
  slabs into crowns (`enter_woods`): rounded caps hashed one to each
  8 m world square (each of its own width and height, their rows bent
  by a slow wave each way: no level top, no straight lanes), the same at every level and frame, in a band 4 m
  deep (a voxel's height at most) under the top, which lies in the
  voxel's own slab, at its top with nothing over it, or in a cut
  voxel's slab over it (so the voxel under a thin top slab is carved
  too, and the band is as deep whichever way the top falls in the
  voxels). So a wood on a far ridge stands against the sky as a row
  of tree tops, not a flat-topped green box. The ray is sampled a third
  of a crown's spacing apart through the band; the view's march then
  halves the last step twice to where it first meets the crown
  (`k_crown_halves`), so the crown's height and slope there do not jump
  a step as the camera moves (a shimmer). A crown's slope fades to
  level towards a neighbour and its own foot (`k_crown_blend`), and
  to `k_crown_relief` of it with a pixel's reach along the ground (the
  view skimming a wood: from one crown's reach to three; never to
  level, which reads as flat paint);
  a crown cut by a voxel's face is lit by how high in the band it is
  met. Under the band the wood
  is solid (no holes inside it); its normal stays up; the weather
  cover map marches it flat (`march_voxels_carved`), as it needs the
  slab's top. The far field (`march_voxels_woods`) never lights a far wood by
  the light word of the voxel met (lit on the wood's top, next to none
  deeper in, unlit ones until lit: a checker of light and dark cubes),
  but by the sky as trees: on a crown, by the crown's normal, its sky
  light and colour less down its sides (`k_crown_foot`) and between
  crowns; met through a side face (where the trees drawn end, at a
  clearing's edge, a step between columns up a slope), as a wall of
  leaves: crowns standing out of it (`crown_shape` along the wall
  and up it, in world metres), lit and coloured as the carved ones
  (`k_wall_sky` on a crown's middle), so a wood's risers are not
  flat panels (crowns under a few pixels wide, on a top or a wall, are
  lit as their mean, `k_crown_mean`: no sparkle far out); from inside, as under
  trees (half the sky's light); the sun as the shadow maps give it. A level whose voxel is as wide as a tile
  (64 m and up) takes each tile as one block. So a 20 m wood is a 20 m
  slab in a 64 m voxel out to the horizon, not a 64 m green cube (as a
  voxel drawn whole stood once), nor gone past the voxels as tall as
  its trees (as it was after, when a column lower than a voxel added
  nothing: woods ended about 2 km out). The far
  field shows them: the frame's `far_field_distance` is held to the
  placer's radius less half a cell's diagonal while tiles are held, so
  no ring of bare ground lies between the last trees drawn and the
  first tile (small things within that ring are then voxels too).
  A cell within the placer's radius that its budget left out
  (`ScatterPlacer::left_out`) is a tile too, and the far field then
  begins half a cell's diagonal before the centre of the nearest of
  them (`ScatterPlacer::left_out_from`, asked each frame), so a forest
  too dense to draw whole is trees as far as the budget reaches and
  tiles from there, with no bare ground between. The groups about that
  edge are looked at every frame, and the cells the placer draws
  within 96 m of it have their canopies made ahead as at its radius,
  so the frame the budget gives a cell up for a nearer one its tile is
  handed over. The distance is through the air: from over the forest
  the tiles' tops' depth below the camera counts as well (a group's
  highest tile, with 16 m of room for its voxels; the groups within
  4 km are asked), so looking down from high up the trees drawn under
  the camera stay trees (from 600 m, those within about 250 m). What this costs: the far field's distance is one
  number for the whole view, so while any cell is left out every
  small still thing past where the budget ends (about 350 m in the
  gate's forest: houses, rocks and the farthest trees placed as well)
  is drawn as voxels of 4 m and up, not as its mesh, and the far
  field's rays begin there over most of the screen, not at 2 km. A
  scene whose scatter fits the budget is as before.
  `tools/forest_gate.py` is the stress test: ten million trees on
  15 km2 (one every 1.22 m), flown over low and looked across from
  600 m at 1920x1080; it checks that trees and tiles together stand
  for 99 of 100 of what the rules place, that the budget holds, and
  the frame times, and saves two pictures for a person to judge the
  looks (on CI: one square kilometre at the same density, without the
  speed; its arithmetic is tested by `tools/test_forest_gate.py`).
  With the voxel world or its far field off nothing is made or held.
  Nothing of a far cell is an instance: nothing to cull, to stream in
  or out, to plan shadows for or to keep in the scatter's budget.
  Behind a loading screen thousands of groups are looked at a frame
  and 64 made at once. Left open: a cell changes from tile to trees in
  one step as the camera nears (no fade); what reaches past a cell's
  edge is clipped from its canopy; a far cell's slopes are the coarse
  ground's, so a layer's limits can cut a little differently there
  than near; a voxel takes a block that reaches into it whole, so a
  far wood stands a voxel high at least; in a world that is not
  streamed each group's ground is copied on the main thread (about a
  megabyte, one a frame); past 8 km (16 km at most) there are no
  tiles; not seen on a GPU here (the null device and the tests only).
  Not yet: masks from
  entities (no trees in houses), layers avoiding each other, painted
  density, and destruction removing placements.
- **Weather and sky (N3 part 7).** `world::Weather` (`weather.h`) is
  optional scene data (saved in scenes and world.json); without it the flat
  sky colours stay exactly as before. The editor's `WeatherState`
  (`editor/src/weather_state.h`) is view state: it follows the scene's
  weather, blends towards a new one over `over_seconds`, and carries the
  cloud pattern along on the wind (an offset, so the clouds move without
  history). `weather_light` turns sun height, haze and cloud cover into
  the sun, sky and ground light the shading uses (the sun through the air
  by air mass, the sky greyed by cloud). The renderer gets a `Sky` in
  `FrameInput` and runs, before shading (`sky.slang`, `sky_common.slang`):
  a 192x108 sky-view table of single scattering (Rayleigh and Mie, round
  earth), a 512^2 tiling cloud pattern made once (with it, a 64^3 tiling
  noise of billows kept as an 8 x 8 atlas of its slices, each with a border
  texel: the clouds' 3D shape, whole repeats to a pattern tile), a 256^2 cloud shadow map
  over 32 km about where the sun's rays from the ground near the camera meet the cloud base (snapped to texels; past it, the clouds' mean shade), and half-resolution
  volumetric clouds (a shell between base and top, a fixed dither, no
  temporal history: rule 2) written as light and transmittance plus the
  distances to the first cloud and to the scene, then smoothed over each
  texel's 3 x 3 neighbours of like depth (`cs_cloud_filter`: the light and
  transmittance, and the distances as the mean of the cloudy texels' by how
  much each hides; only a texel with no cloud in any of the nine stays as
  marched). A texel whose long steps missed a thin wisp whole is so given its
  neighbours' cloud, not left clear among them (a grid of dots over thin
  cloud, lighter by night, darker under a flash), and the dither does not
  show again through the fog and rain before the clouds or cut a lightning
  bolt into dots where it goes up into the base. The air and the fog over
  the clouds are taken in the march itself, at each sample's own distance
  (`through_air`: the sample's light dimmed by the air and the fog to it,
  plus the sky's light along the ray for as much of the air as lies before
  it and the fog's colour for as much of the fog; closed forms, no reads but
  the sky's one), not once a texel to the first cloudy sample: a storm's
  rain begins at the camera, so a ray whose first sample met it drew its
  whole storm with no air or fog before it, and the ray beside it kilometres
  off behind them, pale as the sky (dark and pale texels by the step's
  offset: a grain of blocks over every storm seen from inside its bounds).
  None of the air's light, and a quarter of the fog's with no sun in it
  (`fog_shade_color`, `k_storm_shade_fog`), arises in a storm's shade: the
  stretch of the ray inside the nearest storm's tower, a cylinder carried
  off along the sun's light (`air_along`). The fourth distance channel holds
  how much of the fog over the scene itself is out of that shade, and the
  resolve shades the land's and the sky's fog by it, so what is under a
  storm and what is seen through its rain match. Rain's haze thins within
  200 m of the ground however high the base (`world::snow_haze`): as deep
  as half the base it was 2.7 optical depths straight up under a
  thunderhead and hid the storm from anyone in its rain. Storms do not yet
  shade the ground or the light shafts (the shadow map holds the layer
  alone). The resolve upsamples the
  clouds (the four half-resolution texels at the pixel's depth blended
  bilinearly), composites them over sky and scene, adds height
  fog (exponential in height, capped at 30 km) and darkens the sun by the
  cloud shadow (screen reflections are added scaled by what of the pixel comes through). A change of cloud size rescales the wind offset about the camera, so the clouds overhead stay put. Settings `clouds`, `cloud_steps` (48) and `cloud_shadows`.
  Clouds part round giants: occluders 5 m thick or more whose part in the
  layer comes within 8 km (`pick_cloud_bodies`, the thickest 32, cut to the
  layer) are stamped into a cloud stir map (512^2 rgba16 over 16 km round
  the camera, in the clouds' frame so it drifts with them; two kept in
  turn, each frame's made from the last moved by whole texels: the one
  world-space history beside rule 2's none on screen). Within 1 to 1.6 of a
  limb's radius the clouds are cleared, from 1.3 to 4.2 radii they pile up,
  both only over the heights through the layer the bodies reached (a hand
  in a cloud's top clears the top; the heights are stored times the
  texel's cleared + piled, so the bilinear read blends them by how stirred
  each texel is and the hole's walls do not step with the 32 m texels);
  stirred edges fray. Through stirred cloud (a hole, its walls and the pile round it) the
  march's steps shorten to the pixel's size, 20 m at least, up to 192 more a ray (a coarse step looks ahead along itself at eighths for a stirred patch it would stride over), from an offset
  hashed per pixel (a hole's walls are far thinner than a step out over a
  deck; stepped over at the coarse steps' interleaved-gradient offsets
  they showed as diagonal stripes). The stir pass is timed
  inside "sky". Cleared heals to 1/e in
  40 s of the sky's clock, the pile in 15 s, given in steps of at least
  0.1 s (half floats would round a frame's sliver away); the map is kept
  200 s after the last body.
  Thunderstorms (`Weather::storms`, 0 to 1; presets `storm` 0.8, `rain` 0.3,
  `thunderheads` 0.9 on a fair day): `world::storm_cells` puts at most one
  on each 24 km square of the clouds' frame (so the wind carries them),
  with a chance of storms x 0.35, out to 120 km; each lives 90 min of the
  weather's clock (builds over the first third, core 3.5-6 km, its top rising to 9-13 km
  and its anvil spreading to 2.5-4 core radii, rains itself out over the
  last quarter, then another may build), the 12 nearest drawn
  (`render::Sky::storms`, after the SkyParams as `GpuStormCell`s); when
  more stand within reach, the farthest listed fade out over the 15 km
  before the next, and all fade over the last 15% of the reach and as the
  setting rises past a square's chance (no popping). The wind carries them
  by an offset of their own (never rescaled with the clouds' size).
  Lightning: strikes start in quarter seconds by a hash, more often the
  stronger the storm (half a second's chance x strength squared), each a few
  flickers fading over half a second. In
  `cs_clouds` each storm is marched on its own through its bounding
  cylinder (40 steps, clear air two at a time, dithered; where a ray first
  meets its cloud it steps back and takes 32 short steps through the sunlit
  skin), nearest first,
  up to where the layer's clouds shut the ray: a core swelling over its
  lower third and drawing in under the anvil, its edge pushed about by
  1.8 km billows, its top domed over the middle; an anvil wedge from 0.68
  of its height (rising outwards) carried downwind; its density rising with its strength;
  lit by the sun through it (the optical depth out through its side or
  top, worked out, not read) and by the sky (darker low down), and by the
  lightning from inside (each strike at a hashed spot in the core's lower
  two thirds, its glow falling off as a Gaussian about a third of the core
  wide, stretched up and down and broken up by the billows); rain under its base in streaky curtains (2D noise drawn straight
  down), blown downwind as they fall, ragged at the core's edge and
  evaporating before the ground. A storm's cloud takes out 0.012 a metre (the layer's 0.05): its
  sunlit skin is deeper than a short step, so far towers are not speckled.
  Clouds (with the air's tint over them) and the land past the ground take
  night vision too (SkyParams::night). The layer's march notes its light where the ray first nears a
  storm's core: the layer's clouds before that are laid in front of the
  storms, the rest behind them.
  No fade with distance (the air in front does that). Under a storm's core
  it rains on the camera (`world::storm_rain`: its strength under the
  middle, none past the core; the 12 nearest as the sky lists them; WeatherState raises the shown weather's
  precipitation to it, so falling rain, wet ground and sound follow). Not
  yet: storms' shadows.
- **Weather that changes on its own** (`Weather::changes`, 0 to 1;
  `world::changing_weather`). The weather set is the middle of a ladder
  clear, fair, cloudy, overcast, rain, storm (`weather_level` says where a
  weather stands, from its cover or, when something falls, its
  precipitation). By the weather's clock it wanders up and down that
  ladder in spells of 2 h (`k_spell`, the same whatever `changes` is,
  so moving it swings further or less but never jumps to another spell),
  each turning into the next all through it (a PC look at 45 min spells
  held for half of each went from sun to full rain in 15 min), plus a
  slower swing over four spells; the reach is 4 x changes levels towards
  wet and 2 x changes towards dry (from fair at 1: rain about 15% of the
  time, near clear about a quarter, at most ~1.3 levels in 15 min). The
  clear rung keeps a few wisps (cover 0.08).
  `weather_level` passes smoothly from cover to precipitation as rain
  starts, so a little rain never jumps the ladder. The
  weather's own values move by the ladder's steps between its home and
  the level now (cover, density, base, thickness, wind, haze, fog,
  precipitation, storms, a few degrees cooler when wet), so its character
  stays: a cold weather snows where a warm one rains. The wind veers up to
  40 x changes degrees. A pure function of the weather's clock, which game
  saves keep (the weather section's `seconds`); `set_weather
  weather_seconds` alone jumps the clock (no undo step). The one ground
  (wetness) follows what falls where the camera is, a storm's rain too. WeatherState applies it
  after a transition's blend, so a change of weather blends the homes.
- **Physical sky (photoreal part 1).** With `RenderSettings::physical_sky`
  (default on), the sky passes add three tables, without history, all
  inside the "sky" timing (the last two every frame):
  - **Light scattered many times** (Hillaire 2020). A 32^2 table, indexed
    by the sun's cosine and the square root of height:
    - each texel marches 64 directions with 20 steps;
    - it collects the light scattered once towards it (an even phase,
      plus the sunlit ground's share) and the fraction the air scatters
      again (f_ms), and stores L2 / (1 - f_ms).

    The sky view (`sky_radiance`) and the air over the view add it to
    single scattering, for a deeper, brighter sky and the glow after
    sunset. The table depends only on the haze, so it is made again only
    when the haze changes.
  - **The air over the view** (aerial perspective):
    - 32^2 rays through the screen, each marched over 32 slices ending
      `aerial_distance` * ((k + 1) / 32)^2 away (default 32 km, two steps
      a slice);
    - each slice stores the light scattered in and, per colour, what
      comes through, in two 1024x32 textures with the slices side by
      side, read with a half-froxel clamp so no slice bleeds into the
      next;
    - past the last slice, its air carries on alike (transmittance to the
      power of distance over `aerial_distance`), so far ridges fade like
      the horizon.

    The resolve puts it over every surface, meshes and far-field voxels
    alike (`aerial_at`, before the height fog), and over the clouds up to
    the first of them. The sky background has it already. Far land fades
    blue and the far sunlit land reddens.
  - **The sky's light from all round.** One group projects 1024
    directions onto 9 spherical harmonics, convolved with the cosine and
    over pi:
    - the upper half is the sky view table;
    - under the clouds, as they cover it, it is their deck: grey and
      even, the clear sky's light plus half the sunlight their shade
      takes out;
    - the lower half is the ground (albedo 0.2), lit by the sun through
      the clouds' mean shade and by that sky above;
    - in the dusk (the sun 3 to 6 degrees under the horizon) it goes
      over to the flat `sky_light`/`ground_light` (the night's; no moon
      or stars yet).

    The sky view table itself shows land under the horizon: a view ray
    that meets the round earth (past the scene's own ground, from high
    up over a small world) ends on ground of `Sky::ground_color` (the
    editor gives the terrain's base colour; white under snow), lit as
    the scene's ground beside it is (the sun's light at the ground
    under the clouds' mean shade, and the sky's light from above: last
    frame's ambient table), so the two meet without a step, and seen
    through the air between. Without it that part of the sky was only
    the air's own light: a near-black band under the horizon.

    `ambient_light` / `ambient_light2` (common.slang) evaluate it for
    shading's diffuse and specular ambient, global illumination's sky
    (cone misses, unlit voxels) and dust, in lit views (the voxel view
    keeps the flat colours).
    `sky_light_of`/`ground_light_of` (sky_common.slang) do the same for
    the clouds' light, rain and snow, and the fog's colour. Together they
    replace the flat hemisphere (`FrameConstants::sky_flags` bit 0,
    `SkyParams::atmosphere` bit 2). Global illumination lights voxels
    before the frame's sky passes, so it reads the table filled a frame
    before; until one has been, it uses the flat colours.

  Off, or with the sky off, everything is as before. The sky's ambient
  is physical, about 8% of the sun on flat ground by day. That is 2 to 4
  times darker in the shade than the old flat colours, which were tuned
  by eye. Exposure (part 2) brings the image back up, and light is still
  in the engine's relative units until then. The air over the view has
  no shadows (the fog and the dust near the camera have: the light in the
  air, below). The multiple-scattering table takes
  the sun's angle at the camera everywhere along a ray (as single
  scattering always has), so very long horizon rays shift the twilight
  glow slightly.
- **Glass (`Material::glass`; resolve.slang's `ps_glass`; `glass`):
  see-through surfaces.** The visibility buffer holds one surface a
  pixel, so glass is kept out of it: glass materials are a kind of their
  own (`k_material_kind_glass`), left out of the solid world's passes,
  the sun's and the lamps' shadows (glass casts none), the voxel world
  (it blocks no bounce light and the far field does not show it) and
  mirrors' and water's images. After the solid world is drawn, the
  frame's glass clusters (culled as any, against the same occluders)
  are drawn into a visibility buffer and depth of their own: the
  nearest glass in each pixel. After shading, the sky, water and screen
  reflections, and before particles, one full-screen pass ("glass" in
  the GPU's timings) reads it. Both passes run only in frames where an
  instance of glass has its bounding sphere in the view (a check on the
  CPU over the frame's instances; a material no instance uses is not
  glass to the renderer), so a world full of windows costs nothing
  while none is ahead: where
  glass is nearer than the solid world, the surface is rebuilt from its
  triangle as shading does and shown as its own light (highlights of the
  sun and lamps with their shadows, the sky's and voxel world's
  reflection by its Fresnel term: 4% face on, all of it at a glance)
  over what is behind, times its colour (and colour map: stained
  glass) and what the Fresnel term lets through. What is behind is the
  lit frame itself, looked up to the side the glass bends the view
  (`refraction`: by the normal's lean across the view, up to 25 cm at
  1) and, for rough glass, over nine taps in a spiral as wide as
  roughness squared times 40 pixels at 1080 (frosted glass); a tap
  showing something before the glass is left out, so nothing in front
  bleeds in. The fog, haze and dust before the glass, which the lit frame
  already carries, is taken off before the tint and the glass's own is
  put on by its shading. All in one frame from that frame alone: nothing
  is blended over frames. Limits: the nearest glass in a pixel only (a
  bottle shows its front, not its back; a window behind a window does
  not show); no shadow, tinted or not; no decals, ambient occlusion or
  contact shadows on it; one sample a pixel, so with multisampling a
  pane's edge is as hard as with it off; not in mirrors' or water's
  images; particles behind a pane are drawn over it and water over a
  glass thing is drawn under it (neither is sorted against glass); a
  solid edge before glass (a window bar, hair's thin ends) takes the
  glass's tint in the pixels it shares. Textures on glass are asked for
  by the glass's own pass (the texture feedback is read back after it in
  frames with glass). Glass far off stays a mesh (it has no stand-in in
  the far field). With `glass` off, or in a debug view, glass is drawn
  solid (and casts shadows again: the pages are drawn anew), though the
  voxel world still leaves it out. Its three screen-size targets are
  made in the first frame with glass in view and kept.
- **The light in the air (`shaders/fog_light.slang`; `air_light`): light
  shafts, and lamps lit in fog.** One compute pass before shading ("air
  light" in the GPU's timings), in froxels over the view: 160 x 90 rays
  through the screen, each marched over 64 slices (slice k ends
  `air_light_distance` * ((k + 1) / 64)^2 away, default 300 m), the
  slices side by side in one rgba16 float texture (10240 x 90) as the air
  over the view's are. Each froxel looks up:
  - the sun's shadow (`sun_in_air`, shadow_pages.slang: four taps on the
    finest drawn level no finer than the froxel is wide or half as long,
    and never finer than 12 cm a texel, so the air asks for no fine
    pages; its page is asked for as a surface's would be, the previous
    view's standing in while a new one is drawn; what casts from within
    half the froxel's size does not count, so the air against a wall is
    not in its shade);
  - the lamps listed in its cluster, scattered evenly: each one's inverse
    square summed along the slice's stretch of the ray in closed form
    (the arc tangents; a sample at the middle would swell and fall as
    the slice slid past a lamp), with its reach, cone and shadow as at
    the stretch's point nearest the lamp;
  - the fog's density at its height, and the dust's (`air_dust`, per
    metre, even everywhere: what shows shafts and lamps' glow on a clear
    day).

  A slice holds, from the camera to its end, the light added on the way
  (the lamps' in fog and dust, the sun's in the dust under the clouds'
  shadows, each dimmed by the fog before it) and the share of the fog on
  the way that the sun reaches, weighted by how much of that fog comes
  through to the camera. `clouds_and_fog` (shading_extras.slang, so
  surfaces, water, particles and hair alike) reads it with a linear
  filter across and between slices (`fog_light_at`): the fog within
  reach is darker by the share in shade times the sun's own part of the
  fog's light (`fog_sun_share`: the sun through the clouds' mean shade
  against the sky's light from all round, at most 0.75: strong shafts
  on a clear day, faint ones under an overcast sky), and the added
  light goes over it all. A ray stops at the furthest thing its froxel
  shows (nine pixels of the frame's depth) and where no fog lets
  anything back through; the slices past there hold what it had, so
  nothing is looked up under the ground or behind a wall. Where nothing shades the fog the share is 1, so open ground in fog
  is exactly as without the pass. Every frame from that frame alone
  (AGENTS.md rule 2): no history and no dither, so nothing smears or
  crawls; the price is soft shafts (a froxel is 12 pixels wide at 1080
  lines) and steps of a slice's depth where a shadow's edge lies along
  the view. It runs with a sky, in lit views, when there is fog or dust
  and a sun, moon or lamp to light it (`last_frame.air_light`). A
  mirror's view has none (the froxels are the frame's). Not yet: the
  clear air's own haze further off than the reach takes no shadows
  (shafts from clouds and mountains), a lamp's glow is even all round
  (no forward scattering), under water it is the air's, a mirror's
  image has even fog and no glow, the dust is a layer of its own over
  the clear air's haze (even at every height, with no dimming of its
  own, and more of it the longer the reach), and at the outline of
  something near, the fog behind it is read half from the froxel that
  stopped at it (a soft edge 6 pixels wide at 1080 lines).
- **Exposure, bloom and tone mapping (photoreal part 2, `shaders/post.slang`,
  `src/exposure.h`).** Shading (and the screen reflections) write the
  light before exposure into an rgba16 float target (alpha 1 where it is
  lit, 0 for the background and debug views, which are shown as they
  are). After them, in the "post" timing (lit views):
  - **Auto exposure** (`auto_exposure`, default on). A compute pass counts
    the lit pixels' luminance into 64 bins: bin 0 is black and anything
    under 2^-16, bins 1 to 63 are even in stops up to 2^8 (0.38 stops
    each). The counts are copied to a read-back ring of three and read on
    the CPU once the GPU is done with them (two frames later). Black (bin
    0) is left out; of the rest, the 10th to 90th percentiles, averaged in
    stops, give the scene's brightness (all black holds the exposure); the
    target exposure brings it to middle grey (0.18), plus
    `exposure_compensation` stops, within `exposure_min` to `exposure_max`
    stops (-16 to 3.6 as they come: open daylight settles near 0 and a
    lit room near +1, and past 3.6 the shade under a wood and the night
    are left darker than day, where with no limit a wood's sunlit leaves
    went pale mint and the night a grey twilight; and a place that asks
    for more than that is left `exposure_dark`, 2.5, stops under at
    most, so a moonless night, 11 stops under day, is not black). The exposure eases there at `exposure_speed_up` stops a second
    brightening (default 3) and `exposure_speed_down` darkening (1.5), over
    `FrameInput::delta_seconds` (the editor passes its real frame time, so
    eyes adapt while paused too; a screenshot's extra frame passes 0). The
    first measurement is taken at once; until then, and with it off,
    `Lighting::exposure` alone. Turned off and on again, it eases on from
    where it was; settings changes apply at once to the last measurement. It is always
    multiplied in. It is one number, eased: no image history, so nothing
    smears. The light it measures is before exposure, so it never measures
    itself.
  - **Bloom** (`bloom`, default on). The light halves six times (Jimenez's
    13-tap filter; on the first, each texel held to 64 times white once
    exposed, so a lone blazing pixel cannot flicker it, and only lit pixels
    counted, each by its own alpha, so the flat background never bleeds
    in), then comes back up (each level plus a 3x3 tent of the one below).
    Alpha carries how much of each texel was lit, so the top level divided
    by it is the average of the lit light round a pixel: it takes the place
    of `bloom_strength` (default 0.04) of each pixel's light, so bloom only
    moves light about and adds none, even beside the background. It is
    skipped in debug views. If its textures cannot be made (out of
    memory), the frame draws without it; they are tried again on a resize.
  - **Night vision** (`night_vision`, 0 to 1, default 1): by night, what
    the moon and the night sky light loses its colour as eyes see in the
    dark (rods; the Purkinje shift): shading's sun-and-ambient light on a
    surface (resolve.slang `shade`, so the far field too) is drawn 85% of
    `night_vision` toward a moon-blue grey of its own luminance
    (common.slang `night_seen`). The frame carries how much in
    `sky_light.w`: by how dim the light from above is (the sun's, or the
    moon's in its place, under 0.08 to over 0.4 luminance; the sky's
    under 0.03 to over 0.1), so day shade and interiors are never touched.
    Lamps' light and what glows are added after it and keep their colour.
    Without it a moonlit field came out teal and walls lime, auto exposure
    lifting the sky's blue light on green as if it were day.
  - **Tone mapping** (`tone_mapper`, `shaders/tone_map.slang`): fourteen
    built-in curves, the ones the big engines ship: Khronos PBR Neutral
    (default: base colours true until highlights roll off), AgX
    (Wrensch's fit of Sobotka's: very bright colours go gently over to
    white) and its Blender looks punchy and golden, ACES (Hill's fit, as
    Godot and Unity have it) and ACES fast (Narkowicz's, the one most
    games used, its input scaled by 0.6 as he gives it), Filmic (Hable's, Uncharted 2), Gran Turismo
    (Uchimura's), Lottes (AMD's), Reinhard (extended) and Reinhard on luminance
    (hue kept), Unreal classic (Unreal Engine 3's curve, its gamma taken
    out), Linear (clipped) and an exposure check (Filament's display
    range: one-stop colour bands, cyan middle grey; no look). Middle grey
    (0.18) shows as about sRGB 105 under PBR Neutral, 129 under AgX. The
    look: `tone_white` (the exposed light that comes out white with ACES,
    Filmic, Lottes and both Reinhards; 0.5 to 64, default 6), `tone_contrast` (stops
    from middle grey scaled before the curve, 0.5 to 2) and
    `tone_saturation` (after it, 0 to 2); contrast is per channel, so
    it moves saturation a little too, as a film's does. Light is held
    under 65504 before any curve, so a blazing highlight never makes
    inf / inf. Bad values (NaN, out of range)
    are clamped or fall back on the CPU. The picture's look
    (`picture_look`, post.slang `look_of`): white balance
    (`grade_temperature`, `grade_tint`: a multiplier on the light before
    the curve, a white's brightness kept), then on the tone mapped colour
    lift, gamma and gain a channel, a vignette and film grain (a hash of
    the pixel and the frame: no texture, nothing kept between frames, a
    grain a screen pixel under supersampling). It rides the image's last
    pass in its push constants behind one flag bit, so the defaults cost
    nothing and give the same image to the bit; an HDR screen's
    highlights over the paper white keep their range (only gain and the
    vignette scale them). Depth of field (`focus_look`, post.slang
    `cs_dof`; off by default): one compute pass at half size reads the
    light and the depth, works out each pixel's blur from its distance
    (a sharp band round the focus, then a linear falloff each side) and
    gathers 24 taps on a spiral turned pixel to pixel; a tap behind the
    pixel spreads no further than the pixel's own blur (a sharp thing
    keeps its edge), a tap in front spreads by its own. The image's last
    pass mixes the result in by its alpha before bloom and exposure. It
    uses this frame only; its target is made with the frame's others, so
    turning it on makes nothing. Its numbers ride PostPush's look fields
    in its own dispatch (the push stays 112 bytes). The curve and look go in the
    frame constants (`FrameConstants::tone_mapper`, `tone`), and every
    place that tone maps (post, the dust over a flat background, hair and
    particles over what is shown as it is) calls `tone_map_frame`, a
    branch on a uniform: switching curves while the game runs makes no
    pipeline and costs nothing (the editor's Lighting panel has a Look
    section that does it live). It writes the sRGB image SMAA then
    smooths. Tony McMapface and Blender's old Filmic need lookup tables
    and are not built in yet. The look is view state, as all render
    settings are (not saved with the scene yet; not undoable: the panel's
    Reset look restores it).
  - **HDR output** (`hdr_output`, default on). The swap chain
    (`rhi::SwapChainDesc::hdr`, `SwapChain::set_hdr`) makes HDR10 back
    buffers (`Format::rgb10a2_unorm`, BT.2020 colour, the SMPTE ST 2084
    "PQ" curve, `DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020`) when the
    screen the window covers most is in HDR mode (Windows' "Use HDR"),
    sRGB as before elsewhere. `refresh_display` (the editor: once a
    second) looks again, with a fresh DXGI factory when the screens
    changed, so moving the window or switching HDR in Windows follows;
    the back buffers are made again only when what they should be
    changes. `DisplayInfo` gives the screen's peak and full-frame nits.
    The renderer draws HDR whenever its target is rgb10a2_unorm: the
    shaded and supersampled images take that format too (made with the
    frame's targets), and post, SMAA's blend, supersampling's shrink and
    the voxel view each have an HDR10 twin pipeline made at init (rule
    9: switching makes none). SMAA works on the PQ signal as it does on
    sRGB's (both perceptual). The picture (`tone_map.slang`
    `hdr_extend`): the tone mapped image as on an SDR screen up to the
    middle of its curve (so turning HDR on does not brighten the
    picture), and where the curve rolls the highlights off they go over
    to the exposed light itself, held under the peak by PBR Neutral's
    shoulder reaching it, the channels scaled alike, the colour the
    exposed light's own (an SDR curve fades a bright red lamp to white
    to fit it under 1; an HDR screen shows it red). White
    paper (SDR white, background and debug views, the hair and dust
    composited as they are, and the UI) shows at
    `hdr_paper_white_nits` (80 to 1000, default 200); the peak is
    `hdr_peak_nits` (400 to 10000) or, at 0 (default), the screen's own
    (`FrameInput::display_peak_nits`), 1000 when it does not say. The UI
    (`rhi` `ui.slang`, its own HDR10 pipeline) turns its gamma-space
    colour into light at the paper white and PQ encodes it, blending
    there. Frame constants carry the screen (`display`: HDR, paper white,
    peak over it). Costs: the curve's extension is a few ALU ops in post's
    one full-screen pass; HDR10 back buffers are the same 4 bytes a
    pixel as sRGB ones. Screenshots (an rgba8 target) stay SDR.
    `last_frame.hdr` (on, peak and paper white used, the screen's HDR
    mode and nits). The editor's Look section has the switch, the paper
    white and the peak.

  `RenderStats` (`last_frame.exposure` over MCP) gives the multiplier
  used, whether a measurement has come back and the scene's brightness in
  stops. Costs: the histogram is one dispatch over the screen with shared
  memory bins; bloom is 11 small dispatches at half resolution and below
  (about 2.7 MB of extra targets at 1440p). The light stays in the
  engine's relative units (the sun about 3); auto exposure makes the
  absolute scale not matter, and real units (lux, EV100 cameras) are not
  done. Not yet: lens flare, local exposure.
- **Rain, snow and wet ground (N3 part 8).** `world::falling` splits the
  weather's precipitation into rain and snow by temperature;
  `world::weather_ground` steps the ground's wetness and snow cover
  (exponential approaches in steps of at most 10 s, so any step size
  agrees) from the scene's start values when weather first shows or the
  scene is replaced; the editor's `WeatherState` carries it on each frame
  under the shown weather (view state, like the blend), and set_weather's
  `wetness`/`snow_cover`/`ice` put it somewhere at once. Ice (`Ground::ice`)
  grows at a steady rate below 0 degrees (an hour to all at -10, ten at -1)
  and thaws above (two hours at 10); water.slang freezes still water out
  from the shallows as it grows (`k_ice_reach` metres deep at half, all
  of it at 1; never the sea nor water running over 0.8 m/s): flat, lit as
  a rough surface (dark clear ice where no snow lies, a faint mirror; the
  ground's snow in drifts over it), hiding most of what lies under it.
  Ice is a look only: nothing walks on it and the water sim does not
  know it. The renderer's `Sky` takes what falls, the wind,
  the ground and a time. In the sky passes a cover map (256^2, a metre a
  texel round the camera, r32) marches the voxel world straight down per
  column (from 800 m above, or the coarsest window's top, to the finest
  window holding it, then down that window) and stores the height of what
  is on top, less the size of the voxel it hit (the march reports it,
  whichever level or stand-in brick it was found on). Big bodies stop
  what falls too (a giant is not in the voxel world): occluders a metre
  thick or more over the square (`pick_cover_bodies`, the thickest 64)
  are stamped by the same pass into a second map (`cover_falling`: the
  first with them in it), each over what lies under its axis within its
  radius across the ground. Falling streaks and the rain's rings on
  water go by that map, so it does not rain under her; what lies on
  surfaces (wet, puddles, snow) goes by roofs alone, so the ground does
  not dry in a disc that slides along under her as she walks, and her
  skin is as wet as it was (`last_frame.sky.cover_bodies`; with no voxel
  world the maps are made for bodies alone).
  `weather_surface` (sky_common.slang) then wets surfaces open to the sky
  (darker by porosity, rougher surfaces most; glossier; puddles from a
  noise that repeats every 4096 m in the hollows of flat ground) and lays
  snow on what faces up, before shading, on meshes and far-field voxels
  alike (walls judged from the air beside them). The film of water is
  whole by a quarter of the ground's wetness (`wet_film`: under a minute
  of hard rain, `world::weather_ground` wetting in 2.5 minutes) at
  roughness `k_wet_rough` 0.4, walls half; the rest of the way the
  puddles' level rises from `k_puddle_low` to `k_puddle_high` (a hundredth
  of flat ground under water to a sixth: separate pools, not one sheet).
  A puddle's bed is as dark as the soaked ring round it (`k_puddle_bed`),
  so from straight above, where water mirrors next to nothing, it is no
  black hole in the road.
  An overcast's fill of its gaps follows the cloud pattern (`k_deck_fill`,
  `k_deck_swell`) and its base hangs lower where it is thick
  (`k_deck_base`), so a deck is mottled from below; what its thin
  places let through is taken as cloud light (no sun's disc through them). High clouds
  (`Weather::high_clouds`, 0.3 by default, 5 bits of the sky's `atmosphere`) are one flat
  layer at `k_high_cloud_height` (9 km) behind everything else in the sky
  (`high_clouds` in sky_common.slang, sky pixels only): the clouds' pattern
  read four times in a frame of its own, eight times as long as wide and
  turned 20 degrees from +x (a mask, two sizes of fibre, a slow bend across
  them), the camera's place in it wrapped on the CPU (`SkyParams::high_cloud_at`:
  no seam, carried by the wind with the rest); smears of the pattern along
  the wind were round puffs on the PC. Lit by the sun as it is up there (the
  moon's light at night) plus a little of the sky's, brightest round the
  sun, never hiding all behind them, each fibre size given way to the map's
  mean where a pixel spans its texels (no shimmer at the horizon), off with
  the clouds, under a shut deck and from above their height.
  The aurora (`Weather::aurora`, 0 by default; `aurora_light` in
  sky_common.slang, added to the night's sky beside the stars and veiled by
  the high cloud as they are, so it needs the scene's clock or `Sky::stars`
  set): five curtains standing in the world from 97 km up to some 290 over a
  round earth, each a wavy line over the ground lying east to west, towards
  the pole of the stars' frame and overhead at strength 1. Where the view ray
  crosses over a line between the curtains' foot and top is found, not
  stepped through (no bands): the stretch is cut in 24, the waves taken once
  at the cuts for all five lines, and each change of side closed in on with
  three Illinois steps and one of Newton's, so a curtain folded back along the view shows each of
  its faces (a first version took one crossing a curtain and lost the folds'
  bright edges looking along them; a second took eight cuts, and the pairs
  of folds missed between them drew every edge as a row of even scallops, a
  twisted rope). The light is taken by the ray's height
  there: green from the foot, a violet hem in a strong display, red far
  above, brighter where the ray runs along the curtain, in fine rays with
  ragged feet, fading out just over the horizon. Flat mirrors show it as they
  show the stars; no light on the ground from it yet, and none in water.
  Each line is three waves running along it both ways; the time is in the
  waves at the cuts and a curtain's own phase a constant turn of them, the
  cuts' waves turned on from the first by a fixed step. A curtain is 2 km
  thick: its light is the mean by height over the stretch of the ray inside
  it, times the lit way (four taps), so one seen end on or from straight
  under is a soft band and not a hair line of dots. Its light goes by the
  strength's square (0.35 was already bright). Worked out for every sky pixel
  this cost 0.35 ms at 1600x900 and 1.6 ms at 4K on an RTX 5090, so no pixel
  does: the lights stand so far off that they depend only on the direction,
  and `cs_aurora` keeps them in a sky map (1536 square, an octahedron's upper
  half, 0.04 to 0.16 degrees a texel, 18 MB) that
  the sky reads once a pixel. An eighth of it is drawn a frame
  (`src/aurora_map.h`: no row over about half a second of sky time old, in
  which nothing drifts by a texel's width to speak of), all of it when the
  pole or the clock jumps, none of it in a pause. While its strength changes
  every texel moves: the map is then kept at half the side, whole each frame
  (a quarter of the work), and made sharp again the frame the change ends.
  The rainbow
  (`Weather::rainbow`, 1 by default; `rainbow` in sky_common.slang, after the
  clouds and fog in `under_sky`) is light added round the point opposite the
  sun where rain falls (`Sky::rain`) in the sun's light (the cloud shadow a
  kilometre along the ray: none under a shut deck, one in a shower's gap):
  the bow at 40.6 to 42.4 degrees, red outside, a fainter second at 50.4 to
  53.6 the other way round, the sky a little lighter inside the first, and what
  is behind a band tinted a little its colour (`k_rainbow_tint`, more behind its yellow to red: `k_rainbow_tint_warm`; added light alone was pastel on a blue sky, and its red rim pink); whole
  past 1.5 km of rain, nothing before things nearer than 150 m, none by the
  moon, with the sun down, from over the clouds or with the rain not drawn;
  dimmed by the fog's first 600 m. No texture of its own (the cloud shadow
  map, read once), a few lines a pixel inside the two rings. The scene's
  `sun_color` is the sun's on the ground on a clear day:
  `world::sun_above_air` puts back what the air takes at 60 degrees for
  the sky's `sun_top` and `weather_light`, so noon is not reddened twice.
  `WeatherLight::gloom` (stops, up to 1 under a storm by day) goes to the
  renderer as `Lighting::gloom`, taken off auto exposure's compensation
  (within its limits), so a storm is not lifted to a sunny day's brightness (and under 0, to
  `k_snow_lift` of a stop lighter by day over ground all under snow: a meter alone draws a
  snowfield mid grey; the lift goes by the snow in view, `editor::snow_in_view`: less under a
  roof, none with snow not drawn, and never takes the exposure past its limit,
  `exposure_lifted`: a room or a wood the limit holds back gets none), and rain adds a grey haze to the fog
  (`world::snow_haze`, a downpour about 1.2 km of sight).
  Lightning that comes down to the ground (`StormCell::to_ground`, one
  strike in four) is drawn as a bolt. A cell keeps its newest grounded
  strike apart from its newest strike of any kind (`ground_flash`,
  `ground_strike`, `ground_at`), so a later flash in the cloud neither
  hides nor relights the bolt. Its channel is `world::strike_channel`
  (from just inside the cloud's base over the strike to the cell's ground
  level, the foot aside by up to a fifth of its height each way by the
  strike's number): the bolt drawn and the thunder heard
  (`AudioState::thunder`, from `world::nearest_of_strike`: the channel and
  the strike's part in the cloud over it) are the same line.
  `world::LightningLimit` keeps it safe to look at, per strike and at the
  source: of the strikes that begin, at most two in any second are shown
  (one past that is not shown at all), and a strike shown only fades (its
  later pulses are levelled, and one gone for a frame, as when another
  strike takes its cell or the clock is put back, stays out), so the clouds' glow, the bolt and the land's
  flash, all from the cells' `flash` and `ground_flash`, brighten at most
  that often however many storms stand round. `editor::weather_storms`
  runs it on the cells listed, then makes the grounded strike that lights
  the land at the camera most the sky's, by `LightningLimit::bolt`: the
  one drawn stays the one while it is lit, and one not taken the frame it
  came is never drawn late (`Sky::bolt_top`, `bolt_foot` set
  on the terrain under it, `bolt_light` the ground flash squared,
  `bolt_seed` its number). The renderer makes its shape on the CPU the
  frames it is lit and not too faint to see (src/bolt_shape.h: a main
  channel of 97 points, wandering by 25 knots and crooked between them
  (each piece halved twice, its middle thrown aside by up to a quarter of
  its length: no straight run longer than a few tens of metres, as a real
  channel), and three fainter side channels of 25, each from its own
  stretch of the main one (two knots at least between two starts) and to
  its own side (72 degrees at least between two, so they part at once), the same
  all through the strike, with a ball round each run of 7 points, 28 in
  all, one ball round the whole, and the camera's distance to its nearest
  segment) and uploads them after the storms in SkyParams; `bolt_glow`
  (sky_common.slang) draws it after the fog and clouds in `under_sky`: a
  ray past the whole bolt's ball pays one test; else it tests the 28 balls
  and only the segments of those it passes, takes
  the brightest segment (no beads where two meet), each at least a pixel
  wide and fainter by its width there (no crawl far off) with a soft glow
  round it in metres (half at 4 m, gone at 40 m: the same band at any
  picture size), hidden by anything nearer along the ray and by
  the cloud before it (the share, by distance, of the cloud along the ray
  that lies in front: a bolt down a rain shaft shows through the rain, the
  tower behind it hides nothing), dimmed by the fog and by the air (half gone in about
  5.5 km), and no brighter on screen for a night's exposure
  (`glare_seen`, which holds the storms' cloud glow down the same way).
  Nothing is paid with no bolt lit; particles draw none over themselves.
  Not yet: a mirror's or water's image shows no bolt and water takes no
  land flash.
  The land's flash is its own light, `Lighting::flash`:
  `world::lightning_on_land` (the brightest strike round the camera, one
  kept in its cloud a quarter of a bolt, less by the fourth power of the
  distance past 4 km) times `k_lightning_land`. It reaches shading as
  `flash_light` (common.slang, FrameConstants `ground_light.w`: from overhead, steeper than the sky's light, so the land keeps its shape), added in
  resolve.slang (and by hair, particles and scatter after their ambient
  light) by how open the sky is after the voxel world's light is
  mixed in (so it shows where that light is trusted too, and does not dim
  reflections), and the fog in `fog_color`, for that frame only: never
  the voxel world's light (which would keep it for seconds) nor what
  night vision goes by, and the renderer caps it by the frame's exposure
  (`flash_seen`: a white surface never past 0.2 before tone mapping),
  so a night's flash lights the land without whiting the screen out and
  a day's is a flicker. `RenderSettings::lightning` turns the bolt and
  the land's flash off (`last_frame.sky.lightning`). Voxel-cone reflections
  follow the dry roughness, so rain does not put a cone on every open
  pixel (the wet gloss shows in screen and sky reflections). `apply_falling`
  draws rain streaks or snowflakes on five cylinders round the camera (1.5
  to 24 m), a hash per cell of a fixed size per cylinder, falling whole
  cells per 64 s cycle so the time wraps without a jump, the drops and
  their streaks leaning with the wind (a bounded shear, so cells never fold
  across columns; not carried round, which would differ by view), none
  where sheltered: no particles, no history. Within 30 degrees of straight
  up or down the cylinders ease out (seen from under, their cells crowd into
  a ring round an empty middle and a flake on an upright wall is squashed;
  at the feet no rain fell in a round patch) and four level sheets of drops
  take over, falling down a span over the eye (12.8 m; 2 m under it looking
  down, where they reach out to 49 degrees: the nearest cylinder is under
  the ground at the feet), a whole number of spans a cycle, new drops each
  pass: a sheet coming down at the eye spreads as real drops do (a rain
  streak there lies out from the view's middle as its drop does, straight,
  its length by one rule up and down, at most 0.3 of its cell: shorter at
  the feet, they stood in a dry circle). Where the ground (or a ceiling) cuts the sheets' span short each sheet fades out as it meets it, and the four sheets' fades are scaled to their mean over a pass (`even`), so as much falls at the feet at every moment: cut off whole, it came and went by a third. By day a
  drop against something as bright as its own light (the sky, a shining wet
  road) is drawn dark and up to three times plainer (`drop_look`, once a
  pixel from the colour before any drops: half of what is behind it; a flake
  against the sky a grey speck), light against anything darker or far
  brighter (a sunlit wall, a lamp), so it is seldom drawn at the brightness
  behind it; at night as lit. A streak seen from under is as long as a drop
  falls in a tenth of a second. Snow looking up falls down a short span
  (3.2 m) as clumps of 2.5 to 9 mm, near enough to be several pixels
  across (radii; the cylinders' flakes up to 1.7 times theirs looking up);
  a flake is dark from under against a sky over half as bright as its own
  light, and under cloud takes none of the sun's light then (added over the
  dark it came out at the sky's own brightness); its glow towards the sun
  is bounded. The sheets stand in the world (the camera's wrapped place and
  height are in their cells and fall), and in a gale their flakes smear
  along the wind (at most 0.3 of a cell long, each kept whole in its cell by a margin of
  its own reach either way: one margin for both ways stood them in rows). Under a
  storm's middle its rain and the cloud's base take less of the sky's light
  (`k_storm_core_dark`). Settings `precipitation`, `wet_surfaces`,
  `weather_cover`. Not yet: ripples, splashes, drips, wet voxel colours for
  GI, snow depth (it is a coat, not a volume).

## The ground recipe (living-ground plan, piece 9a)

The authored ground can be made by a recipe (`world::GroundRecipe`,
`engine/world/include/giant/world/ground_recipe.h`, kept in `Scene::recipe`
and in a world's index, key `ground_recipe`): an ordered list of steps,
none of which changes a file, so a height map can be swapped, a step
moved, turned off or given other numbers, and the ground follows.

- **Steps.** `import` lays a height map over a rectangle and replaces what
  the steps before left there; `stamp` adds the map instead; `noise`
  (fractal, rolling or ridged, the same on every machine), `terrace`,
  `raise` and `flatten` shape what lies under them. Each has a `strength`,
  may lie inside an `outline` (a polygon on the ground) and fades in over
  `falloff` metres from its edge. A step is a pure function of a place and
  the height under it (`recipe_step_height`), so the recipe's ground at any
  point is known without its neighbours (`recipe_height`).
- **Rivers and paths (piece 11).** A `river` or `path` step follows a
  centripetal Catmull-Rom spline through its `path` points (each with a
  width), sampled a metre apart, and reads the ground the steps before it
  leave at each sample (`prepare_recipe`, once a command, into a
  `RecipeChannel` with its samples binned for the nearest-point look-up;
  then each height is still a function of its place and the height under
  it). A river's water is the best least-squares level that never rises
  downstream (pool-adjacent-violators), 0.4 m under the ground it follows,
  so it cuts through humps and stands in dips as pools. Each sample is
  classed by its water's fall over five widths (Montgomery and Buffington:
  pool under 0.1%, pool-riffle under 1.5%, plane-bed under 3%, step-pool
  under 7.5%, cascade beyond, falls where it drops more than 1 in 2 over a
  width), stretches shorter than a width taken into the one before, and
  its bed carved to match: pools 1.5 depths deep, pools and riffles every
  six widths, steps every two and a half widths each level to its lip with
  a pool scoured below, a cascade's boulder bed (its `seed`'s noise), a
  plunge pool below a fall as deep as half the drop (at most three depths).
  Beds are blended over a width either side where one class meets another
  (not at a fall). Across, the bed rises as a parabola to an edge 0.3 m over
  the water; past the edge the ground is brought to the edge, fading out
  over the falloff (at most 256 m): where the river runs, low banks are
  built up so its water stays in its channel; where it pools (blended over
  a width), the ground is only cut and the water stands over it as a lake.
  Where two bends come close, a river takes the lowest of what each makes
  (no seam). Lengths are square roots and the pool-riffle wave a smoothed
  triangle, so the shape is the same on every machine (no hypot or cos). A path's level is the ground
  averaged over two widths either side (its widest; 5 m at least), held to its steepest grade both ways, flat
  across with a 2% crown, cut and built to over its falloff. Because a
  river or path reads all its length, a change anywhere under its area
  makes its whole area change (`recipe_changed_area`, and the editor for
  maps that changed).
- **Trails and roads (roads piece 1).** A path step's `surface` is plain,
  trail or road (`engine/world/include/giant/world/roads.h`). A trail is
  worn `dip` metres down in its middle (a parabola to its sides) in place of
  the crown. A trail or road with a `layer` paints that terrain layer over
  itself, fading over `edge` metres past its sides (a trail's side wanders
  by a third of the edge, from recipe_noise): the editor's TerrainPaintSync
  raises that layer's weight in the tiles it hands the renderer, never in
  the terrain's stored paint, so moving a path moves its paint and keeps the
  hand painting. Each path's spline segments are listed by the tiles they
  reach when the paths change, so a tile's path paint costs the segments
  over it. Dense scatter layers keep off trails and roads (`keep_off_paths`,
  default on) through the grass mask, where the cover is over a half; the
  mask holds the paths as it holds water, and a moved path makes only its
  old and new boxes' tiles again. The editor's path pen (Terrain panel,
  "Draw trail" / "Draw road"; `editor/src/path_draw_tool.h`) lays points
  with clicks on the ground and adds the step with set_ground_recipe.
- **Road meshes (roads piece 2).** A road step also lays a mesh along its
  spline (`editor/src/road_meshes.h`): one a road a terrain tile, made of
  the spline pieces whose middle lies over the tile, each sample a row of
  points across (about a ground sample apart, 3 to 33) on the ground the
  recipe flattened and crowned (`Terrain::height_at`, lifted 4 cm), a
  0.35 m wall down each side so the edge meets ground falling away, uvs in
  metres over `road.tiling`. The heights are read on the main thread (at
  most 4 tiles and 0.3 ms a frame, about 850 points a tile of a 12 m road),
  nearest the camera first, only tiles with ground and where the near
  ground draws (FarGround::draws_tile); the meshes are made, cluster built
  (each strip's first and last rows locked, so tiles meet at every level
  of detail) and packed (`Renderer::prepare_mesh`) on two workers; a
  tile's old mesh draws until the new one can. A tile is made again when
  its stretch's samples change (keyed, with one sample either side for the
  rows' directions) or the ground its rows read changes
  (TerrainMeshes::last_changes: sculpting, stomps; a change marks only the
  tiles whose read box reaches it), and the road follows the new ground. A
  waiting tile keeps its place when marked again. A road changed is worked
  out again alone; its look (`road`: colour, roughness, maps) is read at
  draw time: changing it remakes no mesh, and is one undo step like any. Drawn with the tile's ground
  (`always_mesh`, not `ground`: its colour wins a voxel they share), so it
  shows where the near ground's tile does. Its blended edge is the step's
  painted `layer` (a shoulder fading over `edge`). The road is never under
  its ground: each square of a strip reads the ground at nine places inside
  it and rises to clear them by `k_lift` (a footprint's or a crater's bend
  between its points; a tile reads one row past its ends, so two tiles
  agree on the row they share), and its instances are `laid`
  (`render::Instance::laid`): in the eye's and mirrors' views the raster
  takes its depth, at each pixel, from itself a detail error and a pixel
  higher (FrameConstants::grow w, raster.slang's clip_position: the vertex's
  depth as if slid towards the eye by that height over the eye's height
  above it, a quarter of the way at most), since past where
  its lift is a pixel the ground's far triangles would otherwise show
  through. Where it is drawn does not move; shadows take its own depth. Contact shadows,
  found in the drawn depth, are left off a laid mesh's own surface (seen
  low along it, the raised depth shadowed the road with itself in a dark
  stippled streak); the sun's shadow pages still fall on it.
  A laid mesh whose material has no base colour image (a road given no
  `road.maps`) gets tarmac's grain from resolve.slang (common.slang's
  `laid_grain`): stones set in bitumen at two sizes (a 256th and a 96th
  of a repeat: one stone's middle a cell, the nearest the stone, the
  bitumen where the next is as near), then long worn patches and stretches
  of older and newer surface seen from far, on its colour
  and roughness, each fading to its mean as its cells near a pixel's
  width, so nothing finer than a pixel shimmers. No texture, no memory.
  A road's side frays into the ground (`road.soft_edge`, 0 to 1): the
  mesh's edge vertices, and its wall's, carry a mark in their u, a whole
  4096 texture repeats out for each of up to 7 levels (`k_road_soft_shift`;
  a wrapped texture does not see it, and levels of detail keep it, since
  the simplifier only joins a vertex to another, and a soft edge's
  vertices and the next ones in are locked). The shaders take it off
  again (common.slang's `laid_uv`) and mix the corners' softness over the
  triangle: terrain.slang's pass shades such a pixel as the ground under
  it, at its place in the world, with the ground's layers and paint, and
  writes how much of the ground shows (`laid_ground_share`: none in from
  the edge, all at it, ragged by a noise fixed in the world, its cells
  repeating with the place's 4096 m) where the ground's own pixels keep
  far grass's light, negative to tell the two apart; resolve.slang mixes
  the road's colour, roughness and normal with it. The road's wall is
  shaded as level ground, not a cliff's layers. A road pixel with none of
  the ground showing is left to the ground among its other samples, as
  any mesh's edge is. No vertex is added and no
  pass: the cost is the ground's shading on the roads' outermost strip.
  (A ground with no layers has no such pass and nothing to fray into:
  the edge stays hard there.)
  An edge point lying on another road's surface (or on a far part of its
  own road, a loop) is left hard, so roads join without a verge between
  them (past a road's very end is not on it; each road lies 12 mm over
  the one given before it, of every five, so crossing surfaces never
  share a height and flicker, and such an edge point dips 8 mm under
  the lowest a road lies there, so the upper road meets the lower as one
  surface and its step and wall draw no line across it); a tile is made again when
  another road's stretch on a tile beside it, coming within its own
  roads' box, changes.
- **Stomped roads and trails (roads piece 3).** While simulating, each
  dent pressed (PhysicsState::take_dents: a crater, a footprint) is looked
  at by `editor/src/road_scars.h`: where a road's cover under it (its
  middle and eight points round its bowl) is 0.3 or more it cracks (a
  cracks decal 2.6 radii across, stretched along a footprint, and a
  darker broken middle) and throws chunks over the rim (2 to 12 slabs of
  the road's look, 0.15 to 3 m, tilted, laid on the ground: no bodies, as
  rubble); on a trail it churns a wet dark mud splat. The road's mesh
  bends into the dent by itself (road meshes follow the ground). Nothing
  is left floating: a decal's box spans the ground under its stamp (its
  middle and three rings round it: a deep crater's floor and rim, a
  slope); a later dent clears the scars wholly inside its bowl (its
  ellipse, for a footprint), crushes the chunks in it, lays the chunks
  within its reach on the ground as it now is (no corner of a tilted slab
  under it) and fits the boxes of the decals it reaches again. At most
  1,024 scars (about 1.2 MB; the oldest dropped); stopping the simulation,
  a stop and start within a frame (a game loaded) or another scene clears
  them (the ground goes back too). The roads and trails they look at are
  followed every frame (worked out again when the recipe changes, never
  first on a stomp's frame). Drawn with their cell's ground, as its first
  decals and instances: scars laid again (the same count) are made again
  in place with the ground; a cell that gains or loses a scar or a chunk
  is rebuilt whole (once a footprint on a road; a crater's frame, the few
  cells it scars). Ground changed by other than a dent (water wearing it)
  does not lay chunks again. `get_terrain`'s `roads` counts them.
- **Worn roads and trails (roads piece 5).** A trail's or road's `wear`
  (0, new, to 1) scatters decals along it (`editor/src/road_wear.h`): a
  slot a metre of the path, rolled for each kind from a hash of where the
  path starts and ends (its first two points, its last and how many: roads
  branching from one point, or sharing their first points, wear apart) and
  the metre, so the same path wears the same each time,
  however and in whatever order its tiles are made; an edit upstream
  moves what lies past it (the tiles' keys hold where along the path
  their pieces lie). At wear 1, a road has a crack
  every 12 m (a cracks decal 1.5 to 4 m), a patch every 25 m (a
  rectangle of newer, darker asphalt or an older, paler fill, turned
  along it) and a pothole every 30 m (a splat hole decal 0.5 to 1.6 m,
  6 to 18 cm deep); a trail has a pair of wheel ruts every 15 m (soft
  disc holes 3 to 8 m long, 4 to 9 cm deep, a cart's track apart) and a
  wet mud hole every 30 m. Each lies wholly on the surface, between the
  path's ends (its stamp's reach across, a turned patch's corners and, on
  a bend, how far a straight stamp strays: half its length times how far
  the heading turns within 4 m; ruts shortened on bends; none where it
  does not fit), its box fitted
  to the ground under it from 0.5 m below to 0.3 m above (so it stamps
  the road's mesh and the ground, not what stands on it). Made a 64 m
  tile at a time, only within 320 m of the camera, nearest first, 0.25 ms
  a frame (all at once behind a loading screen): a tile crossed by many
  paths is made a piece of a path at a time over several frames and shown
  only when whole, and at most 4 cells are drawn anew a frame for wear
  that came out otherwise, came or went (each such cell's ground is made
  again; one whose decals came out the same is left; a deleted worn road's
  wear goes a few cells a frame). Tiles past the reach are
  dropped once out of date, and all past it and a tile more. A tile is
  made again when its paths, their wear or look (each path's own: a
  change to one leaves the others' tiles), or its ground or a
  neighbour's changes. While simulating, a dent clears the wear
  wholly inside its bowl (its scar takes the place) and the tiles it
  reaches are made again on the dented ground (the cleared ones left
  out; its outline, a rectangle's corners, all inside the bowl's
  ellipse). The run's dents (the newest 4,096) are kept, so a tile made
  later (half made when the dent landed, or out of reach then) leaves out
  what lies in their bowls too; a stop, a new run or another scene brings
  it all back. Drawn with
  the cell's ground as its decals, as the scars are. `get_terrain`'s
  `roads.wear` counts the tiles, decals and those cleared.
- **Baked stretches (roads piece 7).** `bake_path` freezes a stretch of a
  path step (`[from, to)` metres along its spline; `next` bakes on from
  where the last stretch ends, `whole` all of it; parts already baked are
  skipped and the gaps between become stretches) into the step itself:
  `RecipeStep::baked` (`ground_recipe.h`), saved with the recipe a line
  of text each (a decal `"x z yaw along across shape r g b opacity
  roughness softness depth seed"`, an item `"layer item x z scale yaw
  align sink"` naming its layer by the stretch's `layers`). What is frozen is what the rules put there at that moment:
  the wear decals RoadWear lays on those slots (`RoadWear::bake`, no dent
  pressed), and the placements of the graph layers that the along nodes
  make there, found by placing each cell of the stretch's corridor twice,
  with the features as they are and with the stretch marked baked (the
  along node places nothing on a line's baked ranges), and keeping the
  difference (`scatter_frozen`, only layers with an along node aimed at
  paths, hidden ones too; a layer thinned or kept apart from those
  points may then place a few more there, which stay procedural). The
  rules then leave a baked stretch alone: its slots lay no wear (the tile
  draws the stretch's own decals, binned by the cell their middles lie in,
  wherever the path has gone since; each decal's id, for what a dent
  cleared this run, is a hash of the decal itself) and its along points
  place nothing (the layer of each frozen item, by name, places it after
  its graph's own points, `ScatterFeatures::baked`, even once no node reads
  paths; a disabled step's are not placed). Baked things stand on the ground as it is:
  a decal's box is fitted to it when its tile is made, an item stood on
  it (its height and lean read there, its sink kept), so a sculpt or a
  kept crater never leaves one floating. While simulating, the run's
  dents clear baked wear and crush baked things as they do procedural
  ones; `keep_damage` takes those away from the stretches for good, by
  the same rules (things by the scatter's crushers, decals by the wear's
  dents; the dents binned by 32 m squares; a step with none crushed left
  shared; in its undo step; `baked_crushed` counts them), and `unbake_path` hands a
  stretch back to the rules (crushed things come back, as the rules have
  them). A step's stretches are shared by its copies until one is edited
  (`BakedStretches`), so the recipe copied for undo, by the panel each
  frame and into the scatter's world costs nothing more for a baked road,
  and comparing two copies is one pointer (RoadWear and the scatter's
  world take the new list when a copy compares alike, so they compare a
  pointer the frames after). Numbers are written as the shortest decimal
  that reads back the same (about 100 bytes a decal, 70 a thing).
  Limits a path: 1,024 stretches, 65,536 decals and 65,536 things (a bake
  past them is refused as soon as its count passes them). In an open world the ground along the
  stretch must be loaded (else refused: what stands there cannot be
  known). Edit costs (not per frame): `bake_path` runs on the main thread,
  two placements of each along layer per corridor cell (about a second for
  a few kilometres of road with four layers; bake long roads a stretch at
  a time with `next`), and RoadWear bins every path's baked decals again
  the frame a bake changes (a few ms for tens of thousands). Known limits:
  stretches are metres from the path's start, so a point added or moved
  before a baked stretch shifts where its rules skip while its frozen
  things stay (unbake and bake it again); a layer that avoids a baked layer does not see its
  frozen things; the far scatter's canopies do not hold them (trailside
  things are lower than canopies keep anyway). The panel sends its edits
  with each path's stretches named by their step (`set_ground_recipe`'s
  `baked_from`), not as text: a slider tick over 16 km of baked roads
  (7,000 things) went from 830 ms to 34 ms in the sanitized debug build.
  Stress test (`roads stress` in the editor tests, debug build): eight
  crossing 2 km roads and trails baked whole (1,700 decals, 7,100 things,
  790 KB of text) in 2 s; a steady frame's wear 0.09 ms and the scatter's
  world check 0.005 ms; 600 stomps in one frame 1.7 ms of wear; keeping
  them 18 ms.
- **The water a river carries (piece 11b).** `recipe_waters`
  (`engine/world/include/giant/world/recipe_water.h`) makes, from each
  river step's channel and the ground as the recipe has just left it, a
  river body for each run between pools (points a width apart, at its
  levels, as wide as the parabola of its channel is at the water, its
  speed by Manning's rule from its mean depth and fall, n 0.035 or 0.07
  weighted by length, 0.035 or 0.07 where it has steps or boulders, its
  fall leaving falls out; the water look's foam already follows a level
  falling faster than 2 cm a metre). A body keeps every sample where the
  class changes, so a fall runs from its lip to its foot over a metre,
  and one wherever its level has fallen 10 cm since the last (more if the
  body would pass half its 4096 points by fall) (drawn
  straight between points, a bending fall would stand off its banks), and
  it stops where there is no ground and begins again past it; runs reach
  the pools' first and last samples and, where the pool's lake was made,
  on into it until clear of
  its lake's walls (below) by two terrain samples more, measured straight
  so bends and a widening channel are followed: the river's surface is
  laid over the lake's edge (no dry strip between; water has no depth of
  its own, so one of the two shows, no flicker), its points in the pool
  upstream at the lake's level, in the pool downstream falling to its
  lake's level at its end, as wide there, and along the running samples
  next to the pool that stand level with its lake, as the walls reach
  across (the channel's width and six samples, so no dry notch beside it
  where the lake spreads wider than the river's water), its waves 0.5 as the lake's, and its speed
  from the running stretch alone (the drawn river carries its current out
  into the lake as a plume, W4c below). Each pool 0.25 m deep
  or more gets a lake at its lowest (last) level, since a pool's level
  still falls a little along it and its banks stand only the 0.4 m
  freeboard over it: the basin that level fills from the pool's deepest
  sample left off the walls (hydrology's flood and `basin_outline`, round
  bends and the dip's ends too), looked for over the whole tiles at least
  256 m round the pool (16 M samples at most), with the river's channel
  outside the pool walled off so the water does not run down it, where
  the river's level is more than 5 cm off the lake's (where it runs level
  with it, within 200 m of the pool, the lake spreads round it: a wall
  there would leave a dry ring round the river inside the lake; the
  river's own first and last samples and other pools are always walled).
  A lake
  is left out, with its reason in `water_left_out`, when it is too
  shallow, too big to look at, has no sample off the walls, spreads to
  the edge of the ground looked at or onto missing ground, or its shore
  crosses itself. They carry `Water::from_recipe` and are made again when
  the recipe or its ground changes, in the same undo step; where they come
  out the same the list is left alone (order and all), and other water is
  kept. A river below full strength carries none (its banks are not all
  built). A call that changes neither the steps nor the ground makes no
  water and so reports no `water_left_out`; hand sculpting under a river
  does not remake its water until the recipe next changes.
- **Rain (piece 12).** An `erode` step wears the ground inside its outline
  (at most 512 m across each way): `amount` drops a square metre (0.05
  to 4) fall where `seed` puts them on a 1 m grid over the outline's box,
  and each runs downhill for up to 64 steps (after Beyer 2015: it keeps
  0.3 of its way, soil taken where it speeds up, at most what it fell and
  0.5 m a step, from the samples less than 3 m from the corner it left,
  and laid down where it slows or climbs;
  what it still carries when it dries out stays where it stopped, and
  what it carries as it runs off the grid stays at the grid's edge: no
  soil is lost, and the edge is not cut into a trench). What the rain did is then
  smoothed twice (1 2 1 each way): gullies, many drops' work, stay; a
  lone drop's pit or mound goes (with a twentieth of its way kept, 32
  steps and no smoothing, a steep slope came out pitted all over, bumpy
  from afar). `prepare_recipe` works it out
  once from the ground the steps before leave, as a grid of what changed
  (`RecipeChannel::change`), which the step adds, bilinearly, faded in
  over its falloff; like a river it reads all its area (its grid, 4 m
  past the outline's box: `recipe_step_reads`), so a change anywhere
  there moves all of it. A command works out only the rivers, paths and
  erode steps whose area reaches the tiles it makes again, those a later
  one it works out reads, and every river of the new list (their water),
  and reads at each place only the steps whose area reaches it. Drops are placed by an integer hash
  and worked with + - * / and sqrt alone, so the same seed wears the same
  ground everywhere. Its cost, the grid's heights through the steps before
  and every drop's steps, counts in `k_max_recipe_work` (the most rain
  over the largest outline is about 4.5 s in a release build, and a
  command works it out for the recipe as it was and as it is). At 1 drop a
  square metre a slope of rolling hills loses about 0.15 m on average,
  gullies up to about 2.4 m, and all of it is laid down again below.
- **The ground follows by the difference.** `set_ground_recipe` takes the
  whole list. Each height in reach becomes `height + (recipe as it is -
  recipe as it was)` there, so what was sculpted by hand on top of the
  recipe keeps its shape. Only tiles touching the area of the steps that
  differ are made again (`recipe_changed_area`: the steps between those
  the two lists start with and end with alike, so a step put in the middle
  or a name changed costs only its own ground), and the steps both lists
  start with are worked out once a sample. The editor remembers the maps
  the ground was last made with, so a map saved again from another tool
  moves the ground by what changed in it (give the same list again). An
  import step makes tiles where its rectangle has none; the others shape
  the tiles there are. One undo step puts back the tiles, the list and the
  maps remembered.
- **Maps noticed across sessions.** A step with a map keeps the mark
  (`height_map_mark`, `made_with`) of the map its ground was made with. A
  scene opened again whose map no longer has that mark gets a warning from
  `set_ground_recipe` (`maps_changed_unseen`): the old map is gone, so the
  ground there is left as it made it and follows the new one from then on.
- **In the editor.** The Scene panel's "Ground recipe" lists the steps:
  turn one off, move it, change its numbers (the ground is made again when
  a number is let go, not each frame), keep it round the camera, add
  noise, terraces, raises, flattening, rain (256 m round the camera) or a
  height map. Outlines of other
  shapes and exact rectangles are set over MCP.
- **The same on every machine.** `ground_recipe.cpp` is built with no
  fused multiply-adds (`-ffp-contract=off`), and a test holds the noise to
  fixed numbers, so ground made on one processor is the ground worked out
  on another.
- **An open world.** Ground in the world's files that the changed steps
  reach and that is not loaded is brought in first
  (`WorldStreaming::bring`: read before the near cells, whatever the
  distance, and kept while asked for): `set_ground_recipe` then changes
  nothing and fails with "loading ground", and the same steps given again
  once it is in are taken (the Scene panel gives them again by itself).
  The changed tiles stay loaded as unsaved edits until the world is saved.
  At most 4096 cells of ground a command at 64 samples a tile (1024 at
  128), and no more work than the command may then do: both are checked
  before anything is loaded. A call that ends any other way lets go of
  what an earlier one asked for; the panel gives the steps again only once
  the ground asked for is in, and drops them if the scene or its recipe
  changes meanwhile.
- **Limits for now.** The work is done between frames on the main thread
  under the caps of the other terrain commands (4096 tiles a command) and
  its own (`k_max_recipe_work`: heights taken through steps and drops'
  steps, about 10 s in a release build at the worst); every map is read again each command. Ground
  brought in for a change is read and changed between frames like any
  other; a very large world is changed a region at a time (4096 cells). Maps are
  .r16, .raw, .pgm and .png (8 or 16 bits, `texture::decode_grey16`; a
  colour image's grey); EXR is not read yet. The maps the ground was made with are remembered only
  while the editor runs: a map saved again while its scene was closed is
  noticed by its mark but cannot be followed (see above), and one whose
  file is gone leaves its step out of "the recipe as it was".

## Physics (N4 part 1)

`giant::sim` holds the physics world (`sim/physics.h`), Jolt underneath
and kept private: callers see plain types (`BodyDesc` of box, sphere,
capsule, convex hull and height-field parts; `BodyId`; `RayHit`). Jolt is
built in double precision, so bodies sit at world positions tens of
kilometres out without a moving origin. A world reaches `k_world_reach`
(core/math.h: 100,000 km from the origin along each axis) and every
system refuses places past it alike; `tools/far_world_probe.py` builds
and plays the same small world at the centre and out to there and
compares (ground, bodies at rest, a lake, the player, a giant, pictures,
saving). Steps are fixed at 1/60 s, at most
four a call (the rest is dropped and counted, so a slow frame never
snowballs into more work), and run on a `JobSystem` of their own: the
editor gives physics half the cores, two to four, so it never waits on
the voxel, scatter or terrain workers.

`ScenePhysics` (`sim/scene_physics.h`) keeps the physics world in step
with a `world::Scene`: each entity whose shape collides gets a body made
from what the renderer draws (a cube a box, a sphere a ball or, scaled
unevenly, a hull, a plane a 0.5 m slab whose top is the plane, a kit one
fixed compound of its pieces; sizes under a millimetre count as one), and
each terrain tile a height field of its own samples plus its +x and +z
neighbours' edge (the same triangles the mesh draws). It reads the change
list the frame took (`SceneFrame::take_for_followers`) and the terrain's
own second change log (`Terrain::take_physics_changes`), so a frame looks
at what changed, not the scene's size; a moved entity is teleported, a
resized one remade, and a body that goes or moves wakes what slept on it.
`Entity::body` says how an entity collides (`fixed`, `dynamic`, `none`)
and `Entity::mass` its weight (0: from its size, water's density); both
are saved only when not the default. Meshes and decals do not collide
yet, and kits stay fixed whatever their body (they break rather than
fall, N4 part 4).

Simulated motion never goes into the scene. The dynamic bodies' places
are poses beside it (`ScenePhysics::poses`), and the editor draws those
entities there (`scene_frame`'s `poses`, rebuilding the cells of the ones
that moved); the scene keeps where things were put, which is what undo,
saving and streaming see. Simulating in the editor
(`editor/src/physics_state.h`) is view state, like a play button: stopping
drops the poses and puts the bodies back where the scene has them. The
bodies follow the scene while stopped too, so starting costs nothing and a
raycast answers at once. A body remade while simulating (its size, body
or mass edited) starts again from where the scene has the entity.

Ragdolls (C8a). `PhysicsWorld::add_ragdoll` makes a tree of dynamic
bodies (bones, parents first, at most 128) joined each to its parent at
its own origin by a swing-twist joint: a cone the bone may lean within and
limits on its twist about its own axis, about where it is placed or about
a `centre` given (a ragdoll made mid-stride keeps its rest pose's limits).
A bone and its parent never collide (they overlap at the joint; a group
filter per ragdoll), nor do pairs the description lists (`no_collide`:
thighs at the hips, a spine's short bones); other bones, and other
ragdolls, do, and a hard contact between two bones of one ragdoll is not
reported as a hit. Limp it falls as
bodies do, a little friction in each joint. `drive_ragdoll` turns each
joint's motor on toward a turn in its parent's space, as a spring of a
frequency, damping and most torque (an active ragdoll: it follows a pose
and is still pushed about; a motor sags under load as a spring does, less
the stiffer); a new target wakes it, the same one leaves it asleep;
`relax_ragdoll` lets it go limp. A turn asked for outside a joint's limits
is driven to as near as they allow. The root is not driven: its mover
sets its body's velocity. `move_ragdoll` places the whole of it as one
piece (a bone alone is not placed: `set_transform` and `move_kinematic`
leave bones be, as a bone moved alone tears its joints). Bones are bodies like any other with the ragdoll's `user`
(`ragdoll_bodies`, `ragdoll_bone`: rays, contacts, `add_impulse` and
`state` work on them), but `remove` leaves them: they go with
`remove_ragdoll`. A description that cannot be is refused whole. `clear`
lets every ragdoll go (their owner sees `clears()` move on and forgets
them; `ScenePhysics::clear` only takes the fresh-world path when every
body is accounted for, so the editor's physics counts the bones,
`ragdoll_bones()`, into `others` with the forest's trunks). A bone with a
`hinge_axis` folds one way (an elbow, a knee): up to `swing_degrees`
either way about that axis and `side_degrees` the other way (0: not at
all), so a knee that folds 140 degrees is a hinge of 70 whose `centre` is
the leg half folded. `sim` does not see
`anim`: the editor builds descriptions from skeletons.

Editor ragdolls (C8b, `editor/src/ragdoll_state.h`).
`ragdoll_entity` makes a visible skinned mesh entity a ragdoll while
simulating, as it is posed and drawn at that moment (a walker where it
walks, with its velocity; it walks no more). Bones come from the capsules
fitted round the joints at import (the hit shapes): a joint gets a body
when its capsule is at least a twenty-fifth of the character's size, so
fingers and toes ride the hand and foot (every joint follows its own bone
or the nearest above it, keeping its place in that bone's space); mass is
the capsule's volume as water, none lighter than a fiftieth of the
heaviest. Joints are told apart by name (`RagdollState::kind_of`: the
Mixamo, Unreal and Blender names): forearms and shins are hinges folding
140 degrees, forward and back (the character faces +z; the axis is square
to the bone at rest and to that way), the rest cones about the rest pose
(`limits_of`). Bones that overlap in the rest pose, hang from the same
bone, or are two apart never collide. Each frame after the physics steps,
a ragdoll whose bodies are awake hands its joints' model matrices to the
animation (`AnimationState::hold_pose` / `set_held_pose` /
`release_pose` (which can fade from a pose given: getting up, below): a pose from outside shown instead of the clips' or the
matcher's: a clip's time moves on underneath, a matcher waits; posed when due, as any other,
and only when it changed: one asleep works out no pose; its size on
screen for animation LOD is told from where it is drawn), and is drawn where
its first bone has carried the entity's transform (`RagdollState::poses`,
handed to the scene frame, the occluders and the hair before the walkers'
poses; always marked moving). The scene keeps where the entity was put.
While it is one it has no hit capsules: bullets meet the bones' bodies (as
flesh, naming the entity, and the bone's joint and its zone by the file's
zone map: `PhysicsState::ragdoll_joint`) and push them. Let go (`stop_ragdoll`, the
simulation stopped, another scene, a game loaded, the entity hidden,
removed or drawing another file) it stands where the scene has it and its
clips pose it again (one with nothing to play is animated no more). Each
bone starts moving as its joint was, over the character's velocity: the
animation keeps the pose it worked out before the one it shows
(`Animated::before`, `moved_seconds` apart; none across a cut: a clip
started, the matcher taking over), and a bone's speed (at its middle) and
spin are the change between the two, when they are a moment apart (at most
half a second: animation LOD poses far ones seldom) and fresh (worked out
within a quarter second: one long still starts at rest), with no cut
since and the animation not paused. A bone moving faster than 20 m/s or
30 radians a second between the two is a pop, not motion (a loop whose
end does not meet its start): the whole character starts as one then (a
smaller pop still passes for motion: two poses cannot tell). Every
`play_animation` and `blend_animations` call is a cut, so one driven by
such calls each frame starts at rest. Not for a mirrored character. Limits:
let go standing straight on level ground it can balance on its
shins; joints give some degrees under hard landings.

Shots and blasts drop characters (C8b part 2; `connect_blows`). A shot
whose hit on a standing character's capsule gives it
`RagdollState::Settings::shot_drop` N s or more (`knock`) and a blast
(`impact`) that reaches its nearest capsule with `blast_drop` (`blast`)
only ask for the drop (a walker has no capsules: a shot meets its body and
pushes the bone nearest the hit, a blast reaches it by its middle): the hit is taken inside the physics' step, and
making a ragdoll (its bodies, and a copy for a character not yet animated)
is main-thread work a crowd would turn into a hitch. Those asked for wait
in a list (1024 at most, oldest first) and `before_step` makes
`starts_per_step` of them (default 4), each pushed by what dropped it:
a shot's impulse on the struck joint's bone where it struck, a blast's
shared among the bones by mass (one asked for twice is made once and
pushed by both). A blast also throws the ragdolls already lying, bone by
bone from its point; no blast throws a body faster than 12 m/s at its
heart, less toward its edge (a blast's impulse is sized for masonry).
The list is first come, first made, with no entry merged: after a blast
in a crowd a later shot's drop waits behind the blast's; a blast passes
through walls; it looks at every skinned character's capsules (no
cull: a blast is rare); one that cannot be made (a file with no capsules
fitted, the 256 reached) costs its turn again each time it is struck. A ragdoll's hit capsules are
forgotten as it starts (`HitTargets::forget`), so a bullet in flight meets
its bones only. Those waiting are stamped with the scene and the run they were asked in
and forgotten when the simulation stops, runs anew or the scene is another; one gone or hidden before its turn
stays as it was. A weaker shot does nothing to a standing character yet
(staggering under the animation is left until a game wants it).

Saved games (C8c part 3). `RagdollState::lies` gives how one lies: its
bones' joints, each bone's body (place, turn, velocities) and how long it
has lain still; a game save keeps that for every ragdoll in a `ragdolls`
section beside the walkers' (and for those of a load still waiting).
Loading lets all go, and once the save's simulation runs again each is
made anew by `RagdollState::resume`: a ragdoll started at rest as the
character is drawn at that moment (`start`), then every bone put where
the save had it (`sim::PhysicsWorld::place_ragdoll`, told it was made
this moment so that what sleeps where the character stood, another
already lying there, is not woken: asleep when it slept, so its time
lying still counts on and one about to get up still does; else moving on
as it moved, a save mid-fall falling on). Four are made a frame
(`GameSaves::ragdolls_per_frame`), each once its entity has been in the
scene a frame, the bodies round it are made (waited for 120 frames at
most), the ground under its hips is in and its file is read
(`RagdollState::ready`, 600 frames more at most); it is asked once.
Skipped: one moved or scaled in the world since, hidden, walking or limp
already, or whose file now makes other bones than those saved (the
joints are compared). Once a body or a ragdoll of the load has been
skipped, what another slept on may not be there: those made after are
made awake, to settle on what is (their time lying starts again). In the
save each bone is a row of numbers (its joint, place and turn; velocity
and spin too for one awake). Limits: joints without a bone of their own
(fingers, toes) ride as the character is posed when made again, not as
they were; the joints' anchors and limits are those of the new start, so
on a rig whose clips move joints apart a sleeper can twitch when woken;
drops asked for and not yet made (a blast's waiting list) are not saved;
the section's text is made on the frame, as the bodies' and walkers' is;
one skipped before those lying on it were made is covered, one skipped
after is not (the one on it sleeps on in the air until touched).

The characters gate (C9, `tools/characters_gate.py`) flies the N3 flight
over that valley with a crowd in its town: the gates' person
(`tools/gate_person.py`, a skinned glTF written from nothing, about 44
thousand triangles, with idle, walk and run clips) as walkers in the
alleys, each wearing hair, motion matched and kept walking (each in its
turn sent to the other end of its way), people standing round the town,
and a few by the street seen close, each one entity whose skin, clothes
and eyes are the three parts of the person's file, with a look apiece
(`parts`). A blast and shots in the street
drop walkers, who lie and get up. It holds the flight to 60 fps without
micro stutter and the characters' own passes ("skin", "character occlusion",
"subsurface scattering", "hair", "hair shadows") to 2.0 ms half a metre
from a face, and checks that all animate, walkers play their walk and
those standing their idle, that from up the river the crowd (drawn with it less drawn
with it hidden) takes under a fiftieth of its triangles and is posed
less than every frame, that
none struck down was left waiting to be made a ragdoll and at least one
got up, and that skin, eyes,
occlusion and hair were there. Off a real GPU the crowd is smaller (the
null device clears every target on the CPU). It does not hold the draw
count still: skin's and hair's passes come and go with what is in view.

Getting up (C8c part 2; `RagdollState::get_up`, the `get_up` command, or
by itself after `Settings::get_up_seconds` at rest, two a step). Only an
entity that can walk rises (body none): it has no body of its own to be
left behind where the scene has it. A ray down from its hips (from 0.3 m
over them, 3 m long, fixed bodies and the ground only: not another lying
under it; else 0.1 m under the hips) finds what its feet come on, it is
handed to the walkers standing there (`WalkerState::resume`, arrived),
facing the way its hips do, or toward its feet lying on its back, its head
on its front, and only then is its ragdoll removed: one the walkers refuse
lies on (and, rising by itself, is asked again after as long). Its pose
as it lay is carried into the space it is drawn in standing and handed to
`AnimationState::release_pose` with a fade: each joint, in its parent's
space, goes from how it lay to what its clips or its matcher give, eased
over `Settings::get_up_fade` (0.8 s), in the pose job, with nothing
allocated after the first time. So what shows does not jump as the ragdoll
is let go, and it ends standing as its animation has it. Limits: there are
no get-up clips, so limbs take the short way and may pass through the
ground; one with nothing to play stands at once at rest; an entity with a
body lies until `stop_ragdoll`; nothing looks for headroom (under a low
fixed roof it stands up through it); one at rest on a crate or a moving
platform comes to stand on the fixed ground under that, if within the
ray; one told to get up in the air has its feet put on the ground under
it.

## The player (N4 part 2)

`PhysicsWorld` also holds characters (`add_character`, `CharacterDesc`):
Jolt's `CharacterVirtual`, a capsule that is moved rather than pushed
about. Each fixed step, before the bodies, a character's velocity comes
from its input (a wanted speed over the ground, reached within a set
acceleration on the ground, slowly in the air, plus a jump asked for in
the last fifth of a second); then it is swept through the world, sliding
along walls, walking up steps, sticking to the floor going down them and
sliding off slopes over its limit. Jolt keeps the speed it was asked for,
not the one it got, so the character keeps both: how it really moved (a
wall stops it) and its own speed up or down (so a step up is never taken
for a leap). Walking up a slope it can stand on that also leans sideways (a giant's
instep), it is asked a little further into the slope across (by the
contact's normal; not on a jump's step, not down a slope): Jolt takes
the part into the slope off, and what is left is the way it was asked
over the ground, so it is not turned off along the slope (nor is that
drift fed back by the speed measured). No speed up or down is added: it
stays on bumpy ground and over crests as before. A kinematic
body inside it lets rays and falling things meet it. `PhysicsWorld::clear` keeps characters, made again where they were.

Play mode in the editor (`editor/src/play_state.h`) puts one on what is
under the camera, turns simulating on and puts the camera at its eyes,
drawn between the last two fixed steps (`PhysicsWorld::step_fraction`) so
it moves smoothly at 144 Hz as at 60, and eased up steps; the window's
relative mouse mode gives the look, and the panels get no mouse and only
key releases meanwhile. Starting never flushes the bodies (a stall in a
world just opened): it queues a frame's share and holds the player at the
camera until no entity waits and the ground under it is in
(`ScenePhysics::entities_waiting`, `ground_waiting`; five seconds at most),
then stands it on what is under the camera. It also holds it
(`hold_character`) while the ground tile under it is still being made
(`ScenePhysics::ground_waiting`), so streaming in never drops it through.
Bodies are drawn between steps too (`PhysicsWorld::drawn`, below), so a
dynamic platform it rides moves with the view.
Like simulating it is view state: stopping removes the character and puts
the camera and simulating back as they were.

### Bodies that go too fast, or fall out of the world

A fixed step finds what a body touches where it is, not what it passes on
the way: a brick at 10 m/s went through a 20 cm floor in 30 of 200 tries.
After each step `stop_gone_through` casts one ray for every awake dynamic
body that moved a tenth of a millimetre or more, from its centre of mass before the
step to after it, against fixed bodies. One whose middle went through
something is put back to where it met it, at its speed, so the next step
strikes, bounces and reports it as any contact. One that was half in already is not put
back at speed (what it touches there did not hold it, and it would repeat
that step for ever, faster and faster): it loses its speed into the surface
and is brought out by at most 5 cm a step. (Stress: 5,145 bricks,
planks, crates, balls and paired plates flung about a room with 20 cm walls
at up to 150 m/s: about half got out before, 0 to 4 now; 5 to 7% of the
step when 2,000 fall at once.) Jolt's own sweep (`LinearCast`) was tried for
all bodies and dropped: small things went through thin lifts and hands under
them, and a big collapse cost 1.7 times as much. It is kept for ragdoll
bones, which a put-back would tear off, and for bodies of up to 64 parts
whose middle is in the air (a hoop, a table).

What moves as it is told (`move_kinematic`: a giant's hand or foot, a lift)
is not stopped by what it meets: `take_along`, before that, looks at each
that moved over 3 cm in the step, and at the bodies in the box it swept. One
whose middle the mover's surface went past, by the way it made as the mover
sees it, is brought out in front, asleep before or not, goes no slower than
the surface there, and is reported as a hit; the look at walls and ground
comes after, so nothing is pressed through one. It is brought straight out of
the surface (what it slid along since stays) and not through another mover (a
palm under the hand that comes down); movers are looked at in the order of
their ids, so two that go past the same thing do so the same on every run. A
ragdoll goes whole, always: all of it is set where it lay before the step,
moved on by the longest way any bone needs (a contact that threw some bones a
step ahead of the rest is undone: its joints were 1.5 m apart). Its bones are
swept by Jolt against where the mover has come to already, which would stop
one lying in a fast hand short of it at each step and make it stiff:
`let_ride`, before the step, takes the sweep off bones that go with a mover,
`end_ride` puts it back. `stop_dolls`, last, brings a ragdoll with a bone
through something fixed (touching it already, a sweep does not see it) out
whole. (Stress: a foot at 20 m/s left 40 of 100 bricks behind, at 80 m/s 90,
now 0 and 8; of 20 ragdolls kicked, swatted or lifted at 40 m/s it went
through all, now 0 to 3; one in a hand at a steady 20 m/s was thrown out, now
moves in it as at rest; 120 limbs swinging through each other give the same
outcome on 1 to 4 threads.) A body a step wakes is known from where it lay by
Jolt's activation listener.

`fall_floor()` is 200 m under the lowest there ever was to come down on:
fixed and kinematic bodies, a lake's or the sea's level. Every 30 steps
dynamic bodies under it, going down, are put to sleep where they are
(`PhysicsStats::fallen`); under it they pass through each other, so they do
not heap up and wake one another. If something lower turns up they fall on.
A walker under it is put back where it last stood on fixed ground with room
to stand, else where the scene has it, else held there until there is ground
(`WalkerState::mind_fall`; `fell`, `lost`); one that falls seven times on one
way gives that way up. The player has `fall_limit` instead (below).

### Drawing bodies between steps

Every loose thing is drawn the way the camera and characters are: between
where it was before the last fixed step and where that step left it,
`step_fraction()` of the way (its turn by slerp, the short way round), so a
crate, rubble, a felled tree or a ragdoll moves as smoothly at 144 or 240 Hz
as at 60, and nothing is guessed ahead or drawn from old frames (no history:
the world is one step behind at most, as the characters already were).
`PhysicsWorld::step` keeps, before the last fixed step of each call only,
the pose of each body awake then (the active list copied into a kept vector,
each pose written by Jolt's body index into a flat array grown as bodies are
made, never in a step: nothing allocated or sorted a frame once warm); after
it, a body that step woke is taken back along its speed (a second pass over
the active list). One put somewhere between steps (`set_transform`,
`move_ragdoll`, `place_ragdoll`) is drawn there at once (a teleport is not
slid to), and one added since is drawn where it was added. `drawn(id)` reads
it without a lock (game thread, between steps) and says `still` once the
last step did not move it. `ScenePhysics` (entities, loose pieces, found by
piece in order) and `Forest` (felled trees) pose what they draw each update
from `drawn` (settings `smooth`, on), keeping a list of bodies still on their
way so frames without a step pose them too, and dropping each once a step
leaves it still: a body at rest costs nothing a frame. Ragdolls (posed once
more where they lie when they fall asleep) and wet bodies' waterlines follow
the same poses.

Characters riding something that moves (carried by it, pulling up onto or
climbing it, or standing or sliding on it; held: nothing) are drawn on it as
it is drawn this frame (`PhysicsWorld::character_drawn`, used by the play
camera, walkers and wet characters): their place on it before and after the
last step, in its frame, blended by `step_fraction()` and put where it is
drawn. A kinematic body sent with `move_kinematic` counts as where it was last
sent (a cutscene's platform, a giant's hand, seat or limb: drawn at the
frame's pose by their animation), one moved by steps alone as `drawn`, another
character's body as that character is drawn; on still ground it is the plain
blend. Getting on or off a ride (a jump off a rising lift, let go from a
hand), the gap between the two is eased out over `k_ride_ease` (0.1 s), not
jumped. Hands, seats and limbs are sent after the animation, late in the
frame, so the editor draws walkers and the play camera on them once more then
(`WalkerState::follow_rides`, `PlayState::follow_ride`; not over a cutscene's
camera). The play camera's ease up steps is off on moving ground (it would
trail a lift). Stress (release, 200 riders, half carried in hands swinging at
8 m/s and turning 140 degrees a second, 30 to 240 Hz with 30% frame jitter):
carried riders drawn 0.000 m off their hands (the plain blend: 0.17 to 2.2 m
off); 55 to 80 ns a character; walking off a swaying platform and jumping off
an 8 m/s lift draw no jump. `ScenePhysics::poses()` is where things are drawn; a game
save keeps where the bodies are (`body_at`).

Cost (release build, 4 cores, stress probe): 8,000 cubes and spheres falling
into a pile at 144 Hz took 0.74 ms a frame to pose (0.83 ms before, posed
only on frames with a step) and the steps no longer; `drawn` costs about
33 ns a body. Moving things are posed (and moved in place by the scene
frame) every frame instead of every step, so at 144 Hz that work runs about
2.4 times as often while things move: a felled tree's cell rebuilds its
fallen trees in place each frame it has one moving. A drawn free fall's speed
changed frame to frame by at most 0.09 m/s beyond gravity at 144 Hz (65 m/s
before: a step drawn every other frame), 0.12 at 240 Hz, and frames of 2 to
120 ms (steps dropped) drew nothing more than a step behind.

### Climbing and being carried (N4 part 9)

A character told it may climb (`CharacterInput::climb`, on for the player)
takes hold of what it walks into when a ray from its chest (or, that finding nothing, from its head: an overhang stops it head first; up is then along the surface, out and up round a limb's underside; or a ray slanting up from its head to an underside over it, a lifted heel's) finds a surface
too steep to walk, facing it, within a third of a metre, and not a dynamic
body (a crate is pushed, not climbed). On the wall its step is its own,
before the walking step: its input turns into the wall's frame (into the
wall is up, away is down, across is along, at `climb_speed`), it is held
5 cm off the surface (re-found by a ray each step, so it follows round
corners of a convex wall and a moving wall's surface speed), and swept
with no gravity. Its head pressed under an underside (a ray up, or the
most downward-facing of its contacts over its head) it hangs on by that
and works out from under, along it and away from the wall, and for half a
second after (or after hanging by its head round a face leaning out) it
reaches twice as far for a face, and past the underside's edge with
nothing held it goes up and in to the face over it (round a balcony's
edge, a lifted heel's back) instead of letting go; a face leaning
back (up to near flat: a giant's thigh top, her upper chest) is held by a
ray from its feet. Held, the gap is measured from the nearer end of its
capsule. While held, the player's keys turn with the wall (forward is into
it, right is along it) when the camera faces it. It lets go when nothing
holds it (past an
edge, or what it held came loose and is dynamic now), when climbing down
reaches the ground, when told not to climb, and when a jump pushes it off
(away and up; no hold again for 0.4 s); a jump asked for as it meets a
wall is a plain jump, not a push off. At the top (the chest ray hits, one
over the head does not) a ray down beyond the edge looks for ground it can
stand on: if its shape (a little smaller) fits risen beside the wall,
halfway over and there, it mantles, up for 0.27 s and then over the edge
for 0.18 s, moved directly. On a ledge that moves (not static) the path is
kept in the ledge's frame, so it lands where the ledge is now. Climbing
speed, the wall's surface speed included, is held to the characters' cap.

Any body that is not a character's can carry one (`carry_character`): the
character's place in the body's frame is kept, and after each step it is
put there, its speed the body's speed at that point (so a body put
somewhere at once, as `set_entity` does, carries it there without
flinging it on when let go), and what it touches is found again there (so
held up in the air it is not on the ground). Its input is left aside. `release_character`,
`set_character_position`, the body removed or the world cleared let it
go, and it falls on from there. The editor's `carry_player` carries the
player by an entity's body; an entity whose body is made again (its
shape or kind changed) lets it go. It is the start of a giant's hand
picking the player up: the hand will be a kinematic body moved with the
animation.

## Breakable buildings (N4 part 4)

A kit marked `breakable` (with a `strength` in N·s, default 1500) is still
one fixed compound body while whole, but its contacts are reported piece by
piece: `PhysicsWorld` keeps a contact listener that, for each new contact,
records the two bodies, the parts struck and the impulse (closing speed at
the point over the two bodies' inverse effective masses there: inverse mass
plus the turning share, (r × n) · I⁻¹ (r × n)), keeping hits of at least `min_hit_impulse` (50
N·s). Manifold reduction is off for those bodies (`BodyDesc::report_parts`)
so the part struck is the one named.

`ScenePhysics` makes a support graph for a placement the first time it is
struck: pieces whose bounds lie within 2 cm of each other touch, and those
within 5 cm of the kit's lowest bottom stand on the ground. After each step
(`break_from_hits`) a piece hit harder than the kit's strength comes loose;
then a breadth-first walk from the ground pieces finds what still stands,
and every piece not reached comes loose too (a roof whose walls are gone).
The standing pieces are rebuilt as one fixed compound; each loose piece
becomes a dynamic body of its own, up to 2 cm smaller across than drawn (so neighbours
don't wedge it) with a small tipping spin (so a wall falls rather than
balancing). A building's own falling pieces never break the rest of it, so
it does not shake itself apart. `impact` is the other way in: a blow at a
point over a radius, for kinematic movers (a giant's feet) that make no
contacts with fixed bodies.

As with all simulating, it is view state: loose pieces are drawn from
`piece_poses`, the scene is untouched, stopping (`reset_poses`) mends every
building, and a real edit of a placement (moving, resizing, deleting, a
kit change) mends it too, while a colour change keeps the break.

Known limits: `impact` walks every entity (fine for a town; a cell index
later); loose pieces stay in their kit's render cell however far they roll;
decal pieces never come loose, nor a mesh piece without a hull (only
cubes, spheres, planes and hulls collide, and no sphere flattened under a
centimetre); the part index assumes every piece built a shape; damage is not
saved (N4 part 8); a hand-made kit's pieces break whole (a pre-cut file's
come apart by level, below).

### Pre-cut breakable files (destruction PR 1)

A glTF file cut in Blender as `docs/breakable-files.md` says (a root empty
with the extra `giant_breakable`, an optional `<name>_whole`, pieces named
`L1_` to `L4_` nested by parenting, optional `<piece>_col` convex children,
and the extras `giant_material`, `giant_strength`, `giant_support`,
`giant_anchor`) is read by `geometry::read_breakable_gltf`
(`giant/geometry/breakable.h`): each piece's transform relative to the root,
its level, its parent, its material (its own, else inherited), and a hull
of at most 64 points (`hull_points`: the `_col` child's points if it has
one, else its mesh's; farthest points along spread directions (passes of 64 to 512) when
there are more). What is wrong with an object (no level in its name, a
level that does not follow its parent's, under 5 cm, over 2000 triangles,
over 64 children, a material no one knows, a duplicate name) is a problem
listed per object; the piece is kept where it can be. A file without the
root extra is an ordinary mesh file.

`create_kit` with `from_file` naming such a file makes a breakable kit of
its pieces: each a mesh piece "file|object" (the mesh library imports one
node of a file, `geometry::import_gltf_node`, drawn in its own frame), with
the new `KitPiece` fields `parent`, `level`, `whole`, `hull`,
`strength`, `support` and `anchor` (saved in the scene), each with its
file's look, and what it is made of in its material's `surface` (the file's
`giant_material`; `stone`, `plaster` and `drywall` were added to the
surfaces for it). Its result counts the pieces by level
and lists the problems.

In `ScenePhysics` only first-level pieces (no parent, not the whole) stand:
a mesh piece by its hull as a `ConvexShape`. The whole is never solid; it
is drawn while the placement stands and the first-level pieces only once it
breaks (`world::piece_drawn`). A piece with children that comes loose is
*split*: its children come loose in its place with its push, each its own
body of its hull, weighing its bounds' volume times half (a Voronoi cell's
share) times its surface's density (`surface_density`); the split piece is a `PiecePose` with
`split` set, drawn no more. A piece's own `strength` wins over its kit's,
for contacts, shots and blows; an `anchor` piece stands as if on the ground
(a sign hung off a wall). `support` is read and kept for the stress solver
(destruction PR 3).

A blow splits one level: a child with children of its own comes loose
whole, as a body of its hull. A hull's shape is costly to make (64 of them
took 14 ms on the main thread), so each breakable kit's loose hull shapes
are made ahead on the physics builder thread when it is first placed at a
size (`hull_shapes`, at most 8 sizes a kit, as `whole`), each shrunk about
its own middle; a piece that comes loose before they are ready is made
then. Bounds of a hull are its own points' reach each way, however far the
piece's origin is from them (Blender leaves pieces split off one object
with that object's origin).

The mesh library reads a pre-cut file's pieces at once
(`MeshLibrary::read_file_objects`, `geometry::import_gltf_nodes`): at
`create_kit`, and when a scene's kit asks for the first of them, rather than
reading and parsing the file once a piece.

Known limits: a loose piece does not break again when it lands
(destruction PR 4); its weight is from its bounds, not its hull's volume.

### Falling trees (N4 part 5)

A scatter item can be a tree (`ScatterItem::tree`: trunk radius and height
at scale 1, and a strength, N·s, default 8000, grown with the scale
squared). `sim::Forest` holds the trees of the scatter cells near the
camera: the editor's `PhysicsState::feed_forest` hands it each cell's tree
points whenever the placer swaps in a new placement
(`ScatterPlacer::Cell::serial`), at most 32768 points looked at a frame (or
one cell), nearest cells first. Within `radius` (384 m, plus a cell) every
tree stands as a fixed capsule from half a radius above its foot (past what
is sunk) to its top, at most 65536 of them (a nearer cell takes them from
the farthest); past a cell more the standing trunks go, and a cell without
fallen trees is forgotten. Trunks are made and removed 1024 a sync at most
(about a millisecond; rule 9): the bodies of trees let go (far, evicted, a
cell placed again or gone) wait in a queue for that budget.

After each step `Forest::after_step` reads the same contact hits as the
breakable kits: a standing trunk struck at least its strength is removed and
made again as a dynamic capsule (wood, 700 kg a cubic metre) turning about
its foot away from the blow, faster for a harder one (0.4 to 1.5 rad/s).
Falling, it is an ordinary body: a tree it strikes hard enough falls in
turn, and a breakable kit's pieces it strikes come loose (`ScenePhysics`
sees the hit too). A hit's impulse counts the struck point's effective
mass (`PhysicsWorld` hits: mass and inertia), so a falling trunk's tip
strikes far softer than its whole mass, and the default strength keeps a
tree of the same size from felling its neighbour: no chain through a whole
forest. `impact` reaches trees as well (the distance is to the trunk's
segment, foot to top). At most 64 trees start falling a step, the hardest
struck first, 512 move at once and 16384 lie fallen; blows past that are
shrugged off (counted). A fallen tree at rest sleeps (costing the steps
nothing) and wakes, falling on, when what it rests on goes (a tree it leant
on felled, a building's piece come loose).

Fallen trees are view state like loose pieces: `Forest::fallen()` gives,
per cell, the placement serial and the fallen points' foot transforms (the
body's pose with the point's scale). `emit_scatter` draws a cell's fallen
trees after all its other points, so while the same trees are falling only
their instances are made again, in place (`rebuild_fallen`, telling the
renderer only that range changed, as a ground-only change does); a tree
starting to fall or standing up again rebuilds the cell once, at most 8
cells a frame (`SceneFrame::fallen_rebuilds_per_frame`; the rest wait for
the next frames, drawn as they were). A stale list
(another serial) is never drawn. Stopping simulating stands every tree up
again; a cell placed again does so for its trees; a new scene forgets the
forest's ids as the scene's bodies clear the world whole
(`ScenePhysics::clear(others)`).

Known limits: a tree falls whole from its foot (no stump, no splintering;
the destruction rings are N4 part 6), and the foot can slide a little as it
tips since nothing pins it; fallen trees are not saved (N4 part 8) and
stand again when their cell is placed again (a ground edit, the camera
leaving the placer's radius); trunks stand only near the camera, so a tree
farther than about 450 m never falls; the player's and a giant's kinematic
bodies make no contacts with fixed trunks (as with buildings: `impact` is
the way in).

### Destruction near and far (N4 part 6)

What breaks costs by distance from the camera, in rings:

- Near (within `ScenePhysicsSettings::simulate_radius`, 600 m, and at most
  `max_loose`, 4096, loose pieces as bodies at once): a loose piece falls
  as its own body (part 4), a felled tree as a dynamic trunk (part 5).
- Mid (past that, or past the cap): a loose piece comes down at once as
  rubble with no body (`ScenePhysics::rubble_at`): thrown along its push as
  far as half a second carries it (10 m at most), laid with its thinnest
  side down, turned about the up axis by a hash of its placement and index,
  on the first fixed body a ray down finds that is not its own building
  (what is falling, or may yet fall, would leave it in the air); at most
  `rubble_rays` (4096) rays a blow, past them, or when nothing is found,
  at its building's foot. A piece the physics world refuses a body comes
  down as rubble too. A tree whose
  trunk has no body (beyond about 450 m, or still waiting for it) struck
  by `impact` is laid down at once (`Forest::lay`): tipped about its foot
  away from the blow until its top meets the first fixed body a ray down
  finds there that is not a standing trunk (45 to 108 degrees over), at most `lays_per_impact`
  (2048) a blow, hardest first. The editor gives the forest the scatter
  cells the blow reaches first (`PhysicsState::impact`, nearest first, at
  most 65536 points), and keeps a far cell only while trees in it lie.
- Far: the voxel world follows the instances, so rubble and fallen trees
  show in the far field as they are drawn (nothing new).

Dust (`sim::Dust`): a collapse throws up a puff at the foot of what came
down (sized to it, 2 to 60 m), a felled tree one at its foot, a falling
tree landing hard (a quarter of its strength) one where it strikes, and a
laid tree one along its middle. A puff grows to three times its size over
its life (8 to 30 s, by size), rises 0.4 m/s, drifts with 60% of the wind
and thins (its dust across it kept, faded over the last 40% of its life).
Bounded: 512 puffs (a new one takes the faintest's place), 64 emits
between steps, and an emit inside a puff younger than a second swells it
instead (a street falling is one cloud). The renderer draws the 32 nearest
(`FrameInput::dust`, `render::DustPuff`): in the resolve pass each puff's
density (1 − r²/R²)² is integrated along the pixel's ray exactly, clipped
to what the pixel shows, lit by the sun (a mildly forward phase, doubled
for light scattered inside the cloud) and the sky and ground, over the
fog and clouds (over the flat background, without the sky, exposed and
tone mapped as it is not), thinning the screen reflection's weight alike.
A puff emitted into a young one swells it with its growth carried on, not
compounded. No history
(rule 2). Dust is view state: stopping or a new scene clears it.

Known limits: rubble and laid trees have no bodies (the player walks
through them, and they stay as laid when what is under them goes); rubble
lies flat to world up (half sunk on a slope); a far cell placed again (a
ground edit) stands its laid trees up, as near ones do; dust
ignores shadows (a puff in a building's shade is lit as in the sun) and is
drawn over the fog rather than in it; pieces still break whole (no
splintering); craters and footprints are part 7.

### Craters and footprints (N4 part 7)

`world::Dent` is a dent pressed into the terrain: a smooth bowl,
`-depth (1 - e²)²` for the elliptical distance e under 1, with a rim
`depth × rim × (1 - t²)²` out to 1.5 (`apply_dent`, `dent_offset`); a
footprint is the same stretched along a yaw. While simulating,
`PhysicsState::dent` (the `dent_ground` command) presses it into the
scene's terrain itself, so everything that follows the ground follows
with its own budgets: the terrain meshes, the physics tiles (a resting body
wakes as its tile is swapped), the voxel world, scatter (re-placed onto the
new ground). It is still view state: `world::GroundDamage` keeps each
dented tile's heights and version as they were before its first dent, and
stopping puts them back with `Terrain::restore` (the same versions, so
nothing reads as edited or unsaved and every cache stays good). Every
terrain command, every undo and redo of a scene change, a new scene's
copy for its undo, `save_world`, `save_scene` and `open_world`'s unsaved
check run on the ground as authored (`PhysicsState::GroundAsSaved`: the
dents lifted, then put back with their own versions, so nothing that
follows the ground sees a change); a tile such an edit changes loses its
dents, so a snapshot never holds one and nothing brings one back for good.
`simulate off` puts the ground back at once. A dented cell reads as
unsaved meanwhile, so it never unloads.

A cell placed again keeps its fallen trees that stand where they stood
(`Forest::set_cell`: the same x and z to the centimetre, size and model,
whatever their point numbers now: a dent adds or takes other layers'
points). A dent re-places the scatter of the cells it touches; the editor
gives the forest those cells as soon as the placer swaps them in
(`PhysicsState::refresh_forest`, the same frame, so felled trees are
never drawn standing), wherever they are, and the trees felled there stay
down (their bodies wake and settle into the dent; laid ones move with the
ground under their foot).

Cost: a dent walks the samples in its own turned bounds once (radius times
stretch is at most 200 m: about 1.4 million samples at the finest
spacing, a one-off), and keeps a copy of only the tiles it changes.

Known limits: rubble (no body) stays at the height it was laid; stopping
puts every dented tile back in one frame; damage is kept only by
keep_damage (part 8).

### Kept damage (N4 part 8)

Simulating is view state; `keep_damage` makes what it broke part of the
world. `world::CellDamage` (damage.h) is a cell's kept damage, beside what
was authored there: `KeptKit` records (a breakable kit placement's id,
kit and transform as they were, and each piece down with its world
transform) by the cell of the placement, and `KeptTree` records (a scatter
tree's foot x and z and size, and its lying transform) by the cell of the
foot. Craters are not records: `GroundDamage::keep` leaves the dented
tiles as they are, now the ground as authored (the command records their
heights and versions before and after, so undo puts each back exactly).

`Scene::set_damage(cell, damage)` holds it (copied with the scene, saved in
scene files as `damage`, in cell files as their `damage` key) and marks the
placements its records name as changed, so `ScenePhysics` re-syncs them: a
placement whose record still matches it (`kept_of`: same id, kit and
transform, a breakable kit) is made with those pieces down where the
record says, with no bodies (`Broken::Piece::kept`), and the rest standing
as one body (`standing_body`, shared with `loosen`). That holds whether
simulating or not; `reset_poses` leaves a placement broken only as kept,
and remakes one broken further back to its kept state. A real edit (moved,
resized, another kit) no longer matches: it stands whole, and the next
`keep_damage` drops the record. `Forest::set_cell` takes the cell's tree
records: the tree standing at the same x and z (to the centimetre), as
big, lies where its record says, with no body, and stays down through
`reset`; one fallen there now gives its place to the record. The editor's
`PhysicsState::follow_kept` gives the forest a cell it knows again at
once whenever the scene's kept trees there differ from what it was given
(`damage_edits` says when to look); a cell it does not know yet (streamed
in, wherever it is) waits until the placer has placed it and is given
within the feed's budget. Kept trees never count against `max_fallen`, and
a record that finds no tree now (a placement cut short) is kept for when
it comes back.

An undo or redo sets a cell's damage with `hold_empty`: an empty entry
held in the scene says "none here", so for a cell streamed out since, the
scene's side wins over the file's when it comes back, as an entity put back
by an undo does. Two cells may name one placement (a stale record kept
before it moved): `kept_kit(id, &placed)` finds the one made where it is.

Streaming treats kept damage as it does the terrain tile: read with the
cell (`load_cell`'s damage) and set into the scene on insert (one the
scene already holds, put back by an undo, is newer), compared with what
the file holds for unsaved and unload (`same_damage`: a cell with unsaved
damage never unloads), taken out of the scene on unload, and written with
the cell (a cell with only damage keeps its file; cleared, the file goes).

Rotations read back exactly when already unit (normalized again they would
move by a rounding, and a record would no longer be what was kept).

Cost: applying a record is the same work as making the placement (its
pieces counted against the sync budget). `keep_damage` walks the broken
placements and the forest's fallen trees once; follow_kept walks the
forest's cells and the scene's damaged cells only when the damage changed.

Known limits: `clear_damage` leaves kept craters (they are ground); a
record's placement deleted keeps its record (harmless: it applies to
nothing) until `clear_damage`; a kept piece has no body (the player walks
through rubble, as through far rubble); a kit's pieces changed since make
the record's piece indices the new kit's.

## Animation (N5 part 1)

`anim` (core only) holds skeletons and clips as plain data and the work
done on them each frame, so the importer, the editor and later the
simulation share one definition and none of it needs a GPU.

- **Skeleton.** Joints with names, parents (always before their children,
  so one pass from the start works out every joint), a rest pose as
  translation, rotation and scale, and inverse bind matrices; `root`
  places the root joints' parent. Model space is the file's own space.
- **Clips.** Per joint channels of translation, rotation or scale, each
  linear (rotations along the shorter arc at constant speed), step or
  cubic (glTF's Hermite spline, tangents scaled by the key spacing).
  `sample` starts from the rest pose and replaces what the clip animates,
  holding each channel's first and last keys outside them.
- **Skinning.** `model_matrices` then `skin_matrices` (model times inverse
  bind) per joint; a vertex is the weighted sum of its (at most four)
  joints' skin matrices applied to its bind-space place, weights in 255ths
  summing to 255. `skin_point` is the CPU reference the GPU pass will
  match. `pose_bounds` bounds a pose from the joints alone: each joint's
  vertices lie within the reach the import measured from it when bound,
  scaled by its skin matrix, so no vertex is visited per frame.
- **Player.** `AnimationPlayer` plays one clip (looping or once, at a
  speed, paused), cross-fades to the next over a time, or holds two clips
  blended (a walk and a run), the second one's phase following the
  first's when asked. It owns nothing but the clip numbers and times, and
  `PoseScratch` keeps evaluation free of allocation once grown.
- **Motion matching's database** (`motion.h`, N5 C7a).
  `build_motion_database` samples a character's chosen clips 30 times a
  second and keeps 27 numbers per frame: both feet's places and
  velocities, the hips' velocity, and where the character will be and
  face a third, two thirds and a whole second on. All are in the
  character's space: its root is the hips' place on the ground and their
  facing, averaged over a quarter second either side (hips sway with each
  step), so clips must carry root motion. A walk exported in place (hips
  over one spot, as Character Creator's and Mixamo's "in place" motions
  are) is given it when its file is read or added to a character
  (`anim::travel_in_place`): the mean speed its planted foot slides back,
  added to the joint the hips hang from at the top (at that joint's own key
  times if they run over the whole clip, else 60 a second), so it still
  loops; an idle's shuffle, a clip that travels already, a turn or pivot on
  the spot (its planted feet slide less than 0.7 of their way one way) and
  one with its feet seen planted under 5 times are left alone. Looping clips go round (the next
  round moved on and turned by what one round does, so a walk in a circle
  loops too); one-off clips cannot be jumped into within their last second.
  Each group of numbers is divided by how much it spreads and multiplied by
  its weight. `motion_search` returns the nearest frame that may be jumped
  into, skipping whole runs of 64 and 16 frames whose least and most
  already lie further off than the best found; it allocates nothing.
  Measured: 180,000 frames (100 minutes of clips) searched in about
  0.26 ms, built in 0.1 s; building belongs on a job. `find_motion_joints`
  finds the hips and feet by the usual rig names (Mixamo's, Unreal's,
  Character Creator's `CC_Base_Hip`, `CC_Base_L_Foot`: its prefix is
  taken off first, and its `CC_Base_Pelvis` under the hips is not
  them), `clip_loops` tells a
  loop from a one-off clip. A search takes how much the pose counts
  beside the way ahead (0 for a first frame, when no pose shows yet).
- **The matcher** (`matcher.h`, C7b). `MotionMatcher` keeps one frame
  playing, looks every tenth of a second for a better one (at once when
  asked, or when a one-off clip has ended, which is never stayed on) and
  jumps to it unless it is within a few frames in the same clip or less
  than a twentieth better. A jump never shows and two clips are never
  mixed: the difference between the pose left and the pose landed on, and
  between how fast each was changing, is kept per joint as an offset that
  a critically damped spring takes to nothing (halving in a tenth of a
  second). The pose it gives stands in place (`motion_pose`: the
  database's root taken out of every root joint), so whatever moves the
  character owns where it is; `root_motion` says how the clip would have
  moved it. `motion_ahead` eases a way ahead from the velocity now to the
  one wanted. With few clips, none recorded going from one to the next,
  being posed alike outweighs going the wanted way and a walk never
  becomes a run, so the matcher counts the pose half (`pose_weight`).
  Each group of a frame's numbers is scaled by its spread over the set,
  but the way ahead's places by no more than 0.35 m and the hips'
  velocity by no more than 0.4 m/s (what a set that stands and walks
  spreads): a run beside the walk would else make a walk's worth of way
  ahead count for little, and one sent walking stayed in its idle, whose
  pose is far from any stride's (found with the gates' person: idle,
  walk 1.4, run 4). With no slower clip than its walk a character
  slides in its idle until it nears the walk's speed (those clips: from
  about three quarters of it; without the run, from 0.85); it changes between walk and run with a wide band
  between (about 3.1 m/s up, 2.3 down for those clips). The editor
  eases the velocity it gives `motion_ahead` toward the goal's (half
  the gap in 0.2 s of posed time) while the goal itself is what is
  wanted: a goal that jitters does not flap between clips, and one that
  drops to nothing at once still plays a stop clip.
  The editor's use of it is under "Playing them" below.

The glTF importer reads one skin per file (a second is refused). Its
skeleton is the skin's joints plus any node between two of them (their
transforms count, as glTF says), ordered parents first; JOINTS/WEIGHTS
sets 0 and 1 are merged and cut to the four heaviest. Skinned meshes are
kept in bind space, as written (their node's transform is ignored, as
glTF asks); meshes that are not skinned but hang under a joint move
rigidly with it, others with the first root joint. `ImportResult::mesh` is
the character as its rest pose has it, so everything that draws meshes
unanimated (kits, scatter, the bind-pose preview) keeps working.
Validation refuses joint indices out of range, mismatched inverse binds,
key times that do not increase, values that do not match their keys,
clips over an hour, more than 1024 joints and more than 8 million keys.

**FBX files** (`giant/geometry/fbx.h`; how characters come from Reallusion
Character Creator, Mixamo, Maya, 3ds Max and Blender) are read by ufbx and
written out as a .glb in memory, which the glTF importer above then reads:
one reader of skeletons, clips, morph targets, hit capsules and materials
to keep right, and an FBX character is the same thing in the engine as a
glTF one. ufbx turns the file to metres with +Y up whatever it was written
in (Character Creator writes centimetres) by changing the geometry and the
bones' places, so the skeleton has no hundredfold scale in it. What the
conversion does:
- Polygons are cut into triangles and their corners welded (by vertex,
  normal and uv); a part per material. Normals are the file's, or made.
- All the file's skinned meshes become one character on one skin: its
  joints are every bone a cluster names and every node above one (the root
  bone nothing is skinned to, the armature: so what moves them, a walk's
  root motion, moves the character). Each mesh's vertices are placed where
  they were bound in the world (the cluster's bind matrix), so meshes with
  transforms of their own share the skeleton; the four heaviest bones a
  vertex are kept.
- Blend shapes become morph targets named by their shape, so a face, its
  lashes and its teeth merge by name as glTF ones do. Their normals are
  made, not read: each vertex's normal over its faces (by area) before and
  after the shape moves them, as sparse moves of the vertices that turn.
  An FBX's own shape normals differ by exporter and are often left zero.
- Each animation stack is baked by ufbx to keys 30 a second (fewer where a
  straight line holds) and becomes a clip of the joints it moves. Blend
  shape weights' curves are put on the clip after the glTF read, a morph
  channel per shape with its own keys (glTF's form, every target at every
  key, would not fit a face of hundreds of shapes over a long clip).
- Materials: the colour, roughness and metalness values ufbx finds, and
  the colour and normal maps that are image files in the FBX's folder (by
  the file's relative name, else its own name beside the FBX, in
  `textures` or in `<file>.fbm`; never a path outside the folder). Opacity
  marks the material blended (cut out by its colour map's alpha, as glTF
  ones are, or by an opacity map that is a file of its own). FBX keeps
  roughness, metalness and opacity as an image each, where glTF packs
  them: a physically based material's are handed on beside the glTF
  (`ImportedMaterial::roughness_image`, `metallic_image`,
  `opacity_image`) and cooked together by the editor
  (`MaterialMaps::roughness`, `metallic`, `opacity`: "Textures from files").
A one-off check while it was built (not a test in the repo: the files are
ufbx's own samples) set posed imports against the reference meshes ufbx
ships for files from Blender, Maya and 3ds Max (skinned, with pivots and Z
up): within a tenth of a millimetre at the keys. Where a mesh's clusters
do not agree on where it was bound (meshes bound in different poses to one
skeleton), each vertex is placed by its own bones' binds, weighted. Not
read yet, and warned of: a map that is not a file in the FBX's folder
(images kept inside the FBX too), a Phong material's shininess map (it
runs the other way from roughness), in-between blend shapes, a second uv
set.
Cameras and lights are not read, without a word. A character keeps 512
morph targets, as from glTF: weight curves of shapes past them are
dropped, counted in one warning. Blend shapes of a file with no skin are
skipped, as glTF's are. Cost: a load-time step only (nothing at run time).
The import runs where a glTF's does, on the thread that asked for it, and
keeps no cooked copy, so a big character is read again each time the
editor or game starts with it (a cooked cache is its own piece). While it
runs it holds ufbx's scene, then the .glb, then the glTF read, one after
the other (each freed before the next grows), so its peak is the largest
of them beside what is already made, not their sum (not measured on a
full Character Creator export yet).

**Animations in files of their own** (`add_animations`). A character is
made once and its animations over time: Character Creator's "FBX Options:
Motion" export writes a skeleton and its clip with no mesh. Such a file is
read by the same importer as the character (`import_fbx_animations`,
`import_gltf_animations`: a file with no skinned mesh gives its bones, or
the nodes its animations move and those above them, and its clips), so
both are in metres with Y up. `anim::map_joints_by_name` matches the
file's joints to the character's by name, once a file (the first of a
name the file has twice is used, the rest left out and counted), and
`anim::retarget` makes each clip the character's as retargeting usually
goes: the file's rotations on her own build. Every joint's translation and
scale but the hips' are her rest's (keyed ones dropped: a walk from a rig
with longer bones does not stretch her limbs); the hips' keyed translation
is scaled by her rest hips height over the file's (in each one's hips'
parent units; 1 when either is not usable), so the stride fits her legs.
A joint the clip leaves unturned is held at the file's rest rotation where
hers differs; rest rotations that differ between rigs (an A pose against a
T pose) are not made alike, the turns are applied as they come. A file
from her own rig gives exactly her own clips (the same rest). Channels of
joints she lacks are dropped and counted. A file is taken only as an
animation of her rig: its hips and feet (`find_motion_joints`) named as
hers, or at least half the joints its clips move named as hers; otherwise
it is refused (a shared "Armature" alone would have every bone dropped),
and so is a file that gives no clip at all. The scene keeps, by the
character's mesh path, the list of its animation files
(`Scene::character_animations`, saved as `character_animations` in scene
and world files, sorted by mesh; set only by `set_character_animations`,
which stamps the list with a number no list had before, so a copy of the
scene has the same stamp and any change, an undo or a scene loaded a new
one). `MeshLibrary` follows that list (after a command, a scene loaded, an
undo: the main loop compares the stamp each frame, one integer): a loaded
character whose list changed gets a new `Skinned` with its own clips and
then each file's (`Skinned::clip_files` says which file each came from);
one imported later gets them as it is built. The new `Skinned` copies only
the skeleton side (skeleton, clips, capsules, rest matrices) and shares
the body (`SkinnedBody`: clusters and parts, with their morph targets) and
the face's wrinkles with the old, so adding a walk does not hold a
character's geometry twice. Entities animating it pick the new one up as
they do a reload, and motion matching's databases, kept per `Skinned` and
list of clips, are built again. Added clip names are stable: a clip keeps
its own name unless her own clips or an earlier file's have it, then it
takes its file's ("walk (walk_02)", numbered on only if that is taken
too), and `Skinned::find_clip` finds an added clip by that file-qualified
name always (the list only grows at its end, so adding a file never
renames a clip, and taking one off may give a later clip its plain name
back while the qualified one still finds it). Each file is read once and
kept for the session once it has given a character clips, named by a list
or not, so undo and redo read nothing; a file refused, or read for a
command that failed, is let go. It is read again by `import_mesh`'s
`reload` of it or of its character (and every other character listing it
is given its clips anew). Reading is a load-time step on the thread that
asks: the main thread, for the first `add_animations` of a file, a scene
loaded with it, and a reload (as an import is), never per frame.

**Character Creator characters** (`editor/src/cc_character.h`). Reallusion
Character Creator's FBX export writes `<name>.fbx`, `<name>.json` and a
`textures` folder. The FBX carries a colour and a normal map a material;
the JSON says the rest: each material's roughness, metalness, occlusion
and opacity images, which of Character Creator's shaders draws it, and
that shader's numbers. An FBX with such a JSON beside it is imported as
any FBX, then each part takes from the JSON (`list_meshes`:
`character_creator`, and `skin`, `eye`, `hair_cards`, `hidden` on its
parts):
- the maps the FBX did not give (files in the folder only; a path that
  leaves it is passed over), drawn as painted (roughness 1 with a
  roughness map, metallic 1 with a metalness map);
- skin (`RLSkin`, `RLHead`: head, body, arms, legs, nails; a material
  named `Std_Skin_...` or `Ga_Skin_...` too): the engine's skin look, its
  fine normal map the JSON's "MicroNormal" at "MicroNormal Tiling", its
  scatter the JSON's radius (read as centimetres). `RLSSS`: the same at
  half strength;
- eyes (`RLEye`): the engine's eye look with the painted iris, at the
  share of the image Character Creator paints it to (0.147 of the JSON's
  "Sclera UV Radius"). The cornea's mesh is drawn as the eye when it has
  a colour map, and the eyeball under it is then no part at all; else
  the eyeball is the eye and the cornea no part. As Character Creator
  draws it, its numbers read as Reallusion's Unity importer reads them:
  the white at "ScleraBrightness" to the power 0.65 and the iris at 1.5 x
  "Iris Color Brightness" (0.65 and 0.8 on the owner's character, drawn at
  0.76 and 1.2; taken as they are, both drew darker than Character Creator
  5), the white then x1.25 (0.95 for her: her white against her iris
  matched his Character Creator 5 close-up best, measured across the eye), the iris darkened as that importer darkens it by "Limbus Dark Scale"
  (wholly, smoothly from 0.01^0.2 / scale of its 0.15 iris out over
  2 (0.5^0.2 - 0.01^0.2) / scale: 0.53 to 1.79 iris radii for the owner's
  scale of 5, a soft dark edge inside the iris; taken as one depth where
  the ring is whole it was 0.02 and drew none), the limbal ring
  "Limbus UV Width Color" of its 0.15 iris wide (Reallusion's Unity
  importer scales both by its iris scale): the iris giving way to the
  white over that width inside its edge, the ring darkening the iris
  there and never the white past it (as Character Creator 5 shows her
  eyes; darkened past the edge it laid a grey band round the iris), a
  painted iris's edge soft: where the map's own iris ends is measured
  (the outermost rise into the white, alike all round) and the iris gives
  way to the painted white by it (its linear mean 1.1 to 1.3 iris radii
  out, drawn as bright as the white) from half the limbus's width inside that edge to a fifth past,
  the painted white coming back as far past again (drawn sharp, the thin
  dark outline painted round her iris drew as a dark rim where Character
  Creator 5 shows a soft blue-grey band; across her iris's edge against
  his close-up this is 0.27 off in brightness in all, sharp 0.70), the white darkening toward its
  corners to "Eye Corner Darkness Color" (bytes as linear) wholly from
  "Shadow Radius" x "Sclera UV Radius" out from the centre, fading in
  from "Shadow Hardness" of that, and wet at "_Iris Roughness" (0.045 at
  least). The lids' shade and the tear line (`RLEyeOcclusion`,
  `RLEyeTearline`: blended shells) are no parts: the eye look's own
  shade stands in. (The tear line as glass would turn on the glass
  passes, a full-screen pass and its targets, for every character, and
  blur the lid's edge: a highlight-only shell is a follow-up.) What is no
  part is not built, posed or counted;
- skin's gloss: see "Skin at giant sizes";
- teeth (`RLTeethGum`): non-metal, dimmed by the JSON's "Teeth
  Brightness" as its shader dims them, as rough as its "Front Roughness";
  the tongue (`RLTongue`): flesh, a skin look with less scatter;
- hair (`RLHair`), and lashes, brows and a hairstyle's scalp and base
  layers by their names or the JSON's "Node Type" (Hair, Eyelash, Brow,
  Beard): hair on cards, cut out by the opacity image at a low cutoff
  (0.3, the plain layers 0.2: they are painted to be blended, and
  nothing is), from both sides. `RLHair` also brings its own look
  ("Custom Shader": "Image" and "Variable"): "Hair Flow Map", "Hair Root
  Map" and "Hair ID Map" as the look's maps (TangentMapFlipGreen:
  `flow_green_down`); "Specular Strength" as `shine`, "Secondary
  Specular Strength" as `second_shine`, "Transmission Strength" times
  two as `backlight` (Character Creator's usual 0.2 is the engine's
  0.4), "AO Map Occlude All Lighting" as `depth_shade`, "BlackColor
  Reflection Offset Z" and "WhiteColor Reflection Offset Z" as the ID
  shifts, "Hair Roughness Map Strength" by its square root as the
  roughness (as the public Blender importer reads it), "Diffuse
  Strength" on the colour; "ActiveChangeHairColor" as `recolor`,
  "UseRootTipColor" as `root_tip`, "RootColor" and "TipColor" (bytes,
  taken as linear, as that importer does) times "RootColorStrength" and
  "TipColorStrength" (swapped by "InvertRootTip"), and the two dyes from
  "_1st"/"_2nd Dye Color", "Dye Strength", "Dye Distribution from
  Grayscale" (bytes of the ID map), "Mask 1st/2nd Dye by RootMap" and
  "Invert 1st/2nd Dye RootMap Mask". A root map makes `root_darkness`
  0 (its roots are painted). The one CC5 export seen has "change hair
  colour" off on every hair, so its hair shows its colour map as
  painted, turned by its flow map, varied and shifted by its ID map,
  with its own shine. Not read: "TangentVectorColor" (always red, the
  tangent), the reflection offsets' X and Y, "Hair Specular Map
  Strength" and the "Specular" and "Hair Specular Mask Map" images,
  "RootTipBlendMode", "BaseColorMapStrength", the dyes' blend modes and
  "add Specular", and "VertexGrayToColor" and "VertexColorStrength" (the
  engine's meshes keep no vertex colours).
The character's own look, its first part, is its skin with the most
triangles, never hair, so an entity given the file is skin where the
file's is (`take_file_look`). An entity's own `parts` still override any
of it. A character has more materials than the 16 parts a mesh drew, so
a mesh now draws up to 32 parts (`MeshLibrary::k_max_parts`,
`world::k_max_entity_parts`). A game's package takes the JSON and the
images it names along.

What it is built on: the JSON's key names and shader names as the public
Blender importer for these exports reads them (read for the format's
facts; none of its code is here), and one real Character Creator 5
export run through the import (26 materials: 20 parts, 99 joints, 489
blend shapes, about 3.5 s) with its `textures` folder: every image the
JSON names is found. How it looks drawn is not yet checked here (no GPU);
whether its normal maps are green-up (taken so) and the radius's unit
are not checked either. An export
copied without that folder says so once: the first three missing images
are named and the rest counted. A face of this kind has near 500 blend
shapes, and grafts, soft parts and swells add theirs, so a mesh keeps up
to 2048 morph targets (`geometry::k_max_morph_targets`, 512 before, 256
before that; the skinning pass reads a
vertex's moves only, so the cost is by what moves a vertex, not by the
count). Not read yet: each
map's "Strength", the materials' "Diffuse Color", the sclera's own image
and brightness, the masks that vary roughness and scatter over the face,
the cavity and specular masks, the teeth and tongue's gradient occlusion
and masks, hair's vertex colour tint and specular maps. The expression wrinkle maps are
"Expression wrinkles" below.
Two meshes of one character that share a material's name draw alike (the
JSON is read by material name).

**Expression wrinkles** (`editor/src/face_wrinkles.h`,
`render::SkinWrinkles`). A Character Creator head's JSON has a "Wrinkle"
block: three sets of whole-face maps (a normal, a roughness and a colour
map each: `Normal_1`..`3`, `Roughness_1`..`3`, `Diffuse_1`..`3`; the flow
maps are not used), and a list of rules such as
`head_wm1_normal_head_wm1_browRaiseInner_L`, each with a weight. A rule is
one crease family: the first `wm` number is the set its creases are
painted in, the tail the crease. Three things are needed to draw them,
and the export gives one and a half:

- *Which blend shapes bring a rule on.* Not in the export. A table of our
  own (`cc_crease_shapes`) names them by Character Creator's extended
  face profile: `browRaiseInner_L` is `Brow_Raise_In_L`, `smile_R` is
  `Mouth_Corner_Up_R` and `Mouth_Corner_Pull_R`, and so on for the 18
  creases a CC5 export lists. A rule whose shapes the file does not have
  is left out with a warning (a character exported with another face
  profile shows fewer creases, or none).
- *Where on the face a rule shows.* Reallusion's region masks are not in
  the export either, so a region is made from the mesh at import
  (`strain_region`): skin creases where it is squeezed or stretched, so
  for each vertex of the head the most any of its edges changes length
  under the rule's shapes at full weight, scaled so the most strained
  twentieth is full, taken by its root (creases reach past the tightest
  spot: a raised brow lines the forehead above it), put on a 64 by 64
  grid over the head's uvs and smoothed a texel. This is our stand-in,
  not Reallusion's mask: a region can sit a little off where an artist
  would paint it, and two rules of one set whose regions overlap can
  show a little of each other's creases (the open jaw strains most of
  the lower face). The grid knows nothing of uv islands either: a region
  at an island's rim reaches a texel onto its neighbour. Rules of one set
  that the same shapes bring on (the three cheek raises) are one rule,
  the strongest: summed they would fill the set at a third of the
  shape's travel. A head of over 400,000 triangles comes in without
  wrinkles (a region is a pass over the head a shape).
- *How much it shows now* (`wrinkle_grid`). Each frame a rule's value is
  the largest weight of its shapes in the entity's pose (0 to 1) times
  the rule's weight times the block's overall weight; a set's weight in
  a texel is the sum of its rules' values times their regions, 255 at
  most. The export's "ease strength" curve is not applied (the value is
  linear in the shape's weight).

The renderer knows nothing of rules: `FrameInput::skin_wrinkles` is, per
face, nine textures and the grid (one `u32` a texel, a set a byte), and
a skin look names its face (`SkinLook::wrinkles`). The grids ride in the
skin looks' buffer the frame already uploads (16 KB a face, at most
`k_max_skin_wrinkles` = 64 faces; later ones show none). A face whose
whole grid is 0 (at rest, or small on screen) is not sent and its skin
is shaded exactly as skin without: no cost at all. On a creased face a
skin pixel reads the grid's four texels round its uv, twice (once for
the normal, once for colour and roughness); where every set is under
half a 255th that is all it costs.
Elsewhere the shading normal turns toward each showing set's normal map,
and the colour and roughness toward its maps, by the set's weight: one
to three more texture reads a showing set (through the materials' own
sampler: up to nine on a face with every set showing in one place,
which a real face does not do, as a set is a few expressions). Nothing
is kept between
frames, so nothing smears, and each eye of a headset reads the same
grid. A set whose weight is 0 over the whole grid is not asked of the
texture streamer that frame: a face's nine maps are cooked and their
coarse levels loaded when it takes its slot, and their fine levels
stream in when a set first shows and go again some two seconds after
it stops, so an expression after a pause sharpens over its first
frames (no hitch: the coarse levels are always there). A showing set
is asked for at its sharpest whatever the face's size; by the size on
screen, as a material's own maps are, is left open.

In the editor each entity drawn animated whose mesh has wrinkles takes a
face slot when its cell is built (`SceneFrame::faces`); the head part's
skin look carries the slot, so two characters of one file crease apart.
The slot is given up when the entity stops being drawn animated or
leaves the scene. There are 64: with more such characters animated at
once the first 64 built have faces, wherever they stand, and another
gets one when its cell is next made after a slot is free.
`pose_faces` fills the grids once a frame from the animation's morph
weights, and only writes a grid again when a rule's value (in 255ths)
changed: a face holding still costs a compare of its rules, and one
that moves sums only the showing rules, each over the box round its
region (a few hundred texels). A face small on screen fades out
(`face_wrinkle_scale`: all of it from a pose sphere of 140 pixels, none
under 100, where creases are under a pixel): its grid is then 0, which
costs the compare here and nothing in the renderer. What a far
character still holds is its slot and its nine maps' coarse levels. An entity
that is not animated (drawn from the file's shared mesh) has no face. A
mesh drawn whole (one material, or more than 32) has none either.

Tried on one real CC5 export: all 43 of its rules come in, as 39 (the
cheek raises merged; 19, 12 and 8 a set) and their regions sit where the names say (brows, lids, nose,
mouth corners, chin, neck). Not yet seen drawn on a GPU with a real
face (the D3D12 test draws a flat patch); how close the creases sit to
Character Creator's own viewport is for the first look in the editor to
say.

Cost. At import, one small JSON read. At run time the looks are the
engine's existing skin, eye and hair passes and the separate images cook
to the textures a packed one would, so no pass or texture slot is new.
What a character does cost is its parts: each is a draw of its own and,
animated, a posed copy of its own (its joints and morph weights set each
frame), about 12 to 25 for a clothed character. That is fine for the
few characters near the camera and too much for a crowd, which should
stay on the far figures; sharing one pose between a character's parts
is the piece that would lift it. A character's maps, around a dozen
materials of three or four images each, are near 0.25 GiB cooked at
2,048 texels a side and four times that at 4,096 (the streaming budget
is 1 GiB): export characters at 2,048 unless one fills the screen. None
of this is measured on a mainstream card yet.

Drawing them (`render`). A skinned mesh is built by
`geometry::build_skinned_clusters`: its original triangles alone, one
level, every group terminal (a pose moves the vertices, so errors measured
at bind would not hold), vertices merged only where their weights match
too. Asked for `levels` (N5 C1a), it builds the whole hierarchy instead,
errors and bounds in bind space: simplification only drops vertices, so
each level's vertices keep their own weights, and weight seams (corners at
one place with other weights) are protected from simplification, so no
coarse triangle takes a corner from across one (the sloppy fallback, which
ignores protection, is off for them). Where a depth's tree root
(`nodes[depth]`, every group of the depth and its worst error) projects
under the cut's threshold, nothing of that depth is drawn, so it needs no
pose (bounds widened for the pose must widen the roots alike; a depth
holding a terminal group has an infinite root error, so the renderer keeps
its own per-depth bounds without them, below).
Each character adds its own (`Renderer::add_skinned_mesh`: every
instance of one shows its one pose; its clusters must come group by group,
depth by depth, as the builder makes them), and it goes through the same
cluster path as everything else: its groups stream into the geometry pool
as any mesh's do (terminal groups first and kept, finer ones loaded when
asked for and evicted when unused), and a source buffer keeps its vertices
at bind with their joints and weights, cluster by cluster in the pool's
order. Copies of one character share its geometry
(`Renderer::add_skinned_copy`, C1c-1): the CPU clusters, the streamer's
laid-out groups (`GeometryStreamer::add_copy`, a shared `Layout`), the
groups, LOD tree and skin source on the GPU and the per-file skin data
(`SkinShape`); each copy has its own pose, refit cluster bounds, residency,
floor and place in the pool, so a crowd of one character costs its
geometry once (its levels, about twice the original triangles alone). The
original may go before its copies (the shared buffers go with the last).
The editor sends a skinned file's geometry with its import
(`MeshLibrary::Mesh::skin_sources`: one skinned mesh for the file or for
each of its parts, never drawn) and every animated entity's is a copy of
that, so the file's geometry does not go up in a frame (a copy makes
only its own cluster and residency buffers, and its groups stream in as
any mesh's): before, the first of a
character to be animated uploaded it then, 12 ms of the frame for a
43,760 triangle person in three parts (the living-world gate's uneven
frames on the owner's PC, each time the first of a look came near).
Where the renderer refused the source, the first animated copy is
uploaded as before and the rest copied from it. A source is kept for
as long as its file is loaded, animated or not: its buffers, its
coarsest groups in the geometry pool, one pose (at bind) and a place in
the renderer's list of skinned meshes (`skinned_meshes` counts it).
`set_pose` takes one skin matrix per joint and a sphere around the pose;
in the frame after, before anything reads geometry, `skin.slang` (a
thread group per cluster) writes the posed vertices and normals into the
mesh's place in the pool and refits each cluster's culling sphere to
them, so culling, raster, shadows and shading read posed geometry with no
change of their own. It runs for a new pose, and when groups start to show
(loaded, or the floor below lowered), not every frame; an instance whose
shown groups were not all posed (out of transient memory) is not drawn
that frame. Instance culling uses the pose's sphere.

Levels of detail for skinned meshes (C1b). The LOD spheres and errors stay
at bind. `set_pose` bounds how far the pose moves any vertex from bind
(`skin_lod.h` `pose_reach`: per joint, from the bind sphere around the
vertices it moves, |(A - I) c + t| + |A - I|_F r; a vertex blends joints
with weights summing to one, so it moves no further than its farthest
joint alone), and every LOD sphere, GPU (`MeshEntry::pose_reach`,
`projected_error`) and CPU (`LodView::pose_reach`), widens by it. The same
widening everywhere keeps the cut whole and monotonic; it covers where
things went, not how a pose bends them (errors stay the bind pose's, so a
stretched joint or a coarse triangle across a bent joint can look a little
past the threshold). The CPU cut (GPU culling off) tests the pose's sphere,
then takes the cut by the widened spheres, frustum off.
Only depths some view draws are posed. `GeometryStreamer` keeps a floor
per posed mesh: groups finer than it (terminal ones excepted) are hidden,
written "not loaded" in the residency table culling and `skin.slang` read
(`shown()`; parents are always one depth coarser, so what shows stays
closed under parents and the cut whole), so the pose pass skips them and
coarser clusters stand in, as for any group not loaded. The pose pass
dispatches only the clusters from the floor's depth on, plus runs of
terminal clusters finer than it. The camera aims the floor
(`Renderer::aim_skin_floors`, before the streamer's update: per mesh, the
nearest instance in view, the first depth whose bounds over its
non-terminal groups project over the threshold; none in view: the
coarsest). A request for a hidden group, or a usage mark on a loaded hidden
one (shadow culls ask for no loads but mark what they reach), lowers it at
the next update; it rises to the aim once no group below was used or asked
for in `k_keep_frames` (checked every `k_usage_interval` updates). A
character coming close draws coarser for a frame or two, as streaming
does. Shadow pages under a skinned mesh's instances are dirtied when its
pose or place changes. Skinned meshes are never left to the far field, and
the voxel world does not hold them (their capsules shade and tint its
light instead: "Characters in the bounce light" under Global
illumination). The editor imports skinned files with
their levels (cloth sheets stay one level). Morph targets (C3a) come in
with a skinned file (`SkinnedTriangleMesh::morphs`, sparse deltas per
vertex, gltf.h) and are carried through the cluster build to its vertices:
vertices merge only where their deltas match too, and morph seams (a
lip's corners, one per side at one place) are protected like weight seams
at every level. The renderer (C3b) keeps a morphed mesh's moves on the
GPU, shared by its copies: per skin source vertex a range (8 bytes) of
entries (20 bytes: the position's move in floats, the normal's in three
signed 10-bit numbers over -2..2, the target); `set_pose` takes a weight
per target (0, the base shape, until then; callers apply the rest
weights), uploaded after the joint matrices when any is not 0, and
the pose pass adds the weighted moves to the bind position and normal
before skinning. The pose's bounds and LOD reach widen by the
most the morphs can move a vertex (skin_lod.h `morph_reach`: their
weighted largest moves times the joints' largest stretch).

Skin (C4a). A material with a skin look (`Material::skin_look` into
`FrameInput::skin_looks`, packed in `gpu::Material::flags` as
`k_material_skin` and the look's index + 1 in bits 8 to 15) is shaded with
a two-lobe highlight (GGX at the roughness times 0.75 and 1.3, the second
15 %) and its diffuse light spreads under the surface. With
`RenderSettings::subsurface_scattering` on, resolve's `ps_spread` /
`ps_direct_spread` leave the skin's diffuse light (sun, sky, bounce, lamps;
times the look's strength, past the fog) out of the radiance and write it
to a target of its own; `subsurface.slang` then blurs it across and down
the screen (17 taps of the separable kernel from d'Eon's six-Gaussian skin
profile, `src/subsurface.h`, scaled by the look's scatter in metres at the
pixel's distance, at most 64 pixels; a tap off the skin or further in depth
than the scatter takes the middle's light) and adds it to the radiance into
that target, which stands for the radiance from there (screen reflections,
water, post). Its two full-size rgba16f targets are made on the first frame
whose skin spreads (the setting on, a lit view) and freed after 600 frames
without. Timed as
"subsurface scattering"; it runs only on frames with a skin material whose
look spreads (strength over 0). Approximations: the spread light is dimmed
by the fog's average over the channels, and falling rain or snow drawn over
skin does not dim it.

Skin through thin parts and detail normals (C4b). Light also passes
through skin where little of it lies between the point and a light (Jimenez
et al. 2010): the thickness is how far the point lies behind the nearest
surface the light's shadow depths hold, looked up a texel and a half into
the surface (an edge's taps land on it), taken at the point itself with
the push's sideways part put back (else slanted thin skin reads as none)
(`sun_thickness` in `shadow_pages.slang` on the finest drawn level its
pixel needs, the previous view's page standing in as for shadows;
`light_thickness` in `lights.slang` for lamps with a shadow tile). It dims each channel by the six Gaussians
of the same profile (`skin_transmittance`, red furthest; the look's
scatter scales the skin to it, as it scales the spread), times the
diffuse colour, the light, `saturate(0.3 - n.l)` (on through the shade side
a little past the terminator) and the look's `transmission`; the sun's is
dimmed by the clouds. It counts as diffuse light, so it spreads with the
rest. Unknown (nothing drawn, nothing held, or what is held lies more
than two texels beyond the point: lit straight on), nothing passes;
lamps without shadows pass none. Approximations: the sun's depths are
32-bit over 40 km, so thickness is known to a millimetre or two (lamps'
much finer; at the default scatter a step is some 1.6 mm of the profile,
so light through a slowly thickening part can band), and to a texel's
slope across the nearer surface (8 mm texels on the finest level).
A look with a `transmission_map` (linear, one channel: Character
Creator's Transmission Map, white where she is thin) lets the map's share
through instead, as Character Creator and its importers do (transmission =
map x the skin's Subsurface Falloff, 255, 94, 77, `k_skin_through_tint` x
base colour), on the side facing away from the light alone (max(0, -n.l),
as theirs: wrapped past the terminator it lit a backlit hand's whole back
to the knuckles) times `transmission`: the profile through
the shadow depths was right for a 15 mm slab of broad skin, but an ear's
5 mm of a face's look passed under 2% red, and the depths' texel of slack
left only a hard orange line on the helix (the owner's PC, 2026-12-24, 1x
to 300x). The thickness still gates it: none passes past twice
`k_skin_through_thin` (3 cm, an ear or a finger with a texel's slack) times
the character's size, so the head behind a backlit ear or her other hand
blocks it, and a giant's ears glow as a person's do (a sized look's
`Instance::max_scale`, below 1 too: a doll's head is not thin). Where the
map is black no thickness is looked up (most of a body). The map is
wanted at most 1024 texels a side (`k_skin_through_sharpness`: the glow is
an ear's breadth) and is not in streaming's feedback. A look's `detail_normal` (linear, e.g. BC5)
is sampled at the uvs times `detail_tiling` and bends the shading normal
in the tangent frame turned to it, over the material's own normal map
(skin pixels rebuild uvs and tangents even without material textures);
streaming's feedback asks for it the tiling's levels finer than the
material's maps.

Skin at giant sizes. A giant's skin is a person's drawn hundreds of times
larger: her pores grow with her, and a camera near her shin sees the
detail map's texels (and her own normal map's) wider than a pixel, which
plain filtering shows as soft blobs over a grid. Two things keep it sharp,
in `resolve.slang`, costing nothing at a person's size and usual distances:
- `skin_detail` bends by `detail_strength` (0 to 1, Character Creator's
  MicroNormal Strength) of the map's slopes; where the map's texels are
  wider than a pixel, finer copies of it fade in below it (at most 3, each
  4 times finer, turned by the golden angle and shifted so they do not line
  up, and 0.6 as deep): a copy comes in from nothing as the one above's
  texels pass a pixel to whole as its own reach one, so there are bumps
  about a pixel wide at any size and none finer (nothing to sparkle without
  TAA; specular AA's quad change sees them). The copies add the map's
  bumps less its mean slope (its smallest level, read once), so a map that
  leans as a whole is not leant again; a map without smaller levels gets
  no copies. The copies' slopes are turned back into the surface's frame
  (kept along u and up the image, -v: a mirrored frame, so undoing the
  turn is turning the same way again). The map's first reading is smooth
  too where its texels pass a pixel (below). Cost up close: up to four
  more reads a skin pixel (three copies and the mean), and the smooth
  reads (eight in all, from one read); none farther off. The copies'
  places, levels and weights are worked out before any read, and every
  copy and the mean is read whatever its weight (one not in weighs 0 and
  reads the mean's 1x1 level, in cache), so
  the reads go out together with no branch round them (one wait on
  memory, not one a copy, in a shader too large to hide many). A copy's
  weight comes in from 0 at 1/16 of the way to its first texel a pixel,
  so nothing pops. A copy is read bilinearly at a level of its own (at
  level 0, where its texels are wider than a pixel, eased as below) rather
  than through the pixel's gradients with anisotropic filtering: by its
  footprint's shorter axis, the longer counting at most twice as much
  (level 0 while its texels are wider than a pixel). That is at most 2
  texels a pixel along the longer axis (the shorter axis's level alone
  would be up to 8 and sparkle, with nothing in time to smooth it; the
  longer axis's would blur a copy at grazing angles): a level sharper
  than the longer axis at grazing angles, the same seen square on. A
  multisampled edge pixel's other surfaces (a share of the pixel) read
  skin's own normal map and the detail map itself in one eased read
  (never the smooth read's four), and its copies and mean as any pixel,
  so where skin meets skin the band is as bumpy as either side. Copies stop where the map's texels over the
  uvs times the copy's scale pass 2^21, past which a float uv no longer
  steps them (a high tiling on a big map gets fewer). Streaming a sharper
  level in changes the texels a pixel at once, so a copy's fade can step
  in one frame up close (not a flicker: once).
- Pores keep a person's size, and what is not drawn roughens instead. On
  a mesh entity's skin drawn `scale` times a person's (k_material_skin_sized,
  scale over 1: a character, or anything skinned scaled up) the map's bumps
  are drawn scale^-0.1 as deep (0.79 at 10x, 0.63 at 100x: at 1/scale
  her skin read smooth from 3x, at scale^-0.2 faint from 30x), and past
  100x (scale/100)^-0.4 shallower again (0.2 at 1000x: the map's own skin
  cells, metres across there, read as straight-edged facets up close); its copies
  as fine as a person's pores (scale/4^k under 1) are drawn at least as
  deep, so her pores come back up close.
  What is not drawn, by that or because the map's texels are finer than a
  pixel (its levels average its slopes away: at a person's size and usual
  distances, nearly all of them; about one in the texels a pixel stays),
  roughens the skin (`Hit::detail_variance`: alpha^2 widened by 0.07, the
  mean square slope R^2 + G^2 of Character Creator's micro normal map, taken
  for every detail map, x depth^2 x the share not drawn; folded into the
  roughness after `gloss`, so it holds with specular AA off and its
  reflections see it). Before
  (the owner's PC, 2026-12-14): at 20x, 2 m from her thigh, the pores
  were centimetres across, an orange peel whose highlight glittered as
  she walked; at a person's size the skin read wet and oily. Costs no
  read.
- Skin's `gloss` (0 to 1): roughness 1 - gloss x (1 - the material's), on
  every skin pixel. A Character Creator import takes Reallusion's own
  Unity importer's mapping: Specular^0.157 (at most 0.897, Specular 0.5)
  times 1 - Micro Roughness Scale - Unmasked Roughness Scale (the owner's
  character: 0.847, the body's median roughness 0.39 becoming 0.48). Left
  out: the importer takes the unmasked scale only outside the RGBA mask's
  areas, and a head's areas' own scales and cavity; a head exported with
  Specular 0 takes 0.5 (the importer, the body's). A tongue's from its
  Front Specular alone; flesh (RLSSS) keeps its roughness (gloss 1). A
  scene saved before this kept gloss 1 on the entity's own part (the file's
  other parts take it fresh): set the mesh again to take the file's.
- `bent_normal` reads a skin material's own normal map, and skin detail
  its detail map, through a cubic B-spline (`sample_smooth`, four bilinear
  reads of its largest level) where its texels are wider than a pixel
  (fully from two pixels a texel), so her body's shape shows no texel grid
  up close. A multisampled edge's other surfaces, and the detail map's
  finer copies, read once at a uv eased across each texel (`eased_uv`,
  smoothstep between texel centres): no crease along the texel grid for
  one read. (Eased reads for the maps themselves too read a giant's pores
  coarse and leathery as she walked; the owner's PC, 2026-12-16.)
What these do not give (alone): a giant's silhouette is her mesh's
triangles; skin relief (below) gives it shape up close.

Skin relief. Near the camera a skinned character's skin triangles are
cut finer, rounded and pushed out by a height map, so her outline and
her pores have real depth however large she is drawn (`SkinLook`'s
`relief_levels`, 0 to 6, default 5; `displacement`, a linear map whose
red is the height over the mesh's uvs, and `displacement_depth`, mesh
units its whole range spans; `RenderSettings::skin_relief`, default on;
`RendererDesc::relief_triangles`, default 2^18). Only opaque one-sided
skin of a skinned mesh, in the main view, with GPU culling; mirrors,
shadows and CPU culling draw the triangles as they are. In the editor a
skinned file's entity with nothing to play is drawn from the file's
rest-pose meshes, which are not skinned (their grow words hold growth
directions, not relief words), so an entity whose look or any part's
look is skin relief refines (`relief_levels` above 0; one-sided, not cut
out, not glass: `AnimationState::draws_skin_relief`) is animated all the
same while relief can reach it (`relief_wanted`): relief on, with GPU
culling (main hands the setting over each frame), and near, from when
its rest sphere's radius reaches 150 pixels on screen until it is under
100 (`k_relief_near_pixels`, `k_relief_far_pixels`: between them it keeps
what it had, so it does not flip from frame to frame). Then it is a
posed copy in its rest pose, posed once, drawn as skinned meshes are (no
far field, no bounce light from it in the voxel world); farther, or with
relief off, it stands in the file's mesh again, which has both. It counts
in `max_animated`, but those with something to play come first: each
takes the place of one posed for relief alone (the highest id first)
when none is free, and a free place goes to them before any waiting for
relief. One whose clip goes, or whose file turns out not to be matchable,
keeps its copy while relief wants it. Rounding is on
by default (levels 5, even with no map), so existing skinned scenes'
close-up silhouettes change (rounder, by up to 3/8 of an edge between
differing normals): to draw a look as before, set its `relief_levels` to
0 (`set_entity`'s `skin`), or turn relief off for the whole view
(`set_render_settings` `skin_relief` false, or the panel's toggle).
- Which vertices may move: `build_skinned_clusters` gives each vertex a
  relief word in the mesh's otherwise empty grow word (`geometry/mesh.h`
  `k_relief_*`): refinable; `fixed` (never displaced) where vertices at
  one place differ in uv, normal, weights or morphs (uv seams, hard
  edges, part borders) or lie on an open border; `flat` (never rounded)
  where the normal, weights or morphs differ or the border is open. Two
  sides of a seam then put the same points on it whatever their maps.
  Places match bit for bit, so a seam welded inexactly (two places a
  hair apart) is two open borders, pinned: safe, only not rounded.
- Each edge is cut by its own length on screen alone
  (`src/relief.h`'s `relief_segments`: 4 pixels a segment at budget step
  0, at most 2^levels; an edge wholly outside one frustum plane, by its
  rounding's reach (3/8 of its length) and the displacement's, is not
  cut; an edge both of whose ends are fixed and flat, a pinned border, is
  never cut: `relief_edge_pinned`), so the two triangles that share it
  cut it alike. A triangle is a patch of N x N small
  triangles, N its edges' most; grid points on an edge cut fewer times
  slide to that edge's own points (triangles there fold to nothing, none
  turns over: `relief_spot`, tested for every cut up to 12). Points on an
  edge are worked out from its two ends in one order (by their positions'
  bits) and corners never move: no cracks between triangles, clusters or
  meshes' parts of one look (an edge's points are reached through one
  call, and their positions, `vs_relief`'s and the plain draw's
  `world_at` / `clip_at`, are `precise`, so no shader contracts them
  differently). Points are rounded toward the corners'
  normals (Phong tessellation, 0.75) unless a corner is flat, then pushed
  along the interpolated normal by the map less the corners' own heights
  (the mesh's shape is the map's mean already), times the share of
  corners not fixed; the map's level from the segment's length in uv.
- The frame's lists (`relief_build.slang`, before each raster pass of
  the main view, after culling listed its clusters; GPU timing "skin
  relief"): skin clusters with relief whose bounding sphere spans more
  than 4 pixels are candidates (65,536 a pass); each pass counts the
  triangles every candidate takes at each of 8 budget steps (each 2^(1/2)
  coarser), and the first picks the first step whose expected need fits
  the budget: the larger of its own need times 1.5 (room for the second
  pass) and the whole need last frame (both passes, kept after the
  candidates' list; a budget count, not an image; `relief_expected_need`), for
  every cluster of the frame alike (so the budget never refines one
  cluster beside a coarser one); each candidate with an edge cut lists
  a patch per triangle and its small triangles (room taken only when
  both fit, so every listed triangle is written), and is marked in the
  visible list (bit 31 of its cluster word), so the plain draws skip it.
  The second pass uses the first's step and the room left.
- Drawn by `raster.slang`'s `vs_relief` (a draw of three vertices a small
  triangle, after the pass's clusters, into the same visibility buffer):
  its triangle word is bit 31 and the small triangle's index, which
  `resolve.slang`'s `surface_at` works out again (no vertex is stored).
  Shading takes the displaced point and normal; the sun's and lamps'
  shadows and light through thin parts are looked up at the flat point
  (shadow pages hold the plain triangles), so relief shades itself
  through contact shadows and ambient occlusion only.
- Limits: past the budget in the second pass (the frame after a cut,
  when last frame's depth hid what this one sees), or past the
  candidates in it, a cluster is drawn plain
  (`last_frame.skin_relief.plain`), which can open a thin crack beside a
  refined neighbour for that frame (the next frame's step makes room); past
  the candidates in the first pass, no relief that frame. Culling grows a
  relief material's bounds (`cull.slang`'s `relief_reach`, from a float
  per material the renderer sends in the main view alone) by rounding's
  most (3/4 of the radius) and the displacement's depth, both times the
  instance's scale, so relief bulging past a cluster is not culled. Looks
  with different levels meet only at pinned borders, which are never cut
  (straight on both sides: no T-junction).
- Cost (RTX 3060, by estimate; not measured): nothing without skin in
  reach. With a giant's skin filling a 1440p screen up close, the build
  passes are a few dispatches over at most a few thousand clusters
  (under 0.1 ms); the draw is at most `relief_triangles` small triangles
  (2^18: 0.3 to 0.6 ms, each vertex re-evaluating its patch); shading
  rebuilds three refined corners a relief pixel (three map reads more:
  about 0.3 ms full screen). Lists: 12 bytes a triangle at the budget
  (3 MiB) and 256 KiB of candidates, made at init.

Eyes (C5a). A material with an eye look (`render::EyeLook`,
`FrameInput::eye_looks`, `Material::eye_look`; an eye is never skin) is a
mesh with uvs whose iris is centred at uv (0.5, 0.5): uv-based, so it
holds under any transform and on skinned meshes. `resolve.slang`'s
`eye_surface` bends the view ray at the cornea (index 1.376, its normal
leaning out toward the rim by `bulge`) and carries it down to the iris
plane, `iris_depth` (at most 0.45 of the iris radius: deeper would fold
the iris over itself at its near rim) below at the centre and none at the rim; the
material's textures are sampled where it lands, so the iris and pupil
shift under the cornea as the eye turns. `eye_colors` then draws the iris
and pupil (unless `painted`: the base colour texture holds them), the
limbal ring and the lids' shade toward the texture's edge, and makes the
whole eye wet: non-metal at `cornea_roughness`, lit by the cornea's
normal. Looks reach the GPU as `gpu::EyeLook` (48 bytes each, cleaned by
`to_gpu`), uploaded only on frames with eye materials; the material's
flags carry `k_material_eye` and the look's index in the bits skin uses.
Along v the frame is minus the normal maps' bitangent (which runs toward
smaller v), so the shift is the eye's whatever way its uvs lie or its
instance is turned. The cornea's turn over a pixel is added to
specular anti-aliasing's variance, so a small far eye's highlight widens
to its pixel. The iris is lit as the cornea is (no caustic inside it yet),
the normal map is read at the unshifted uv, and the parallax takes the uvs
to run evenly along the tangent and bitangent.

Eyes in worlds and the editor (C5b). `world::Material::eye`
(`world::EyeLook`, optional) is saved with entity, kit piece and scatter
item materials as an `eye` object (fields left out on load take their
defaults; values out of range, or skin on the same material, refuse the
file). The scene frame keeps an eye look beside each eye material
(`SceneFrame::eye_looks`, shared by eyes alike whatever their whites, at
most `render::k_max_eye_looks`: later ones draw plain until a look frees,
as skin's do), and a material with an eye is never given a skin look. Over
MCP `eye` sits beside `skin` on entities and scatter items
(`editor/src/material_maps.h`): setting one takes the other off.

Hair on cards. Strands (C6, below) are for the few heads near the camera;
a material with a hair card look (`world::Material::hair_cards`, a
`world::HairCardLook`, saved as a `hair_cards` object; `render::HairCardLook`,
`FrameInput::hair_card_looks`, `Material::hair_card_look`; never with skin
or an eye, in files, over MCP and in the scene frame, which shares looks
alike up to `render::k_max_hair_card_looks` as it does eyes') is the hair
for everything else: strips of mesh with the hair painted on them, cut
out by the base colour map's alpha (`alpha_cutoff`, `two_sided`), drawn
with every other mesh in the visibility buffer (clusters, LOD, culling,
shadows, the voxel world, skinning: nothing of its own, no pass, no
sorting, no blending) and lit as hair in `resolve.slang`: `hair_cards`
reads the look (`gpu::HairCardLook`, 192 bytes, uploaded only on frames
with such materials; the flags carry `k_material_hair_cards` and the
look's index in the bits skin uses) and `hair_light` takes GGX's and
Lambert's place for the sun and the lamps. The strands run along the
cards' v (`along_u`: u; roots at 0, `flip`: at 1), their direction the
tangent frame's (hair card pixels rebuild uvs and tangents even without
textures). Two highlights run across them (Kajiya and Kay's strand lobe
as Scheuermann shifts it along the normal: a white one `shift` toward
the roots, one in the hair's colour as far toward the tips and twice as
wide; their width the material's roughness, never under a quarter so a
flat card does not flash whole as it turns, widened by specular
anti-aliasing and a lamp's size as GGX's is), the diffuse light wraps
half way round, and light from behind glows through by `backlight`, most
looking toward the light (from the sun, and from lamps that cast
shadows: of the others nothing says a head is in the way, so they light
the side they are on alone); a card is shadowed on the side its light is on
(the lookup pushed off it less as the light grazes it, so no line shows
where the side changes).
Across a card `strands` strands differ in lightness and in where their
highlights sit by `variation` (a smooth step between neighbours, from a
hash of the strand's number: nothing stored), fading out from where a
strand is four pixels wide to two so far hair does not shimmer (the
streaks are a close-up's: past a couple of metres the painted map alone
breaks the highlight up); the roots are
darker by `root_darkness`, and the occlusion map is the strands' depth,
dimming the deep ones' direct light too by `depth_shade`. The cost is a
few dozen instructions on hair's own pixels and a branch on the others,
and hair pixels trace no voxel reflection cone and take no screen
reflections (a card's mirror direction says nothing of strands). The
cut-out edges against anything else are multisampling's, so thin tips
over a face or the sky fade by their share of a pixel with no blending
over frames; a card's edge over another card of the same head, a few
millimetres behind, is one surface to `samples.slang` (as a leaf over
its neighbour is: samples of one hair-card instance within 2% of the
distance of each other, shown by the card most of them see) and shaded
once, so edges inside the hair are as sharp as the cut-out; a pixel whose
own surface is hair lists one other surface at most, and any other pixel
one hair surface among its others
(`RenderSettings::multisampling_hair_layers`, on as it comes). Before
that was so (the rule for one surface's depths running on, half a
percent, held only for a head seen from afar) nearly every pixel of a
hairstyle was an edge of three hair surfaces, each shaded in full: 12 ms
of shading at 4K with a giant's hair over half the screen, the owner's
RTX 5090, 2026-12-13. Off, to compare: the layers shaded apart. Each eye of a headset draws it as it draws any
mesh; nothing in it reads the pixel's place or the frame's number. The
ambient light is the plain material's (no strand lobe for the sky's
light yet), cards cast the shadows their cut-outs do (no softening for
thin hair), and flat cards want bent normals or a normal map, as any
highlight does.

A look may carry Character Creator's own hair maps
(`HairCardLook::flow_map`, `root_map`, `id_map`: image files over the
mesh's uvs; `render::HairCardLook`'s texture ids; the look's buffer, now
192 bytes, carries their read descriptors), and its colours and dyes
below; scene files and MCP write them only when set, so other hair
saves as it did. The flow map is cooked as a
kind of its own (`texture::Kind::flow`, `TextureLibrary::Slot::flow`:
linear BC5, red and green as slopes; `flow_green_down` flips green as a
DirectX normal map's): never made unit, and its coarser levels average
it weighted by where the strands are (the material's opacity image, else
its colour map's alpha), so it shortens where strands cross and what
lies between them in the map (Character Creator paints it near white,
which as slopes is a diagonal) is no direction and never pulls the
strands' way off at a distance. It is read in the normal maps' frame: red
along the tangent, green along the bitangent (the one `bent_normal`
uses, up the image), the way it points its own (`flip` is the card's).
Its direction takes the card's own place for both highlights wherever
it is over a quarter long, the card's making up the rest below.
Character Creator writes strands running down its images with green 0
and TangentMapFlipGreen 1, which comes out as the card's own way on
straight cards (checked on the CC5 export's hair: all but a few in ten thousand of the covered texels
of its main hairstyle's map is within 15 degrees of it), and follows the
strands where they curl. The root and ID maps are cooked as masks
(linear, BC4, red). The root map is how far along its strand a texel is
in the uvs' place (`root_darkness`, the colours, the dyes); the ID map
numbers the strands in the hash's place: lightness and the highlights'
place vary by `variation` with it, and the highlights also move by
`id_shift_dark` (ID 0) to `id_shift_light` (ID 1) on top of `shift`. Its
coarser levels average neighbouring strands' IDs, which are no strand's:
the lightness streaks fade by themselves there (the average is the
middle), and the ID shifts and dyes go by how far the map's texels are
the pixel's own (a strand being a few texels wide: full while a pixel
spans two texels at most, none from four): far off every strand takes the middle of the two shifts,
and a dye shows by the share of evenly spread IDs its range covers
rather than by whatever range the average falls in. With `recolor` (0: off, and the colour rows of the look are
not even read) the colour map's lightness against a mid grey (0.18,
capped at three times) is coloured from `root_color` to `tip_color` by
`root_tip`, then up to two dyes (`world::HairDye`) on the strands whose
ID lies in their range (rising from `from` to `peak`, falling to `to`),
each kept toward one end of the strands by the root map as its
`root_mask` and `root_mask_invert` say. That colour model is ours: it
stands for Character Creator's, whose shader is not public. Each map is
one more texture read on a hair pixel, through the pixel's own uv
footprint (no new derivatives; the ID map also asks its size), so a
Character Creator hair pixel reads three textures more than other hair,
and does a few dozen more instructions with `recolor` (and seven more
loads of the look); a look without maps or `recolor` shades exactly as
before, its only cost the look's third load widened to 16 bytes and a
fourth of 16. The maps are
asked for by the scene frame as skin's detail maps are (only on things
with uvs) and streamed at the base colour's level (texture feedback),
and are part of what makes two hair looks the same (MaterialKey).

A character file's hairstyle comes in as hair cards by itself. The glTF
importer keeps each material's `alphaMode`, `alphaCutoff` and
`doubleSided` (`geometry::ImportedMaterial`), and the mesh library
(`file_material`) makes a part's look hair cards when its material is a
cut-out or blended one with a base colour map and is named as hair
(a word of its name begins with "hair" or is "lash", "brow", "beard" or
the like, any case, words parted at capitals and at what is not a
letter: English names only; the file needs uvs): the default
look, two sides, cut out at the file's cutoff (0.4 when blended; nothing
is blended here). Such a part draws with its own sides and cut-out, not
the entity's, and a look the entity gives it (`parts`) starts from
them. `import_mesh` says which parts came in so. The first part is the
entity's own look, so hair is never first: with the most triangles it
goes after the busiest part that is not hair. A file that is hair alone
takes the entity's look and is warned of. Any other part after the
first whose material is a cut-out or blended one with a base colour map
(a dress with holes, a fence) is cut out by the map too
(`MeshLibrary::Part::cut_out`): at the file's cutoff over the base
colour factor's alpha (0.4 when blended, warned of) while the entity has
no `alpha_cutoff` of its own, two-sided if the file or the entity says
so, with the entity's translucency and canopy (`Part::surface_on`, which
drawing and `parts` both go by). Files often mark solid surfaces blended,
and a cut-out gives up early depth and is alpha tested in shadows, so
`scene_frame` sends a material as a cut-out only while its base colour
map is not here yet or has a texel under the cutoff (the map's coverage
summary). A clear shell (blended, base colour alpha under 0.4, map or
not: a cornea over an eye, a window pane) would hide what is under it
when drawn solid, so entities do not draw it (`Part::hidden`) unless one
gives the part a look; it is still clustered and posed, scatter and
files drawn whole still draw it, and kit pieces cannot name it. A glow
that only an emissive map places (maps not drawn yet) is taken off, or
the whole surface would glow. Cut-out materials with no map, or on the
first part, still draw solid, with a warning. Known
gaps, the cut-out path's own: a cut-out draws solid until its base
colour map has come, and a cut-out material coming into use or leaving
it draws the sun's shadow pages again (within their budget). The hair is a part of the skinned mesh, so it follows
the head's joints as the rest of the character does; it is not simulated.

Skin in worlds and the editor (C4c). `world::Material::skin`
(`world::SkinLook`, optional: none is not skin) is saved with entity, kit
piece and scatter item materials as a `skin` object (its numbers all written, the
detail map and its green-down flag only when set;
fields left out on load take their defaults; values out of range refuse
the file). The scene frame keeps a skin look beside each skin material in
its table (`SceneFrame::skin_looks`, shared by materials whose skin is
alike, whatever their colours; an unused material is not skin for the
renderer, so a character gone stops skin's pass; past
`render::k_max_skin_looks` later skin draws as plain, and the table is
made again once an unused material holds a look) and asks the texture library for
the detail map as a normal map (only on things with uvs), its renderer id
filled in when ready. MCP: `skin` on `create_entity`/`set_entity` and
scatter items (`skin_schema` in `editor/src/material_maps.h`),
`set_render_settings`' `subsurface_scattering` and
`last_frame.subsurface_scattering`; the panel has its toggle. The MCP
smoke turns it off outside `gi_gate` with the other full-size passes.
Skin on a mesh entity spreads light over its look's scatter times the
largest scale its instance is drawn at (`render::Material::skin_sized`,
`gpu::k_material_skin_sized`: `resolve.slang` multiplies the look's
scatter by `Instance::max_scale`, so one look serves every size and one
growing changes nothing in the material or look tables): a giant's skin is a
person's seen bigger, the spread as far across her (the renderer takes
scatter to 100 m; the pass's reach stays at most 64 pixels, so it costs no more; a tap is weighed by the lesser
of the two skins' scatter, so a person before her does not bleed onto
her). Light through her thin parts goes by the look's own scatter, not
the grown one: a grown hand is as thick as it looks and lets nothing
through (at the grown scatter a 10x hand glowed red, and its shade side
speckled red where the shadow map's depth was a texel off); with a
transmission map the map says where it is thin at any size, and only what
is thicker than her thin parts at her size blocks it. Shapes, and
scattered things whatever their size, keep the look's own; people's
figures go by their look's height as their entities do.

Playing them (editor). `MeshLibrary` keeps a skinned file's skeleton,
clips and bind-space clusters beside its rest-pose mesh, which every
entity drawing it shows until it animates. An entity animates when it
draws a skinned file and has something to play: its saved
`Entity::animation` (clip, speed, loop; `set_animation`, undoable, saved
in scene and cell files) or a clip a command plays in the view
(`play_animation`, `blend_animations`: view state, until `set_animation`,
the entity hidden or drawing another file, or a new scene). `AnimationState` follows the scene's
changes (its own copy of them, kept by the scene frame beside the
physics', and what the scene has not handed out yet just before the scene
frame is built, so no cell is built with a copy it should not draw), gives each animated entity its own copy of the character in the
renderer (a few a frame, so loading many never stalls a frame), moves
their `AnimationPlayer`s on by the frame's time (its own `animation`
phase, after physics; a clip started this frame starts at its start),
works out the poses on two workers (`parallel_for`) and hands the renderer
only poses that differ from the last one sent (a same pose would redraw
its shadows for nothing). The
scene frame draws an entity's copy instead of the file's mesh once it is
loaded and posed. At most 4096 animate at once: those animating keep their
place, a free one goes to the lowest id waiting, and the rest stand frozen
in the rest pose. Crowds are posed by size on screen (animation LOD, C1c-2):
time moves on for every character every frame, but the pose is worked out
every frame only for one whose pose sphere's radius is at least 100 pixels
on screen, and down to four times a second for one under 5 pixels; those posed less than
every frame share a budget of 256 poses a frame (at least 64 of them however
many are posed every frame), most overdue first, their phases spread by id so
a crowd does not pose all on one frame. While time stands still (paused, a
menu open) what moved since its last pose catches up within the budget. A pose a
command or a (re)start asks for always goes at once.

Morph weights play as the pose does (C3c). A clip's channel can animate a
morph target's weight (`anim::Path::morph`, the channel's `joint` naming
the target; glTF's `weights` channels are split per target and point at
the merged morphs). `AnimationPlayer::evaluate_morphs` starts from the rest
weights (`set_morph_rest`), sets what the main clip animates and blends
toward the other clip, or toward the weights caught when a fade began, by
the pose's own share, so a face fades and blends with the body. The editor
works the weights out with the pose, lays the ones `set_morphs` holds over
them (view state, as `play_animation`'s, let go when the saved animation
changes) and hands them to `set_pose` beside the joints.

Matched entities (C7c). `EntityAnimation::matched` (saved; `set_animation`)
names clips of the file the entity is motion matched among (`"*"` alone:
all of them) instead of playing one. `AnimationState` keeps one
`MotionDatabase` per file and list of clips, shared by every entity of
that file and list and let go with the last: built once (joints by
`find_motion_joints`, each clip a loop or not by `clip_loops`) on a job
system of its own with one worker, because the main thread helps the pose
workers' pool while it waits on it and would run a build itself. Until it
is built, and when the file cannot be matched (the joints not found, none
of the clips there, no frame to start from: logged once, reported by
`get_animation`), the saved `clip` plays as ever; one that cannot be
matched and has no such clip animates no more (its place goes to
another), and its database is kept until a new scene so it is not built
again each time it is asked for. A build not begun when its last entity
lets go is skipped. Once it is built each entity's `MotionMatcher` poses
it (they come to it 16 a frame, `matches_per_frame`: a first pose and
search each, which a crowd must not do on one frame): `advance` only adds
the frame's time up, and the pose job moves the matcher on by that sum
(a second at most) and searches, so animation LOD spaces a far crowd's
searches out and they run on the pose workers. The way ahead is the
entity's goal held from now on (`set_goal`, each frame, by whoever moves
it; none that frame: standing), not eased from how its clip moves: a
walker's body does not wait for its clip, the clips catch up with it.
The editor's main loop sets a walking walker's goal from the velocity it
is steered at, seen from where it faces (`goal_of`); a walker turns at
once to where it goes, so its goal has no turn yet and turning clips wait
for a mover that turns over time. A command's play takes over from the
matcher and `set_animation` hands it back; both are cuts (nothing fades
between the matcher and a clip player), as is the change from the saved
clip to the matcher when the database arrives. Morph weights rest while
matching (the matched clips' morph channels do not play; `set_morphs`
holds do). `speed` and `loop` are the saved clip's only. Nothing of the
matcher is saved: a loaded game picks a first frame again.

### Hair (C6)

Hair near the camera is strands (plan: C6, five parts; cards for all the
rest: "Hair on cards" above). C6a is the data.
`geometry::Groom` (`giant/geometry/groom.h`) holds every strand as
`k_strand_points` (16) points, root first, in the space of what the hair
hangs on at rest, with the scalp's normal at the root and a seed for the
look. The first `guide_count` strands are the guides, the few (a few percent)
that are simulated; every strand follows its three nearest guides by
inverse-square weights (`StrandFollow`), and `pose_strand` moves each of
its points as the weighted guides' points moved from rest. Strands after
the guides come in an order whose every run from the first covers the scalp, so
drawing the first N thins the hair evenly (LOD by strand count).

`generate_groom(scalp, params)` grows a groom from a mesh, so nobody
models strands: roots spread over the triangles by area with a
low-discrepancy sequence (that is what makes prefixes even), each strand
leaving along the normal and bending down point by point (`droop`), with a
helix (`curl_radius`, `curl_turns`), a wander (`frizz`) and tips drawn in
to the nearest guide (`clump`). Guides are picked far apart from one
another among the first strands and moved to the front. Values out of
range are clamped; a scalp without area grows nothing.
`groom_from_strands` builds the same from lines made elsewhere (a file's
curves), resampled evenly along their length and shuffled.
Such curves come from a glTF file's line primitives
(`ImportResult::curves`) or from an Alembic groom (`alembic.h`,
`read_alembic_curves`): a small reader of our own for the Ogawa kind of
.abc file, with no Alembic library. It reads every shown curves object's
first sample, placed by the transforms above it, leaves out the curves
the file marks as guides (`groom_guide`, the Unreal groom convention: the
engine picks its own) and keeps the file's units and axes, which
`to_engine_space` turns (`FileAxes`: y up, z up, or Unreal's left-handed
z up; 0.01 for centimetres). Widths, colours, root uvs and animation are
not read yet. The file is never trusted: every offset and count is
checked against its size, and the work is bounded.
`groom_problem` says what is wrong with a groom from outside. All of it
is deterministic and CPU only; the simulation, drawing, shadows and the
editor's side follow in C6b to C6e.

The guides are simulated by `sim::HairSim` (`giant/sim/hair.h`, C6b), one
per groom, from the guides' rest points alone (the sim module does not
know grooms). Position-based, as the cloth is. Each fixed step a point
keeps its speed less `damping` (1/s, measured against its root's move, so
hair on a running head is not held back), falls, is dragged toward the
wind's speed (the share grows with how fast the air passes, capped so it
never overshoots), and is pulled back toward where it rests in the style
by a spring of `root_stiffness` Hz by the root down to `tip_stiffness` Hz
at the tip, taken implicitly (curls stay curls, long hair still swings;
finer steps sag a little less and swing longer, so a style is tuned at
the step it runs at). Then each piece is set to exactly its length from
root to tip, so hair does not stretch (sharing a piece's error between
its ends first, as cloth does, was measured to make hanging hair wriggle
and was left out). In that pass the point above gives up speed for the
move (Mueller's follow-the-leader
correction): without it a strand let go whips up higher than it began,
with all of it hanging hair wriggles for ever once a step's fall is large
against a piece's length, so the share is `1 - 0.7 cbrt(fall / piece
length)`, measured to do neither for even and uneven pieces of 3 mm to
6 cm at steps of 1/30 to 1/240 s (the range `step_seconds` takes). In a storm loose hair flutters, as hair does.

Capsules (`HairFrame::capsules`, at most 16, known by their place in the
list, taken to ride the head between frames; each guide tests only those
within its reach) are kept out in the strict pass: a point is put out by
the radius and the hair's `thickness`, held from sliding by `friction`
(by how hard it was pressed in), and its piece set to its length again, a
few times over, ending on the length. So pieces keep their length and
may lie a little into the stand-off; a point still pressed after that is
put out of the capsule itself, which is the one case where a piece
stretches (a capsule driven into hair faster than it can get out of the
way; a capsule faster than its own width a step can pass through). A
point is
never kept further out than it rested when the hair was placed, so a
head's capsule does not lift hair off its own scalp while a shoulder
brought against hanging hair still pushes it aside; the price is that a
limb crossing the rest shape at the moment of placing is let through
there until the hair is placed again, so hair is placed with the
character at rest.

Points live in the world's directions about the place the hair hangs
from (`HairFrame::position`, rotation, uniform scale), so moving the head
swings the hair and floats stay exact far from the origin; `points()`
gives them in the groom's space, ready for `pose_strand` and the
renderer. The hair is simulated up to the last whole step before now and
rides the head from there; each step sees the head where it was at that
step's time (between the last frame's place and this one's). So a frame
shorter than a step changes nothing, and frames of any length up to
`max_steps` steps neither stretch the hair nor show it a head faster or
slower than it is (time past that is dropped: the hair moves in slow
motion on such a frame). A new scale resizes the hair as it hangs. A
jump (over 5 m plus 100 m/s for the frame's time) or numbers gone wrong
carry the hair whole at rest (`HairStats::resets`). Moves
under a hundredth of a millimetre are not shown, so hair at rest keeps
its `version()`. Work is bounded: steps of `step_seconds` (1/240 to 1/30
s), at most `max_steps` a frame, nothing allocated after construction.
Not saved (view state, as cloth).

The renderer draws it (C6c, `src/hair.h`, `shaders/hair.slang`).
`Renderer::add_groom` packs a groom (16 bytes a strand for its guides,
weights and seed; 8 bytes a point, 16 bits an axis across the groom's
bounds) and sends it to the GPU over the next frames under
`groom_bytes_per_frame` (4 MiB); `groom_ready` says when it draws. A frame
names what hangs where in `FrameInput::hair` (`HairDraw`: the groom, a
place, turn and uniform size, the guides as `sim::HairSim::points()` gives
them or none for rest, a `HairLook`, a cap on strands). The nearest 256 in
view are drawn, in the lit view, after opaque shading and before water and
particles, timed "hair" (their strands are posed, and their shadow tiles
drawn, before shading: see below).

Strands are far thinner than a pixel, so hair is a matter of coverage, and
one surface a pixel (the visibility buffer) cannot hold it without history.
It has passes of its own, with nothing kept from frame to frame:

1. A compute pass poses each drawn strand: its 16 points moved as its
   guides moved from rest and put in the world. A second lights it, once:
   the sun through Marschner's three lobes in Karis's fitted form (R off
   the surface, TT through the strand, TRT the coloured highlight) plus a
   scattered term, shadowed by the scene's sun shadow at three places along
   the strand and by its own groom's hair at four (below); the lamps listed
   where it is; the sky's or the voxel world's light once; and the air in
   front over it. The result is 16 bytes a point (place, light as 9 bits a
   channel with a shared exponent). No later pass lights anything.
2. Ribbons facing the camera are made from the vertex id alone (no vertex
   buffer), half a pixel wider each side than the strand; each pixel takes
   the share of itself the strand's width covers, so a strand a tenth of a
   pixel wide is a smooth line a tenth as opaque. They are drawn twice:
   into a depth target of hair's own (the nearest hair), then into
   weighted sums (the blend mode particles use) where a pixel's weight
   falls off by e for each 3 mm (or two pixels' width there, if more)
   behind the nearest hair. So the colour is
   the outer layer's, averaged where strands share a pixel, and what shows
   through is the exact product of every layer, in any order.
3. The sums go over the light, and where hair covers more than half a
   pixel its depth is written into the scene's, so water, particles and
   post treat it as a surface.

LOD is by strand count (`hair_lod`): a groom draws as many strands as make
each about 1 / `hair_detail` (a render setting, default 3) of a pixel wide,
the first of the groom, each widened by the share left out, so it covers
the same; at least 64. A strand's 15 pieces are joined to 5, 3 or 1 while a
piece is under 3 pixels. A frame draws at most 2^18 strands (past it every
groom is thinned alike). `HairLook`: `melanin` and `redness` give the
colour (`hair_color`: white through blond and brown to black, ginger with
redness; `tint` for dye), `roughness`, `width` and `tip_width`,
`variation` by the strand's seed. Stats: `hair_grooms`, `hair_strands`,
`hair_segments`, `hair_left_out`, `hair_draws`.

Hair shades itself from the sun (C6d, `hair_shadows`, a render setting) by
deep opacity maps (Yuksel and Keyser). After the strands are posed each
drawn groom is drawn as the sun sees it into a tile of its own (128 x 128
of a 2048 x 2048 pair of targets, 48 MiB, made with the first groom added):
the tile spans the ball round the groom's hair as posed. One pass keeps
the depth nearest the sun at each texel, the next adds up (an additive
blend) how much hair lies within 2 %, 6 % and 18 % of the ball's width
behind that, and in all. A point's shade is read between those sums by
its own depth (four texels, blended), so it is none at the front (a
strand never shades itself; a point within a texel's depth of the front
counts as at it, so a sheet of hair struck at a slant does not shade
itself either) and deepens smoothly inwards. Past the third depth the
shade runs up to all the hair in the texel by half the ball's width, so
the middle of a very deep groom is shaded a little by hair behind it, as
is hair lying far behind a stray strand that is the front of its texel. The three lobes lose `exp(-hair before)`; the scattered term
loses less the lighter the hair (light hair passes light on), which is
what makes blond hair glow where black hair is dark. At most 4096 strands
of a groom go into its tile (its first, in pieces of three points or more,
each standing for the rest). Lamps (the first 32 listed in the strand's
cluster, with each lamp's own shadow looked up once at the strand's
middle) light it through the same lobes at six places along the strand;
they have no map of the hair, so against a lamp hair shades itself as a
ball round the groom's middle would (the side turned away dark).

Hair shades the world the same way (C6d part 2, the same setting). The
strands are posed and the tiles drawn before shading (`prepare_hair`,
timed "hair shadows"; the lighting and ribbons come after shading, timed
"hair"), and shading multiplies the sun on each pixel by `hair_shade`
(`shading_extras.slang`): for each of the 16 nearest drawn grooms whose
ball's column, as the sun sees it, holds the pixel, the hair before it by
that groom's tile, as `exp(-hair)`. So a fringe shades the face under it
softly and by how thick it is, a head of hair lays a hair-shaped shadow on
the shoulders and the ground (fading out over 40 times the ball's width
behind it), and nothing is drawn into the sun's shadow
pages (which would have to be redrawn whenever hair stirs).

Limits: one groom's hair does not shade another's; hair further than the
16 nearest grooms casts nothing on the world, nor does any hair on water,
particles, the far field or the voxel light; hair lying closer to the skin than a texel's depth (4 mm on a head 0.5 m
across: stubble, brows) casts nothing on it; hair out of view casts
nothing either, so a shadow on the ground goes when its head leaves the
view; the sun through skin (ears, the thin back-lit shine) is not shaded
by hair; only the sun has deep
shadows of hair;
the sky's light reaches inner hair as it does outer; a tile's texel is
4 mm on a head of hair 0.5 m across, so shade is soft at that scale; a
strand blown past the ball round its guides takes the shade at the tile's
edge; against a lamp a flat sheet of hair darkens away from the point
nearest the lamp; a strand's lamps are those listed at its middle; the
shadow passes are bounded but not free (at most 2^18 strands in pieces of
five, twice, and both targets cleared whole each frame), and are not yet
in a gate;
inner layers
take the outer layer's colour where they show through (a stray strand
in front of a lock of another colour tints its pixel); hair thinner than
half a pixel's cover leaves no depth, so water and particles behind it
draw over it; falling rain and snow are not drawn over hair (fog,
clouds and dust are); hair is in no reflection; a groom has one place (one
joint). At most 4 MiB of guides are taken as simulated a frame (the
nearest grooms'); the rest draw at rest.

In a world (C6e) hair is `world::Hair` on an entity: whether it is on, how
it grows (`geometry::GroomParams`' fields and `top`, the share of the
shape's height that grows hair), its look (`render::HairLook`'s) and its
motion (`moves`, `stiffness`, `damping`), saved with the entity only when
set and kept while off. The editor's `HairState` (`hair_state.h`) follows
the scene: for each visible cube or sphere wearing hair it grows a groom on
a worker from the top of the shape as the entity scales it (so scale
stretches the head, not the strands; the shape is cut at the height `top`
gives and its normals are the sized shape's), packs it there too
(`Renderer::prepare_groom`: packing 200,000 strands takes tens of
milliseconds), hands it to the renderer, and lists it in
`FrameInput::hair` at the entity's place and turn. A change to what it
grows from grows it again: one job an entity at a time, the old groom
shown and moved until the new one is grown and the renderer has all of it
(`groom_ready`), a result no longer wanted thrown away (hair changed every
frame keeps its old groom until the changes stop); look and motion change
at once, without putting the hair back at rest (`HairSim::set_motion`).
The nearest within 30 m with `moves` on are simulated under the weather's
wind (`sim::HairSim`), up to 16 of them and 4096 guides in all, stepped
side by side on two workers of their own; one already moving keeps its
place to 33 m and until another is clearly nearer, and at most two start
moving in an update, and at most two grown grooms are handed to the
renderer in one (each is a GPU buffer made; the first hair ever also makes
the renderer's shared hair buffers, once). The rest hang as grown. Entities wear hair lowest ids
first, up to 256 and 2,000,000 strands in all; the rest are left out.
Closing the editor does not grow what was still waiting. `get_hair` reads
it. View state: not saved, not undoable.

Hair at any size. A character's hair is grown for the character at scale 1
and drawn (`HairDraw::scale`) and moved (`sim::HairFrame::scale`) at its
entity's largest scale: strand width, length, curl, the body's capsules
and the stand-off off them all follow, gravity goes by the scale (so hair
sags the same share of its length at any size), a move counts as a jump
only past scale times a person's, air drags it per metre over the scale
(so it swings as a person's does, and a wind moves it less), and it moves
from 30 m times the scale, ranked among the 16 that move, the 256 drawn
and the 16 that cast hair shadows by how near it looks (distance over
scale). Known limits at giant size: hair shadow tiles stay 128 texels
across the hair, soft seen from her shoulder; the sun's shadow on hair is
asked for at 1 cm; contact shadows (0.3 m) and the ambient occlusion's
radius (1 m) stay a real world's; her capsules' shade ends 4 radii from
them (8 in the voxel light), so the ground far under her body between her
legs gets little of it; she is not in the voxel world, so not in its
reflections nor the far field's shadows; water's mirror image stops at
`planar_water_far` and the light shafts at `air_light_distance`, short of
most of her; in the voxel light her boxes of change (part 12: a few, in
cells that grow with her limbs) hold more fine bricks than their share of
the budget lights, so near her the shade past 4 radii, the bounce off her
and the ground her shadow darkens follow at the round's pace (a full pool
of 32,768 bricks at 256 a frame: two to three seconds at 60 frames a
second; twice that with the 65,536 a 20 GiB card gets) while the coarse bricks a far view shades with (from 32 to 64 of
her limb's radii off) are lit again ahead of it, 16 a frame of the
default budget. A character
changing scale grows nothing again: the hair is resized as it hangs.

Live growth (giant-scale characters, part 5; editor/src/growth_state.h,
MCP `grow`, `stop_growth`, `get_growth`). `GrowthState` holds, for each
entity that has grown, its size: how many times the scene's scale it is
drawn at, about its origin (a character's feet). A spurt takes it from
the size it has to another over its seconds by the same share each
moment (evenly in the size's logarithm, so it looks as fast at 100 m as
at 2 m), eased in and out unless `linear`; `GrowthState::size_at` is the
whole of it, worked out from the spurt's start each time, so nothing
drifts. It runs on the game's time while the physics simulates (and with
`step_physics`'s fixed steps: `connect_growth`). View state: the scene
keeps the scale it was given and nothing is undone; game saves keep each
one's size and spurt (the `growth` section, with the cell it is kept in
and how far it is seen from, once a frame has told the streaming of it;
put back at once on loading); stopping the
simulation (even to start it again at once: `PhysicsState::runs`), or
another scene, puts everything back. At most 256 at once, sizes 0.01 to
1000; a cloth and a mirror are refused (a mirror that moves has its cell
built again each frame; one made a cloth or a mirror while grown is
drawn as the scene has it). One whose entity has gone (deleted, streamed
out, a person's entity given back: people get a new id each time, so a
person's growth does not come back with them) keeps its place among the
256 until its entity is back or `stop_growth` with `reset`.
Nothing is made again as it grows: `GrowthState::place` gives each a
pose (where the physics, a walker or a swing puts it, else the scene,
with its size on top) that the scene frame takes before every other
(`drawn_at`), and its instances are moved in place (`rebuild_moved`: no
cell rebuilt, no material, look or mesh made), marked as moving only
while a spurt is under way (`GrowthState::changing`: the voxel world
ignores a moving instance's size, `VoxelScene::differs`, so one growing
writes nothing there; standing at a size it is held again as anything
of that size is). The same poses place a character's hair (resized as
it hangs; hair on a plain shape stays the scene's size), the capsules
that shade the world round it (`character_occluders`) and how often it
is posed (`AnimationState::grown`: by its size on screen as drawn);
`HitTargets` makes its hit capsules again at its size when that changes
(`GrowthState::serial`). What a spurt does cost each frame: its shadow
pages are dirtied whole (the instance changed: shadows part 3 tracks
joints only while it stands), drawn again within the pages' budget of a
frame (64), so at hundreds of metres its shadow's edge follows in steps
of up to a quarter of a second and the frame pays that budget for as
long as it grows; lamps' tiles under it likewise. Not measured on a
GPU. A character's cell stays loaded, and loads again, from as far as
it is now seen (`GrowthState::seen_more` to
`WorldStreaming::set_seen_more`: what `seen_from` says of its scene size
times its size, up to the next 256 m so the wanted cells are worked out
again only now and then, and only when a cell not loaded is named; over
1024 m; never written to the world's files); anything that is no
character goes by the load radius as before.
Movement at her size (part 6; `WalkerState`, editor/src/walker_state.h):
a walker asks its size each step (`size_of`, `GrowthState::size`) and
walks at it. Its speed is its speed at the scene's size times the square
root of its size (`pace`), and its clips and matching play that much
slower (`tempo`, through `AnimationState::tempo_of`; the goal the matcher
is given is the velocity over `pace`, so it picks the clip it would at
the scene's size): the two multiply to a stride its size times as long,
which is how anything that large and heavy walks, and its feet do not
slide. Everything it steers by is its size times as large (`sized`). Up
to 1.5 m round (`k_stride_radius`, about four times a person) it is a
physics character as wide, tall and high-stepping as it is, as heavy as
its volume (`describe`), made again where it stands whenever its size is
a fiftieth from its character's (`sim::PhysicsWorld::reshape_character`:
a new Jolt character at the same place and speed; grown into a wall or
over the player it is the one pushed out over the next steps, and for
half a second that push is not taken for speed of its own, so it does not
slide off). Wider, it
strides: a character that wide would sweep every triangle under it each
step, so it has none, and after each fixed step (`stride`) its feet are
moved by rays against the fixed world only (the fixed tree: nothing that
moves is looked at): three ahead at its step's height across its width
(something higher than its step: it slides along it, three more, or
stops), five down round its feet (the highest no higher than its step is
stood on, followed at four steps' height a second, so a house under a
hundred-metre giant's knee is climbed onto, not popped onto; lower: it
falls; nothing under it for a kilometre down: the world there is not in,
and it waits where it is, one walking then failing as stuck; ground that
comes in above its knee meanwhile is not seen). One standing looks at the ground
again only every thirty steps. Its way is then straight to where it is
going (the map is a person's; looked for again whenever it starts or
stops striding), it steps over walkers and the player under a third its
width, and walkers of any size steer round those wider than a square of
the grid (a short list beside the squares). Cost: for walkers at the
scene's size one call each a frame and a copy of their settings; for
every animated entity one call a frame while anything is grown (all that
is grown plays slower, walking or not); a giant striding, eight to eleven
rays a fixed step (five every thirty once it stands at rest; falling, or
waiting for the world, up to thirteen more down); one growing as a
character, one character made a fiftieth of growth, eight a step at most,
those furthest from their size first (`fits_per_step`). Game saves keep a striding walker (`standing`). A
plain shape walking stands on its feet at its size (one grown where it
stood is drawn about its middle, half sunk, and starts walking from its
drawn bottom).
Footfalls (part 7; `FootfallState`, editor/src/footfall_state.h): each
foot a character three times the scene's scale or more puts down presses
a footprint into the terrain (`PhysicsState::dent`: a person's foot times
its size, 12 mm deep for each time its size, since its weight over its
sole grows with it), strikes what stands there (`PhysicsState::impact`
within 0.3 m for each time its size, 60 m at most, with half its weight
landing at the speed something that size steps: 35 N s times its size to
the power three and a half, no more than 1e9, which is reached at about
135 times; so kit pieces come loose, trees snap, swings and cloth are
pushed, characters under it are dropped as ragdolls and the people hear a
blow, all by the paths a blow already takes) and from five times throws
up dust (`PhysicsState::puff`). The blow is her own: `impact` is given
the entity whose step it is (`blow_from()` while `on_impact` is told) and
`RagdollState::blast` spares it, so a giant is never dropped by her own
footfall. A foot is put down when its joint (`anim::find_motion_joints`,
looked up once a file, the file kept) has been lifted 6 cm over where it
stood, has come 6 cm down from the top of that lift and has slowed to a
stop (under 0.12 m/s in its clips' own time, so a giant's slow step is
not taken for a foot that stopped in the air; a pose not made again, as
for one small on screen, counts as stopped only after 0.3 s, so when a
foot lands does not hang on the camera by more than a pose's interval),
at the scene's size, as its pose has it: so a stamp played in place counts, a foot set down higher than it
stood counts, and a pose held from outside (a ragdoll) does not. One with
foot joints puts its feet down only so; a walker with no such joints (a
plain shape) puts one down every 0.7 m for each time its size, left and
right in turn (moved more than four of those in a frame: put somewhere
else, no step). Nothing is put down or worked while the game's time
stands still. Cost: two joint reads a frame for each grown character; a
footfall itself is a blow (scatter cells in reach handed to the forest,
at most 8192 points) and, when it prints, a dent (its tiles' meshes,
bodies and scatter follow as for `dent_ground`), so one is worked a frame
(`per_frame`, four at most), up to 32 wait and more are dropped and
counted, and prints are held down further: only a foot at least two of
the terrain's spacings wide prints (a narrower one would not show), at most
one each `print_seconds` (half a second), never where one of the last 64
prints is (a stamp in place does not dig), and none once `most_tiles`
terrain tiles are dented (256). A walking giant puts a foot down about
every half second times the root of its size (1.6 s at ten times, 5 s at
a hundred). Not measured on a mainstream machine, and no gate measures a
footfall yet: what a dented tile's rebuild costs there is the unknown.
Left open: a footfall does not hurt or push the player or loose bodies
under it (it is heard and shakes the view: part 13, below), presses nothing into a floor that is no terrain, the print is the
same whatever the ground is made of and is flat however the foot is
tilted; a foot's print is at its ankle joint, not its sole's middle;
dented tiles stay dented for the run and are kept whole by game saves;
the print limits are the run's, not each giant's (once 256 tiles are
dented, by craters too, no more prints); a giant who is one of the
people hears her own footfall as a blow.
A striding giant with nothing under her waits; while ground there is on
its way (`ScenePhysics::ground_waiting`) that is not being stuck (it was:
a giant sent as a terrain came in failed as stuck).
Following (part 8; `FollowerState`, editor/src/follower_state.h; `follow`,
`stop_following`, `get_followers`): an entity told to follow the player,
or another entity, is a walker sent again and again to where its leader
now is. `WalkerState::head_for` does that without stopping it: one
walking keeps to the way it has while the next is looked for (over the
next frames, within the map's own budget, as any search), takes it from
where it then is, and keeps the old one if none is found (`missed`
counts those, and the follower sees it); one striding is turned straight
there; how far it had got is kept, so one held up is still found stuck.
A follower stands off from its leader by its own radius, its leader's,
and `distance` metres (0.25 at least) times its size, so the gap grows
with her and a hundred-metre giant never puts her feet down on who she
follows (she is sent to 0.85 of that, on her own side of her leader, and
stops at once, with no way looked for: `WalkerState::halt`, when her
leader comes inside it); it walks again when its leader is 1.35 times
that away, runs past `run_from` times it (with a fifth of slack back),
backs off when its leader is inside 0.6 of it, until it is 0.8 away
(`back_off`: one that grew where it stood, a leader that walked up to
it), and standing turns to
face its leader at 2.5 rad/s times its tempo (`WalkerState::face`). One
that arrives short (others stand in its way) stays as near as it got
until its leader has moved; one that lost its way looks again every 2 s,
the other way round (to where its leader stands, or beside it). One that
is a ragdoll, is hidden, has a body, has no ground under it yet, or
that a loading game still has to put back where it was
(`GameSaves::holds`), waits (one with no walker is given one, standing,
tried once a second where that fails). Cost: a distance and a few compares a frame
for each (64 at most), no allocation while nothing changes; a way is
asked for only when its leader has moved a fifth of what is left to walk
(0.5 m at least), at most every half second each, never while one of its
is still being looked for (for 3 s), and 16 a second over all by the
game's time, whatever the frame rate, in turn. A striding giant's way
costs nothing to ask for; a person's is a map search. Nothing
view-dependent; nothing while time stands still. Game saves keep who
follows whom (a `followers` section) and each follows again once it and
its leader are in. Left open: it does not match its leader's speed (it
stops where it stands off and starts again a third further, so behind a
walking player it stops and starts); it follows over the ground only (a
leader in the air, climbing or carried is followed to under where it is,
and one riding it is not known to be: riding is a later piece); it does
not go round what stops a striding giant, is not brought along when the
player travels fast (it walks the whole way), and is not kept from
standing between the player and a door; the budget is fixed, not a
setting; when all 64 places are taken, one whose entity is not in (gone,
or only not streamed in yet) makes room for a new one.
Hands (part 9; `anim::reach`, engine/anim/include/giant/anim/reach.h;
`HandState`, editor/src/hand_state.h; `offer_hand`, `pick_up`,
`put_down`, `withdraw_hand`, `get_hands`): a character reaches down, lays
a hand palm up on the ground, picks the player up and carries them before
its chest, with no clip of any of it. The reach is worked out from the
skeleton alone, over whatever its clips or its matcher give: the joints
are found by the usual rigs' names (`find_reach_joints`: Mixamo, Unreal,
Character Creator), `plan_reach` chooses how far the hips come down and
the trunk tips so the hand can lie at its goal (the bow first, to level,
then the crouch, to 0.72 of the legs: a Character Creator woman's arms
are short for her height, and at an 80 degree bow her shoulder stays an
arm's length over the ground), and `apply_reach` moves the
hips, bends each leg so its foot stays where it stood (two-bone solves
with a pole: knees forward, the hips let down further if the legs would
not reach), bends the arm (its elbow out and back), and turns the hand
palm up with its fingers the way asked, from its index and little
fingers' first joints (which way round they give the palm is told from
the rest pose). `AnimationState::set_reach` lays a goal over one
animated entity (one with nothing to play is animated for it, as a held
pose's is), applied on the pose workers after its clips; a goal that
changed is posed the next update whatever its size on screen. `HandState`
gives that goal each frame, before the animation's update: the place the
hand was offered, put into the character's own space as it stands and is
drawn now (a body's or a walker's pose, its size on top), so one that
walks, turns or grows keeps its hand there as far as its arm lets it;
moves between goals (the ground, before the chest, none) are eased over
`seconds` (1.2 times the root of its size unless told). After the
update the palm, a kinematic slab as long and wide as the hand as that
pose has it (made while the hand lies offered, lifts, holds and lowers,
never over the player: one laid where they stand is not solid until
they are clear of it or lifted onto it; made again when its size has
changed by 5%, whoever rides it put at the same place on the new one),
is moved there (`move_kinematic`: a fixed step behind what is drawn; the
physics now stops a body so sent once the step has got it there, so a
frame of two steps does not carry it as far again), and the player is
carried on it as anything carries the player
(`PhysicsWorld::carry_character`, `PlayState::carry_on`): taken at once
when they stand on it, else lifted onto it from within about its length,
up first and then over, at 8 m/s at most (half a second to three). Only
a palm 2.2 times the player's radius long and wide carries (about eight
times a person); a smaller hand stays offered and says why, one that
shrinks under them lets them go, and one carried by something else is
not taken. A hand is let go at once (the player released where they
are) when its character is hidden, goes, draws another file or is a
ragdoll, the game's time standing still or not; the hand holds nobody
once play stops or the player travels. One reaching is not sent walking
by `follow` meanwhile (it would back away from who it holds). Cost: for
each hand (16 at most) one plan (13 trials of a few sines) and one goal
a frame, and on a pose worker a reach of ten joints with up to six
passes over the skeleton's matrices; one body moved (made again some
twenty times a second only while she grows fast); no allocation while
nothing changes, and a hand that stands still asks for no new pose;
nothing view-dependent, so a headset's two eyes see one hand; no hand
moves while time stands still. Game saves keep each hand offered or
lifted, whether the player rode it, and whether it was about to take
them or to be taken back (a `hands` section; one put down half way is
saved as down, the player standing on it free; one whose character is
not in or not read yet is tried again four times a second for 20 s by
the clock, and a save made meanwhile keeps it; who is ridden is kept there too, see
Riding below), and the player rides the
palm again once it is made (until then they fall from where they were).
Left open: the palm is one slab (no fingers closing round who it holds,
no thumb; the rest of her arm is bodies of its own, see Limbs below); it trails the drawn hand by a step while she walks; a
hand laid where a wall or a slope is goes through it (only its goal's
height is given, nothing is felt on the way); she does not walk nearer
by herself when asked to reach too far (the error says how far she
reaches: a follower comes near enough only with `distance` about 0.3,
not the default 1; bringing her is for the commanding piece), nor look
at who she holds; an empty hand put down comes down solid on whoever is
under it; nothing else knows her palm for hers (a walker's ground ray
may meet it); only the player is picked up (not
people, bodies or ragdolls), one hand each; a rig without index and
little finger joints gets a level slab where its wrist is; kneeling
(lower and steadier than a deep bow) wants clips.
Limbs (part 10; `LimbState`, editor/src/limb_state.h; `set_limbs`,
`get_limbs`): while simulating, every visible skinned entity with no body
of its own (`body` none: a walker's, a follower's, the people's) whose
thickest bone capsule is `from_radius` metres or more as drawn (0.5: from
about three times a person's size) has a kinematic capsule for each of its
bone capsules (the ones fitted at import, which bullets meet on a
character) at least `least_radius` thick (0.1 m), sent each frame, after
the animation, to where the pose has the bone (`move_kinematic`: one speed
over the frame's steps, so what stands on it is carried evenly). Their ends
are drawn out to the joint the bone turns about and to the next bone's
joint, where the fitted ends stop within a radius and a half of them: a
fitted capsule stops a radius short of each, which left a groove at every
knee and ankle and an overhang above it. With that the player is kept out
of her, climbs her from the ankle up (the characters' climbing takes hold
of any body that is not dynamic and follows one that moves; it now also
takes hold of what stops it head first, the underside of a limb), stands
on her arm or shoulder and is carried as she walks, and stays on as she
grows; things that can move are pushed by her feet. Each body is named as
hers to the physics state (`PhysicsState::set_stand_in`): the `raycast`
command, the player's `standing_on` and `wall`, and bullets say her entity,
and flesh; what listens and what looks lets her limbs through (her voice
and her footfalls start inside them, and one grown looks out from among
its own). A body is turned on from how it lay by the least turn that lays
it along its bone (a shin hanging straight down is not spun about itself,
which threw a climber aside), and one sent twice its radius (4 m at
least) and three times what it moved the frame before further (she was put
elsewhere, her pose snapped) is put there at once, standing, not swept
through what lies between (`set_transform` takes back a move it was sent
on and had not begun). A body's shape cannot change, so one is made again,
where the old one is and then sent on like any other, when she has
grown or shrunk by a twentieth of the size it was made at, at most 24 a
frame, 16 of them made again (the rest keep following as they are a frame
longer: no hitch as she grows, and a third of the frame's makes are kept
for bodies she has none of yet; a hull's shape is made once a file, in its
joint's space, within a millisecond a frame (`k_hull_shapes_ms`; her
capsules stand in meanwhile), and scaled for each giant and size
(`PhysicsWorld::scaled`, next to nothing: about 0.25 ms a hull made
again would be 5-12 ms a frame as she grows); a giant scaled unevenly or
mirrored gets hers made as drawn), and `most` in all (512, at most
1024), the giants nearest the player (the camera when nobody plays) first
(`left_out` counts what got none); one further from there than `within`
metres (150) and 20 of her thickest radii has none (`too_far`: nobody is
there to meet them, and a far giant is posed only a few times a second).
While a giant's palm is solid that hand and its fingers get none (the palm
stands for them), and no forearm's end is drawn out to a hand's joint; a
ragdoll's bones have their own. Only an entity whose `body` is none gets
them (walkers and followers need that anyway): a mesh entity left at the
default `fixed` has no body at all and gets no limbs. Cost: nothing on the
GPU. With no giant the update returns at once until who is skinned, a held
pose, a size or a setting changes (`AnimationState::followed`, not every
pose: a town of people playing clips is walked once, a few lookups each,
the file's thickest capsule kept by file). A giant's bodies are a few dozen kinematic
hulls and capsules sent a frame (a hash lookup each in `move_kinematic`), awake
every step while she moves: each is tested in the physics' broad phase
against what lies in its box, which for a thigh 40 m long over a dense
town is many fixed bodies turned away one by one. That part is not
measured (no such town in a test yet; a layer of their own that is not
tested against fixed bodies is the answer if it shows). Nothing while not
simulating. Nothing view-dependent (a headset changes nothing). View
state: not saved (they follow from the scene, the poses and the sizes).
Her feet are not capsules: each foot (`find_reach_joints`) gets a convex
hull fitted at import to the skin its joint and its toes carry, and the
shin's below the ankle within a fifth of the foot's size round it (a
heel's underside is often the shin's twist joints'; a skirt's hem is not
taken) (`anim::fit_hull`: the farthest vertex along 128 directions, in the foot
joint's bind space), turned and scaled with the foot joint, standing for
the capsules of the foot and its toes. So her sole is flat, her toes are
solid to their tips (a capsule ran short of them and round over them) and
her instep is a slope the player stands on and climbs onto, not a curve
they slide off. One hull body a foot (up to 128 points: queries against it
cost more than a capsule's, not measured apart). Toes
that bend ride the foot's hull as it is.
Every other bone with a capsule gets a hull too (`anim::fit_bone_hull`, at
import: the skin it moves a quarter or more of, `k_bone_hull_share`, in its
bind space; `BoneHull::subtree` false: it stands for that joint alone), so
her shins, thighs, hips, chest, arms and head are solid as the skin is, a
climber's head meets her leg's skin and not a capsule a hand's width
inside it. A bone skinned whole as a box (its child's skin shares none of
it: `k_shared_weight`, a tenth, on a twentieth of the child's skin at most) is drawn out
to the joint of each child with flesh of its own, with the child's skin
round it, so no gap opens between two hulls. A twist or share joint (a
leaf with a capsule, as thick as a quarter to all of the bone it sits on,
sharing two fifths of its skin with it, turning within one and a half of
that bone's thickness of its capsule: a shin's lower twist, a knee's share
joint) has no hull of its own: its skin goes into that bone's hull
(`BoneHull::holds`, `anim::stands_for`; a sibling's hull only where the
parent has no capsule, a CC calf), so a shin is one shape with no
seam between rigid pieces for a climber's head to wedge in (the 100x knee
cap's edge stood out 2-3 m over the shin as she was posed). A head on its
neck (skinned whole to itself) keeps its own. Seats on her shoulder are
measured on the hulls (`RideState`).
Left open: hulls are rigid with their bone, so where skin bends round a
joint they stand out or fall short by up to ~4 cm at 1x (her walk, the
CC test character, measured by hand; no test); a jaw or a hand with no
finger capsules, weighted two fifths or more with its parent, would be
held by the parent's hull (rigs seen so far: none); a hull's thickness
for `least_radius` is its bone capsule's (a foot's, half its size); they
trail the drawn pose by a step;
a giant with a body of its own (`fixed`, `dynamic`) keeps that and gets no
limbs; a limb swung fast through the player pushes them out by the
physics' own recovery (no blow, no damage); the camera is not kept out of
her; nothing grips: the player holds on only by climbing input, and slides
off a shoulder that tips; walkers and people are not bodies, so her limbs
pass through them (footfalls are what her steps do); her limbs pass
through buildings, trees and the ground (kinematic bodies meet no fixed
ones), so one riding her is scraped off or pressed into what she walks
through, and the player or a crate caught between her foot and the ground
is pressed into it (a kinematic body cannot be stopped); a limb made, or
made again a twentieth bigger, where the player stands pushes them out by
the physics' recovery; a limb's tip moving faster than the characters' cap
(100 m/s: a fast clip on a hundred-metre giant) leaves a climber behind;
two giants' limbs pass through each other; she is partly solid for the few
frames her bodies take to be made; a bone a clip stretches keeps the
length it was made at; sight and sound are not stopped by any giant's
limbs, hers or another's; bodies are made one by one, not in one batch,
and made again rather than reshaped; a body does not turn about its own
bone (a shin's twist, a head's or a chest's turn as she turns on the spot:
who stands on her head is not turned with her); a giant swung by the wind
(`swing`) has her limbs where she would hang still.
Sounds by size (part 13; `AudioState::footfall`, `speak`, `size_rate`,
`voice_rate`; `FootfallState::shake`, `PlayState::shake`; `speak`,
`set_footfalls`'s `sound` and `shake`, `play_sound`'s `rate`). The mixer
plays a sound at a rate (`audio::Play::rate`, 0.125 to 4): each tap reads
between the sound's samples as it goes (an index, two reads and a blend a
sample), so slower is lower and longer by as much and no copy of the
sound is made; a rate of 1 reads the samples as before, the same numbers.
Faster than made nothing filters what is skipped (it can alias). A grown
character's footfall is played at her size to the power -0.2 (0.63 at ten
times, held at 0.4 from a hundred): the thud (`audio::synth_footfall`: a
tone falling from 170 Hz to 75 Hz with its octave, the sole's slap, the
ground giving at 250 to 900 Hz, grit; 0.35 s) is then at 30 Hz and over
with its octave and the ground's noise above it, within what ordinary
speakers play. Each footfall worked (`FootfallState::on_footfall`, taken
by `connect_sounds`, called once the footfalls are there) plays it from a
quarter of her size in metres (25 m at most) over where the foot landed (the ankle, so a
rise in the ground or her own print's rim does not muffle it), as loud at
1 m as 0.05 times the impulse of her weight landing to the power 0.4 (a
person's hard step 0.2, 5 at ten times, 50 at fifty, 130 at a hundred,
200 at most; the setting `force` does not change it) times the setting
`sound`, never over the sound's own level at the listener (times a
`sound` under 1; a step beside the player does not flat-top the mix, so
within that range, 130 m of a hundred-times giant, every step is as
loud and a `sound` over 1 only reaches further), late by its distance (a giant a kilometre off is
seen to step three seconds before she is heard), duller with it, with a
knock's echoes (16 rays within 300 m, about 33 casts: 132 in a frame at
the most, with `per_frame` 4), none from past 5 km or too quiet for its
distance (loudness over distance under 0.002). While playing it shakes
the view of a player standing on the ground (not one carried, riding
her, climbing, swimming or in the air): the camera rides up and down
3 mm for each time her size to the power 0.75 where the foot lands
(1.7 cm at ten times), a quarter of that at four of her sizes off, none
past 2 km, 6 cm at most, times `shake`, five times a second, coming in at
1.2 m/s (50 ms for all of it) and
falling to a third each 0.35 s (under a millimetre within a second and a
half); only its height moves, never where it looks, and it is the view's
alone: the player's body is not moved. Stopping or starting play, or
travel, ends it. It comes with the footfall seen, before its sound. A headset wants it off (`shake` 0): it moves the view with no move
of the head. `speak` plays a sound as an entity's voice: from 1.55 m
over its origin for each time its height's scale and its growth, at its
growth to the power -0.15 (0.71 at ten times, half from a hundred; or
the `rate` given), louder by its growth (1000 at most). Size here is how
much it has grown, as for footfalls: one only placed large in the scene
sounds as a person. Cost: a footfall is one play (a voice of the mixer's
64, at most 16 taps), its casts and a dozen small allocations on the game
thread. Not measured on a mainstream machine: neither the casts of four
footfalls in a frame nor the audio thread with every voice slowed. Left
open: a sound is slowed whole, so a voice's pace slows with its pitch (no
formants kept: a recorded line is best made for her size and played with
`rate`); the game picks what is said and when (nothing moans or speaks
by itself as she grows); the footfall is the same thud on any ground (no
surface in it, no splash in water beyond the water's own); people-sized
characters' steps make no sound (only what has grown puts feet down);
the shake is the view's alone (no rumble in loose bodies, no controller,
no command to give one, none without the audio: it is wired with the
sounds), goes by distance through the air (a wall
between does not count), is not kept by saves or settings files and is
not felt in the editor's own camera; a view shaken under a low ceiling
can pass it; a giant's own movement, breath and clothes are silent;
`speak` takes a ragdoll's or a swinging entity's place from where the
scene, its body or its walker has it, its mouth straight over that, and
the voice stays where it was made while a line plays (it gives no handle
to stop it by).

Riding and orders (part 11; `RideState`, editor/src/ride_state.h; `ride`,
`dismount`, `get_ride`; `OrderState`, editor/src/order_state.h; `order`,
`get_orders`). Riding: the player is set on her shoulder and carried
there. The seat is one more kinematic body, a level slab over the shoulder
joint (a little in toward her neck, its middle over the top of every bone
capsule that rises from below the joint to under it as the file has them
at rest: her upper arm's, her collar's and her chest's, which on a
Character Creator rig is one ball rising over the round of the shoulder;
her own upper arm's and collar's however they lie, never her neck's, her
head's or what hangs from them; 0.9 of her upper arm's length across), sent each frame after the animation to where the pose has the
joint and turned only as she turns on her feet, so who rides stands level
whatever her arm does; the player is carried on it as a palm carries them
(`PlayState::carry_on`) and it is named as hers like a limb. A shoulder
narrower than 2.2 of the player's radius seats nobody (about three times a
person and up), and one that shrinks under them lets go. Getting on is
from her hand (the hand holding them is brought by her shoulder first:
`HandState::hold` with `high`, then they are lifted across, up then over,
each leg eased and 8 m/s at its fastest however far it is) or from
wherever they stand on her (the nearer shoulder; a seat made under where
they stand takes them at once). Getting off: her
hand is raised by the shoulder empty and takes them from it
(`HandState::take_from_her`: a lifted hand taking from any distance), then
holds them before her chest as `pick_up` leaves them; or they are let go
where they stand, on her shoulder's limb. A hand lifted for a ride that
ends with it empty (the rider gone elsewhere, let go on her shoulder) is
taken back. The seat is made again as she grows (the rider put
where they stood on it by its new size) like a palm. A character with no
clip playing is not posed by the animation at all: the seat then stands
where the file's rest pose has the joint. Steering: while riding, the
player's own move keys walk her (`steer`): every 0.3 s she is sent on
(`WalkerState::head_for`) to the ground 6 m, or eight of her radii, ahead
along where the player looks and pushes, at a walk or (sprint) a run; let
go of, she is halted. Orders: a character is told `stay`, `come`, `go`,
`pick_up`, `ride` or `put_down` and works it through over the frames it
takes with what is there: it walks (`head_for`) toward 0.6 of its own
hand's reach from the player at the size it has (there within 0.69 of it;
never nearer than its own radius, theirs and half a metre; aimed short by
0.3 m a size, since a walker stops a quarter of a metre a size short of
where it is sent; its reach is worked out once an order,
`HandState::reach_of`, and kept as metres a scale; it is how near and
how far straight before it its wrist is laid. One nearer the player than
its hand can be laid by them, its wrist a hand's length and a little short
of them and no nearer its feet than that reach's near end, as one grown
beside them, backs off to past that; once there it stays until 0.9 of
that, so it does not step back and forth; one whose band, so measured,
is narrower than its stop is short fails at once: it cannot lay a hand by
the player), turns to face them, lays its hand by them and takes them (`pick_up`), sets
them on its shoulder (`ride`), or takes them off it into its hand and lays
the hand down (`put_down`, with `withdraw`). A hand that falls short has it
come 0.08 of its reach nearer (0.2 at the least) and try again; a player
who walks off while it reaches is come to again; eight tries, a minute and
twelve seconds by the root of its size not walking (its hand's moves take
that much longer), or three stops short of where it was sent with the
player standing still and out of reach, and the order fails with why.
What it was doing for a failed, dropped or replaced order is stopped (it
walks no further, a hand down for nobody is taken back; a hand on its way
to take them is kept when the new order is to pick up or ride). An order to pick up or
carry while another giant has the player is refused, and a new order that
cannot begin leaves the one it had. `follow` drops the order and has it follow as before;
`none` drops it. This closes what part 9 left open (she comes near enough
to reach by herself). A follower with an order not ended, or ridden, is
not sent walking by `follow` (`FollowerState::busy`: ridden, or with the
player standing anywhere on her, her leader is on her and she would back
away from them for ever), and an order that walks her has her before the
rider's keys (one that has ended, or only has her stay, does not: the keys
walk her on). Cost: nothing on the GPU.
The ride is one body moved a frame and one lookup of her file; steering
asks for a way every 0.3 s while a key is held; each order (16 at most)
is a distance a frame and a way asked for when the player has moved a
sixth of her reach, half a second apart at least; her reach is worked out
once an order from her file (its joints looked through by name, 24 small
solves; and once more as the order is given, to refuse one with no arm).
Steering casts one ray down every 0.3 s, and each follower asks once a
frame whether the player stands on her. While paused no order, lift or
steering moves on (the seat is still looked up and sent where it is).
Nothing is drawn by it and nothing depends on the view; steering reads
where the player looks, as their own walking does. Game saves keep who is ridden, on which shoulder and
whether steered (`ride`, in the `hands` section; one whose hand still
brings them is kept as that hand holding them; one whose character is
not in yet is waited for 20 s by the clock, the player falling until
then, as with a hand); orders are not saved, and a loaded game has none. Left open: the seat follows
the joint as posed, so a rider on a hundred-metre giant bobs metres with
her stride (a headset wants that eased); the rider's view is not turned
as she turns; who rides is lifted across by the engine, not handed over
by closing fingers, and from her foot to her shoulder if they stand
there (a lift that long passes through her own limbs, which may push them
off it: it is then given up, and they stand where they are); a save made
while they are lifted across may bring back her empty hand lifted;
steering asks for a new way every 0.3 s, which a slow search over the
map (a giant too narrow to stride) may not answer in time: untested; the
seat trails the drawn shoulder by a step; let go of, a steered giant
stops at once (no slowing stride); a shoulder too narrow for the order
`ride` is found only once she has picked them up; her hand taking them off
her shoulder moves them at up to its own cap (3 s a take), faster than
8 m/s on a hundred-metre giant; one seat a shoulder, none on her head or in a pocket; steering is
toward where the player looks, not a rein: she takes the map's way round
things, or strides straight; a hidden giant's walker lets her go, so one
hidden while ridden is back where the scene has her; `go` stops where
her walker stops (a quarter of a metre a size short); orders are given by
command (a game binds them to keys, a wheel or a whistle), nothing is
said or heard, and she does not refuse; only the player is picked up,
ridden and put down.
Left for later pieces: one growing while she only stands (no
walker) has no walker of her size; a giant between a person's width and
striding paths by a person's map (she can be sent where she does not fit,
and fails as stuck); striding takes no account of water, of slopes too
steep, of bodies that move or of walkers that are characters, walks
through fixed things narrower than the gaps between its rays (0.7 of its
radius) or wholly above its knee (a bridge), and stops rather than steps
round what is in its way; there is no slack at the width where striding
begins (one hovering there changes back and forth); no walker goes faster
than 100 m/s; while a character grows, and for half a second after, it is
not thrown faster over the ground than it was going (a blast then); a ragdoll (a
shot that drops her makes a ragdoll of the scene's size); cloth;
footprints and dents; sounds; people do not react; a swing's pivot and a
lamp's range on a grown entity; the editor's own answers about an entity
(`get_entity`, picking) give the scene's. A
shape's hair is grown at its entity's size, as before.

On a character (a mesh entity whose file has a skeleton) hair grows from
the skin: `hair.joint` names a joint (none named: the first with "head" in
its name), and the scalp is the original triangles the joint and the
joints under it move by half their weight or more, as they stand at rest
in model space (so y is up and sizes are true whatever way the file's bind
space or the joint's own axes turn, or a node above the skeleton scales),
about the joint's place, cut at `top`'s share of their height and sized by
the entity's largest scale. The groom is drawn at the joint as the body
is drawn (`HairState::place`, each frame before the draws are read: the
animation's pose once its copy shows, else the rest pose, under the
entity's drawn transform), turned as the joint has turned since rest. A
joint's own scale in a clip does not resize it, a mirrored entity turns
its hair the wrong way and a non-uniformly scaled one wears hair of its
largest scale. Hair answers its head a frame late (it steps after the
frame is drawn). While a groom is grown again for another joint the old
one stays on the joint it was grown round.
The body's 16 capsules nearest the joint at rest (`sim::HairCapsule`,
posed each frame) push the hair aside. Every entity's hair is drawn where
its entity is drawn: carried by the physics, a walker or a swing it goes
along (the same order as the scene frame). A mesh entity whose file has no
skeleton, or no such joint, grows none and `get_hair` says why
(`problem`: file not loaded, no skeleton, no such joint); it is looked up
again whenever the mesh library changes. Everything the joint's skin holds
above the cut grows hair, eyes and all: name a joint whose skin is the
scalp, or lower `top`.
In the editor the "+ Hair" button adds a head of hair (a sized ball), and
an entity's settings have "Wears hair" with its growth, look and motion,
a character's joint by name, and what the hair is doing (strands, growing,
moving, or why none grew); each change is a `set_entity`, so it undoes.
`tools/mcp_smoke.py` grows hair on a ball.

A file may bring its own hair: the glTF importer keeps line primitives as
curves (`ImportResult::curves`: a strip or loop is one curve, a list's
segments are joined end to start, or where they meet; where they stand at
rest in the file's space, a skinned mesh's own lines skinned to the rest
pose; none of no length; the first 262,144 and 16 million points), `MeshLibrary::Mesh::curves`
shares them, and an entity with `hair.from_file` wears them instead of
grown hair: `hair_strands` takes up to `strands` of them evenly, about the
joint's place at rest and by the entity's largest scale on a character
(the space the scalp is in), else in the entity's space by its scale, and
`geometry::groom_from_strands` makes the groom on the worker (`guides` and
`seed` choose the simulated ones; the growth settings are unused). A file
still needs triangles to be imported, and curves are root first as the
file orders them. Limits: mesh files without a skeleton grow no hair of
their own (they can wear their file's), and kits made from entities do not
carry hair.

Or hair wears a groom file (`hair.file`: an Alembic `.abc`, read by
`geometry::read_alembic_curves_file`), which wins over `from_file` and
grown hair on any entity that may wear hair. `HairState` reads a file on
its growing workers, never on the main thread (an 84 MB groom of 65,000
strands takes a few seconds from disk), once for all the hair that wears
it, and lets it go some 600 updates after the last hair stopped wearing
it (hair hidden and shown again, or put back by an undo, reads nothing
again), or at once when hair waits for room; its curves are freed on a
worker too, wherever the last of them is let go. The curves are kept in the file's own space: the file says neither
its units nor its axes, so each hair gives them (`file_scale`,
`file_axes`) and `hair_strands` turns and sizes the strands it picks on
the grow worker, which makes trying another setting a regrow and not
another reading. Until the file is read the hair is `reading`: nothing new
is grown or shown and what it had still shows. At most
`k_max_groom_files` (8) different files are held (those that could not be
read hold nothing and take no room); hair past them is `reading` too, and
`waiting`, until there is room. The curves then go the way a mesh file's
do: a groom is modelled round the head it is for, so on a character they
are taken as in its model space, about the joint the hair rides; on a
shape, in the entity's space. A file that cannot be read is the hair's
`problem`, and is tried again once the setting changes or nothing wears
it. A file changed on disk is read again only once its old reading has
been let go.

### Jiggle and soft parts

Soft parts lag behind the body and spring back (`editor/src/jiggle.h`): a
damped spring per part toward where the pose puts it, driven by how the
body's motion through the world speeds up and slows down (moving at a
steady speed, walking or running, it sits where the pose puts it; a start,
stop, turn or landing swings it), a giant's swinging slower by the square
root of her height, but only as far as her motion plays slower (a grown
one's clips play 1 / sqrt(size) as fast; one scaled but played at a
person's pace swings at it, or every step would throw her soft parts to
their reach and hold them there), and straying as far for her size;
growing, shrinking (the swing kept as it was for her size, within her
reach) and teleports (faster than 60 heights a second) shake nothing, nor
does a growth pulse's swell (the springs follow the pose without it; the
pulse's own kick swings them). A kick lands at the end of the time since
the character was last posed, so one standing still a while is not swung a
quarter second in one frame. Sub-steps are short enough for the spring to
stay stable at any size. Stress tests: random frame times (0, NaN,
seconds), sizes (0.0001 to 100,000), settings, jumps and kicks stay finite
and within reach; a stop swings as far and as long at 20 to 240 frames a
second and through a half-second hitch; a spring costs about 0.1
microseconds a frame (release, 10,000 of them 1.2 ms). A soft joint, by name
(`geometry::soft_joint_name`, by whole words: CC's breasts, a rig's glute
or belly joints; not "Breastplate" or "Button"), moves itself and what
hangs under it. Buttocks, belly and thighs have no joints on the usual
rigs, so the import makes them morphs instead (`geometry::add_soft_parts`):
three targets a part (x, y, z in bind space, the most in its middle and
fading smoothly to nothing at its edge), found from the hips, legs and arms
(`find_reach_joints`; the body's root is the joint all four hang from) and
the skin round them at rest, only on skin carried by that root below the
chest, or a thigh above its knee (not an arm, a hand hanging beside a
thigh, a soft joint's skin, the neck, head or hair). A rig with its own
glute or belly joints keeps those instead. Each frame the part's middle,
carried by its anchor joint (the one carrying most of its skin), springs,
and its offset taken back into bind space through the anchor's skin matrix
sets the three weights (not those `set_morphs` holds); the joints then bend
that skin as before. A character posed less often than 15 times a second
(small on screen) or held (a ragdoll) does not jiggle; one whose spring is
out is posed until it rests. Cost: a spring per part on the CPU (a few
dozen sub-steps a frame each), and on the GPU up to six more morph entries
for each vertex of those parts (where two overlap), in the skinning pass
that already applies morphs; a humanoid that had no morphs now runs that
pass's morph lookups. A mesh short of morph slots (2048) gets the parts that
fit, both sides of a pair or neither. Left open: a part's shape does not
change as it moves (a whole patch slides; no squash), skin carried by
other joints than the anchor turns its move with them (a little shear when
a hip is bent far), and clothes over those parts move with them only where
they are one mesh with the skin.

## Ballistics (W1a)

`sim::Ballistics` flies bullets through the physics world as point masses:
fixed steps of 1/240 s (the same flight at any frame rate), quadratic drag
(exact over a step for drag alone) then gravity, and one ray along each
step's chord. What a ray meets is a `world::Surface` (on `Material`: an
entity's, a kit piece's; the editor calls trees wood, characters flesh and
the ground's tiles dirt), and each surface has a resistance (joules a metre),
a ricochet angle and the share of speed a ricochet keeps (text-tunable,
`set_ballistics`). Under the ricochet angle it is mirrored off the surface;
otherwise its energy says how far it could go in (`reach = energy /
resistance`, at most 4 m), and a ray cast back at the same body's same part
(`RayFilter::body`, `part`: a Jolt shape filter on the compound's children)
from that far in finds the far side: found, it comes out there with the
energy left and meets what is next (another part of the same building is a
layer of its own, with its own surface); not found (it would end inside the
part, which a convex shape reports as a hit at once, or the terrain's height
field, which has no far side) it stops. A far side as near as the entry is
the entry seen from behind and does not count. A ray that starts inside
something (met at distance 0, or on a face it is leaving) never ricochets.
One step's ray goes through at most 8 surfaces, at most 4096 bullets fly and
a step() call casts about 16384 rays at most (fixed steps past that wait).
`target_of` names what each ray met as it happens (the entity and kit
piece), so hits applied after a piece is shot out still know what they
struck. Every meeting is a
`BulletHit` (speeds in and out, energy left there, the blow given), which
the editor turns into effects: dynamic bodies pushed by the momentum lost
(`PhysicsWorld::add_impulse`), and a breakable kit's piece worn
(`ScenePhysics::strike`: `blow_per_joule` of the energy, adding up to the
kit's strength, then shot out with what it held up; a frame's hits loosen
each placement once). `ScenePhysics::owner_of`
names the entity and kit piece behind a body and its part (`RayHit::part`).
Bullets fly with the simulation (after its step, so they meet the bodies
where they are now) and are cleared when it stops.

Characters (W1b) are met by their bones, not a body in the physics world:
at import `anim::fit_capsules` fits a capsule round the vertices each joint
moves most (in the joint's space: along the way to its children, or to its
vertices for an end joint; from the 2nd to the 98th percentile along it, as
thick as 70% of them lie from it). Each frame after the animation,
`editor::HitTargets` poses the capsules of every visible skinned entity
whose pose or placement changed (the animation's model matrices, or the rest
pose; `AnimationState::skinned` and `pose_serial` say what changed) into a
`sim::HitShapes`, a plain list beside the physics world (remaking Jolt
bodies every frame would cost far more). Bullets test it along each step
with an analytic ray-capsule test (the union of two balls and a cylinder:
in where it first enters one, out where it last leaves one) behind a
bounding sphere per character, and the nearer of it and the physics ray is
met. A character is one solid: its capsules overlap at the joints, so the
way out is where the ray leaves the last capsule it is still inside of (one
hit, named by the capsule it went in by). Only what changed is posed again
(nothing skinned changed: `HitTargets::update` returns at once), and an
animated entity is met in its pose once its copy is drawn (the rest pose
until then, as shown). Decor (`body` none) is not hit. Known limit:
`HitShapes::raycast` looks at every character's bounding sphere per ray (a
grid comes with crowds). Zones are named by rules on bone names
(`sim::HitZoneMap`, per file). Bullets meet the pose of the frame before
(the animation runs after the physics step).

## Gameplay rules (G1 part 1)

`gameplay` holds the rules of the game being built (FOLD, see
`docs/game-plan.md`): what items there are and what happens to them. It is
plain C++ data and functions with no GPU state, tested in ctest; the
engine decides how things move, render and get hit, `gameplay` what the
numbers are and what they mean.

- **Items** (`items.h`). An `ItemCatalog` holds every kind of item once
  (`ItemDef`: a stable id, a name, a kind, weight, base value, how many
  stack, whether it is worn, that is, has a condition from 0 to 1). It is
  loaded from text files (`"format": "giant-items"`), several into one
  catalog, all or nothing per file; an unknown field or a key given twice
  is an error, so a typo never passes as a default. Item indices follow the
  order of loading, so the game loads its files sorted by name; files and
  saves use ids. Numbers are written as the shortest decimal that reads back
  the same (0.73, not 0.7300000190734863), so files stay diffable. The game's files are `game/fold/data/*.items.json`
  and the tests load every one.
- **Inventories** (`inventory.h`). A backpack, a body, a crate or a stash
  is a list of stacks: an item, a count, a condition. Stackable items fill
  their stacks up to `max_stack`; worn items never stack, each keeps its own
  condition. Each stack has an id unique in its inventory and never reused
  (saves keep the next id too), so the UI and later rules can point at one
  stack. `set_condition` is the hook for repairs and wear. `remove`
  takes the worst condition first; `move` carries a stack's condition
  across. Weight is no hard limit, as in GAMMA: `burden` says whether the
  load is light, heavy or overloaded, and the player controller will slow
  down by it. Saved as text (`"format": "giant-inventory"`), items by id.

## Wind (E1 part 1)

`giant/core/wind.h` is the wind and how things move in it, shared by the
renderer, the editor and (later) the simulation. `world::ground_wind`
takes it from the weather: half the clouds' wind (the ground slows it),
gustiness 0.2 plus a fiftieth of the clouds' speed (a storm gusts at 0.8).
`WindClock` moves it on each frame (the editor's `WeatherState::wind`,
handed over as `FrameInput::wind`; without a weather, the default
weather's breeze): the gust pattern drifts at 0.8 of the wind and the sway
and flutter clocks run faster as it blows harder. Gusts are a sum of three
waves over a 64 m tile; the clocks wrap every 256 turns, and every
frequency used is a whole number of turns in that (rocking rates in
sixteenths), so nothing jumps when they wrap and floats keep their
precision for ever. The shader works camera-relative with the camera's
place modulo 64 m (`FrameConstants::wind_camera`); every phase is a whole
number of waves per 64 m, so the pattern at a place is the same from any
origin.

A thing sways when its material has `sway` or `flutter` (0 to 4 each,
`Material` in world and render). Its origin is its foot; `MeshEntry::top`
(the mesh's highest vertex) times its scale is its height. A point at
height fraction h moves along the wind by `height * h^2 * lean` (the lean
grows with the gusted speed and its square, rocks about itself at a rate
that falls with height, and is held to 0.3), a little across it, and drops
so it bends rather than stretches; `flutter` adds a small fast shake that
grows from the trunk outwards (leaves at the tips). The rates are on the
wind's own clocks, in real game seconds, whatever the day's clock speed: a
16 m tree rocks once in some 7 s in a breeze (grass and things under a
metre keep the quicker rate, 2 / sqrt(height) turns of the sway clock;
from 4 m it is 1.25 / sqrt(height), never under an eighth), and leaves shake two or
three times a second (1.25, 1.5 and 2 turns of the flutter clock; at 3
to 5 they buzzed on the made trees). `sway_offset` (C++) and
`wind_offset` (common.slang) are the same function, line for line;
`max_sway_offset`/`wind_reach` bound it. raster.slang moves each vertex as
it draws it and resolve.slang moves the three corners it finds the hit on
the same way, so the visibility buffer and shading agree; normals stay as
they rest (the bend is gentle). Culling (instances, clusters, the retest,
and the CPU's cut) grows each swaying instance's spheres by its reach.
Skinned meshes never sway (their `top` is 0).

Sway fades out over the last third of `RenderSettings::wind_distance`
(150 m), so the far field and the voxel world, which hold things at rest,
match what stands still out there, and cached shadow pages far off stay
valid. Near the camera, the renderer gathers swaying instances into 32 m
squares each frame (`sway_shadows`) and `ShadowPages::sway` marks the
pages under them on the levels whose texels are finer than the motion;
`plan` draws up to `wind_shadow_pages_per_frame` (32) of those again a
frame, longest drawn first, besides the usual budget, so the shadows sway
too, at a lower rate when many pages do. Known limits: that gathering
walks the frame's instances (a byte per material says which sway, so still
ones cost a load and a test); a kit's pieces each sway about their own
origin, so a tree should be one mesh with its foot at its origin.

## Cloth (E1 part 2)

`world::Shape::cloth` hangs a sheet from its entity's origin, in the
entity's x-y plane (`ClothSettings`: `width` across, `height` down, `pin`
top edge, top corners or left edge, `weight` per square metre,
`stiffness`); kit pieces and scatter items cannot be cloth, and the
entity's scale is unused. `giant/sim/cloth.h` moves it: a grid of points
about 0.15 m apart (3 to 32 a side, so at most 1024: the skinned meshes'
joint limit) joined by springs along the grid, across each square and over
two points (softer as `stiffness` falls), with position-based dynamics:
a Verlet step under gravity and the wind, then the springs' lengths put
back 6 times. Each sheet is simulated in its own space (wind and gravity
turned into it), so moving its entity moves it whole. The wind is
`wind_at` where it hangs (the gusts the trees show); it pushes each point
along its normal with the relative wind's normal part squared (a flat
plate), a little along its face, and in ripples that run away from what
holds it on the flutter clock, so a storm throws it far harder and faster
than a breeze and heavier cloth moves less. No point moves more than half
the grid's spacing a step; after the springs, tethers keep each free
point within 1.05 times its rest distance of the pins holding it (its
column's top, its row's pole, or both corners) and a last pass shortens
any spring over 1.1 times its length, so a 60 m/s storm stretches a 4 by
6 m sheet at most about 1.4 times between neighbours (blowing along its
face; about 1.1 face-on). A sheet whose numbers stop being finite is put
back at rest (`resets`).

Work is bounded (rule 9): the nearest `max_simulated` (32) sheets within
`distance` (60 m) of the camera move, at most `max_points` (8192) points
between them (the nearest always), in fixed 1/60 s steps, at most 4 a
frame; the rest hold their last pose. A sheet that has moved less than
0.02 mm a step for a second with no wind sleeps until wind, a push or its
entity moves it. 32 banners 1 by 2 m (112 points each) cost about 1 ms of
one core a frame; the editor spreads sheets over three workers.

The editor's `ClothState` follows the scene's changes before the scene
frame is built (as the animation does), makes each sheet its own skinned
mesh (`cloth_mesh`: the grid's points at rest, front and back faces, each
vertex weighted wholly to its point, so the joints are the points; at most
256, a few a frame) and, after the weather, steps the sheets and hands
the renderer the pose of each that moved: per point, a matrix from where
it rests to where it is, turned to its patch's frame (along the grid and
its normal). The renderer draws it as any skinned mesh: posed on the GPU,
culling spheres refit, shadows drawn again where it moved; it is never
left to the far field and the voxel world does not hold it. A cloth entity
draws nothing until its mesh is loaded; one given a new size (a drag in
the panel) keeps its old mesh, still, until the new one is loaded and
swapped in before the next cells are built, and a mesh the renderer
refuses is tried again only when its entity changes. `get_cloth` and
`push_cloth` follow the scene's latest edits first. `Cloths::push` (the `push_cloth`
command) gives every point near a place a change of speed, less towards
the edge; `Cloths::blast` throws the points away from a place, the blow's
impulse over the sheet's weight (at most 30 m/s): the `impact` command
does that (E1 part 3, below). Known limits: cloth passes through what it
hangs against (no collision yet), bullets pass through it untouched, and a
far sheet holds still rather than waving.

## Ropes and chains

`world::Shape::rope` is a line from its entity's origin to `end`
(`RopeSettings`: `end` in the entity's space, 0.05 to 100 m away;
`hold_end`, or that end hangs free; `slack`, its length against that
distance, 1 to 3; `thickness`; `look` rope or chain; `weight` kg a
metre). Saved with the entity (`rope`, only when set), a prefab field of
its own; kit pieces and scatter items cannot be ropes, and the entity's
scale is unused. What it looks like, not what it holds: it carries no
load and pushes nothing (`world::hangs` is true of cloth and
ropes: neither is a body, a walker's floor, a follower or grown).

`giant/sim/rope.h` moves it: points about 0.15 m apart (3 to 64; a longer
rope has longer pieces, not more), simulated in the entity's space as
cloth is. A Verlet step under gravity and the wind (`wind_at` where it
hangs; the push across the rope as on a cylinder its thickness across,
never more than the whole difference of speed in a step), no point moving
more than three pieces' length (so a short rope's blast is slower than the
30 m/s `Ropes::blast` gives at most); then the pieces' lengths put back 6
times; then no point left farther from a held end than the rope between
them is long, and passes along the rope and back from its held ends (as
an arm reaching for a point is solved; until none is over, at most 32
rounds), what is still left over at the first piece of an all but taut
rope shared among all its pieces. So no piece ends a step more than 1%
long, in a storm too (tested piece by piece): 4.8 m over a 4 m gap hangs
1.155 m deep (a catenary: 1.17), and a rope with no slack sags 0.11 m
over 4 m. The ground (`Ropes::Ground`: the editor gives the terrain's
height) is asked once a frame (on frames long enough for a step) for each
point of the lines that move, on the caller's thread; a point is never
left under the height it was given, gains no speed from being lifted
more than 5 mm (ground that rose, a ledge), loses half its slide along
the ground as it lands and again as the step ends, and holds still where
the slide is less than 0.6 of its weight's press (so what lies there does
not creep under the pull of what hangs). Where the ground will not let a
rope be as short as it is (a taut one over a mound) the ground wins and
its pieces stay stretched. A rope is made with a slight wave to one side,
so that what comes down on the ground spreads over it and does not fold
back along itself. Numbers that stop being finite put the line back at
rest (`resets`); wind, gravity or a step length that are not numbers are
taken as none or the default.

Work is bounded (rule 9): at most `max_simulated` (64) lines within
`distance` (80 m) of the camera move in a frame (measured from the
line's sphere, so a long rope's far end counts), at most `max_points`
(2048) points between them (the nearest always), in fixed 1/60 s steps,
at most 4 a frame. When more are awake in reach than that, the nearest
move every frame, up to half the budget, and the rest take turns at the
other half in order of distance (`unmoved` in `get_ropes`: how many had
no turn last step; a frame too short for a step is no turn): they move
slower, but all come to rest, and one
made or moved since it was last laid among its solids has the first
turn (half the turns at most, so ropes on moving things do not keep the
others out). The first in turn always moves, as the nearest does, so a
line longer than what is left of the points is not left out; a budget
of one line goes round them all. A waiting line is `pressed` or `tight`
only on the frames it moves. (Until this the lines past the budget held the pose they were
made in for as long as the camera stayed: 56 of 90 lines strung over
nine sheds stood through the roofs on a PC run.) Lines out of reach
hold their last pose. In calm air a line sleeps after a
second moving under 0.1 mm a step, or four seconds under 0.6 mm, or when
two looks running (97 and 61 steps apart, so no swing keeps time with
both) find no point 1 cm from where it lay (pieces pressing on each
other on rough ground never quite stop). Wind, a push, a blast or its
entity moving wakes it; so does the ground: each frame one sleeping line
in reach, each in its turn, has the ground under its points asked for
again, and wakes if it moved 1 cm (dug, raised, or only now loaded). 32
chains of 64 points in a storm over rough ground cost about 0.6 ms of
one core a frame (release); the editor steps lines on two workers.

The editor's `RopeState` is `ClothState` over again: it follows the
scene's changes before the scene frame is built, makes each line its own
skinned mesh whose joints are the line's points (`rope_mesh`; at most 4 a
frame and no more once 4096 vertices are made in it, at most 256 ropes,
with coarser levels for far ones) and hands the renderer the pose of
each that moved, so nothing new is drawn and shadows, culling and LOD
are the skinned meshes'. The mesh lies straight along x whichever way
`end` points (the pose turns it), so moving a rope's end about keeps its
mesh; a new length, thickness or look makes a new one (the old one
showing until it is loaded), a new weight does not. A rope is a six-sided
tube whose section turns along it (at most 512 rings), closed at its
ends; a chain is links of a ring of wire as wide as `thickness` (never
wider than the chain is long), every other one turned a quarter, at most
192 of them: a longer chain has longer links, not fatter ones. Each
vertex is carried by the two points it lies between. The pose carries a
frame along the rope by the shortest turn from point to point, and the
first point's frame is kept from step to step (`Line::bound`), so no
twist comes in and nothing spins however it swings or whichever way its
`end` was set. Picking follows the curve it hangs in at rest. `get_ropes`
and `push_ropes` follow the scene's latest edits first; `push_ropes` is
on the keys' allow-list; the `impact` command's blasts throw ropes as
they do cloth (`Ropes::blast`: the impulse over the line's weight).
Solids keep it out (`Ropes::set_solid`, `RopeSolid`: a box or a ball in
the world; `RopeState` gives it the scene's entities with `body` fixed
that are cubes or evenly scaled spheres, hidden ones too, following
edits and undo; a cube with `swing` on is left out, it does not stand
still). A point that would enter one stops at the face it came through
(found along its step, so a 4 cm wall is not jumped at 25 m/s, nor a
small ball) and slides along it, gripping as on the ground; lying on a
face it stays on that face, so it slides over the seam between boxes
set flush. So a rope drapes over a roof's edge, lies on a table and
falls when the table is taken away (lines a changed solid could touch
wake and gather their solids again; others are left asleep). Only its
points are kept out: between two (15 cm) it cuts a corner by that much.
A line minds the 48 solids nearest where it lies, of those its length
can reach, and each step only those near its points; at most 32,768
solids are kept (more are left out, with a warning in the log, and
given again once there is room). A fixed plane keeps ropes out too (the
slab half a metre thick physics gives it), and so does a kit placement:
each of its pieces that is a cube, a plane or an evenly scaled sphere,
placed as physics places it (`rope_solids`, a solid a piece:
`Ropes::set_solids` by the placement's id and the piece's index). An
edit to a kit is seen by a hash of its pieces' shapes and places each
frame (only while there are ropes) and gives every placement's solids
again (the same ones wake nothing; lines made running through one of
its pieces are judged anew where they lie, `Ropes::forget_threaded`:
piece 3 may be another wall now); a breakable kit's pieces that have
come loose are no longer among them (`RopeState::set_loose`: they are
movers, below), so a rope strung over a house comes down with its
roof. A solid put somewhere at once (a kit
given a taller roof, a hut put back whole when the play stops) does
not sweep a rope along: one it came to stand over is left under it.
Imported meshes keep no rope out: they have no collision of any kind
yet. Solids that move keep it out as well (`RopeMover`,
`Ropes::set_movers`, at most 1,024, a line minding the nearest 32 of
those near it; `movers` in `get_ropes`): the editor gives, each frame
(`RopeState::set_movers`), the cubes and evenly scaled spheres whose
body falls or swings, where physics and the swings have them, and the
breakable kits' loose pieces where they lie, those in a cell of the
ground plan (8 m) that a rope near the camera reaches (one wider than
a cell wherever it is). A mover is followed by its id from where it
was as the last step was taken, and a point is met along the way both
have come since, in the mover's own frame: a crate pushed into a rope
carries it before it however fast (up to 1.5 m a frame, told by its
middle; further is a leap, and it is taken as set down anew: what lay
on it where it was wakes), a rope lying on a crate rides on it (its
grip is on the crate, unless that would stretch the line), a ball
rolled at it does not pass through. One set down over a rope at once
puts it out by the nearest face with no speed. A sleeping line wakes
when a mover that has moved is at one of its points, or one it could
lie on is gone. Its length has the last word: a mover faster than the
line can get out of its way, or one that draws a line held at an end
tight across itself, would leave it stretched, so after up to 40
rounds of length and solids by turns (only for a line a mover put a
point of out that step) a piece left over a quarter too long is put
right and the line is in the mover by centimetres until it comes
free. Put by a mover through a solid that stands (a crate come down
on it over a floor) a point goes as far as the one that stands and
lies there, the crate on it: nothing pushes back on a mover. With
frames shorter than the ropes' step a fast mover is ahead of the rope
by up to a step's way until the step comes, and a line that waits its
turn over the budget is not swept by what passed it meanwhile.
Measured: a crate and a ball driven at 1 to 40 m/s through the middle
of a line between posts (slack 1.3 and 1.02) are never in it; a bar
spinning through a hanging rope at up to 60 rad/s is in it by less
than its own thickness. Stress (`GIANT_ROPE_SEED`; six yards by
default): 60 crates and balls of every size and turn thrown at up to
15 m/s through 12 hanging ropes and 12 strung lines for 23 s at 60,
144 and 20 frames a second: none broken, none over 2.4% longer than it
is at any frame and no piece over a quarter, all at rest out of every
mover when they stop and again when they are gone. Of 12,400 looks
that found a line within a centimetre of a mover (not counting the
rope by a held end that a mover is on, or was half a second before,
4,000 looks; nor a point of a line drawn all but straight through it
with no rope left to go round, 115 looks, the deepest 16 cm), 143 had
a point over 1 cm in it, 47 over 5 cm, none over 20 cm (the deepest
15), for a third of a second at the longest (most of them a strung line dragged by one
end's side while its slack is on the other); a frame of the 24 lines
among the 60 movers costs 0.4 ms. The pass that puts a line's length
right from its held end makes a long line as a whole no faster than
it was, its points free to hand their speed on to one another (it
moved the whole tail below a kink each step, and that was
speed to it: a rope over 5 m long hung against a ball thrashed at up
to 30 m/s for good; now it calms, and rests in a minute or two). The
rule comes in from 24 points and is whole from 32: a rope of up to
3.45 m leans in a storm and is thrown by a blast or a push as it was
before (its own test, with what was measured before as its bars;
longer ones are thrown and lean too, a little less). Stress: three towns of 49 kit houses turned and sized every way
with 62 lines over them, as roofs come loose, a kit changes and houses
move and go: in 21,000 looks (every half second, each line) no point
in a standing piece and no line over a whole roof in the room under
it; the same towns with no bodies fail half their looks. Seven
placements of a 4,096-piece kit cost 0.13 ms a frame to watch, 4 ms
when the kit is edited and under 1 ms a frame as one comes down. As a
rope is made or moved, a stretch that would be taken to run through a
box, while the straight way between free points either side of it
(those next to it first, then ones twice as far along the rope each
try) is clear of every solid, is turned about that straight way to its
other side (free points between them too; none of them held), where
every point and piece of it then lies free: a line strung over a roof,
its slack starting inside it, comes down onto it. (A stretch counts
as run through a box too when a piece of it lies across one no point is
in: into a house through a roof thinner than a piece is long. Where the
turned stretch never lies free, it is laid flatter onto the straight
way, down to along it. Slack made under the ground is first lifted onto
it.) A rope with a free end, as it is made hanging in the air with
about half a metre or more of it clear over a solid (dropped onto a
roof), is not through that either: from its last point clear above, the
rest is folded back up along itself, each piece its length, or, where
something is in the way of that (a ceiling), coiled a piece wide about
that point, and falls onto what is under it. (It used to hang straight
through for good: the 18 ropes left under their roofs in the second PC
run of the nine sheds. Of 2,800 dropped from 0.7 to 3 m over pitched
roofs, tables and balls, 2 to 30 cm thick, none runs through, has a
point in a solid at any step or ends under a roof, and all rest within
four minutes, most within one.) That is only for one being made: one
judged anew where it lies (moved far, what it ran through renumbered)
is not folded. One made in a solid or less than about 0.4 m over it (a
lamp's chain out of a ceiling) hangs through as before.

Only a rope's points are kept out of solids, so a piece between two
points that are both out of a box can run through the box's corner, or
right through a slab. Drawn that way the pull on its ends is into the
box's faces and nothing slides them round its edge: a rope hanging off
an eave and drawn up the roof stayed against the slab's lower end, one
drawn across a ridge against the end of the slab that stands over the
other, the piece between several times its length for good. So after
the points, each pass looks at the pieces left long (over 1.25 of their
length) that run through a box that stands with both ends out of it.
In by one face and out by the one across (through a slab): both ends
go the same way, toward the nearest of the faces between, until the
whole way through is clear of it. In by one face and out by the one
beside it (across a corner): the middle of its way through is pushed
out by the nearest face, and each end also goes along the face it is
on toward the edge between the two. Half a piece a pass at most, no
speed gained, and an end that would come into a solid by it, or through
one, stays. With that go three smaller rules: a point lying on a solid
beside a piece drawn long has no grip on it; one lying on a face, drawn
on, and a centimetre or less under the face beside it leaves by that
one; and a point whose way is refused goes back to where the step's
last pass left it clear, not to where the step began. (Before: of 180 ropes dragged a centimetre a
frame across ridges of 15 to 50 degrees and back, slabs 10 to 40 cm
thick, 30 to 39 rested with a piece over 1.5 of its length, up to 42
times. After, with the way round measured as below: none of 2,400 over
40 seeds, 1.24 at most.) A loose line's point left the
other side of a box from the one before it (its way round over the
nearest edge more than 1.25 of a piece, or the piece drawn long over a
corner) is drawn after that one the way it has to go, up its side, over
and down, its tail behind it, and until it is round the piece between
the two does not pull (`m_round`): the straight pull is into the wall,
and brought it level with the other each step. The climb is a piece and
a half a step at most; once round, its length brings it up to the other
at once, as fast as a rope's length ever does. An edge that another
solid stands against (the next panel of the wall) or that is under the
ground is no way round. Where there is none, or a point is pinned on a
box's very edge, a second (`k_cut_steps`) after it was left there the
far side is laid back along the near one and falls from there: the rope
slips through the wall once, rather than hang stretched through it for
good. (Of 3,000 loose ropes blasted at walls 10 to 60 cm thick 903
rested with a piece over 1.25 of its length, 12.6 times at most. Now, of
9,800 at walls, tilted ones, panels, corners, posts, rooms and stacks,
three, 1.49 at most, and no piece is over 1.5 for more than a second.
About 7% more a step for a loose rope by a wall. A rope whose hold
stands in a solid still rests stretched at the hold.) A piece
of a line held at both ends that runs through a box, across a corner or
right through, has its length measured the way it has to go instead of
straight: from the one point to the box's edge, over, and down to the
other (`Line::Round`, found as a step ends, for the next one's length
passes). The two are drawn together that way, as over a pulley, and the
line's weight on either side holds the other up. (Of 480 lines laid
slack over walls 2 to 50 cm thick, 361 were cut into, up to 1.9 m deep;
now none, and none rests with a piece over 1.25 of its length.) An edge
another solid stands against, or one the line is too short to go round
by, is no way. A piece with a long way to go (a wall set down across a
line at rest) is brought in by half a piece a step, `Round::goal`, and
so is one that has come round with metres of the line still in it; what
it is over its length is let to the passes that bound the line by its
ends. (All at once, the line was thrown at up to 118 m/s.) A line moved
while it stays where it lies takes its edges with it. Left with a piece
over 1.5 of its length for a second all the same, a line too short to
go round is left to the pushes alone until no piece of it is long.
(Over 6,750 random lines held over 15 kinds of walls, crates, roofs
and rooms, left alone, dragged, blown about or with the solids set
down on them, against before: 1,070 rested with a piece over 1.25 of
its length, now 180; 25 never slept, now 7; 220 had a point over
40 m/s, now 181, most of them spun with their holds.) A point's own way is
never let round a box's edge by any of this: a rule that did took a
taut line pulled down onto a ridge into the attic, in by each slab's
end and out by its underside, and the test of hollow houses is there
for that. Pieces are not kept out of balls, nor out of solids that
move. A
stretch of it found inside a box with free rope
on both sides that shares no face to be beyond runs through that box (a
rope through a wall, a chain through a crate): it stays threaded and
that box keeps it out no more, until it is moved again; a stretch that
only dips in (or an end dangling in) is put out by the face both sides
are beyond. That is for a rope made, or one whose holds are moved more
than 60 cm at once. One only moved a little (its entity nudged or
dragged) is not judged anew: where the move would put a point of it
into a solid, carry one through a solid (a roof thinner than the
nudge) or lay a piece across one, the whole line stays where it lay in
the world; its holds are walked to where they are held, half a piece a
step, and its length draws the rest after them, adding no speed to any
point until no piece is long (it does not sleep meanwhile). A solid
that moved with it (the deck it lies on) is not in its way: it rides
on that as it lay. It keeps running through what it ran through, until
it is carried out of it. (Judged anew, a line lying on a roof and
nudged three centimetres into it had its slack turned about and stood
three metres in the air; its holds moved at once, its length took the
line after them in one step through the roof, was refused, and left it
stretched for good; left to the speed of the correction, its first
pieces were thrown half a metre over the hold.) A rope fallen into a
room is so not strung over the roof again by a small move: by a change
to it (its slack, its end) or a move of more than 60 cm, which make it
anew. Over 43 seeds of 150 nudges of up to 30 cm with turns and a drag
down into the roof, at 60 and 144 frames a second and over a round
roof: no point in the roof or under it, none above the higher hold; a
dragged line of 53 points costs 0.05 ms a frame. Also held: a rope on
a deck moved with it at 2.3 m/s for ten seconds (1.6 cm from where it
lay), a hold nudged into a wall, a loose rope dragged up over an eave
and nudged a hundred times, one hung through a box with its tail on a
table, one dragged off a table (it hangs a metre under its holds two
seconds on, at 60 and at 15 steps a second). Known and not this
rule's: a line drawn across a ridge where two slabs' ends stand over
each other, or into the nook between a ball and a box, can catch there
and rest with one piece long (over 1.5 of its rest length in 4 runs of
129, 3.6 at most; after a move of a metre or more, laid anew, up to
3.5). A solid put over a rope later moves all of the rope inside
it out by one face. No step hands a point through a solid: one that
ends a step inside a solid it began outside, or whose straight way from
where the step began passes through one (pushed out of a slab into the
wall under it, pulled through a thin slab by its pieces), stays where
the step began (but for two seconds after a solid near it changed: what
a house set down on it covers goes out through the house's roof). In calm air a line nothing has stirred for ten seconds
tires (it loses more of its speed each step, most of it by a minute),
unless its points' mean height is still finding new lows (sliding off a
roof, the ground dug from under it: as fresh as when stirred); a minute
tired, it sleeps where it lies. `get_ropes` gives `solids` and
`touching`. Cost: 32 chains of 64 points among 2,000 boxes in a storm,
each minding 48, about 2.5 ms a frame on one core against 0.5 ms with
no boxes (release build). The roof stress test (`GIANT_ROPE_ROOFS`,
`GIANT_ROPE_SEED`) strings lines every which way over pitched roofs:
400 by default in a release build, up to 1,600 a set.
Characters keep it out too (`RopeCapsule`, `RopeBody`, `Ropes::set_bodies`,
given every frame: the editor gives each character's hit capsules as posed
this frame, of those within the ropes' reach of the camera, and the
player's own capsule as he walks; `get_ropes` tells `bodies` and
`pressed`). Each piece of a line (not only its points) is kept out of
each capsule near it, the push shared by its two ends; a body known by
its `id` is followed from where its capsules were a frame ago and
brought up in three stages through a step's passes, so a limb that moves
further in a step than it is thick carries the rope before it and does
not step past it (one that moved more than 1.5 m is taken as set down
anew; one with no `id` is new every time). As a step ends the slack a
line has is drawn to the limb from both sides, its length given back
from its held ends with each point put round the limb, and the limbs
once more, four times at most; then its length has its word piece by
piece (stretched by a tenth at most while a body is against it), and the
bodies the last one (six passes at most: out of one limb may be into the
next), unless the line is tight. A line held at both ends is tight when
the way from end to end, straight between all the bodies touch of it,
takes 97% of its length; any line is when its pieces add up to a quarter
over its length. It is judged where the bodies pushed the line to and at
the height they caught it: a line does not ride up a limb, and one that
sags deep is nearly straight from each end to its lowest place, so a
thick limb that catches it there has it tight at once (it is still kept
out of the limb for as long as its length allows). A tight line is
allowed through the body, since nothing stops a body (`Line::tight()`,
`tight` in `get_ropes`: a game may read it as a trip line run into);
one with slack left goes round it, and one with a free end always has
its tail to give. A limb pushes it through no wall: the solids have the
word after the bodies. A piece lying on the ground with a limb set down
on top of it is stood on, not ploughed along. A line against a body,
pushed or only resting on it, does not sleep; a sleeping one wakes when
a limb comes into it or goes by it. A line that stops moving (asleep,
out of reach, over the budget) is no longer said to be pressed or tight.
A line minds the first 96 capsules near it (the player's is given
first); the editor gives the characters within the ropes' reach of the
camera, 256 of them and 4,096 capsules at most. All lines
step on one clock, so frames too short for a step keep a body's way
until the step comes. The stress test (`GIANT_ROPE_SEED`; three woods by
default, 48 more run by hand) walks and sprints 24 people of 15
capsules, one in five four times the size, through 120 lines (half
hanging, half strung between posts) for 40 s, stops them five times,
then takes them away: no line broken or reset, all asleep after. While
they stand none is entered: of 240 stops with 2,399 points resting on
people the deepest was 0.09 of a limb's reach (its radius and half the
line's thickness), but for a thick line pinched between two limbs that
leave it no room (an arm by the trunk, the thighs), which is in both and
counted apart. While they move it is not exact. Most of what they meet
(five pieces in six) is strung lines they walk on through, pulled tight
and let through; the test checks each such call with a measure of its
own (the way round the limbs' skins takes nine tenths of the line) and
finds one in 280 called without that cause, a limb having thrown a few
points far that step. Of the looks that found a moving body in a line
that was neither tight nor pinched: at a walk one in seven is over a
tenth of the limb's reach in and one in 80 over half; at a sprint (over
4 m/s) two in seven and one in 36. Those are a foot swung into a line
lying on the ground, a limb closing on a piece another holds, and the
first pieces by a held end, which cannot move aside. Cost: 2 to 4 ms a
frame on one core for that crowd among 120 waking lines (release
build); nothing when no body is near a line. Only what has hit
capsules is a body: characters with a `body` shape and the player;
walkers and people without one are not yet.
Known limits: it holds nothing up (no joint between bodies yet: hang the
load as a swinging thing beside it) and stops no one who walks into it; of the scene it is kept out of
fixed cubes and evenly scaled spheres only (below), passing through
kits, meshes and things that fall or swing, and does not
slide down a slope; shots pass through it; the wind is sampled once for each line;
picking uses the rest curve, not where the wind or the ground has it; a
line that has never been near the camera shows its rest curve, which
ignores the ground; cluster building for a new mesh runs on the main
thread (a 192-link chain is about 6000 vertices); and a far line holds
still.

## Swinging things (E1 part 3)

Lanterns, signs, bells, lamps on chains: any cube, sphere, plane, mesh or
kit entity with `SwingSettings::on` hangs from a pivot `length` metres
straight above its origin and swings about it (`hinge` free, any way; or
`x`, only about its own x axis made level: a sign on two hooks), at most
`limit` degrees from hanging straight, weighing `weight` kg. Saved with
the entity (only when set); kit pieces and scatter items do not swing
(the kit entity swings whole).

`giant/sim/swing.h` moves them: each is a pendulum, its origin on a rod
from the pivot. Each fixed step (1/60 s, at most 4 a frame) gravity pulls
it, the wind where it hangs (`wind_at`, so the gusts the trees show)
pushes on its box as it is turned now (`size`: the area it shows the
relative wind, a box's drag, growing with the speed squared, never past
the wind's own speed in a step: a light thing in a storm stays stable),
its pivot slows it, then the rod puts it back (its length, the hinge's
plane, the limit) and its speed is what the rod let it do. So a storm
leans a lantern far over and throws it about in the gusts, a breeze barely
stirs it, and a sign swings only across its face. Shots (`knock`: the
bullet's momentum lost in it, over its weight, at most 20 m/s), pushes and
blasts (away from the blast, the impulse over its weight) change its
speed. Work is bounded (rule 9): the nearest `max_simulated` (512) within
`distance` (100 m) move; the rest hold their pose. One that moved under
0.02 mm a step for a second sleeps until the wind about it changes (by
0.05 m/s) or something knocks it, so steady wind costs nothing.

They have no meshes of their own: each is drawn turned about its pivot.
The editor's `SwingState` follows the scene's changes (as the cloth
does; the box is the entity's scale for primitives, its pieces' bounds
for a kit, its mesh's size once loaded), steps after the weather and
lists those whose pose moved more than 0.1 mm. `scene_frame` takes those
(and the physics' moved bodies) as `moved`: each cell keeps what each
entity drew (`Slot`: its instances in the cell), so only the moved
entities' instances are written again in place and the renderer is told
of that range alone (`CellRange::prev_version`, joined with the cell's
ground change in place that frame, if any; decals moved with them), and
the instance store uploads just that range at the cell's kept anchor; a
cell with anything else changed, or an entity drawing other than it did
(a piece's mesh not loaded), is rebuilt whole as before. The nearest four
times `max_simulated` are looked at a frame (sleepers waking), the rest
wait. Swinging entities' instances are marked
`render::Instance::moves`: the voxel world does not hold them (no brick
work as they move; they bounce no light, as skinned meshes, even far ones
holding still) and the far field never stands in for them. Their shadows move with them (the shadow
pages under moved instances are drawn again). While the physics poses an
entity (a dynamic body, simulating), its pose wins over the swing's.

Bodies moving are kept out of the voxel world the same way: a dynamic
entity whose body moved in one of the last 30 `update_poses` calls
(`ScenePhysics::moving`), and a breakable kit's loose piece likewise
(`PiecePose::moving`; rubble and kept damage lie still), are drawn with
`moves`; once still that long they are drawn again, into the voxel world
(once). So a piece drifting down a river, a crate bobbing, costs the voxel
world nothing for as long as it goes on moving, instead of its cell's
bricks being made again every frame.

`PhysicsState::on_hits` and `on_impact` (set by `connect_blows`) carry the
shots' hits and the `impact` command's blows out: a hit on a swinging
entity knocks it; a blow throws the swings and cloth in reach. The
commands `get_swing` and `push_swing` follow the scene's latest edits
first. Known limits: a swing does not collide with what it hangs by (the
wall behind a lantern), it does not spin about its rod, its physics body
(if any) stays where it hangs at rest, and what it hangs by is one rigid rod
(a chain that sags and swings link by link is a rope entity: Ropes and
chains, below).

## Water (water plan part W1a)

Lakes, rivers and the sea are scene data (`world::Water` in scene.h, the
queries in `world/water.h`), saved with the scene and in a world's
world.json, made and changed by `create_water` / `set_water` /
`remove_water` (undoable) and listed and asked by `get_water`. A lake is a
level inside its shore (an outline, even-odd inside), a river a strip down
its path (each point's width and level, taken along it, flowing from its
first point), the sea a level everywhere: what is under the water is the
ground's (water is there only where the ground lies under the level, so a
sea's shore is where the ground rises over it). Water never moves the
ground: the bed is carved with the terrain brushes. Where bodies overlap,
the highest surface counts; a hidden body is not there at all.
`water_at(x, z)` answers what is at a point (level, a river's flow and
width), bounding-box first.

Floating and swimming (W1b): the editor's PhysicsState hands the scene's
water to `PhysicsWorld::set_water` while simulating, whenever what the
physics uses differs (kind, shown, level, flow, shore, path: compared, as
its edits come from many places, microseconds for ordinary water; a new
colour wakes nothing). The physics keeps a copy cut into parts (a lake's shore, the sea,
each river stretch), each with the ground it covers and its highest
surface, filed in a grid of 128 m squares (the sea and huge parts looked at
everywhere): a body finds the few parts under it (each river's nearest
stretch, then the highest surface, as `water_at`: past a waterfall the
upper level is not there), and one over all water costs a compare. Before each fixed step every awake dynamic body whose
bounds dip under the surface at its centre gets Jolt's buoyancy impulse:
the water it displaces under a flat surface at 1000 kg a cubic metre (so a
body lighter than that floats with that share under, a heavier one sinks,
and one of the default mass, made at water's density, hangs where it is),
quadratic drag, and a river's flow as the water's speed (logs drift down
it). Bobbing settles: a share (3 a second when half under, less for a body
heavier than water) of its speed against the water is taken off before
the buoyancy; only what floats (or nearly) is drawn towards a river's
flow, a sunk body being left to the drag (a block stays on the bed, a
round boulder rolls a little in a fast river). Water does not reach a
room: a body all under it with something fixed over it before the
surface and something fixed under it, at most 6 m apart (a tunnel or a
basement under a lake is dry; open water under a pontoon, a pier or an
overhang is not: the terrain's bed is no floor, though a fixed rock or
wreck on the bed under a deck still reads as one). Setting water wakes the sleeping bodies where it was
and where it is (lowered or removed, what floated falls).

A character with `swim_depth` (1.3 m, at most three quarters of its
height) of water over its feet swims, until 0.3 m shallower: no gravity,
through the water at its input up to `swim_speed` (1.6 m/s) relative to a
river's flow, `velocity.y` up (to where it rests, feet `swim_depth` under
the surface, no higher) or down; with none it floats up at 0.6 m/s. Up and
down change at 15 m/s^2 plus water's drag (0.5 v^2), so a fall into deep
water stops within a few metres. At the surface (not diving), swimming
into an edge out of reach of walking up (over its step height above its
feet), up to 0.4 m over the surface and shallow enough there to stand, it
pulls itself out, as onto a ledge climbed; a higher bank is climbed
(climb input, the default) or not left by, and climbing down into water
deep enough lets go. Shallower than swimming it wades, slowed from 0.3 m
deep to half speed at `swim_depth`. The same room rule keeps a character
in a tunnel under a lake dry. In play Space (held) is up and C down, given
without taking over the rest of an input set by command. The surface is
flat until waves (W2/W4) move it.

Drawing the surface (W2a): the caller hands `FrameInput::water_vertices`
(world positions, a flow, a look index), `water_indices` (triangles) and
`water_looks` (`WaterLook`: the colour deep water shows, absorption a
metre per channel, turbidity, how wavy), with `water_seconds` for the
waves' clock; `RenderSettings::water` turns it off. `pack_water`
(src/water.h) makes them camera-relative (at most 2^18 vertices and
triangles, 256 looks): a triangle with a bad index or a vertex that is not
a number is dropped (`RenderStats::water_dropped`), one past the caps left
out (`water_overflow`), a look out of range takes the default. In the lit view
only (not the light alone), after shading (and screen reflections) and before post, the pass
(water.slang, timed "water", two post draws; one when only the camera's
water is drawn, W3) copies the light into a
texture of its own and draws the water's triangles over it, each pixel
tested against the scene's depth (no depth target): the normal is a sum
of 8 travelling waves made from the wind (`water_waves`: the longest
where a sea under that wind peaks, 2 to 200 m, steeper in a storm; each
phase folded at the camera in doubles, so the waves are the same at a
place wherever the camera is, and a wave shorter than a few pixels fades
out); what lies under it is seen through, bent by the waves (straight
where the bent pixel shows something above the water), dimmed by
Beer-Lambert over the distance the view travels in the water and
replaced, as that grows, by the look's colour lit by the sky and the sun;
the sky (its ambient light round the mirror direction) and the sun's
glint (GGX) are mirrored by Fresnel's law (n 1.33). With a sky, what is
mirrored is the sky view's table, which holds no clouds: under a cloud
deck it gives way, by the deck's cover, to a grey as bright as the
ambient table's light from overhead (which has the deck in it; by night
the 0.33 of it the clouds are drawn at), so overcast water is grey, not
the blue of the clear sky behind the clouds (`clouded_sky`, water.slang). Seen from below: W3.

Lit as the scene is (W2b): the pass reads shading's own extras (the same
`gpu::ResolveExtras` upload, shading_extras.slang shared with
resolve.slang). The mirror is what the screen shows along it (screen
reflections on: the ray screen_trace.slang shares with reflect.slang), else
a cone through the lit voxel world (voxel reflections and GI on; skipped
where the screen's is sure; both skipped under thick foam), else the sky's air along it (the flat
hemisphere without the sky). The sun's glint, the moon's at night (it is
the light then), is shadowed by the sun's pages and the clouds; the lamps
in the pixel's cluster add highlights widened by their size, shadowed as
shading's are. On wavy water foam shows where the bed comes near, soft
and broken into lumps of froth (`white_lumps`, carried down a river):
thinning out as it deepens (faint past about 0.4 m, in its biggest
lumps, none from 0.6 m), most at the very
edge. (A solid band's inner edge followed the depth's contour, which on
a bank steeper than the ground's triangles are wide zig-zagged with them
in white teeth.) It is lit by sun, sky and lamps (unshadowed). Then the air,
as shading puts it over the scene (aerial perspective, fog, clouds, what
falls, dust), over the water's own light; what is seen through it already
holds its own air, which is taken off before the water dims it, and the
screen's reflection is added over it as reflect.slang's is.

The editor draws its water (W2c, editor/src/water_meshes.h): each visible
body gets its own look (colour, absorption, turbidity, waves); a lake's
shore is cut into triangles at its level by ear clipping (a shore that
crosses itself is not drawn, counted in the stats panel and
`last_frame.water.broken_lakes`; the water commands refuse one,
`world::check_lake_shore`, but a scene saved with one still opens), a river is a strip down its path (each
point's width and level, widened at bends so each stretch keeps its
width, at most doubled; square ends, as physics' `water_at` has them: no
water past a river's first or last point, and past a point inside it the
stretch beyond has the water at its own width, the stretch before only
in the wedge outside a bend; where a river's end points lie
in a lake at its level, within 0.25 m (or, at its last end only, at a
sea's level within as much), the river's mouth (W4c,
`WaterMeshes::river_plume`): from its last point that runs (below a fall
into the water, the fall's foot: the fall is drawn as one) its current is
carried out into the still water as a plume, fastest down its middle and
slowing to nothing 6 widths out (20 to 300 m), running on straight past
the river's end to there (the recipe's rivers end a few metres into
their lakes) but never past the shore of the still water its end lies
in (stepped out half a width at a time, the last step halved down to
the shore, and the plume's reach cut to there so its current fades out
at the shore: past a small pool's wall it would lie as a sheet over the
land, or in the air), widening to 2.5 times from its banks at the mouth
(its sides, where its middle is in that water, drawn in to stay inside
it: the widest each side reaches that is in it, never narrower than the
river), its sides
slowing over 0.75 widths so they meet the still water with no seam; where
it flows in (its last end) the water churns white by its speed (0.15 a
metre a second, at most 0.35), from none at the mouth to the most half a
width out, gone 2 widths out; where a river leaves a lake its current is
drawn towards its mouth, with no churn; three corners across (side,
middle, side) at each end and every eighth of the reach between, at most
8 to a stretch, none past the reach; its corners carry the river's course
on (down it from the mouth's place, up it at a lake's outlet, whole turns
of the 512 m taken off and a piece cut where the course wraps, as the
river is; across, as wide as the river at the mouth however far the plume
has fanned, so the pattern's lanes fan with it), so the river's foam
thins out over the plume with its speed and does not end at a line
across the mouth; its corners take the look of the still water they lie
on (by its name, when the meshes are put together) and on a sea ride the
swell as the sea under them does (`WaterVertex::swell`; cut 2 m fine
along and across there, at most 64 rows a stretch and 16 columns, to
follow the waves as the sea's mesh does), so the plume is
lit as that water and shows no edge where its current has died away; its
sides are still and unwhitened 0.75 widths out (a fall's pool alone
boils right across); a river with a plume is cut again
when the still water its ends lie in changes, not for other water; a river wholly in a lake lies still), a sea is handed over as its level and look (the renderer
draws its rings, W5a). The pass draws over itself in order, so bodies go
lowest first (a
river by its highest point, so at a river's mouth the river shows over
the lake): where surfaces overlap the highest shows, as the physics has
it. Each body's triangles are kept and cut again only when its shape
changes (the scene's water compared each frame, as the physics' copy is;
a new colour, waves or lake level only puts the triangles together
again). Cutting a 4096-point shore takes a few to a few tens of
milliseconds (its corners that turn back filed in a grid, its edges
checked for crossing by a sweep along x, worst for a star whose every edge
spans its middle): a hitch while such a shore is reshaped, none in play.
The editor feeds the water in every view (the voxel world keeps it in
the debug views too, below); the water setting off skips the water pass
and takes the water out of the voxel world. The
waves' clock is the game's time (not a screenshot's; paused, it stands
still; it keeps up with physics stepped by a command). `set_render_settings` `water` turns it
off; `last_frame.water` counts triangles drawn, dropped and overflow.

Waterfalls throw up mist, spray and splash (W4d, `editor/src/water_falls.h`),
made by themselves from the scene's rivers: a fall is a run of a visible,
flowing river's stretches whose surface drops at least 0.35 m a metre,
1.5 m or more in all (a sheer fall, two points a hair apart, too), cut
down to its steepest part (the stretches round its steepest at least half
as steep), what lies on either side of that looked at again (steep rapids
below a sheer drop, or a cascade above a sheer lip, are falls of their
own), its
foot that part's last point. Off each foot, across its width and a little
downstream (a quarter of the drop out over its pool), the built-in `mist`
(born up to 0.45 of the drop high, rising
slowly, drifting on the current and the wind, puffs 0.6 plus 0.2 times
the root of drop times width the look's size, at most 10) and `spray`
(thrown up and out downstream at up to 0.3 of the falling water's speed,
ending on the lowest water two widths on) and `splash` (white water
churned up in billows hanging over its own pool all along its foot, out
to 0.4 of its half width plus a tenth of the drop, at up to a quarter of
the falling water's speed, the look's size 0.6 plus 0.08 times the root
of drop times width, at most 3: the drops alone left a big fall's foot a
thin flat strip; 3 a second a metre of its width times the root of its
drop, less on a trickle under 1 m/s, never more than keeps 10 billows over
each spot of its foot) are born; spray by the fall's power, drop times
flow times width: 0.6 a second for each, at most 600;
mist 0.12, at most 160, and never more than keeps 10 puffs over each spot
of its cloud's ground (so its puffs, and the overdraw of standing in
them, stay bounded however much power falls). Within 250 m of the camera
all of it; farther, fewer mist puffs and bigger (down to a tenth), no
spray or splash past 500 m, nothing past 2.5 km; the nearest first. A river
RiverBelow runs falls with the share of its flow coming down to the
fall's foot (`RiverBelow::flow_at`: above the window all of it), and its
centimetre step at the window's side is no fall.
Given to EffectsState within the waterfalls' own budgets (`add_burst`
`Share::water`, a sixteenth of the renderer's births, apart from the
weather's and the effects'), on the game clock (paused: none),
deterministic; the falls found again only when the drawn water changes
(`WaterMeshes::version`). `set_water_falls` (`on`, `amount`),
`get_water_falls` (the falls found, what they gave), `get_effects`
`emitting.water_falls` and the Effects panel.

Water parts round what stands in it (W4e: rocks, piers, posts, a boulder
just covered; `editor/src/water_rocks.h`, `world::obstacle_flow`). Found
by themselves each frame: the scene's shown fixed mesh, cube and sphere
entities and the scatter's items that never fall (a tree's box is its
crown), placed within 400 m of the camera, whose box meets a lake's or a
river's surface at its middle (as world::water_at has it, from the bodies'
parts kept apart, each river stretch its own box, found through a 64 m
grid), at least 0.2 m and at most 60 m wide there (its width the circle of
its box's shadow from above, turned as it is: an ellipsoid's for a mesh or
sphere, cut where the surface meets it), or whose top is under the surface
by no more than its width (covered). Nothing is worked out again but what
changed: an entity's transform and mesh are compared (kept by its place in
the list, by its id across a change of the list), a mesh loaded again
(MeshLibrary::version) redoes those with meshes, a scatter cell's kept until
it is placed again, all of them worked out within 1,024 things a frame
(entities first, then the nearest cells' points; the old ones standing
till then), and when the scene's bodies
change (compared only when the drawn water's version moves: the moving
water's window cut out of it is no change) only what lies near a body that
changed. Ranked again when anything changed or the camera has come 4 m, by
distance over radius (a big rock far off counts as near as a pebble close
by); the first 32 go to the renderer
(FrameInput::water_obstacles, uploaded after the waves: a count, a circle round all they reach (a pixel outside it reads none), then each,
camera-relative) and the first 128 to physics
(PhysicsWorld::set_water_obstacles).

The field is one function, CPU and GPU to the letter (water.cpp,
water.slang's obstacle_one), in the current's own frame (U its speed
there, R the radius): potential flow round a cylinder (the water never
through it, 2U at its sides), faded out from 4 to 6 R; Bernoulli's height
(U^2/2g piled at its nose, dips at its sides; none behind, where the wake
replaces the ideal flow's tail); from 0.15 m/s a wake (a deficit of 0.45
of U near it, back up against it, as wide as it and widening, faded over
three eddy spacings) and a Karman street: an eddy leaves each side in turn
every D / (St U) seconds (Strouhal 0.2), carried off at 0.8 U (spacing
8 R whatever the speed), its circulation 2 U D fading over 4 sheddings, a
Lamb-Oseen core 0.35 R widening as it goes, felt within one spacing along
of it (faded out there: the two each side of a point are summed, so none
jumps as it passes), the surface dipped in it as a whirlpool's
(0.69 (G / 2 pi r_c)^2 / g). The eddies' phase is the clock
times the shedding rate, worked out in double (world::obstacle_phase; the
renderer gets it, physics uses its own swell clock, the same seconds). A
covered rock parts the water less (half, to nothing at a depth of its
radius) and sheds nothing. The flow change is kept within 3 U, the height
within R and 1.5 m. Water whose surface is more than 1 m (and 0.15 m a
metre away) from its own level is other water (a pool under a fall, a
stretch above it) and is not parted (world::obstacle_water). Physics adds it to the water at a point (not the
sea's), so what floats or swims is carried round, caught behind, and what
drifts into a rock with no body of its own is pushed back out to its rim.
The renderer adds the flow to the vertex's (its waves carried along the
parted current, roughened at the fast sides), leans the surface by the
height's slope (finite differences a pixel apart), and froths: a ring
where it meets the water (still water too, where waves lap), piled at its
nose, trailing from its sides behind it, gathered in the eddies' cores, a
boil over a boulder just covered in fast water, broken up by white_lumps.
Pixels out of the box round it where it does anything (in the current's
frame) or on other water skip it at once, and its slope (two more
evaluations) is worked out only where it does something; the white
water's froth lumps are shared. Stress (Debug + sanitizers, null GPU):
11,000 rocks near a river cost 0.5 ms a frame on the main thread once
found. `set_water_rocks` (`on`),
`get_water_rocks` and the Water panel's "Flow round rocks".

Under the surface (W3): FrameInput::underwater names the water the
camera is over (the editor's camera_water: world::water_at at the camera,
off in a room under it, PhysicsWorld::water_reaches as the physics keeps
bodies dry there: something fixed overhead and a floor of its own within
6 m, the terrain's bed no floor, so under a pier is open water; skipped
while the camera is more than 2 m over every body's surface). Pixel by pixel, where the near plane is under its
level, the copy pass (ps_copy) dims what is seen by the water between
(Beer-Lambert, from the near plane to what is there, or to where the view
comes up through the surface) and adds the water's own light: single
scattering of its colour lit by the sun and the sky, the light dimmed by
the water above each point, so the view darkens with depth and is
lighter looking up; from above the deep water's own light is the same
model along the view bent into it, so in the sun it does not jump at the
surface (from above the sun on it is shadowed, from below not). So the screen splits where the near plane meets the
surface when the camera bobs at it, and nothing extra is drawn when no
part of the near plane is under (found on the CPU from its lowest corner:
then the copy is a plain copy, as before). The surface seen from below
lets the world above through Snell's window (the sky along the bent ray,
or what the screen shows that way if it lies above the water), and past
48.75 degrees mirrors the water under it (total internal reflection: its
own light, or what the screen shows along the mirror, a pool's floor,
through the water back), then the water between it and the camera. Caustics: the sun's ray to a
point on the bed came through the still surface at a point found by
refraction; the waves' curvature there spreads or focuses the light
(one over the determinant of how the bed point moves with the surface
point, the curvature taken three times for the finer ripples the eight
waves stand for, at most five times as bright; a crest gathers like a lens), the pattern
fading over 10 m of depth and with the waves too short for the pixel,
laid over the sun's share of the light from above (none under lamps with
the sun and the moon down) where the sun reaches (its shadows and the clouds'): from above on the bed seen through the surface, from below in
the copy pass. Approximations: the light already in the image keeps the
air shading put over it (a few metres of fog under water); the
in-scattered light is unshadowed; the caustics' place is pushed about by
two noises (3 m and 0.8 m) so the few waves do not gather the light into
a regular lattice; caustics also brighten what faces
away from the sun under water when shadows are off; no sun disc through
the window, nor its radiance gain; the sky seen dimmed under water
is exposed as drawn things are, a background's alpha set; what
lies above the window is looked up on screen as if far. `last_frame.water.underwater`
says when some of the view was under.

Running water (W4a): each vertex carries its flow (m/s), its rapids
(`WaterVertex::rapids`, 0 to 1) and its surface's slope (`slope_x`,
`slope_z`, rise a metre, at most 10, snorm16 on the GPU). The editor
gives each river stretch its own corners and its own rapids, from
how steeply its surface falls (none under 2 cm a metre, the most from
10 cm, a waterfall's two points at one place too); where a stretch's
neighbour is whiter, the white fades from the neighbour's to its own over
the point's width (4 m at least, half the stretch at most), cut across
there, so white water thins out instead of starting at a line (a waterfall
stays one quad, all its own); below each fall (stretches 0.35 steep or more dropping
1.5 m or more in all, as WaterFalls finds them: a recipe's fall is many
metre-long steps) its plunge pool churns white from its foot: all white as
far as its sheet is thrown and half its width on (2 m at least), thinning to
patches (0.45) over 1.5 times its drop (a width, 4 m at least), the patches
carried on down the river four times as far again, fewer and fewer, drawn
out in lines along the current (3 to 1, on level water: sloping rapids keep
their round lumps), over every stretch it reaches (a cut where each fade
turns; the whitest four pools at a point, so a small fall below a great one
never ends its trail), and out over the lake or sea a fall comes down into
(white right across the mouth's plume, gone by its end), and each point its
stretches' own slopes averaged, so the lighting leans smoothly where the
geometry folds (a waterfall's corners its own, the steepest: 10). Two
corners a cut, four cuts a stretch and three more for each pool on it (sixteen at most): the vertex cap (2^18) holds
8,192 stretches at worst (65,536 where none fades). The waves on running water are carried downstream as a
flow map's two phases would carry a texture: the wave sum taken where
the water was up to a second ago and a second ahead, from two starts
half of `k_water_flow_period` (2 s) apart, each faded out as it starts
again (the second shifted by a few metres so the two differ, both in one
loop over the waves), the blend's slopes and crests scaled back to one
sum's spread so it does not calm and pulse halfway, and coming in over
the first 0.1 m/s (slower, the two phases come together into still
water's waves, never seen starting again); the clock is folded on the CPU in double. Faster
water is rougher (taller, broader-glinting waves, up to 4 m/s, and
rapids more: running water ripples even with `waves` 0) and foams on its
crests from 2 m/s (at the water's edge its surface, mirror, glint and
shore foam, fades into the bed over the last 8 cm of depth across it, the
line lapping in and out over 6 s with waves, never on white water or a
steep face; a lake's or river's shore foam reaches 0.2 m deep, a sea's
0.6 m); rapids foam on most of their crests (white water),
the crests mixed with lumps of froth carried with the flow, drawn out
along it in streaks on fast water (up to 4 times as long as wide by 8 m/s:
a fall is mostly white with clear water running down between, not one
solid sheet; on a fall's face, past a 0.35 lean, the place runs on by the
height fallen downhill, two phases 32 m apart faded across each one's
wrap, the ground's pattern faded into it by how steep, its noise faded by
the face's own pixel width, the froth falling at 4 to 12 m/s, streaked: by the ground place alone a
face's whole height lay over a metre or two of it, its lumps grey smudges
as tall as the fall; between the froth whole rapids and steep faces are
aerated, pale and lit through, the bed hidden) (value noise
over the ground place, 1.6 and 0.8 m, from two starts half a period apart
as the waves are, scaled back to one's spread where they cross-fade;
`white_lumps`): the waves' few crests alone lie in a regular lattice of
dots.
A river's corners also know their own place (`WaterVertex::course_along`,
`course_across`: metres down its course, wrapped every 512 m, and across
from its left bank; in the look's spare bits, 13 for 8191ths of the 512 m
down it and 8 for quarters across, up to 63.5 m, the far side of a wider
river all lying at that; a lake's, the sea's and a sheet's have none; a
mouth's plume carries its river's on). Where the course wraps inside a stretch the mesh
cuts it, corners either side, so no triangle spans the wrap. water.slang
lays its foam and its standing waves out along it (`course_noise`: value
noise that wraps with the course), so they follow the river's bends where
a pattern stretched along the flow over the ground swung about wherever
the flow turned. The foam (`course_foam`) is carried down at the river's
speed from two starts half a turn of the 6 s surf clock apart, cross-faded
(down its own course a river's speed is one, so nothing shears in that
time; in the waves' 2 s a pattern moved less than its own length before
it faded, coming and going where it lay). Its place is first pushed about
by a slow noise (2.5 m along, 1.5 m across) and a finer one, then four
octaves of froth read there (lumps 2 m by 0.75 m and halves to an eighth),
the patches they gather in (16 m by 4 m) and the lace: thin lines where
the two coarsest octaves cross their middle. Long thin cells laid straight
down the course drew a hatched grid of blades, and what slides along its
own length is not seen to move; bent lumps a few times longer than wide
are seen drifting. From it: foam lines (the lace's top, in the patches,
about a hundredth of a river running 2 m/s or more, none under 0.5 m/s;
their edge never thinner than a pixel, and past a pixel 0.25 to 0.5 m wide
they fade into that share spread evenly; a fall's foam trail is drawn out
of the same lines) and white water off the faces, in mats (where the
patches rise over what the speed, from 2 to 6 m/s, the rapids and a
standing wave's crest leave clear; broken up inside by the froth and the
lace, never whole; a crest by itself drew a ladder of white bars across a
fast level river),
and standing waves (in rapids
and on water over 2.5 m/s, in patches 8 m by 2 m over half the river:
trains of waves that stay where they are, as long as the speed makes
them, 2 pi v^2 / g, 0.75 to 2 m, blended from the two lengths about that
which are powers of two of a metre, so each goes a whole number of times
into the course's wrap and the length never changes from pixel to pixel;
each a short arc (its crest bowed 0.7 of a length by two noises, standing
only where a third lets it: crests straight across at one spacing were a
ladder in the sky's reflection); their faces leaning the surface
up to 0.06 along the flow, in the normal alone: what is under the surface,
the bed's depth and the shore's edge go by the surface without them; their
crests draw the white water's mats to them; each length gone by a pixel a
quarter of it).
The ground by the water is wet (`RenderSettings::wet_shores`). The editor
keeps a shore map (`editor::WaterShore`, water_shore.h): 256 x 256 cells of
1 m round the camera, its corner on a 32 m grid so it moves seldom, each
cell the level of the water over it (lakes row by row from their shore's
crossings, `world::lake_row`, the same answer as `world::water_part_at`'s;
of a river's stretches the nearest as `water_at` takes it, the sea with its
swell's crest; of two waters the higher; a stream thinner than the cells
looked for round each cell's middle) or, up to 3 cells out, the mean level
of its neighbours a ring nearer the water with the ring's number in the
level's two lowest bits, or none (the sea is laid last, under all that is
left and over any water lower: laid as a body it gave every cell a level,
and no ring took a lake's level up its banks). It is built on the CPU from a copy of
the water near the camera, body after body, a ration of work a frame
(`k_work_a_frame`: one to three tenths of a millisecond; a lake's row
costs its outline's points once, a river's stretch its own few cells),
then the rings 64 rows a frame (a small map takes about 15 frames, 60
lakes of 400 points and 12 rivers of 1,500 about 100), when the
water, the swell's crest by a tenth of a metre or the camera's square
changes; a map begun is built to its end, then the next begun (water that
changes four times a second, a lake filling, would begin again for ever),
and the map in use is kept until the next is whole (dropped at once with
another scene). The renderer takes it as `FrameInput::water_shore`, writes
each new one into the one of two r32 textures not in use (three frames
apart at the least) and gives shading its place (`ResolveExtras::shore*`).
`shore_wet` (shading_extras.slang) reads the level and ring between the
four texels round a surface, those with water near: a film of water from
just under the level to 6 cm over it, damp fading out by 0.4 m over it,
and soaked under it (darker by its pores, its gloss left to the water over
it). From the second ring out the band thins to nothing by the third, and
what lies under the level there dries too, by a metre under it at the
most, so the reach ends on no line and the dry side of a dam is not a
bed; all of it fades out 88 to 104 m from the camera, whichever square
the map is on. The film goes where a wet decal's does (`wet_surface`):
porous ground, earth and sand, darkens, smooth ground glosses, metal
neither, so a bank or beach shows its wet band by what it is made of,
with nothing set by hand. The band over the water is the ground's and the
static world's: skin, hair and grass are wet only in the water.
A fall itself is a sheet (`WaterMeshes::fall_sheets`: every run of a
flowing river's stretches dropping 0.35 m a metre or more, 1.5 m or more in
all, is drawn as one, in place of its flat stretches): the water leaves
each lip level at 1.3 times the river's speed (1 to 8 m/s) and falls free,
thrown out in an arc clear of the rock; where the river's own surface is
higher than the arcs from every lip above (the arcs' upper hull, one pass),
it runs down that. Its rows follow the river's channel, centred on its path
and as wide as its banks there (round a bend under a fall too; straight on
past the river's end, out on the lake or sea it ends in). It lands where
its arc meets the river below, on its level there however that slopes; a
river that ends in the air ends its sheet straight down from its end, and
a sheet that lands past its run's foot starts the next run from where it
landed (stairs never overlap). A row across it at every path point it
passes, and through the air every 0.05 s of falling or a 48th of the fall
so far if that is longer (never on rock: a long chute costs its path's
points alone), drawn after the river's own stretches (over the pool it
lands on). `WaterFalls` takes its falls from the same sheets:
a foot (mist, spray, splash; the mist's cloud born evenly from three quarters of a
puff out past the fall's sides and back over its foot as far as its sheet was thrown, hiding it) where
the sheet lands at its end, and part way
down wherever it comes out of the air on to water running at 0.75 a metre
or less after 1.5 m or more of drop.
Each corner carries the seconds fallen, the metres across and the fall's
width (`WaterVertex::fall_*`: the look's spare bits hold the time in
256ths of a second, up to 512 s, and the place across in fifteenths of the
width, the rapids' float the width: the vertex stays 32 bytes). water.slang breaks the sheet up
as it falls: whole and glassy over the lip (0.12 s; the rock behind shows
through it: a sheet is 0.4 m of water at most, a quarter of that broken up), then
strands (0.35 m across) gathered in clumps (1.1 m), covering 0.3 of it at a
slow river's foot to 0.92 of a fast one's (6 m/s) in the air, 0.94 running
down rock (told by its slope: under 1.2 rock, over 2.4 air), its edges
drawn in raggedly (up to 0.3 of its width, 1.2 m; its slope at a row taken over 1.5 m of the sheet each way). The water pass blends a
sheet over what is drawn behind it by its cover (straight alpha; all other
water writes alpha 1, as without), from either side; a pixel no water
covers is left at once. The pattern is the water's own: its place across
and the moment it left the lip (the surf's clock less the time fallen,
cross-faded over the clock's last second at one pattern's spread), so
strands fall with the water and draw out as it speeds up; the cut's edge
is never finer than a pixel, and past where a pixel holds many strands
their share covers it evenly (no shimmer).
Still, slow water never foams but at the shore. A sloping surface is lit
as it leans (its slope added to the waves'; the bed seen through it
bent only by the waves, not by its lean), and the caustics under it
take its roughness (not its flow). Still level water draws as before.

The sea (W4b): surf. Where water shoals over a shelving bed (any water
with waves), waves run in to the shore in bands: their crests along the
depth's contours, one every 0.8 m of depth, each coming in as the depth
it is at falls, one every `k_water_surf_period` (6 s, its clock folded on
the CPU in double), drawn as they break into foam from 1.8 m of depth (a
fifth at 1.5 m, all of it from 0.3 m, broken up by the crests), as high as
the wind makes them (`water_surf`: a calm's 0.15 laps, 1 from 8 m/s). How
much the bed shelves comes from the depth's change between neighbouring
pixels over the pixel's width on the surface (whole from 1 cm a metre,
none over a level bed: a pool, a flat-bottomed pond; fading out from 50
cm a metre, none past a metre a metre: an edge, a body's or a rock's
side, not a beach). None on running water (fading out with its speed,
gone from 0.3 m/s: a river carries its waves down it, and the bands lit
the foot of each bank and a crater's sides every wave). The depth is the screen's: a floating body's or a
sunken rock's gently sloping top within 1.8 m of the surface gets surf
of its own. Only as much as the body's fetch lets waves grow
(`world::surf_share`, the look's `surf`): its open water's run, 4 x area
/ shore length for a lake (a round lake's width, twice a strip's), twice
a river's mean width, the sea's unlimited; none under 40 m, all of it
from 400 m, between as its square root (wave height grows so, JONSWAP).
A narrow lake (a river's basin filled, 13 m across) has none: its
depth's contours drew white lines down its bed.

The sea's swell (W5a). `world::sea_swell(wind)` gives four long sines:
three running with the wind, the longest about as long as the sea that
wind grows peaks (Pierson-Moskowitz, 40 to 250 m), one from far off
across them 1.4 times that, scaled so their significant height is the
grown sea's (0.3 m in a calm to 4 m in a gale), none steeper than k a
0.12. `world::SwellTrack` follows a changing wind without the waves
jumping (a sine's phase k x - w t moves far out and late on by metres of
wave with the smallest change of k): a set's lengths and directions are
held while the wind's stay within a tenth and 15 degrees, only their
heights following (easing, 10 s to come most of the way, so a sudden
wind steps nothing); past that a new set fades in over 20 s as the old one
fades out (eight waves while it does). A sea's height at a place is its
level plus the sum (`world::swell_at`, in double, with its slope) times
its `waves`; lakes and rivers stay flat. One set, two users. Physics
(`PhysicsWorld::set_swell(swell, seconds)` before each step, its clock
the given time less what is still to step, moved on by its own steps)
floats bodies on the risen surface and tilts the plane Jolt's buoyancy
takes by its slope, keeps floating bodies awake while they ride it (a
body sunk to the bed sleeps), wakes the water's sleepers each time the
swell has risen another quarter metre, and swimmers bob with it. The
renderer (`FrameInput::swell`) folds each wave's phase at the camera in
double (`water_swell`) and raises the vertices that ride it
(`WaterVertex::swell`, the seas' own) in the vertex shader, its slope
worked out again per pixel for the lighting. The renderer draws the seas
itself (`FrameInput::seas`: a level and a look each, at most 4): rings
round the camera made from the vertex id (no upload but the radii), fine
out to 2 km (each 1.03 times the last, 256 round: triangles about 3 % of
their distance across), then coarse to the horizon, about 113 thousand
triangles a sea; each wave fades out where the mesh cannot follow it
(under 6 triangles a wave, none under 3, and all of it from 1.5 to 2 km).
Physics keeps the whole swell everywhere, so a body far out bobs a little
against a sea drawn calmer there. The swell knows the bed
(`RenderSettings::water_shoaling`, on by default): the ground's heights
the GPU already holds as tiles for dense foliage (`GroundTileStore`,
`Renderer::set_foliage_heights`) are bound to the water pass too (a 48
byte block before the swell's in the water's data, `gpu::WaterBed`), the
editor feeding tiles out to `k_water_bed_reach` (192 m) round the camera
while a visible sea swells, with or without foliage. The sea's vertex
shader reads the ground under each corner (`shoaling` in water.slang):
the swell's height fades to nothing over the last `k_shoal_depth` (2.5 m,
times the sea's `waves`) of water and on dry ground, rising a little
(`k_shoal_rise`) just before, and fades back to the open sea's by the
reach's edge and where no tile is held; the pixel's lean takes the same
factor. `RenderStats::water_bed` says the bed was read. Physics does not
shoal yet: a body afloat in the last metres off a beach bobs against a
sea drawn flat.

Breakers (`RenderSettings::water_breakers`, on by default; `breaking` in
water.slang). Where the bed shelves the surf's waves (one every
`k_surf_period`, `k_surf_spacing` of depth apart, crests along the
depth's contours) are made of the sea's own corners, from the same
ground heights (one look a corner for the shoaling and this; the bed's
rise gives the way to the shore). A wave starts to rise at twice the
breaking depth (1.5 m times the sea's waves, surf and the wind's surf),
to 0.7 of that depth at breaking and never more than 0.14 of its length;
its crest, a bell that narrows from 0.22 to 0.09 of a wave, is pushed on
toward the shore by up to 1.107 of its width, which stands its front
upright (a height alone cannot, and the push gathers the corners where
the face is steep). A crest is never narrower than 2.2 of the sea's
triangles there, so waves far off are rounder and fade out. Between 1.1
and 0.55 breaking depths the lip is thrown: the seas' rings are drawn
once more (`WaterPush::sea_on` 2, `RenderStats::water_lips`), the corners
up to a quarter wave ahead of each such crest laid along a sheet that
leaves the crest level and falls to the water 1.6 wave heights ahead of
it, all other corners left out (off the screen, their pixels dropped);
the sheet is glassy at the crest, torn and white toward its edge, seen
from both sides, and only drawn where a few rows of triangles lie along
it (to about 40 m on a 1 in 20 beach). After that the crest falls to a
bore 0.79 of the depth high, and after each crest reaches the water's
edge a film runs up the beach to 0.35 of a breaking wave's height and
back (the swash: corners over ground lower than its top ride 2 to 7 cm
over the ground). The pixel shader takes the wave's slope, its phase
and its depth from the corners, so the foam lies where the shape is:
none on the face before breaking, a cap along the crest as the lip
starts out, the bore white from its foot over its crest with foam
thinning out behind, patches left lying in the shallows; past the bed's
reach the surf is the bands of foam by the pixel's own bed depth, as
before. Physics knows none of it: a swimmer is not carried by a breaker.
The bed's slope under a breaker is taken over a 6 m span (`bed_shelf`), so
a crest does not kink at each terrain cell. A lip's left-out corners clip
their triangles (`SV_ClipDistance`), the lip rides the swell with the wave,
is hidden from the sea side and under water, is drawn only on the rings
within 136 m, and is glass from its root with a torn white edge lit by the
sun from either side. The surf's foam is the river's froth (`course_foam`)
standing still.
The beach under the swash is wet sand: the editor builds the shore map
with the sea standing its swash's run (`render::water_swash`, rounded to
a tenth) over its still level instead of its swell's crest (which dies
away there; with the shoaling on and no breakers, the still level), and
gives the renderer that still level and the run
(`WaterShoreInput::sea_level`, `swash`; `ResolveExtras::shore_sea`,
`shore_swash`): `shore_wet` films the ground from the still level up to
the run, fading out over its upper part, so the sand the sheet comes
over mirrors the sky between two waves and is damp and dark above. The water pass has no depth, so the
rings are drawn far to near (a nearer crest hides the sea behind it),
after the water lower than the seas and before the rest
(`FrameInput::water_indices_under_seas`). A surface is shaded as seen from
below only when the eye is under it as it lies there (a crest seen from a
trough is seen from above). Under water, the line where the near plane
meets the surface follows the swell per pixel (the camera's water rides
it, `Underwater::swell`; the near plane's test takes the highest crest),
and the depth the water's glow and the caustics take is the risen
surface's. The editor's water clock is the game's: paused, the sea stands
still with what floats on it; a sea's `waves` reaches physics as soon as
it is edited. Wakes and rings round floating bodies wait
for the effects part.

Where a lip lands the surf throws up spray (`editor::WaterSurf`): each frame
a few places round the camera (9,600 a second, within 60 m, evenly)
are tried against the same numbers the shader draws the breakers from
(`render::water_breakers`); one over the band of depths a lip lands in
(0.55 to 0.85 of the breaking depth), on a bed that shelves 0.02 to 0.5,
where the sea's mesh is fine enough for the shader to throw a lip,
with a crest on it now, gives a burst of the built-in `splash` or `spray`
thrown up and toward the shore, within the water's share of the particles.
It does not follow the crests' wavering (a noise the shader alone has).

The chop (`RenderSettings::water_chop`, on by default). Under the swell's
few long waves the wind raises thousands of shorter ones, made as oceans
are in films and games (Tessendorf's method): `world::Chop` samples a
fully grown sea's spectrum (Pierson-Moskowitz, spread about the wind) on
three grids of wave numbers, three squares of 128 samples that repeat over
97, 17 and 3.1 m, each holding its own band of wave lengths from 26 m (the
swell draws what is longer) down to 10 cm. Each wave turns at deep water's
speed for its length and moves the water toward its crest, so crests pinch
and troughs flatten; an inverse Fourier transform (two a cascade) gives
each square's heights and moves, and central differences their slopes and
how far the moves draw the surface together. Where a cascade's surface
is drawn to under a share of its still area that rises with the wind
(0.72 in a calm, 0.86 from 20 m/s) its waves break and lay foam, which stays
in the field where it was laid and fades over about five seconds: a breeze
leaves the sea dark, a fresh wind whitens about a hundredth of it and a
gale about a fifteenth, in patches that trail off behind the crests that
made them. The wind eases in over 8 seconds; a wave's
phase only ever moves by its own speed, so nothing jumps. The editor
begins it on two worker threads when the waves' clock moves and waits for
it when the frame is recorded (about 2.5 ms of work a frame, on one slow
core, off the frame's thread); the same clock again, a calm, or no visible
sea with waves makes nothing. The fields go to the renderer in
`FrameInput::water_chop` and are written, with their smaller levels, into
three sets of textures in turn (2.1 MB a frame, in the frame's uploads).
In `water.slang` the sea's corners move by them where the mesh's triangles
can follow a cascade's waves (`chop_move`); shading takes their slopes at
the place the water came from (`chop_at`, the level by the pixel's
footprint), draws the fields' foam through the rivers' foam pattern
(whole where it was just laid, torn to lace as it fades; its plain share
where a pixel outgrows the pattern), lets the sun glow through peaks
leaning to the eye, and smears the
mirrored view by the slopes the pixel cannot show (each cascade's own
steepness, by the level read). The chop dies away over shallows with the swell.
Water that is no wind sea (lakes, ponds, rivers, a sea's shallows) takes
its ripples from the same source (`RenderSettings::water_ripples`):
`world::chop_ripples` makes the two finer cascades once, under two winds
at right angles so they run no one way; the renderer keeps their slopes
in two textures written once, and `water.slang`'s `ripple_slope` slides
them over still water (a tile every turn of the surf's clock, each field
twice, crossing) and carries them down running water from two starts
cross-faded, scaled by the water's own waves and speed.
The foam the chop lays and the breakers' froth are drawn through one
pattern, a square of a froth's cells (`renderer.cpp`'s `foam_pattern`:
the distances to the nearest two of points scattered one to a grid cell,
wrapped, giving a lace along the cells' walls, a body shaded by finer
cells and a coarser lace; made once and written to a texture with its
smaller levels the first frame water is drawn, 4 m a tile, read at two
sizes with the larger turned). Over the thin half of a patch's edge only
the lace shows, then the cells fill in toward its core; a breaker's froth
is the same cells. A spilling lip's spray is the built-in effect
`surf_spray`, a veil of fine puffs gone in a second, with drops.
Physics floats bodies on the swell alone, and the camera's waterline does
not follow the chop: both are known gaps. Not timed on a GPU yet.

Water in the voxel world (W5b). Lakes and rivers become voxels: the
renderer hands the frame's water triangles to the voxel scene
(`VoxelScene::set_water`; with the water setting off it hands none, so the
setting compares the whole picture with and without water). The scene
groups them by look into bodies (a colour and its triangles, the seas'
own vertices left out), each filed in 64 m squares (pieces: the triangles
whose ground plan meets the square, and their box within it). Whether
anything changed is `FrameInput::water_version` (the editor's WaterMeshes
counts its changes; 0: a hash of the whole, every frame, about 20 ns a
vertex); then each body's own hash says which did, and only those are
filed again (row by row, the squares under each triangle's span: a few
milliseconds on the main thread for a 4096-point lake a kilometre or two
across, while it is edited) and built again: the bricks under their old
pieces cleared, those under their new pieces built, so a brick is marked
only where water is. Building a brick adds the water's triangles over it
after its instances, gathered once from the pieces over it (the bodies as
they were then are kept by the build, so an edit elsewhere never restarts
it), a few dozen between looks at the clock (a lake of thousands of
slivers is built over frames, never in one). A brick waiting for room in the pool
comes back when there is room if water is over it, as if an instance were.

A water voxel is marked by its normal bytes both zero (`pack_water_voxel`,
`water_voxel`; an ordinary normal that would pack so is written as 255,
255, the same straight down) and reads as facing up. In a brick, water
gives way to a stand-in; it shows over the ground or anything else in the
same voxel where it covers at least half of the voxel's plan
(`voxel::k_water_share`, its clipped area), so a shore shows water and a
5 m river in a 16 m voxel of its valley shows the valley; where nothing
else is, any water covering part of it shows. Light cones and reflections that meet water from
above see it as a mirror: its diffuse light times (1 - Fresnel) plus the
sky mirrored at that angle times Fresnel (n 1.33); from below, its diffuse
light only. Water voxels block the sun and sky like anything else, so beds
and what is under water are darker in the bounce light (the water takes
the light, roughly). The water pass's own reflections pass through water
voxels (`k_no_water`: a sloping river's upstream would mirror itself). The
far field does not draw water voxels (they are not stand-ins): the water
pass draws every body at every distance.

The seas are not voxels (they reach the horizon): `Frame::sea_level` is
the highest sea's level (none, or the water setting off: -1e30). A cone or
reflection ray that crosses down through it before hitting anything stops
there and sees the same mirror over deep water's colour (WaterLook's
default: the seas' own looks are not in the frame); one from under it that
crosses up sees the water's glow, dimmed (the seabed's bounce light is not
the open sky's). The water pass's reflections ignore the sea plane (they
start on a surface riding the swell about it). Waves and the swell are not
in the voxels (they are flat at the body's level), and dry ground below
the sea's level is under the sea plane, as the sea is drawn there too.

Weather on the water (W5c). Rain rings the water where the sky is open
over it (the cover map's shelter, as for falling rain: without the cover
map, as without the voxel world, rain rings water under a roof too; none with
`precipitation` off or without the sky's weather): three layers of cells
0.5, 0.4 and 0.32 m across on the ground's wrapped place, each with a drop
a second landing by chance (`Sky::rain` times 0.85) at a hashed place and
moment, its ring spreading to 0.3 of the cell in 0.6 s as it fades (crests
3 cm apart, 1.2 mm high), faded out before the cell's edge. Nothing is
kept from frame to frame: the drops are hashed by their second within the
weather's 64 s clock on the water (`WaterPush::rain`, `rain_clock`).
Rings are drawn where a pixel has four to a ring's wavelength (as the
waves: near by, looking down); past that, and on water running faster than
half a metre a second (the rings would ride its flow), the rain roughens
the glint instead.

A strong wind's crests foam: whitecaps over the share of open water
Monahan and O'Muircheartaigh's fit gives (`water_whitecaps`: 3.84e-6
U^3.41, about 1 % at 10 m/s, 10 % at 20 m/s, at most 0.3, none under
3 m/s). Crests are 0.5 plus the mean of the waves' sines, spread normally
(a quarter with every wave drawn), so the foam is on those above 0.5 plus
the spread times the share's normal deviate (`water_whitecap_z`); past
0.97 (crests are clamped at 1) the line stays and the foam thins to the
share. Where the waves are too fine to draw (far out) the foam is the
share spread evenly (the crests' line used only once nearly every wave is
drawn). A noise drifting with the wind breaks it up (thin foam keeps its
share, solid foam loses about a tenth), each octave smoothed as the pixel
outgrows it. The waves
themselves already grow with the wind (W2a), the surf with it (W4b) and
the sea's swell (W5a). Snow falls into the water and is gone; ice waits
for a later part.

Sound and splashes (W5d, W5e) and wetting (W5f) follow below; the water
gate (W6, `tools/water_gate.py`) flies the N3 valley with a lake, a river
past the town and a coast, over and under the water, and holds the water
to 1.5 ms of GPU time.

## Particles (effects plan FX1a)

Smoke, sparks, spray and the like are particles (`render/src/particles.h`):
born on the CPU from `FrameInput::particle_bursts`, each written once into
a ring of `k_max_particles` (262,144) 64-byte records on the GPU, made at
init, and never simulated after. A particle's place at any age is a closed
form of how it was born: it takes the speed of the air it was born in (the
wind times its style's `wind`) at its style's `drag` per second while
gravity and buoyancy pull on it, so x(t) = x0 + air t + (v0 - air) E1 +
lift E2 with E1 = (1 - e^-kt)/k and E2 = (t - E1)/k (plain ballistics with
no drag; series to the 7th power where kt is under a half, so a little
drag over a long life loses no digits). The same age is always the same place:
nothing is kept from frame to frame, so particles cannot drift or flicker
without the history AGENTS.md rule 2 forbids. A burst given a `ground`
height has each particle's landing age found at birth (its height has one
top or bottom at most, so Newton within a bracket on one side of it); it
stops there. Births cost the CPU about 0.05 microseconds a particle and
that search about 0.3 more (measured on the build machine), so a frame is
capped at `k_max_particles_born` (16,384) births and
`k_max_particles_grounded` (4,096) of them with a ground: about 2 ms at
worst. A style's numbers are
bounded (gravity and wind shares to 100, buoyancy to 100 g, sizes to
1 km, colours to 1e4) so nothing overflows a float.

Births are deterministic: a particle's spread, cone direction, speed and
life come from hashing the burst's `seed` and its index. Bad numbers, a
missing or bad style, or a burst over 8 km from the camera leave its
particles out, counted in `RenderStats::particles_dropped`, as are those
past the caps. Positions are relative to an
anchor near the camera (floats); a camera over 4 km from the anchor drops
them all and moves it. Each frame's births are one span of the ring that
ends when its longest-lived particle dies (lives are at most 60 s); spans
end from the oldest, so the alive range is known without reading anything
back (some in it may have died: the shader skips those by age), and a full
ring cuts the oldest (`particles_cut`). The clock is
`FrameInput::particle_seconds` (the game's: the editor passes its game
seconds, so a paused game's stand still), or `delta_seconds` when that is
negative (at most 1; 0: still), and births go on whatever view
is drawn. A frame's births go up in one upload (at most 1 MiB, two copies
where they wrap); with no upload memory they are taken back and counted
as dropped ("particles" in the CPU sections).
Drawing them (FX1b, `shaders/particles.slang`, timed "particles") comes
after water and before post, in the lit view, over the light before
exposure (`RenderSettings::particles`). A compute pass takes each alive
particle once: where it is (the same closed form, plus its style's seeded
wobble), its size, opacity and colour over its life, and its light at its
centre: the sun shadowed (the virtual shadow map, the clouds' shadow), the
sky and ground round it or the voxel world's bounce light where it has
some, the lamps listed in its cluster (shadowed), its own emissive light,
then the air between it and the camera (aerial perspective, fog, clouds,
what falls, dust) as over a surface there. A soft ball is lit on the side
the camera sees and a quarter on its far side. Dead, out of the frustum or
of a bad style, it is not drawn. Then a quad for each (a puff facing the
camera with a lumpy edge its seed picks; a streak stretched along its
motion as seen, a sixtieth of a second long) is drawn at half resolution
into weighted blended transparency's two sums (McGuire and Bavoil 2013;
no sorting, so nothing pops as the order changes), each pixel testing the
scene's depth itself (no depth target), fading over its style's `soft`
metres into what lies behind and over the last half metre before the
camera. The sums are 32-bit floats (bright sparks near the camera
outgrow 16-bit ones). Last, the light is copied into a target of its own
with the sums brought up to full resolution over it, each full pixel
weighting the four half-size pixels round it by how near their scene
depth lies to its own (so a particle behind an edge does not bleed over
it); over the flat background (shown as it is, not exposed) the
particles are exposed and tone mapped there, as dust is. No temporal
noise or history: the same clock draws the same image. Known gaps:
particles under a water surface draw over it (the depth tested is the
scene's, without the water); lit at their centres, a big puff half in
shadow is lit evenly; a particle whose centre is off the screen while its
quad reaches onto it takes the lamps of the cluster at the screen's edge
nearest its centre.

### Particles that meet the world

A style may `collide` (`ParticleCollide`: bounce, stick or die) with
`FrameInput::particle_world`, an interface the editor gives over the physics
world (`editor/src/particle_world.h`: a ray cast along a segment against the
bodies near the camera, characters' left out). Still nothing is simulated:
each such particle's path is traced once, at birth, on the CPU
(`ParticleRing::trace`), in at most `k_particle_world_segments` (8) chords of
the closed form a leg. Where a chord meets something, the age the path itself
crosses that surface's plane is found by halving within the segment, and the
path up to there is cast once more (in a corner it may meet another surface
first). That leg is then gone at that age (a negative `stop`), and the next
leg is another record born with it, in the same frame's span: the same
`born`, seed, style and life, its own `start` (the age it begins at, before
which it is not drawn), from where the last leg was at that age (on the
surface's plane, a centimetre off it; from the point met itself if that
would put it past something else) with its speed off the surface (the share
`bounce` of its speed into it kept, `friction` of its speed along it lost).
After `bounces` bounces, or slower than 0.3 m/s, or for `stick`, the last leg
rests there (starting and stopping at once); `die` leaves no next leg. A
bouncing leg that would rest on a steep surface (facing less than 60 degrees
up) slides off it once instead. Its look, opacity and wobble go by its whole
age, so a bounce does not pop; the path traced is the one drawn, wobble and
all, and a resting leg holds its wobble where it stopped (so a stuck leaf does
not drift off what it stuck to). A path is cast in chords from 0.1 s growing
half again each (eight at most, the last to the end of its life), and where a
chord meets something the curve is halved down to the point met. A hit the
path is leaving (born on or in a surface, moving off it) is not a hit. Lift
and drag are kept as two half floats in one word (`lift_drag`), and the CPU
traces with those same halves, so the GPU draws exactly the traced path. A
burst's flat `ground` stands only where the path met nothing (beyond what
physics holds). Costs: a short cast is about 0.4 microseconds against physics (release,
rolling ground among 400 boxes: the sim physics stress test); a frame
traces at most `k_max_particles_colliding` (2,048) particles (past them left
out) and casts at most `k_max_particle_casts` (2,048) segments (past them the
rest are born meeting nothing, `untraced`, though a burst's ground still
stops them), so a huge burst cannot hold the frame (about 1 ms with the tracing). The `born`
stat counts records: each bounce is one more. Built in: sparks, debris_chips and splinters bounce, leaves stick,
embers die. Limits: what moves after a particle is born is not seen (a door
swung shut, a body falling); water surfaces are not met; nothing is met
beyond the bodies physics holds near the camera.

## Prefabs

A prefab (`world/prefab.h`, `Scene::prefabs`, saved in the scene and a
world's world.json) is a named list of whole entities, its parts: each part
is an `Entity` whose `id` is the part's key and whose transform is relative
to the prefab's origin. A kit shares meshes and looks between placements; a
prefab is ordinary entities with every field (lamps, effects, bodies, swing,
hair), so everything that works on entities works on its instances. An
instance is the entities placed from it, each carrying a `PrefabLink`
(prefab name, part key, the instance's id: its first entity's, and the
instance's origin), saved with the entity, so cells keep them too.

What an instance's entity made its own (an override) is not stored. It is
whatever field group (name, transform relative to the origin, shape,
material, decal, cloth, swing, lamp, mirror, effect, hair, visible, body,
animation) differs from its part placed at its origin, so any command that
changes an entity makes an override with no bookkeeping, and reverting is
copying the part's group back. When a prefab changes (`apply_prefab`), each
instance's entities take the new part's groups where they matched the old
part, and keep the rest; members of parts the change left alone are not
looked at. Parts removed are removed from every instance; parts added are
added to every instance at its own place; a part deleted from one instance
alone stays deleted there (`revert_prefab` with `instance` brings it back);
a part's key is never used again (`Prefab::next_key`, saved), so a link
never finds a different part. Places relative to the origin are worked in
double (a part 50 km from its origin keeps a tenth of a millimetre); an
override of place is a tenth of a millimetre, about a hundredth of a degree
or a hundred-thousandth of the scale. Renaming a file (`rename_asset`)
renames it in prefab parts too, and their meshes are imported with the
scene's.
Copying a whole instance (`duplicate_entities`, each entity listed once)
makes a new instance; a lone entity copied out of one, or a second copy of
one, is plain. A prefab change that moves or reshapes a kit placement makes
it stand whole again, as any such edit does (kept damage). Prefabs do not nest. Cost: one pass
over the scene's entities and the changed parts' members; a change to a
64-part prefab placed 300 times (19,200 entities) takes about 65 ms in the
debug ASan build, undo about 1 ms; undo keeps the prefab list only for
steps that change it. Limits: no nesting; an open world must have every
cell loaded to change, rename, delete, move, unpack or wholly revert
prefabs or instances its unloaded cells may hold (overrides are found by
comparing with the part, so a cell loaded after a change has nothing to
compare with: keeping each entity's overrides and the prefab's revision in
the link would lift this); mods bring no prefabs.

## Effects (effects plan FX2, FX3, FX4)

Effects are world data (`world/effects.h`), saved with the scene and the
world's world.json like water. A `ParticleLook` is the renderer's
`ParticleStyle` by name (the world module does not see the renderer; the
editor turns one into the other). An `Effect` is a named list of up to 16
`Emitter`s, each a stream of one look: `rate` a second while it runs, a
`burst` when spawned, from a point, sphere, box or disc at an offset, in a
cone round a direction, at a speed, stopping on the ground or not. A spawned
effect runs its rates for its `duration` after its bursts; an entity's
`EntityEffect` (on, effect name, rate scale) runs it while on, turned with
the entity. A built-in library (smoke, fire, sparks, dust_kick, spray, surf_spray, mist, splash,
embers, debris_chips, splinters, leaves, rain_splash, grit: a look and an effect of each name, made once per
process) is always there; the scene's own of a name stands in for the
built-in one (`find_particle_look`, `find_effect`), so a world can retune
smoke without naming a new look. Looks are bounded as styles are (and at
most 192 a scene, so with the built-ins they fit the renderer's 256 styles).
Effects name looks loosely: one naming a look found nowhere draws nothing of
that emitter (get_effects lists it in `missing_looks`), and removing a look
an effect still needs is refused.

The editor's `EffectsState` (editor/src/effects_state.h) turns them into
the renderer's particle bursts each frame, on the game's clock (paused:
nothing born, and those alive stand still: `FrameInput::particle_seconds`;
a frame not drawn hands its births and seconds to the next). It follows the scene's changes for entities whose effect is
on (never scanning every entity a frame) and keeps spawned effects
(`spawn_effect`, at most 256, held in place so a spawn never allocates; by
name, so an edit made while one runs is followed and one removed or renamed
ends it). Effects
farther than 1000 m from the camera run nothing; the rest go nearest first
within budgets of 8,192 births a frame and 2,048 that stop on the ground
(where there is ground under them)
(half the renderer's caps, shared with the events' spawns; an eighth goes to the weather, the rest is headroom), the farther ones'
left out and counted. A rate's fractions carry from frame to frame, a long
frame owes at most a second of them (as the particles' clock steps), a
spawn's stop with its duration, and each burst's seed hashes
the entity (or spawn), the emitter and a count of updates, so the same steps
give the same particles. Points and spheres are one burst each (a sphere is
the burst's spread); boxes and discs are up to 64 bursts of their own
points. Where particles stop is the terrain's height under each box or disc
point, under a sphere's middle less its radius, or where they were born when
that is under it; with no terrain there they fall on. Its lists are made at
their caps once. Effects are found by name through an index remade when the
scene's effects change, and only for those within reach. Each look keeps its
style slot while it is there (particles alive up to a minute keep their
index): a changed look is changed in place, a new name takes a new slot, and
a removed name's slot is reused only once the renderer's 256 are full, the
one gone longest first.

The world's events set effects off (editor/src/event_effects.h, effects
plan FX3), as spawned effects, so within the spawned cap and the budgets
above (nearest first): a shot's hit throws up what its surface is made of,
turned to the surface (sparks off metal; chips and dust off concrete, brick
and the rest; chips off glass; splinters off wood; a few leaves off
foliage; dust and chips off dirt; nothing off flesh), more for a round
leaving more energy (a rifle round's 3 kJ as built, 0.3 to 2 times); what
goes into water throws spray by its size and speed (a person jumping in as
built, up to four times); every new dust puff (`sim::Dust` keeps up to 256
as `DustEvent`s between takings, with what threw it up, rubble, ground or a
tree, and where from: the ground under the puff; emits swelling a young
puff, as a trunk bouncing, are none) throws chips off a collapse, leaves off
a felled tree, dust and chips off a crater or an uprooting, by its radius;
and the player running (3 m/s or more) on dry bare ground (dirt: the
terrain, or what is made of it; not wet past 0.3, snow past 0.2, nor in
water, nor carried) kicks a little dust every 1.6 m. Spawning allocates
nothing (spawned effects keep their effect's name in place). They chain after the sounds on the
physics' `on_hits` and `on_splashes`; the dust is taken each frame before
the effects update. `get_effects` counts them (`emitting.events`), those
left out past the cap too.

An effect may give light while it runs (`EffectLight`, effects plan FX4a):
a point lamp at an offset in the effect's own space, of a colour,
intensity, range and size, casting shadows or not, dimmed by up to its
`flicker` share. The built-in fire glows (firelight, 4 at 1 m, 8 m,
flicker 0.3), and a scene's own effect made under a built-in one's name
starts with its light. The flicker is three sines (1.7, 4.3 and 9.1 Hz) of
the effects' running clock (the game's seconds summed while they run, at
most a second a frame; not saved) whose phases hash the running effect
(entity id or spawn), so it is the same at the same time, apart frame to
frame only as the clock runs (no noise), each fire its own; paused, it
stands and the glow stays. `EffectsState` gives the lights of the effects
running within reach, dimmed by their rate below 1: an entity's while on,
visible and at a rate over 0; a spawn's for its duration, at least a
quarter second on the game clock (only that at rate 0: a flash from bursts,
the same at any frame rate), holding its spawned slot while it glows and
following its effect's light turned on or off meanwhile. Another scene's
lights go when it does. The nearest 256 a frame are given (the rest counted as
`lights_cut`), from lists made once; a casting one's shadow is kept by its
entity or spawn (ids with the top bit set; the lamps' have it clear). The
editor puts them after the scene's lamps in `FrameInput::lights`, last
update's as with the particles, so they bin, shade, cast and feed the voxel
GI as lamps do (a flicker changes no shadow: only a move or a new range
redraws one).

The weather gives particles near the camera too (editor/src/weather_effects.h,
effects plan FX4b), on the game clock (paused: none), each from a hash of a
running count so the same frames give the same bursts. Rain splashes on
what it falls on within 20 m: 600 a second in the hardest rain (by how much
of it is rain, as the weather draws it: `world::falling`), at most 64 a
frame, none on snow lying past half cover, each a crown of 3 tiny drops
(`rain_splash`) hopping up off the first surface a physics ray down from
100 m over the camera (or the ground there) meets (a roof, a deck, a slab;
not under the terrain), else the terrain. A splash at or under the water's
level (the physics' water, which has its own rings) is left out; so is one
whose ray begins inside something tall, and all of them with the camera
over 30 m under the ground there (a tunnel) or over 100 m above it. In a storm (wind from 8 m/s, the most from 20) leaves (40 a second
at most) and grit (`grit`, 120, only off dry ground: less by its wetness and
snow) are blown along from a disc of 25 m centred 12 m upwind of the camera,
already moving at 0.8 of the wind, at most 16 of each a frame, off the top
of what lies on the ground (a ray down from 3 m), none over water nor where
something is overhead (a physics ray up 100 m: indoors, under a bridge);
each stops on the lowest terrain along its way downwind as far as the wind
takes it in 7 s (sinking from sight over a rise, never resting in the air
over a fall). They go to `EffectsState::add_burst`,
within the weather's own budgets of 2,048 births a frame and 512 landing
(an eighth of the renderer's caps, apart from the effects'), all of a burst
or none. get_effects reports them (`emitting.weather`).

The effects gate (FX5, `tools/effects_gate.py`) flies the N3 flight over
the water gate's valley with smoke from every chimney, fires along the
street and the river, a breakable boathouse knocked into the river and
shots fired from the street, in a storm, simulating. It holds the flight
to 60 fps without micro stutter and the "particles" pass to 1.0 ms in the
street (caught up first), and checks every kind of effect went off (all
but grit, which the rain keeps down). The
gates that fly the storm count draws less the particles' two passes, which
come and go with what is alive.

## Cutscenes (timeline piece 1)

A cutscene is world data (`world/cutscene.h`), saved with the scene and the
world's world.json like effects: a `name`, a length in `seconds` (0.01 to
600), camera keys, entity tracks, clip and sound events, and what happens at
its `end` (stop, hold, loop). At most 64 a scene; 1024 keys a track, 64
tracks and 8192 track keys in all, 1024 clips and 1024 sounds a cutscene, so
the largest is about 700 KB in memory (3.7 MB of text); and 65536 keys and
16384 events in all a scene's cutscenes, so 64 of the largest cannot make a
scene of hundreds of megabytes (seven of the largest fit). `load_cutscene` and the scene's reader
share one strict path (unknown keys, non-finite or out-of-range numbers,
keys out of order or two at one time are refused, with where; the path of
a key is only spelled out when something is wrong with it, so a valid
cutscene builds no message text); events are put in time order on reading,
keys are not (two keys at once have no meaning to guess).

Its text uses the names of the commands beside it: a camera key's `yaw`,
`pitch` and `vertical_fov_degrees` are `set_camera`'s (with its ranges:
pitch -89 to 89, field of view 10 to 120); a camera key's `focus` (metres
to what is sharp) and `focus_blur` give the shot depth of field: between
keys the focus moves by ratio (1 m to 100 m passes 10 m half way, as a
lens's ring does), and while the cutscene drives the view
`lay_shot_focus` lays it over that frame's render settings (the sharp band
0.15 of the focus, the falloff 1.5 of it, the blur fading when focused
past 20 m, where a lens is sharp nearly everywhere), the view's own settings left
alone; a track key's `rotation` is
`{pitch, yaw, roll}` degrees as `create_entity` and `set_entity` take an
entity's, or a quaternion `[x, y, z, w]` as the scene file keeps an entity's
(saved so, losslessly; `get_cutscenes` gives it as degrees, as `get_entity`
does); a clip's `blend_seconds`, `loop` (default true) and `speed` are
`play_animation`'s, a sound's `loudness` and `rate` `play_sound`'s and
`speak`'s, and a clip's name is capped as `play_animation`'s (128 bytes).
Events and tracks call their entity `entity`, where those commands call it
`id`.

Sampling is pure and in the world module: a binary search finds the stretch
a time is in, a key's `ease` (linear or smoothstep) shapes the stretch from
it to the next, positions run on a centripetal Catmull-Rom curve (worked out
about the stretch's first key, so far positions keep their millimetres; a
point on top of its neighbour is taken as an end, so repeated keys do not
blow the curve up), the camera's yaw goes the short way round (359 to 1
passes 0), rotations are slerped the short way, scales lerped. A track keys
rotation and scale on every key or none; none leaves the entity's own.

A camera key may `look_at` an entity (its id) or a point (`CameraLook`; in
text a whole number or [x, y, z]); the cutscene's own `look_at` is that of
every key without one. Such a key's yaw and pitch are not used: at time `t`
each of the two keys round it faces its target from where the camera is at
`t` (on its curve), and the two are turned between as plain keys are (yaw
the short way, pitch lerped), so keys looking at one target keep it in the
middle of the view the whole way, and a key looking elsewhere turns away
from it over the stretch. Straight above or below the target the key's own
yaw is kept (pitch within -89 to 89). An entity is found through
`world::CameraLookTargets` (`sample_camera(cutscene, t, targets,
&missing)`): the editor's `CutsceneState` poses the camera after its tracks
and gives where each entity is drawn now, in the renderer's order (below),
so the camera follows an
entity that is tracked, grown or thrown; the export's sound track uses its
tracks and the scene at each sound's time. A target not found (deleted, a
cell not loaded) or under the camera leaves the key's own yaw and pitch and
is reported (`look_missing` in `get_cutscene_state`; `get_cutscenes` lists
look_at entities under `missing` with the tracks' and events'). An entity is
aimed at `{entity, offset}`'s offset from its position (world metres) when
given, else at the middle of a skinned character's box (its mesh's, placed
by where it is drawn: `MeshLibrary::find_normalized`, a hash lookup), else
its origin. A key's `look_at` `"own"` keeps its yaw and pitch under the
cutscene's look_at (the cutscene's own may not be `own`). Straight up or
down is told by the level distance against the height (under a millionth),
not a fixed length; pitch stays within -89 to 89.

Where an entity is drawn is one order for the renderer and the camera
(`editor/src/drawn_pose.h`, `drawn_pose`; `scene_render.cpp`'s `drawn_at`
uses it): grown, then the cutscene's track pose, then the physics', its
ragdoll's, its walker's, its swing's, else the scene's.
`CutsceneLookTargets` looks there (with a cutscene's tracks sampled at the
time asked, for commands and the sound track). `CutsceneState::aim` samples
the camera again at the time shown; main calls it, then `apply_camera`, as
the frame is drawn (after `GrowthState::place`, and after the walkers,
ragdolls and swing have moved), so the camera faces an entity where that
very frame draws it, the exported one too. Main clears `drawn_poses` (a
scope guard) before the states it points at go.

Editing look_at: a new camera key (`set_cutscene_key` with no key at `t`)
starts where the camera is there facing as it does (its targets found where
they are drawn) and looks at what the key before it does. A key whose
look_at is set or taken off gets the way it then faces (set) or faced
(taken off) as its yaw and pitch (those not given), so taking a look off
keeps the view. `key_camera_here` keys the view as seen: the key's look_at
is taken off (`own` while the cutscene's would still turn it) unless
`keep_look`. Both return `looks_at`: what the key faces (its own or the
cutscene's; null: its yaw and pitch). `change_cutscene` sets or clears the
cutscene's `look_at` as one small undo step.

Editing: `set_cutscene` replaces one whole; `set_cutscene_key`,
`remove_cutscene_key`, `move_cutscene_key` and `key_camera_here` change one
key (a camera key, or a track's, by its entity or its place),
`add_cutscene_event`, `move_cutscene_event` and `remove_cutscene_event` one
clip or sound (the last two by its place in its list, `clip_event` or
`sound_event`), `change_cutscene` its length or end, so the AI never sends a
whole cutscene for a small change. On the undo history, `set_cutscene`,
`remove_cutscene`, `set_cutscene_key`, `remove_cutscene_key` and
`key_camera_here` keep the one cutscene before and after (not the scene's
list: at the caps two copies are about 1.4 MB a step); `move_cutscene_key`,
`move_cutscene_event`, `remove_cutscene_event`, `add_cutscene_event` and
`change_cutscene` keep only what changed (a key's two times; an event's
places and times, or the event itself; the old and new length and end): a
few dozen bytes a step, so dragging keys about at the caps does not fill
memory. Each finds its cutscene again by name when undone or redone (every
later step is undone first, so a key's time or an event's place is where it
was). A no-op is refused (`change_cutscene` with neither field, a key or
event moved onto its own time) or records nothing (`change_cutscene` to the
values it has). An edit, its undo and its redo are followed by the copy
playing (`EditorState::cutscene_edits` counted): at its time, or stopped
and the view handed back when the cutscene is gone. "The key at `t`" is
`world::cutscene_key_at` (within `k_cutscene_same_time`, a microsecond; a
binary search), shared by the commands and the timeline.

The editor's `CutsceneState` (editor/src/cutscene_state.h) plays one at a
time, on a copy taken when it starts. It is made at start-up; each frame
`follow` (before the scene is drawn, beside the effects') stops it when
another scene was loaded, and `update` (after play's step, with the game's
seconds) moves time on, then the camera where its keys put it, then its
entities posed, then the events it passed run. The camera is taken over and
handed back by value, each part by itself: where it is, where it looks
(yaw and pitch), and its field of view when the keys set one. The first
frame it drives keeps each part as it was; a frame that finds a part other
than what it last wrote (play's eyes rewrite position and look every frame,
a command set it) keeps that one instead, so play goes on from its own eyes,
a `set_camera` meanwhile is not undone, and the field of view, which play
never writes, comes back as it was. The editor's fly camera does not take
input while one drives, but for one held at speed 0 (a preview): flying it
then gives the camera up (`give_up_camera`): its entities stay posed and its
field of view keyed, but where the camera is and looks are the person's,
never handed back, until the next `play` (a scrub) takes the camera again.
Each `play` counts `serial()` up. Playing the same cutscene again in the
same scene while it plays (a scrub sends one a frame) neither copies it nor
lets its entities go (its copy is current: every edit is followed by
`refresh`); it is only moved, its speed set and posed. In play, one played with `lock_player` (the
default) holds the player still while it drives the view: the player's keys
and mouse are not given to play (Esc still is), and what was held is let
go. One played `skippable` (the default) is ended by Esc while it drives the
view in play (that Esc is not the menus' or play's), or by a key bound to
`stop_cutscene` with `skip`: as `stop_cutscene`, so the view is handed back
and events not yet reached never fire.

Entity tracks are view state, like animation: the poses go to the scene's
drawing (`SceneFrame::cutscene`, looked up before every other pose but
growth's) and never into the scene or the undo history. A grown entity on a
track is grown where the track has it (the cutscene's poses come first
under `GrowthState::place`), so its size and its footfalls follow the
track. Entities that start or stop being posed are redrawn (kept out of the
voxel world while they move), the rest moved in place; each is noted once a
frame, and past 128 noted (more cutscenes played between two frames than
that) every cell is drawn again rather than one left where it was. Tracks
whose entity is not in the scene (deleted, or a cell not loaded) are skipped
and counted.

Events fire once each as time passes them: a cursor per list stands at the
first event not yet fired, and a step from a to b fires those in [a, b) (at
the end [a, end], so one at the very end fires), whatever the step's size.
`from` and seeks move the cursors by binary search without firing what they
jump over. A loop fires the rest of its pass, skips whole passes a long step
went over, then fires the new pass up to its time but not past where the
step started, so each event fires at most once a step. An edit while it is
at its end (held, or cut shorter) counts the events there as passed. Fired
events go into a queue made once at its cap (4096: two steps' worth, a
step fires 2048 at most) and are run by the main loop as the commands they
stand for (`play_animation`, `speak` with its lip sync and subtitles,
`play_sound`), off the undo history, 32 a frame (the rest the frames after,
in order: an event is a command, and a sound is heard through the world);
a command cannot run commands, so those fired by `play_cutscene` or
`step_cutscene` run from the next frame. The queue is kept when it ends by
itself (its last events still run) and dropped, counted, when it is
stopped, skipped, replaced by another, edited, or another scene is loaded.
A frame costs a binary search and a curve per track; once its entities are
posed, a frame that fires no events allocates nothing (one that does builds
each event's arguments as JSON). `step_cutscene` moves by an exact step for
frames exported one by one (timeline piece 3). A loop whose live frames
(`update`) step half of it or more would put its view and entities at a
point of the loop the frame's length picks, a different one every frame: the
camera thrown about its whole path (the voxel world following it) and the
entities' cells redrawn each frame. So from half a loop a frame they stay
where they were shown (`shown_time`) until frames step under 0.4 of it (so
frames wavering about half do not flip it each frame); time and passes go
on, and its events still fire each pass. `advance` (`step_cutscene`, export)
always poses exactly the time. `take_live_snapshot` shows
its poses, queue and lists under `cutscenes`.

A line spoken by a moved entity comes from where its track has it. Known
limits: a track moves what is drawn only. An entity's effect emitters, its
hair (unless grown), its physics body (what collides and what bullets hit)
and a walker's simulation stay where the scene, the physics or the walker
have it; a walker on a track is drawn on the track while it goes on walking
where it was. Events run as commands, not by calling the state directly.

### The Timeline panel (timeline piece 2)

The editor's "Timeline" panel (Scene menu, closed by default;
`editor/src/ui/timeline_panel.cpp`, drawing only) shows one of the scene's
cutscenes as rows of markers along a time ruler: the camera's keys, a row a
track (named for its entity, "(missing)" when the scene lacks it), its clips
and its sounds. The wheel zooms about the pointer, sideways or with the
middle button it pans, shift and the wheel scrolls the rows (a list clipper
draws only the rows in view). Above the rows: a cutscene picker, New (off
while the name is taken: `set_cutscene` would replace that one) and Remove
(`set_cutscene`, `remove_cutscene`), Play/Pause, Stop and Step
(`play_cutscene`, `stop_cutscene`, `step_cutscene` a frame, its events
fired), Preview, the time (and frame), the speed Play plays at, the end
mode and the length (both `change_cutscene`), "Key camera here"
(`key_camera_here` at the playhead), "Key selected entity"
(`set_cutscene_key` with where the scene has the entity, its rotation and
scale too when its track keys them), "Add event" (a popup putting a clip on
the selected entity, its names from its skinned mesh, or a sound, its names
from those loaded, said by the selected entity or made where the view is, at
the playhead: `add_cutscene_event`) and the frame rate (24, 30 or 60) that
snapping and stepping go by.

Dragging on the ruler or an empty part of a row moves the playhead and holds
the cutscene there (`play_cutscene` at speed 0 with `lock_player` false,
sent only when the time moved: on a frame, or with Alt held a millisecond,
so a move within one sends nothing; the camera and the entities show that
moment and nothing fires). A scrub is the state's fast path (the same
cutscene again: no copy, no entities let go). A play scrubbed over goes on
from where it is let go, as it was played (its speed, `lock_player` and
`skippable`; Pause and a speed change carry them too), also when the panel
is closed or hidden mid-scrub. `step_cutscene` is not used for the scrub: it
only goes forward and fires the events it passes. Such a hold is the
timeline's preview (`TimelineView::previewing`, and
`TimelineView::preview_serial`, the play it is by `CutsceneState::serial`),
and `settle_timeline_preview`, called every frame whether the panel is open
or not, ends it with `stop_cutscene` when the panel is closed, another scene
came or the editor's Play started (the view handed back, the entities back;
a preview never holds the player still in any case). Any later play, also
the AI's own `play_cutscene` at speed 0 of the same cutscene, is not the
timeline's and is left alone.

Click a marker to pick it (the playhead goes to it, held there while
previewing). The key inspector shows the picked marker: its exact time
(moved there by `move_cutscene_key` or `move_cutscene_event`), its frame,
and for a key its ease and position (`set_cutscene_key` at its time), for a
camera key what it looks at (an entity, "(missing)" when gone, a point, its
own view, or its yaw and pitch; the cutscene's when the key has none), with
"Look at selected" (`look_at` the selected entity), "Own view" (`look_at`
`"own"`: its yaw and pitch under the cutscene's look_at) and "Clear look"
(`look_at` null; facing kept), and Go to. Delete (or the button) takes it out: a key by
`remove_cutscene_key`, a clip or sound by `remove_cutscene_event`. Dragging
a marker (once past 3 pixels it follows the pointer, back near its start
too) shows where it goes and sends one command on release (one undo step):
`move_cutscene_key` puts the key, all it holds, back in time order (refused
onto another key of its row), `move_cutscene_event` puts the event after
those at its new time. A drag snaps (`snap_timeline_time`) to the playhead
or another marker within 6 pixels (any row's, its own row's events too, not
its own row's keys, where a key cannot go), else to the nearest frame; Alt
held, to the millisecond. The picked marker is drawn on top, also when its
pixel column shows another.

Many markers can be selected at once: Ctrl+click adds one or takes it out,
Shift+click adds, Shift+drag on an empty part of the rows boxes the markers
in it (with Ctrl too: added to those selected), Ctrl+A selects them all.
The first picked is the one the inspector shows; the others are kept sorted
in row order, so a row drawn finds its selected markers by a binary search
and draws those within the strip, one a pixel column (no allocation a
frame). A plain click on one of many, let go unmoved, selects it alone.
Dragging any selected marker moves them all by its move (each dimmed where
it was and shown where it goes; snapped to frames only, Alt for none) and
sends one `edit_cutscene_markers` with `shift` on release (moved events go
after those already at their new times); Delete sends one with `remove`.
Ctrl+A, Ctrl+C and Ctrl+V wait while a drag or box is in hand. Ctrl+C runs
`copy_cutscene_markers` and puts its `copied` text on the clipboard; Ctrl+V
parses the clipboard and runs `paste_cutscene_markers` at the playhead, so
keys go between cutscenes, scenes and editor sessions as plain text (rule
8). Each is one undo step (the cutscene kept whole, as `set_cutscene`). The
selection is found again after any edit by each marker's row and time, as
the picked one is (events sharing a time each keep their own place among
them); the commands return the moved or pasted markers' places and the
timeline selects those. Copied camera keys with no look of their own take
their cutscene's look; pasted track keys that key no rotation or scale take
what the track shows at their time.

Keys, on the focused route (`ImGui::Shortcut` with `RouteFocused`, asked
every frame while the panel or its rows have focus, so they come before the
viewport's global keys; the panel takes no keyboard navigation, so the
arrows and Space are its own): Space plays or pauses, Left and Right a frame
back and on (back is the scrub's way, nothing fired; on is `step_cutscene`
while it plays or is held, its events fired), Home and End the ends, K keys
the camera at the playhead, Ctrl+A, Ctrl+C and Ctrl+V select all, copy
and paste (above), Delete takes the picked markers out (with the
panel focused and nothing picked, Delete does nothing: it never deletes the
selected entity from there). None of these clash with the viewport's W, E,
R, F, Delete and Ctrl+D or Ctrl+P and Ctrl+Space: the focused route wins
where they overlap, and the chords differ elsewhere.

None of these sends the cutscene whole, and the small edits keep only what
changed on the undo history (above). Every command is queued while the
panel draws and run after it, so it draws from the scene's cutscene with no
copy a frame.

The logic is in `editor/src/timeline_rows.h`, apart from ImGui and tested:
rows built from a cutscene (into storage kept: built again, it allocates
nothing but for longer labels), the ruler (seconds to pixels and back, zoom
about a point, pan and clamps that keep some of the cutscene in view, round
tick steps), the markers worth drawing in a row and the one under the
pointer, snapping and frame steps, and the edits. The rows are laid out
again only when the cutscene's data changed: every cutscene edit, undo and
redo counts `EditorState::cutscene_edits` up, and the scene's generation and
identity are compared; entity names are taken again when the commands'
`changes()` moved. A frame then costs, per row drawn, a binary search for
the first marker in view and one for each pixel column after a marker
(markers sharing a column are skipped), so a row never draws more than the
strip's width whatever it holds, and nothing is allocated: the list of a
row's markers is reserved at start for 8192 (an 8K-wide strip and its
slack) and never grown (a wider strip leaves its far end bare). At the caps
(1024 camera keys, 64 tracks of 128 keys, 1024 clips and 1024 sounds: 11264
markers, 67 rows), built -O2: the rows take 33 us to build; a frame's
markers over all 67 rows 55 us with the whole cutscene across 1600 px
(every marker in a column of its own), 16 us for the 20 or so rows the
panel shows, 2 us with 10 s in view (254 markers). In the debug ASan build
a scrub step (`play_cutscene` on the fast path) is about 0.6 ms, mostly its
JSON, where a fresh play copying the cutscene was 1.2 ms; a key drag's
release (`move_cutscene_key`) about 1.4 ms, where copying the cutscene twice
for undo was 10 ms. The test checks what is bounded (markers a row against
pixel columns, the list never grown, a scrub re-played in place) and only
prints the times.

`show_timeline` (`TimelineView`, view state on `EditorState`) is how the AI
opens and steers it: the cutscene shown and the playhead are kept there,
not in the panel, so the command works headless and the panel follows it;
with `preview` it holds the cutscene at the playhead as a scrub does and
moves it with the playhead after (the view is changed only once the play
has started: a refused one changes nothing). While a preview drives the
view, flying the editor camera (the right mouse button over the viewport)
takes the camera from it (`camera_given_up`) until the playhead moves
again, so scrub to a time, fly to the view wanted and press "Key camera
here" (or K): it keys where the camera was flown, the preview left on.
Known limits: "Key selected entity" keys where the scene has the entity,
not where a preview draws it; one marker is picked at a time (no
multi-select, copy or paste yet).

### Video export (timeline piece 3)

`export_cutscene` renders a cutscene to disk at 24, 30 or 60 frames a
second, the same whatever the editor's own frame rate is
(`editor/src/cutscene_export.h`; the commands in
`cutscene_export_commands.cpp`; `get_export_state`, `cancel_export`; the
Timeline panel's "Export..." popup with the frame rate, size (typed sizes
rounded down to even), folder, video, "Keep PNG frames", Preroll and Settle, and a progress
bar with Cancel while it runs). Into its folder go `sound.wav` (48 kHz
stereo 16-bit) and, with ffmpeg on PATH, `<name>.mp4` (H.264 yuv420p crf 18
tagged BT.709: matrix and primaries, sRGB's transfer, limited range; and
AAC) with `ffmpeg.log` beside it. The frames (the scene alone: no panels,
gizmos, debug text or game UI, which are all ImGui and drawn only on the
window) go one of two ways (`frames`): `none`, the default with ffmpeg,
pipes each frame's RGB pixels into ffmpeg's input as it is drawn (no image
encoded or read back from disk, and only the video and the WAV on disk);
`png`, the default without ffmpeg, writes `frame_000000.png` on (RGB, colour
type 2) and runs ffmpeg on them afterwards. Without ffmpeg the frames and
the WAV are left and `get_export_state` says `ffmpeg` false. ffmpeg is
looked for once, as the command runs (a few file checks along PATH: only
absolute folders; on Windows `ffmpeg.exe` or `ffmpeg.com`, never a bare
name). It writes `<name>.part.mp4`, renamed `<name>.mp4` once it succeeded
and removed when it failed or was cancelled.

**Where it may write.** The folder is a path inside the working folder (the
project), checked as a package's paths are (`path_inside`: '/' between
parts, no "." or "..", no drive or backslash, no part ending in a dot or a
space), not `giant_cache`, no '%' (ffmpeg's frame pattern); it is made, and
both before and after it is made `path_under` follows links, so a link in
the working folder cannot lead the writing out of it. It must be new,
empty, or one an export made: the command writes `.giant_export` into it
first, and refuses a folder holding other files without one (someone's
files are never written over); the old `frame_*.png` of a marked folder are
cleared on a worker before the first frame is taken. No file is written
through a link at its path: `sound.wav` and each PNG are refused if a link
is there just before they are opened, `ffmpeg.log` is opened `O_NOFOLLOW`
(`FILE_FLAG_OPEN_REPARSE_POINT` on Windows), and the video is written to
the `.part.mp4` (refused if a link) and renamed. The command refuses an
export the disk has no room for (`export_bytes_needed`: half the RGB bytes
a PNG frame, a tenth of a byte a pixel a frame of video, the WAV; and
256 MB spare). The size defaults to the view's (made even); 16 x 16 to
7680 x 4320 (set_window_size's largest), even (yuv420p halves both).
`supersampling` (1 to 2, default the render settings') is the renderer's
while it takes frames.

**A state machine on the main loop, never a blocking loop.** The command
plays the cutscene from `from` (speed 1, not skippable, the player held)
and hands it to `CutsceneExport`. Each frame `begin_frame` (at the frame's
start, before anything reads the frame's seconds) says how far time moves
(an export started later in a frame, by chat, MCP's turn or a panel's
button, has no step that frame: main moves the cutscene and the game by
0 whenever it is `taking_frames`, so frame 0 is at `from`):
on one frame exactly the next export frame's step, then 0 on the frames
after until that frame is drawn. The editor's `delta` becomes that step for
the whole frame, so the game's seconds (physics' fixed steps, animation and
lip sync, cloth, hair, particles, weather, water, the clock, scripts) and
the renderer's easing move by exactly one frame; the cutscene moves by
`CutsceneState::advance` (the same path as `step_cutscene`), not `update`.
The step is the frame's time less the cutscene's time, which is the frame
before's exactly, so the sum lands on `from + i / fps` exactly (two doubles
within a factor of two subtract exactly): no error gathers over 36000
frames, and an event at a frame's own time fires on the step after it, as
in play ([a, b)). A frame is drawn (`capturing`) once its folder is readied,
a frame buffer is free, every event its step passed has run (more than the
32 a frame run on the frames after, before it is drawn) and the world round
the view is in (`hold_for_world`, after `ViewJump` saw the camera, which is
the cutscene's while it drives the view or an export takes frames, in play
and in a game too: a cut far away waits up to 600 frames for the streaming,
as a loading screen does). It is drawn only when the cutscene's time is the
frame's exactly: anything else having moved it fails the export, said why
(`step_cutscene` and the cutscene edit commands are refused meanwhile). It
is drawn into an image of the export's size made
when the export starts (`ExportFrames`; nothing made on a frame), the
panels drawn on the window alone over a cleared image, and on the frames
that only step or wait the scene is not drawn at all. The crowd's view
(people placed near the camera) and the animation's level of detail use
the export's size while it takes frames. Before `end_frame` its copy into
one of three GPU readback buffers is recorded in the frame
(`GpuExportFrames`: an `rhi::TextureReadbacks` ring made with the image
when the export starts); nothing waits for the GPU. The game goes on
drawing and stepping the frames after it while up to three are in flight
(a frame that would make a fourth waits, the game held still). Each
frame, `begin_frame` reads the oldest readbacks whose frame the GPU has
finished (`try_finish`, never waiting) into a free frame buffer (its own
storage: no allocation a frame once it is large enough), in frame order
whatever the GPU's pace, made RGB on a worker and handed on; with every
frame buffer held, a finished readback stays on the GPU side until a
worker frees one. Piped: one job
on the exporter's two workers (a `JobSystem` made at start-up) mixes the
sound, starts ffmpeg (`platform::Process`, its input a pipe) and writes each
frame into it in order as it comes, a megabyte at a time; PNG: a job a
frame encodes the PNG and writes it, and once every PNG and the WAV are
written ffmpeg runs on a worker. At most three frames are held (read back,
not yet written) and three readbacks in flight (captured, not yet read):
when the GPU, the workers or ffmpeg are behind, frames wait (the game held
still) and nothing is dropped. A job that throws fails the export, its
frame buffer given back. Once every frame is captured the cutscene is
stopped (the view handed back); the readbacks still in flight are read on
the frames after (one or two on D3D12), then the image and the readback
buffers let go. Cancelled or failed, they are let go at once, those in
flight dropped (the device frees the buffers once the GPU has passed
them: no wait). ffmpeg is run by `platform::Process`: an argument vector,
never a shell: posix_spawn with every descriptor but its three closed in it
(`posix_spawn_file_actions_addclosefrom_np` on glibc 2.34 and later,
`POSIX_SPAWN_CLOEXEC_DEFAULT` on macOS, else each open one closed), a write
to it never raising SIGPIPE, and a waitpid that fails killing it and
waiting; or CreateProcessW with each argument quoted as CommandLineToArgvW
reads it back (an argument that is not UTF-8 refuses to run it) and only
its two handles inherited; its output to ffmpeg.log; killed by cancel.
When the workers are done the frame buffers are let go. `cancel_export` stops it all (what was written
stays); `stop_cutscene`, another play of it, or another scene fails it.
While it takes frames the editor camera and brushes take no input, play's
keys are let go and its key binds do not run, the speakers are silent
(the mixer's volume given back as its frames are all taken, not when
ffmpeg ends), and the Timeline panel's transport and rows are disabled.

**The sound track** (`soundtrack_voices`, `write_soundtrack`) is worked out
on the main thread when it starts (1024 sounds: under 10 ms in the debug
ASan build) and mixed on a worker a second at a time, never held whole
(600 s of stereo would be 230 MB of floats): each sound event within
[from, to), and each made before `from` that still sounds then (heard from
its middle), from its `at` or, said by an entity, from its mouth where the
cutscene's track has it then (as `speak`: 1.55 m over its feet times its
height and growth, louder by its size, at its voice rate unless the event
sets one), heard where the cutscene's camera is at that moment (none: the
view as the export started): late by the distance over the speed of sound,
quieter by `audio::distance_gain`, panned left and right by
`audio::pan_of` (the mixer's own equal-power pan) from the camera's yaw,
read at its rate between samples. The decoded sounds are the mixer's own,
shared (`Mixer::shared_sound`), so the worker keeps them alive. Each mixed
sample goes through a soft limiter (`soft_limit`: as it is up to -1 dBFS,
above it bent by tanh towards full scale, never past it), so a loud mix
rounds off instead of clipping hard. The WAV is written by
`audio::wav_header` and `append_pcm16` (encode_wav's parts).

**What follows the fixed step and what does not.** Follows it: the
cutscene (camera, tracks, events), everything stepped by the game's
seconds (physics' fixed 1/60 s steps with their remainder, walkers,
ragdolls, animation and its blends, lip sync, cloth, hair, swings, growth,
particles and the effects, weather and the clock when they run, the
water's sim and swell, scripts' delta) and the renderer's auto exposure
(eased over one export frame). Does not: what is made on workers or within
a per-frame time budget in milliseconds: world streaming and terrain,
scatter and far-ground meshes, texture uploads, animation copies and pose
bakes, the voxel world's and GI's updates (`voxel_ms_per_frame`), lip sync
bakes and motion matching's database; what is shared out "a few a frame"
(people's senses and routines) counts loop frames, of which an export frame
is two or more. A camera cut far away is waited for (above), and
with `settle` the streaming near the camera too (below). The
null-backend run shows the frames and their timing are the same on every
run; the pixels need a real GPU.

**Pre-roll and settle** (export determinism). `preroll` (0 to 10 s,
default 0) runs the game before frame 0 for that many seconds at the
export's own fixed 1/fps steps (`round(preroll x fps)` frames): `begin_frame`
returns the step as the frame's seconds, so the game, physics, cloth, hair,
particles, water and the renderer's easing move as they will in the frames
taken, while `preroll_frame()` tells main to advance the cutscene by 0: it
stays at `from` (its camera and tracks posed there, nothing fired: the
events at `from` fire on the step after frame 0, as without). The pre-roll
starts once the world at `from` is in: `hold_for_world` records ViewJump's
word every frame, and while the frame before said the world is arriving
`begin_frame` holds (time 0, no pre-roll step counted, `world_waits`
counted) up to 600 frames; the export's first frame is held to hear it (the
camera cut to `from` is seen only after its first begin_frame). Nothing is
captured; each pre-roll frame is drawn into the export's image
(`drawn_not_captured`), since what the GPU steps (particles, the water's
sim) and streams moves only on a drawn frame. The Timeline panel's bar
shows the pre-roll's steps (`prerolled` of `preroll_frames`) until frame 0.

`settle` (default true) holds each frame still (time 0) while the streaming
near the camera is busy: after `hold_for_world`, on a frame that would be
captured (`settling()`), main adds up what comes in near the camera (the
terrain tiles and plants placed round it, cells being read, the voxel
world's pending bricks; not the far ground's levels or the far canopy,
which fill in at the horizon over many frames) and the renderer's last
drawn frame's GI bricks not yet lit and textures waiting for a level
change, worked out once a frame with what ViewJump counts. `settle(busy)`
always holds the first look after a step (drawn, not captured: the
renderer's counts were of the frame drawn before, another view, as the
step frame is not drawn), then holds while busy is over what is stuck and
still drops; a frame where it has not dropped for 8 loop frames, or at 120
loop frames, is taken as it is (`settle_gave_up`). After 3 such frames in a
row what is left is taken as never coming (`settle_stuck`, a pool too small
for what is wanted): the frames after settle only on what is more than it,
and it is lowered when less is busy. While a frame settles, and while the
pre-roll waits for the world, the world streams at loading rates
(`settled_last_frame()`, sticky over one frame, ORed into main's `loading`
for the terrain, scatter and far budgets and the cell readers): no one
watches those frames. The count is asked only on those frames (it walks the
tiles: about 0.23 ms for 4096 terrain tiles in the debug ASan build; the
exporter's own part under 0.001 ms). Settled frames have had more loop
frames of world-space gathering (the voxel light, probes) than a live frame
at that moment would: steadier, but their noise may differ from one frame
to the next where one settled longer than another.

At the caps (600 s at 60 fps: 36000 frames, 1024 camera keys, 64 tracks of
128 keys, 1024 clips, 1024 sounds; 16 x 16 frames so the exporter's own
cost shows, null frames), the debug ASan build: the exporter's main-thread
work (begin_frame, the pixels read into a buffer and handed over) 0.011 to
0.015 ms a frame on average, 0.08 ms at the 99th percentile, 2.9 ms at most;
three frames held at most (3 x width x height x 4 bytes: 24 MB at 1080p,
400 MB at 8K, let go at the end), and as much again in the three readback
buffers while it takes frames (rows padded to 256 bytes: none at 1080p
or 8K); 600 s of track with 1024 three-second voices mixed and
written in 4.3 s (0.5 to 0.7 s built -O2), on a worker. The same run
through the readback ring on the null device with the GPU held a frame
behind (a debug build without ASan): the exporter 0.0006 to 0.0015 ms a
frame on average, 0.012 ms at the 99th percentile, three readbacks in
flight at most, the last read two or three frames after it was drawn, and
2.7 to 3.1 loop frames an export frame against 3.7 to 4.1 with the
waited read-back (the PNG workers are what holds it here: the readbacks
in flight are three more frames of slack before the game waits). On a
GPU the read-back also no longer waits for the GPU on the main thread
each export frame.

Piped against PNG frames, the real ffmpeg on this machine (debug ASan
build, 48 frames of 320 x 180 with sound): 0.16 s piped, 0.4 to 0.8 s by
PNGs; the PNG way also leaves about half the frames' RGB bytes on disk.

Known limits. The read-back no longer waits for the GPU (above); an export
frame still takes two loop frames at least (its step, then its drawing),
and the renderer makes its targets again at the export's size when it
starts and at the window's when it ends (a resize). Only `finish` (tests,
tools) waits for a readback. The window shows no preview of the frames while it
takes them (the export image is sRGB, and the UI draws only rgba8_unorm
textures). Without `preroll` physics, cloth and hair start from where
they are. The sound track has no echoes, walls,
reverb or air filtering (what the live mixer traces), no water or weather
ambience, footfalls, shots or other sounds the world makes while it plays
(only the cutscene's own sound events). The PNGs are 8-bit sRGB (an HDR
view is tone mapped as an sRGB screenshot is). `undo` and `redo` of a
cutscene edit are not refused while it takes frames (the time check does
not catch an edit that leaves the time alone). A loop or hold cutscene is
exported once through, up to `to`.

### Tracks that push (kinematic tracks)

A track moves its entity in the view only, but while physics is simulating
the entity's body follows it: each frame the cutscene poses its entities
before the physics step, and `PhysicsState::drive_posed` hands their poses to
`sim::ScenePhysics`. An entity driven so has its body made again kinematic
whatever its own `body` says (fixed or dynamic), so it pushes dynamic bodies
out of its way and is not pushed, and `move_kinematic` sends it to its pose
by the end of the frame's fixed step (the next one, on a frame that runs
none): the body is where it is drawn, and a character standing on it (the
player on a lift) is carried by it. Camera keys looking at entities are aimed
again after the step, at where it moved them. Until its kinematic body is
made (queued like an edit, within the sync budget) nothing is moved, but
where it was last sent is kept and the body is made there and at that scale,
then moved on (so a rider is never dropped back home for a step). The first
time a driven body is seen otherwise, and on a move faster than 120 m/s over
the frame (a cut, a loop going round; also measured while it waited), it is
put there at once (`set_transform`), so it never sweeps through what lies
between. Kits are never driven (they stay fixed: their breaking goes by a
fixed body, and making one again would mend it); neither are entities with
body `none` (walkers, ragdolls). The track's scale over the scene's (sizes:
a mirror's sign aside) scales the body's shape
(`PhysicsWorld::rescale_kinematic`: a scaled copy of the shape it was made
with, never scaled again over itself, made only when the scale changed: a
track whose scale moves every frame makes one small shape a frame), waking
what rested on it or it now meets; a scale the shape cannot take (zero, a
plain sphere made uneven, or skewing a part turned within it) leaves it as it
was.

When the cutscene ends, an entity leaves its tracks, or simulating stops,
the body is let go and made again as the scene has it: a fixed one where the
scene put it (whoever stood on it falls if it is no longer under them), a
dynamic one where it was last driven (at rest, drawn there, falling from
there; stopping simulating puts everything back where the scene has it, as
always). Another scene forgets what was driven. The set is compared each
frame (a hash lookup an entity; nothing queued or allocated when it is the
same); `get_physics` reports `driven`. A character riding one is drawn on it
as the frame draws it (`PhysicsWorld::character_drawn`, see "Drawing bodies
between steps"), not a step behind. Limit: a character standing on one
carried sideways lags it by a step's motion as it starts (the physics, not
the drawing).
Stress: a cutscene's 64 tracks each sweeping a wall through four crates cost 0.9 ms a frame on average in a debug ASan build (letting all 64
go: 0.45 ms); growing all 64 every frame as they sweep, 1.4-1.9 ms.

## Where water goes (living-ground plan, piece 1)

The living-ground plan (design: https://claude.ai/artifact/HC6jLZSP1N7uTPdMHeGueV)
lets a giant's footprint in a river change where the water goes: the hole
fills, the river below dries to pools, the full hole becomes a lake that
spills on. Almost all ground stays baked; a GPU sim wakes only where
something moves (later pieces). Piece 1 is the CPU side that works out where
water goes from the heights alone (`engine/world/include/giant/world/hydrology.h`):

- **Grid.** `hydro_grid(terrain, from, to)` copies a rectangle of tiles
  into a `HydroGrid` (NaN where a tile is missing: no ground, water leaves
  there, as at the grid's edge).
- **Drainage.** `drain(grid)` fills every pit to the height it spills at
  (Priority-Flood, Barnes et al. 2014) and gives each sample the neighbour (of
  eight) its water flows to, steepest first, and an order from highest to
  lowest. Every sample's water leaves the grid. Ties go by sample number,
  so the same heights always drain the same way. A full basin is exactly
  flat at its spill height; across it (and any flat) water follows the
  flood back the way it came, out over the spill. A river coming in at the grid's edge
  runs inland (an edge sample leaves only with no lower ground beside
  it). About 50 to 70 ms for 512 x 512
  on one core: worker work, never the frame.
- **Basins.** `basin_curve(grid, seed)` floods out from a seed lowest
  first and records how much water stands at each level up to where it
  spills (the sample it runs out to, or off the grid);
  `level_for_volume` and `volume_at_level` read it (a basin filling at a
  known inflow rises by this curve, no simulation).
- **Pools.** A `Pool` is a seed and a level: still water is flat, so that is
  all a lake needs. `pool_depths` writes the depth it gives each sample
  (the eight-neighbour flood under its level from the seed).
- **Flow.** `route_flow` adds sources (springs, a river coming in at the
  edge) down the drainage: flow in cubic metres a second at every sample.
- **River.** `river_network(grid, drainage, flow, min_flow)` cuts the
  samples carrying at least `min_flow` into reaches between where streams
  join (length, drop, the reach below, settled flow, width by Leopold's
  w = 3 Q^0.5). `RiverNetwork::step` carries a change down them: each reach
  a linear reservoir whose delay is its length over the flood wave's speed
  (5/3 of the water's, Manning's depth for the flow), stable at any step;
  `hold_inflow` holds all that comes into a reach, its own and what the
  reaches above bring (a crater at its head taking all of it) and `release_inflow` lets it go (the crater spills). A dry reach
  still takes water in (its speed from the incoming flow), so a refill
  front runs down at its own speed.

**Water from the ground (piece 2).** What the drainage says becomes the
scene's own water, so drawing, floating, swimming, the voxel world, wet
ground and sounds follow it as they follow any lake or river.
`basin_outline(grid, pool, tolerance)` traces the shore of a pool: the
outer edge of the squares round its wet samples (squares meeting at a
corner stay one shore, as the flood joins them), anticlockwise,
Douglas-Peucker simplified (more if over `k_max_water_points`); islands
stay inside, since water is drawn and found only where the ground lies
under the level. `river_path` turns a reach into a river's path: a point
about every `step` metres, smoothed (a sample path zigzags), the reach's
width, the surface at the filled surface plus its depth (across a full
basin, its level plus the depth running over its lip: never rising
downstream), ending on the first sample of
the reach below so rivers join. Two editor commands use them (undoable,
one change each): `fill_basin` (x, z, optional level, radius) makes the
lake the basin there holds, full to its spill by default, and returns the
spill point and capacity; `trace_river` (x, z, flow in m^3/s, radius,
lakes) follows that water down the loaded ground and makes the river,
its speed by Manning's rule, plus a lake in each basin it fills on the
way. Both read the loaded ground within their radius once (about a
second at 1 m samples over 1 km: an authoring command, never in play).

**Water that moves (piece 3a).** Where something disturbs water (a stomp
in a river, a dam let go) it is simulated: the shallow-water equations on
a staggered grid of square cells (core's `shallow_water.h`, in core so
world and render share it as they share wind). Each cell keeps its bed, a
`lift` over it (what stands in the water: a foot, a fallen trunk; water is
pushed off it and flows round it) and its depth; each face the water's
speed across it. A step carries the speeds with the water in the form
that keeps momentum (Stelling and Duinmeijer 2003: a dam break runs out
at Ritter's speed, not the crawl a plain upwind or semi-Lagrangian carry
gives a thin front), speeds them up down the surface's slope with
Manning friction and a Courant limit, moves water across each face from
its upwind side, and scales down what leaves a cell that would give more
than it holds (the virtual-pipes rule): depth is never negative and not a
drop is made or lost but by sources and open edges. A still lake stays
exactly still over any bed. `ShallowWater` is the CPU reference;
render's `WaterSim` runs the same arithmetic in seven compute passes
(water_sim.slang) over a window of up to 8 x 8 pages of 64 x 64 cells,
its buffer made once at load, and a software-adapter test holds it to the
CPU's step for step.

**Water that moves where the ground is struck (piece 3b).** The editor's
`WaterWake` takes the dents pressed since last frame
(`PhysicsState::take_dents`): one in or beside a lake or a river wakes a
window round it (128 cells a side, a quarter of the dent's radius a
cell), its water as it stood on the ground before the dent, on the ground
as it is now, so the water falls into the hole and rushes in to fill it;
a river's starts at its flow. A sponge of cells round its edge is held at
the water's level there (`ShallowWater::hold`, `hold_rate`: pulled harder
toward the edge): the lake or river beyond, giving what the hole takes and
taking in the waves that run out instead of sending them back. A river's
window is the river as it was made while nothing disturbs it: the band
calms its water to the river's own speed there, not to rest
(`ShallowWater::set_held_velocity`, `hold_speed_x`/`_z`; through the
window's edge, a wall otherwise, held cells let it in and out at that
speed), and the bed is as rough as keeps the river at its speed down its
own slope (`set_roughness`: Manning's n = depth^(2/3) sqrt(slope) /
speed, by depth over the river's cells as woken where its surface
falls, 0.01 to 1; a window with no river in it keeps 0.03; one n for the
whole window). Not yet: a river running across the grid's diagonals or
round a bend stands up to 0.3 m over its made surface (the cells' stair
of a bank drags), and one made level over a falling bed or uphill does
not hold. Without the two a river 1.2 m deep at 2 m/s down
1 in 100 started from rest at the band, dropped to 0.6 m just inside,
stood up in a wave halfway and came over its banks at the far side (seen
on the first build run on a real GPU); with them it holds 1.19 to 1.22 m
and 1.95 to 2.03 m/s from end to end. (Asleep again, such a window
leaves no lake where a river covers its water to within half a metre:
running water heaps up a hand over a hole in its bed, which is the river
still, not a pool lying on it.) Dents
inside it change its ground (`WaterSimInput::bed`: the water over them as
deep as it was); grown characters' feet standing in it
(`FootfallState::feet_now`) are columns out of the water from the ground
up (`lift`), `set_lift` pushing the water a rising cell takes off to the
cells beside it that are not rising. The renderer steps it by the game's
clock in steps short enough for `max_speed`, at most `max_steps` a frame
(past that it runs slower than real time, never over budget), and draws
its surface with the rest of the water, from the GPU's own numbers (a
compute pass writes the water pass's vertices: a quad a few cells, at the
wet cells' level, carrying their velocity, slope and white water); the
scene's water is cut out of its rectangle (`WaterMeshes::set_cut`). One
window at a time, awake until it has gone still (piece 4a, below) or the
simulation stops.

**Floating on the water that moves (piece 3c).** What floats and swims
reads the window, not the lake it was cut from. Each frame the renderer
copies the surface it made for drawing (the vertices: a height and a
velocity a corner) into one of three readback buffers
(`WaterSim::keep_surface`), and `Renderer::water_sim_surface` gives the
newest the GPU is done with (three or four frames old by the time the
physics steps on it; no wait, no stall; none on the null device). The
editor's `WaterWake::float_on` hands it to
`PhysicsWorld::set_moving_water`: inside that rectangle the physics'
water is the window's, corner by corner (blended between four), in place
of the scene's lakes and rivers; a sea over it is the sea still (the
higher of the two). So a hole struck in a lake is dry until it fills
(what floated there falls to its bed, and rises with the water coming
in), waves lift, and the flow carries. A lookup there is a few array
reads (cheaper than a lake's shore); reading a surface and giving it is
about 0.1 ms a frame at 128 cells a side, 0.5 ms at the most (512). All
the bodies in the window are woken when it comes and when it goes; while
it stays only those its surface passes (where a corner's level has moved
2 cm since they were last woken, one box of them a quarter second), so
one asleep on a dry bed is lifted when the water reaches it and what
rests under still water sleeps on. A surface from another window is not
taken; corners over no ground are dry; with no new surface for 8 frames
(it is made while the water is drawn), or once the window sleeps, the
physics has the scene's water everywhere again. The sound of water and
swimmers use the same lookup. Not yet: the surface's slope (bodies do
not lean with its waves), and water beside a standing foot reads up to
its lift high.

**Live water in the editor (water reacting, piece 3a).** While not
simulating, `WaterWake::follow_edits` compares the scene's water each frame
with the last: a lake or river added, or its level, shore, path or flow
changed (not a look; not the sea or the ground recipe's own water, which
the recipe makes exactly) wakes a window over what changed, before and
after, with a margin of 15 % and at least 8 cells (`wake_edit`; cells of
`Settings::spacing`, else the box over `cells` less 16, 0.5 to 4 m; too
wide for 512 cells at 4 m, the new shape stands at once as before). A body
removed wakes nothing while all is asleep (it is simply gone); while water
already moves for an edit, its removal counts, and its water drains. It
starts from the water as it was on the ground as it is now (woken already,
from its surface as the GPU last finished it, level and flow, so a drag
carries on), holds its cells that are water after the edit at their new
level (`edit_pull`, 1 a second) — a lake or river added fills from nothing,
a changed river's ends are held at its new levels — and those round its
side at the scene's (`pull`); cells whose water before was a body's that
no longer stands over them (taken away, a shore drawn in, also inside
another body's outline under that one's level) are let go and drain, and
go on draining when a later edit wakes the same window (the last body taken
away stops it: nothing is baked). The rest runs: raised, a lake climbs
its shore and floods what lies under its new level; lowered, it draws back
and a hollow keeps what ran into it; a river's new bed fills and runs. A
body's outline over ground higher than its level holds nothing there.
Roughness is fitted to the water as it will be. Edits close together wake
it again at most every quarter second, in the same window while what
changed fits it (8 cells to spare), so a long drag does not walk or grow the
window; an edit far from what moves (`near_edit`: over 32 m or a quarter of
the larger box's side away) lets what moves stand as its shape and wakes a
window of its own, so edits across a big map do not stretch one coarse,
slow window over them all (the cells look only at the bodies their row
crosses, so a window over many lakes stays cheap to wake); a body far off
only taken away is simply gone, and what moves goes on. Edits waiting
together (made within one rewake) are gathered as clusters (`gather`):
those near what moves wake it again with it, else the last edit and those
near it, grown while any is near; the rest stand as their shape at once.
Ground edited near water wakes it too (piece 3b): tiles within 16 m of a
lake, of a river's stretches (each its own box, not the river's bounds)
or of what moves (those first) are watched by version (at most 8192),
with their heights kept (16 MB at most) so a changed tile wakes only over
the samples that changed, and only with a body within 16 m of that (or
what moves, within 16 m of its box); where what changed reaches a tile's
side, the tile past it is looked at too if its version is newer than the
last look (`Terrain::latest_version`), so a channel dug out in one stroke
is followed past the tiles watched. The water then starts as it stands,
on the new ground: dug beside a lake, it runs into the hole; raised under
it, the water over the raised ground is less (none above the lake's
level) and is not pushed aside. It bakes as an edit's does. Tiles
streamed in or out are no edit (the watch is made afresh); ground changed
while playing is no edit, though keeping a play's damage after it
(`keep_damage`) is. The watch is looked at only when the terrain's
`edits()` moved, against the ground as last watched before water changed
that frame is taken in, so a dig and a water edit together both count. A lake's level alone dragged further (`shift_levels`) only moves
its held cells' levels (a new `hold_version` uploaded), nothing woken,
unless a held cell would come to stand under its ground or the bodies are
no longer the wake's. It runs on the
editor's own clock (the game's stands still while not simulating), and
never moves the editor's ground (no dents, feet, slides or carving).
An edit's water runs faster than real time (piece 3c: `edit_speed`, 8
times by default, as far as 2 million cell steps a frame allow, at most
0.9 s of its own a frame and never more than the GPU's steps take, so its
clock still tells the water's own seconds for lying still; at 1 the steps
a frame stay `max_steps`): a raised lake is ready to bake several times
sooner (about 6 in the CPU test). Its waves and flow play like a
time-lapse while it settles; `edit_pull` and `still_for` are in the
water's own seconds. The Water panel has a Settle speed slider.
Nothing is copied while playing, and the first frames after playing are no
edit (the physics puts the saved water back). Settled (as below) and
nothing edited for half a second (`ready_to_bake`), the editor runs
`settle_water` (which fails while water moves, while an edit waits to be
followed, or for another scene's water): `leave()` as a game's, then
`WaterWake::standing` lets go of any lake with lower water just outside its
shore over ground lower than it (the sheet still draining down a bank the
lake drew back from, which would go on: dropped in turn until all left
stand in hollows of their own); the rest are added to the scene as their
own undo step, and it sleeps (`baked`: the bake wakes nothing, and nor does
undoing it). With something to redo (an edit just undone) the editor lets
the water go instead of baking (`let_go`): a new step would throw the redo
away. Playing, another scene, or `set_live_water` `on` false ends it
(`on` true also switches the moving water on). `get_live_water` reports
it; the Water panel has its switch and whether water is moving.

**Still again: it sleeps, and leaves a lake (piece 4a).** The window does
not stay awake. `WaterWake` compares the surface read back for floating
against the one half a second of the game's clock before (a frame apart
the camera-relative rounding alone would read as moving), on the corners
the water reaches both times (a corner with no wet cell round it is
written half a metre under its ground, so a shore's film coming and going
would read as half a metre of wave): when no corner's level moves 5 mm a
second and no corner's flow changes 0.05 m/s a second for 5 s
(`Settings::still_*`), with no foot in it and no new dent, it is
`settled()`. With no surface read for over a second (the water not drawn)
the count starts again. Then `leave()` makes the scene's water of what it
holds and the window sleeps: water over ground the scene's water already
covers as high is the scene's own again (a lake or river is drawn and
found wherever the ground lies under its level, so a hole struck inside
one needs nothing); water standing where the scene has none (a crater
beside a lake that broke into it, a hole wider than its river) becomes a
lake a joined patch of the surface's squares (wet at all four corners,
5 cm deep, neighbours within 10 cm of each other's level: two ponds a step
apart are two lakes), at its level (beside the scene's water within 10 cm,
at exactly that water's), its shore traced on the window's ground
(`basin_outline` over the patch's own squares and the ring round them),
looking as the water that woke it. At most 8 a window, the biggest;
patches under 4 m^2 are let go. It is one frame's work: the scene's water
is looked up as a wake looks it up (`WaterOver`: bounds first, a lake's
shore crossed once a row), 16 ms for the widest window (512 cells) by a
400-point lake in a debug build with sanitizers, a sixteenth of that for
the default 128. `PhysicsState::leave_water` adds them to the scene's
water and keeps them aside as it keeps the dents: stopping takes them out
with the dented ground, and a save, an undo, a redo or any command that
changes water or terrain works with them out of the way (`GroundAsSaved`;
they go back where they were), so none ever becomes the author's by
accident, and none can be edited by command while it is only left. So
afterwards the crater is a lake like any other (drawn, floated on, heard,
in the voxels) and costs what one costs. A hole still filling slower than 5 mm a
second is left part full and fills on asleep (piece 4c, below). Not yet: game saves keeping
these lakes (piece 7).

**The river below runs dry, and fills again (piece 4b).** A window woken
in a river finds where the river's path leaves it (`WaterWake::outflow`)
and what the river carries there as woken, and twice a second reads off
the surface how much water the struck ground still lacks (over the cells
a dent lowered, how far the surface stands under the water as it was
woken): how fast that is made up is what the hole takes, and `running`
is what it leaves of the river (1 while it takes under a tenth: water
rocking in the hole). It is measured on the hole alone because the
window's own through-flow settles to what its held ends and its bed make
of it, not to the river's flow as authored. `RiverBelow` runs the river
beyond by it: the path from the window's side on down cut into stretches
of about the river's width, each a reach of a `world::RiverNetwork` whose
inflow is held at `running` times the river's flow, stepped on the hydro
clock (`Settings::time_scale`, 10: the river's model only; the window's
water stays real time). Each point's surface stands as deep over its
ground as its flow makes it (depth as flow to the 3/5; dry, a tenth of a
metre under the ground). So while a crater takes the river the bed beyond
empties from the window's side down, and once it is full, or the window
sleeps, the front runs back down it and the river is the saved one again,
point for point (the test, with the CPU's solver in the GPU's place: a
crater 8 m across and 3 m deep in a river of 18 m^3/s takes all of it for
5 s, the 120 m below are dry at the window in 3 s and full again in 15; a
footprint that takes next to nothing leaves the river alone). The
window's own water follows at its side: the cells held at the river's
level there are held as much lower (`WaterWake::lower_outflow`,
`WaterSimInput::hold`, `WaterSim::set_hold`: one upload a change), so the
stretch between hole and side drains and fills with it. The scene's river
is changed through `PhysicsState::run_river` ten times a second at most
and only when a level moved a centimetre; its path as saved is kept aside
as the dents are (stopping puts it back; saves, undo and commands that
change things see it as saved; changed by its author meanwhile it is
theirs). Each change is one river's strip cut again (`WaterMeshes`: 0.04
ms for 300 points) and the physics told of that body alone
(`PhysicsWorld::set_water_levels`: the moving water stays as given, and
only what lies in that river is woken); the voxel world takes changed
water every 30 frames at most (it makes a whole body's bricks again), and
a wake looks a river up by the stretches crossing each row (`WaterOver`),
so a second footprint in a river cut into thousands is as quick as the
first. Not yet: one river at a time (a window taking water from another
river, or at another place on this one, starts it again from full, and a
window woken on a river running low keeps its sides as low until it
sleeps); cells of the hole near the window's side feel the side's own
fall and rise, which can keep a river a little under full while the
window is awake; a river carrying under 0.5 m^3/s is left alone; the
physics still sets all its water again at each change (whole rivers of
thousands of points cost there); only the river that woke the window (another crossing the same
side is held as it was); commands that only read (`get_water`, the world's unsaved
mark) see the river as it runs, as they see piece 4a's lakes; the far
ground and navigation following the dry bed (piece 7). Not seen on a GPU
yet: the loop is proven against the CPU's solver, which the GPU's is held
to step for step.

**A hole still filling keeps rising asleep (piece 4c).** A crater filling
over a sill rises slower than counts as moving, so the window sleeps and
leaves it part full. `WaterWake::watch` keeps how fast each corner's level
rose between its last two looks, and `leave` gives, for each lake left
that was rising over half a millimetre a second and not joined to the
scene's water (`take_rising`): that rate, and its hollow, flooded on up
from its level as left, the lowest square round it first (through any of
a square's eight neighbours, as shores are traced), filling the dips
behind a saddle as it comes over it. The flood ends, and the lake will
stand, where it first meets other water (the scene's, looked up as the
flood comes to it, or another lake left: two craters each with water
rise to the saddle between them), runs off the window or its ground, or
stands level with the water that woke it. What is kept is how much more
the hollow holds at each level (a `world::BasinCurve`) and the window's
ground round the squares flooded, a sample a square, other water standing
in it as walls at its level. `LakesFilling` takes what raised the lake
that fast over its area as left as its inflow and lets that go on coming in on
the hydro clock (`Settings::time_scale`, 10, its own setting, as the
river's model has its own): the lake stands as high as its hollow holds
the water (`world::level_for_volume`: it climbs slower as it widens, and
waits at a saddle while the dip beyond fills), and its shore is traced
again on that ground (`world::basin_outline`, 1024 points at most) as it
climbs, until it is full. The scene's lake is changed through
`PhysicsState::raise_left` (it stays one of those left: out of saves,
gone on stopping; changed by its author it is theirs), four times a
second at most for all such lakes together, twice for any one, one a
frame, and only once it rose 2 cm (or is full). Each change is that
lake's mesh made again and the physics given its water again
(`PhysicsWorld::set_water_levels`, which sets all its bodies up again as
for the river; what sleeps in the lake is woken only each quarter metre
it rose, so debris on its bed is not kept awake). One raise on the widest
window (a crater 120 m across in 256 m) is 5 ms in a debug build with
sanitizers, the physics included, the mesh and the voxels not; the frame
the window sleeps in takes 65 ms there in place of 27 (the hollow's
flood). While a window of moving water is awake again the lakes wait (the
window would sleep at once were the scene's water changed under it) and
fill on when it sleeps. Not yet: the level steps (2 cm and more, more
with several lakes filling at once: nothing eases it between); the voxel
world makes a rising lake's bricks again up to twice a second while it
fills, and the physics all its water (both measured in the water gate,
piece 8); a lake touching another left only at a corner, level with it,
is held where it stands; a dent struck in such a lake since is not in its shore (its
ground is the window's as left); the inflow stays what it was when left;
a hollow reaching past the window's side fills no higher than where it
meets it; a hole in a river's own bed is the river's water, not a lake
left; not seen on a GPU yet.

**Loose ground slumps (piece 5a).** A crater's wall is steeper than soil
holds, and under water it holds less. `core/ground_slump.h`
(`slump_ground`) is one pass of that: each pair of cells side by side
where the higher stands steeper over the lower than it may (0.8 dry,
about 39 degrees; 0.45 where either is under 2 cm of water or more, about
24) moves a share of what is too much from the higher to the lower, so the
ground's volume is kept and only its shape changes. Only loose ground
moves: a pair slides where one of the two is loose (lowered by a dent,
wet or dry, or slid already) and the other is free to be, and both are
loose from then on. A pair that stood steeper before the dent than the
slope it may (the ground as it lay at rest, kept from the window's
waking) holds that steep: a bank authored steeper than wet ground holds
is stable as authored, and only what the dent made steeper slides.
`WaterWake` leaves free the ground within twice a dent's reach of its
middle and fixes the rest, so a crater's wall eats back into its bank
that far at most (the test: a footprint 1 m deep on a lake's bank
authored at 0.6 slides 21 m^3 round itself, the bank beyond 11 m is as
authored, and the window sleeps a second later than without). `WaterWake` runs
a pass on its window's bed every eighth of a second of the game's clock
(once a second while nothing moved), over the box of its loose cells only,
with the water over each cell as the surface last read back has it. The
bed that moved is the renderer's from the next frame (one upload, as a
dent's), and the water follows its bed by itself: ground sliding into a
pool lifts the water over it, which runs off level, none made or lost
(the test, with the CPU's solver in the GPU's place: a crater 12 m across
and 4 m deep in a lake's bed, walls 0.95 as struck, slides 71 m^3 in 176
passes to 0.45, and the window sleeps no later than without). The window
stays awake while some cell still slides 2 mm a pass; the last creep under
that may be cut short by its sleep. The terrain takes what slid
(`WaterWake::take_worn`, `PhysicsState::wear_ground`) once a second while
ground slides (each cell's move of a millimetre and more; less waits for
more) and what is left when the window sleeps: each terrain sample by the
loose cells moves by what the four cells round it moved (where the
terrain's samples lie further apart than the cells, by the mean of the
cells in its own square, so no ground is made or lost), through the same
`GroundDamage` a dent goes through, so
the ground drawn, stood on and walked follows, stopping puts it back as
authored and a save in between does not hold it. Another scene, or the
simulation stopped and started between two frames (`PhysicsState::runs`),
and what slid is gone with the window. What the hole takes of a river
(piece 4b) is read against its ground as struck, so ground sliding into a
dry hole is not taken for water. A pass over a loose
crater 160 cells across is 8 ms in a debug build with sanitizers (a
footprint's few hundred cells: far under a tenth of that). Not yet: the
terrain's tiles (their meshes, collision, relief, scatter and paths) are
made again each second while ground slides in them, what rests on them
woken each time
(the live height offset on the GPU that would spare that is piece 5c);
between those the ground drawn is up to a second behind the water's bed;
one slope for all ground (no rock, no
sand); a window woken in the very frame another went to sleep reads its
ground before that one's last slide is in it; ground slides only inside a window of moving water (a dry crater
far from water keeps its walls); game saves keeping slid ground (piece 7).
Not seen on a GPU yet.

**Fast water carves its bed (piece 5b).** Water running fast over loose
ground drags it along. `core/ground_carve.h` (`carve_ground`) is one pass
of that balance (Exner's): each cell's water carries `carry` times the
square of its speed over `still_speed` (0.02 m^2/s and 1 m/s) the way it
runs, each side of a cell is crossed by the load of the cell the water
comes from, and the bed falls by what leaves less what comes. Where water
speeds up (over a hole's upstream lip, through a breach) the bed is cut;
where it slows (inside the hole) it builds up; running evenly as much
comes as goes, so a river's bed lies as it is. What crosses a side leaves
one cell and comes to the other whole, so the ground's volume is kept: a
cell gives up 10 cm a second at most and 1.5 m in all, and takes no more
once built on as much (`most`, `deepest`), and nothing crosses into a
cell whose water is too shallow to carry (under 5 cm: banks and dry
ground are not built on).
Only free and loose ground changes, as it slumps; fixed ground and all
round the box is the river beyond, which takes what comes and brings what
its water carries. `WaterWake::carve` runs it at the head of the ground
pass (so a cut too steep slides in the same pass) over all the ground
free to move, once for each surface read anew (every half second: the
speeds read are the water's answer to the last cut, and with none read
nothing is cut), each cell's depth and velocity the surface's corners
round its middle weighed by how near. What it moves goes the way slid
ground goes (the window's bed, then the terrain each second through
`PhysicsState::wear_ground`); cut or built faster than 1.6 cm a second
it keeps the window awake, for 60 s of such cutting after the last dent
at most. Measured on
the CPU's solver: a hole 4 m wide and 2 m deep in a 3 m/s river has its
upstream wall built up 20 cm and its lip cut 3 cm in half a minute
(15.2 m^3 cut and built together in 54 passes) and then rests; the window
goes still after 144 s, as without carving (142 s); a 0.8 m/s river moves
1.7 m^3 as it first pours in; with the surface read every other cell at
half a metre the same within a few percent (9.6 against 9.8 m^3, the
beds 2 cm apart at most). A pass
over the free ground of a hole 10 m wide at 512 cells (some 190 cells
square) is 35 to 50 ms in a debug build with the sanitisers, twice a second;
the core pass alone, optimised, is 0.5 to 1 ms over that box and 5 to
10 ms were a whole 512 window free (only under a dent as wide as the
window: to be spread over frames if piece 8's gate shows it). Not
seen on a GPU yet. Not yet: sediment is not carried as a cloud in the
water (what a cell loses its neighbour downstream gains in the same
pass); banks above the water are only undercut through the slide; one
`carry` for all ground.

**How it looks and sounds (piece 6).** The moving water carries what the
ground gives it: `WaterWake::mud()` (0 to 1) goes to a half with a dent
struck in the window and up with every cubic metre that slides or is cut
(all of it at 4 m^3), and settles by half in 8 s while ground still
moves, in 1.5 s once it rests; the window does not sleep with more than
a twentieth left (`settled()`), so the scene's water drawn again
changes little to the eye (mud delays sleep for seconds only: once
carving alone has kept a window awake as long as it may, nothing more is
stirred in). With more than a hundredth, and room for one more
look, the editor gives the window a look of its own for the frame
(`WaterWake::look_for_frame`, `muddied`: the scene's water's look, more
turbid and toward wet earth's colour, after the scene's looks; the voxel
world keeps the scene's). Water falling is white as fast water is:
`water_sim_mesh.slang` whitens a corner from a surface sloping 1 in 4,
all of it by 1 in 1, where it runs 0.5 m/s and more (over a hole's lip,
down a breach; not a film standing on a steep bank), beside the 2 to
6 m/s it had. And it is heard: `WaterWake::rush()` is where the surface
last read runs fast (2 m/s and more over the speed the water there was
woken at, corner by corner, which is heard as the river already) and how
much of it does (20 m^2 as loud as 1, 3 at most; none once no surface
has been read for over a second and three updates, and such a window
does not count as still either: it does not sleep on a surface it has
not seen),
and `hear_rush` (audio_state.h) adds it to the rivers heard, by 1 over
its distance from where it is. Measured: a crater 12 m wide struck in a
lake is all mud while its walls slide and under a tenth about 26 s after
the dent. Not yet: mud is one value for the window (not a cloud that drifts
downstream) and the camera under the window sees the scene's water;
water white only for falling slowly is not heard; no spray or splash
particles from the water that moves; the mesh's white water has no test
(it is made on the GPU), and none of it has been seen or heard on a real
GPU and speakers.

**The valley gate (the recipe's showcase).** `tools/valley_gate.py` makes a
valley two kilometres square with one `set_ground_recipe` call and no hand
sculpting: a 16-bit height map it writes (`.r16`, a texel every 2 m: a
valley falling east, a basin half way down, a shelf below it and a steep
fall) imported, rolling noise, ridged hills along the north, terraces on a
south slope, rain over 512 m of the north slope, a river down the floor
(it falls into the basin, stands there as lakes, the basin's reaching back
through the cut it makes in the shelf, and steps down the fall) and a road along the south side. Scatter rules alone
place stones along the river's banks and the basin's shore, trees kept 14 m
off the stones and 8 m off a hidden layer along the road (overlap rules),
and bushes. It times the recipe (8 s at most, 20 s on CI's null device: about 2 s in
a release build), checks no river runs uphill, the
water is made (river bodies and a lake at least 1 m deep, all marked
`from_recipe`, nothing left out), the bed carved under the map and the
road flat across, then flies down the river low and climbs to 400 m
looking back up the valley, held to the gates' frame times, with no water
dropped, no lake broken and the lake mirrored at some stop over it. Every
scatter cell is placed before the flight (the ground is no wider than the
scatter's reach), and the overlap rules are not checked, only that each
layer has things. It saves three
pictures (`valley_gate_river`, `valley_gate_lake`, `valley_gate_high`).
On CI's null device it flies half the stops and checks all but the speed.

**The stomp gate (piece 8).** `tools/stomp_gate.py` strikes rivers on a
real GPU and times the water that moves from each blow until it sleeps:
a calm river struck in its bed, again beside that while it moves, on its
bank and by a giant (a 10 m radius, a window 320 m a side), then a river
full to the brim and a fast one. It holds every stage to the gates' frame
times, the water to sleeping within three minutes of its last blow, its GPU
passes while awake to the budget (1 ms on a mainstream card; a quarter of
that on any other, taken to be four times as fast: the budget has not been
measured on the card it is meant for yet), the ground to being written to
about once a second while the water moves and not at all asleep, and the
river to running low below a filling crater and standing as it did after.
It reads `get_physics`'s `moving_water` (`moving_water_json`: the window
awake, its wakes, stillness, mud, the ground slid and cut, the lakes left
and raised, the river run low below) and the frame's `water.sim` (steps,
cells, behind). On CI's null device no surface is read back and the water
never stills: there it checks the blows wake it, dent the ground and are
undone by stopping. Not covered yet: a lake left rising behind a sill, and
what dented ground keeps loaded in a streamed world. Found
with it on the CPU first: a river full to its banks never slept after a
blow (what the blow throws over the banks lies there as a film that
creeps for minutes), so water no more than a film (`k_film`, 5 cm) over
all the ground round a corner keeps the window awake only half a minute
(`k_film_seconds`) past the deeper water lying still: such a river sleeps
in about 80 s. Thin water is still judged for that half minute because a
shallow hollow trickling full looks the same; one still filling over a
sill when the window sleeps is left as a lake rising to the river's
level (LakesFilling). Found with it on a GPU: a giant's crater (10 m
in radius, 4 m deep) in a running river never slept, because the
river cut it for ever and its walls slid after the cutting. The bed is
now cut only as long as cutting may hold the window awake
(`k_carve_awake`, 60 s) until it is struck again, and ground creeping
too slowly to be seen stirs no mud in (over cells metres wide such a
creep is cubic metres a minute, and the mud never settled): such a crater
sleeps in under two minutes.

## Navigation

`giant/nav/nav.h` says where people can walk and finds the way. The
walkable ground is a grid per world cell (64 m): 128 x 128 samples 0.5 m
apart, each with the height one stands at and whether one can. A sample is
walkable where the ground is no steeper than `max_slope_degrees` (40),
nothing is in the way from `step_height` (0.4 m) above it up to
`clearance` (1.8 m), and it is `agent_radius` (0.35 m) from what is
(obstacles, oriented boxes, grow by it). Low things (a kerb, a slab) are
stood on: their top is the height there. Where there is no terrain, the
ground is the lowest obstacle top with no lid too low over it (a floor
plane, a deck, not a footing under the floor). `build_tile` is pure (any
thread): about 1.6 ms a tile, sampling the terrain once on a grid a sample
wider than the tile for the slopes at its edges.

`PathSearch` is A* over the samples of the tiles there are (8 ways, no
step higher than `step_height`, no corner cut past a blocked sample), in
slices of `advance(nodes)` (rule 9: about 0.45 us a sample, so a frame's
1536 cost about 0.7 ms), from and to the nearest walkable samples within
`snap_distance`. What it knows of each sample is kept densely, per 8 m block of a tile reached.
Reaching a tile not built it stops in `missing` (that cell): build it and
advance again. A path found is pulled straight where the way is clear
(corners only where it turns). It gives up at `max_nodes` samples (about
0.8 km of open ground across, far less among hills and trees).

Links (`nav::Link`, `NavMap::set_links`; authored as `world::NavLink`, saved
with the scene or world under `nav_links`, and made with `set_nav_link`) are
moves the ground does not give: a jump over a gap, a drop off a ledge, a
climb. Each joins the sample under one point to the sample under another,
one way or both, costing the distance and `cost` metres more. The map keeps
them by the sample they leave, the sample they come to and the coarse block
of either end, plus the set of cells that hold an end, so a search in a world
with no links (or in a tile with none) pays one test a node. The same links
set again change nothing; a real change starts running searches again
(`links_version`), without counting against the times a search may start
over. The fine search takes a link when it closes the sample it leaves
(`Seen::from` 8, the sample it came from kept in a small map), waiting for
the far end's tile like any neighbour's; the walk back and the pull keep a
corner at both ends (`path_links()` marks the far one) and never pull a line
straight across one. The coarse map joins the two ends' regions the ways the
link goes, with its `cost` on that step, so a long trip takes or leaves a
link as a short one does and one against a one-way link goes round at once.
The look round a walled-in end steps back over the links that come to it.
`NavState::follow_links` gives the scene's enabled links to the map when the
list changes (a compare a frame: two empty lists in most worlds; commands
that send many walkers in one frame compare once). A link's id in the map
is its place in the scene's list. `WalkerState` walks a way with links a
stretch at a time: the follower gets the corners up to where the next link
is taken, the rest waits (`Walker::rest`). Arrived at the link's start, the
walker crosses: the character is moved along a line (`crossing_point`: an
arc for a jump, a fall for a drop, straight for a climb, a drop taken
upwards climbed) for as long as that takes at its pace, with no steering and
no stuck test meanwhile, then it is given the rest and walks on. It waits up
to 3 s while someone walks where it would land. One at a time: while
another is over the link, either way, it waits at its end for as long as
that takes (a crossing always ends), unless the link is `together` (a wide
gap a crowd leaps). `WalkerState` lists the links in use once a step
(`m_over`, a scratch list, each link told by its two ends, so the list of
links may change under a crossing): who is over each, and the longest
anyone has waited for it. The turn is the longest waiter's; one beginning
to cross marks the link, so two in one step cannot both begin. A wait not
gone on with at the next look is over (`waited_at`: pushed off the start,
stopped, failed). Those in line are not stuck while their link is in use:
near its start, or right behind one who is in the line (`lined_at`, handed
back along the line a walker a step), so a line of any length, trailing
any way, holds; one kept back by something else is stuck as any. One that
lands in the line for the way back has the queue's patience until it is
8 m clear or sent anew. The follower's rule that one standing nearer the
end ends a walk (`pack`) is for a crowd sent to one spot:
`nav::Neighbour::in_line` switches it off for a neighbour, and
`WalkerState` leaves it on only between walkers whose ends are within a
metre of each other, once the other has come to rest (arrived or failed).
Before, any walker standing nearer one's end ended one's walk on the last
stretch, metres short, and some of a crowd never set off because those
beside them had not yet. Near its end a walker kept from it by one
standing there is not sent to look for its way again: the near-end rule
ends its walk after 10 s. (Stress: 16 seeds of 52 walkers at a ladder both
ways, a plank and a wide gap, the plank drawn up for a while and walkers
taken out of the world in mid-air; 200 at one ladder; 20 from each side of
one; the list of links changed under a queue. Never two over a link that
takes one, every walker at its own spot, none given up. 200 take 5.2 s
each where a climb takes 4 to 6, the longest wait 31 s. Known: a crowd
sent to one spot stops in a trail behind the first to
come, not in a ring round it.) Over a link, a save or a new
way asked for goes by where it lands (`standing`, `from_where`). A link
taken away, switched off or moved before a walker reaches it is not
leapt: at its start the walker checks that the link in that place of the
list is on and still joins where it stands to where it would land, and
otherwise looks for its way again from there (failing with `no way` when
there is none); one already in the air lands. Limits: the
crossing is drawn at the physics' steps (not eased between them), the
character still stands in the world as it is moved, and animation sees only
its speed over the ground. Cost: 2,000 links far from a way change nothing a
search can measure; nothing is allocated per frame.

Over a link a walker's character plays a clip of its own file
(`LinkClips`, `link_clips.h`, after the walkers' step and before the
animation's update): the one the link names (`NavLink::clip`), or with none
named the clip called as the way it crosses, `jump`, `drop` or `climb` (a
drop taken upwards is a climb), so a character that has clips of those
names leaps and climbs with nothing set (a scene made before plays them
too; a link that names a clip the file lacks plays none). A jump or a drop
plays once at the speed that ends it with the crossing (`LinkClips::fit`;
0.05 to 20 times its own, over the character's tempo: one grown plays its
clips slower, and its leap still ends as it lands); a climb goes round a
whole number of times over what is left of the crossing (a link's own clip
on a ladder, the kind's own whenever the crossing is a climb). Only a
character animated now and showing its own animation is played: one with
nothing to play or past the animation's budget is moved as it stands (and
takes the clip up as far in as the crossing is if it becomes animated part
way over), one a command plays keeps that, and a pose held from outside (a
ragdoll) shows instead. At most 8 clips begin a frame (each play poses its
character at once: 200 begun in one frame took 10 ms), the rest of a crowd
leaping together over the next frames. A file with no such clip is asked
once a crossing. When the crossing ends, or the walker goes, its own
animation shows again (`AnimationState::end_play`: as `restart_saved`, but
morphs a command holds stay held and a face goes on speaking); a clip a
command played over the crossing's meanwhile, or a saved animation set
meanwhile, stays for the rest of the crossing and after. View state: not
saved, and nothing a save depends on. `get_walker` tells the clip
(`crossing.clip`). (Stress: 48 characters to and fro over a ladder, a
plank and a gap for five simulated minutes, three seeds, while commands
play other clips on them, saved animations are set, characters are hidden,
deleted and stopped, links are removed and name other clips, and the
simulation is turned off and on: about 465 clips over 770 crossings; every
frame whoever plays a crossing's clip is over a link, what a command
played is still playing, and afterwards nobody plays a crossing's clip.
1.6 us a frame for the 48. Six changes that break a rule each, made to the
code by hand, each failed a test. Limits: a clip's own movement of the
hips is not taken out, so a leap animated forward travels twice; the clip
is not matched to the arc's height; a command that plays the very clip the
crossing plays cannot be told from it and ends with the crossing; not
tried: a ledge climbed back up, people with activities at links, a save
loaded in mid-air.)

While editing, the viewport draws the links (`nav_link_view.h`,
`set_nav_view`, `get_nav_view`; `ViewportTools::draw` returns before them
while playing): each the way a walker crosses it from `from` (a jump's arc
and a drop's fall as `WalkerState::crossing_point` has them, a climb's
straight line), an arrow head where it lands (both ends of one taken both
ways), a tick at each end and, within 40 m, its name; yellow jumps, orange
drops, blue climbs, grey when switched off, fading over the last third of
`distance` (150 m, to a link's nearest end or its middle; 512 links at most
by default). `nav_link_lines` turns the scene's list into lines in window
points (as `project_to_window` puts points), cut 5 cm ahead of the camera
and clipped to the window and 16 points round it along the line itself
(Liang and Barsky), so a link running past the camera is drawn where it
is; a head is drawn only at an end that is itself in view.
`ViewportTools::draw_links` hands the lines to ImGui's background list. It
draws nothing itself, so it is tested without a window; the lists are the
viewport's own, kept between frames. View state: not saved. (Stress: 4,096
links of every kind seen 1,200 times, from inside links, from 1,000 km up,
50,000 km from the origin, with fields of view of 1 to 170 degrees and
windows a point wide: every line finite and within the window's margin,
and every link wholly in view has each piece of its way where
`project_to_window` puts it. Seven changes that break a rule each, made by
hand, each failed a test. 0.16 ms a frame by default in the middle of
4,096 links, 236 of them drawn. The smoke run checks the editor itself
draws one and stops when turned off.) Limits: a link is drawn at the
heights it was given, not at the ground's own there (which walkers use);
the lines are not hidden behind what stands in front of them; with more
links in reach than `max_links`, the first of the list are drawn, not the
nearest; a drop taken both ways is drawn as it falls, not as it is climbed
back.

A long way (`SearchLimits::long_trip`, 128 m, or more between its ends) is
searched in two layers. Every tile carries a coarse map of itself
(`build_coarse`, made by `build_tile` on the worker, about 0.1 ms): its
samples in blocks of 16 a side (8 m), each block's walkable samples in
regions one can walk through without leaving the block (about 60 a tile on
open ground; 255 a block at most, the rest sharing the last). The search first asks whether the regions round the end close
without the start's (256 of them at most: an end in a pen fails at once),
then runs A* over the regions, a region's neighbours found by looking along
its block's edge (counted as 24 samples' work each, about 8 us), the
estimate to the end stepped eight ways as the blocks are (a straight-line
one is up to 8% under every way off the axes, and the search looked over an
ellipse of the map for it: ten times the regions), kept near the straight
line between the ends, a region swum by the share of it that is deep; then A* over the samples of the
`corridor` only: the blocks that way passes and the eight round each, with
the estimate to the end counted double there (the corridor bounds how far
off the shortest way it can go, so it runs along it and does not look over
all of it). Measured on 2 km of hills with 4,000 boxes on them: the samples
alone give up after a million samples and half a second; the layers find
the 3.1 km way in 850 regions and 4,600 samples, 14 ms, no call over
about 1.1 ms at a frame's 1536. Regions join wherever a sample's move either
way does, so where they do not join there is no way, known without a sample
searched; where the samples then find no way in the corridor (a diagonal
move taken one way only), the search starts again over all the samples, as
a short way's. The coarse search reads at most `max_long_tiles` (384)
tiles; once the corridor is made only its tiles are watched for changes.
What a search knows of each sample is kept per coarse block reached (handed
out of chunks of 32 blocks), so a way along a corridor across a hundred
tiles keeps a few megabytes. Not done yet: the estimate inside a corridor is
still the straight line to the end, so a way that winds (a maze) looks over
most of its corridor; many walkers sent the same long way each search it;
and a way through a town past about 2.5 km can pass `max_long_tiles`.

The editor's `NavState` (editor/src/nav_state.h) keeps the map for the
scene: it follows the scene's changes (each fixed entity's boxes, shown or
not, as the physics collides with hidden ones:
cubes, spheres, planes as a slab under their top, meshes as a box inside
their bounding sphere, kit pieces not knocked loose; scatter trees'
trunks) by cell, and a built tile's inputs (the terrain's tile versions and
the scatter serials around it, its cell's entity stamp) are checked a few a
frame: tiles whose inputs changed are built again, two at a time on its own
two workers, from copies, so the scene changes freely meanwhile. Searches
(`find_path`) move on within `nodes_per_frame` a frame, asking for the
tiles they wait for first; the oldest unused tiles go past `max_tiles`
(512, about 50 MB; a rebuild is not a use; the tiles a running search has
read are marked used every 32 frames, so a long way's are not dropped under
it; `find_path` asks at once for the tiles along the straight line of a way
of 128 m or more, so both workers build ahead of its search). A search found over a tile
older than what it is built from is searched again once that tile is
built. A search that read a tile since rebuilt or dropped starts again
(`PathSearch` checks the versions of the tiles it read; at most 16
times, then it fails), and making a
found path (walking back, pulling straight) is spread over `advance`
calls like the search. A kit or mesh change looks at the entities using
it again, 256 a frame; a new scene drops every tile. The `find_path`
command builds what it needs now (bounded), rebuilding a stale tile its
path crosses and searching again (`stale` says one was left).
Water (water piece 7c): a sample with water `wade_depth` (1.2 m: the
physics swims from 1.3 m) or more
over the ground is `deep` (`build_tile`'s `waters`, `world::water_at` a
body at a time over the samples its box covers: lakes, rivers, the sea;
hidden bodies are not there): walkable by swimming whatever the bed's
slope, with no step too high between two deep samples (a steep bank under
water is swum over; the height stays the bed's; a deck stood on over it
is not deep; a bank too steep at the waterline is still a wall, so a
lake with such banks all round is not entered or left; what floats or
stands in deep water is in the way, or stood on, by where a swimmer is,
`wade_depth` under the surface, not by the bed). A step into a deep
sample costs `k_swim_cost` (5) times its length, and a path is pulled
straight only along a line all dry or all deep, so found paths go round a
pond or a crater that filled since, cross a river where the way round is
over five times longer, and reach an end in the water (a follower after
a swimming player, a walker a lake rose round). `NavState` compares the
scene's water each update (it is not tracked) and keeps a box and a stamp
a body: its kind, name, whether it shows, its level in steps of 0.2 m,
its ground to the metre, its shore to 2 m and a river's path as it is, so
a lake rising millimetres a write (`LakesFilling`) builds the tiles under
it again as a step is passed, not each write; a tile's inputs hold the
stamps of the bodies reaching its cell, and its job a copy of those.
Limits: the map can be up to a level step (0.2 m) behind a lake that
stopped rising; a walker already on its way is not sent round a lake
that appears ahead (only searches not yet answered are run again);
a walker steered faster than about 4.8 m/s is taken for stuck while it
swims (the physics swims at 1.6 m/s; followers' 4 m/s passes);
people on the town's routes (`PeopleTravel`) and striding giants do not
ask the map and go through water as before; the swim cost and
`wade_depth` are one size's (a grown walker pays them in water it could
wade); the water moving in a window (a stomp's splash, until it sleeps
and leaves a lake) is not in the map; a bridge high over a bed is an
obstacle, as before.

Dynamic bodies, swinging things, animated meshes, cloth and decals are not
in the map: what moves is avoided by what walks, not by the map. Known
limits: scatter trunks count only where the scatter is placed (within its
radius of the camera), so a far path ignores forests and tiles there are
built again as the camera nears; an entity covering more than 64 cells (a
floor under a town) makes every built tile stale when it changes; felled
scatter trees still block until their cell is placed again;
a mesh is a box (not its shape); one storey a sample where there is
terrain (a bridge over ground is stood on only if within a step).

### Walkers

`giant/nav/follow.h`'s `PathFollower` steers along a found path: towards
the next corner (turning for the one after within 0.6 m, or once nearer
it), slowing over the last 1.2 m and stopping within 0.25 m of the end.
Others near (the nearest 8 within 1.5 m past touching) push it away, the
closer the harder, and one ahead coming at it makes it step to its right,
so two meeting pass left side to left side. A corner is passed once it
is near or walked beyond (along the way to it), so a hairpin is walked
round. Its end taken by others, it gathers round them (below). Given what it
walks on (`nav::Ground`) it is not pushed off a ledge or a bank: it keeps its
own width from a drop to one side, steps in from one nearer, and stops on
none's lip. Its way cutting a corner over a drop (the map's ground reaches a
little past a real edge), it goes along the edge until past it, and a corner
is not left behind while the way on from it leads over one. Pure: the caller
moves it.

The editor's `WalkerState` (editor/src/walker_state.h) makes an entity
sent walking (`walk_to`, body `none`, while simulating) a physics
character, steers each before the physics steps (others found by 2 m
squares) and poses each after (between the last two fixed steps, turned
to face where it goes). Poses go to the scene's drawing (the first rebuilds its cell, marked
moving; later ones move it in place; kept out of the voxel world); the scene keeps where it
was put. `walk_to` finds the way at once when it takes at most 64 tiles,
else NavState searches over the next frames. A walker that moved under a third of
what it was steered to over 2 s of simulated time looks for the way again
(four searches in all, then it has failed); it takes a search's answer
only once NavState has settled it (not waiting on stale tiles). Its
character is as wide as the entity (0.2 m round up to the map's agent
radius) and, for a cube
or sphere, as tall (up to the map's clearance); it carries the entity's id, so shots and raycasts name
it (it is hit as its capsule: no hit zones yet). Others it keeps clear of
are the walkers in the 2 m squares round it (its own first) and the
player. Stopping the simulation (even started again before the next
frame) or another scene lets every walker go; `step_physics` steers them
before each fixed step.

Many sent to one spot gather round it (`nav::PathFollower::steer`). Once
others of its crowd (sent within 1 m of the same spot and come to rest)
stand on its end or in its way there, a walker makes for a place beside
one of them instead: six round each, 10 cm clear, the nearest the spot of
those it can walk straight to and that nobody still walking has the better
claim to (nearer it, or all but on it and nearer the spot). A place counts
only as far out as a full disc of as many would reach
(`nav::gather_radius`, from the room each takes up); with none in sight it
goes on round the crowd to its open side, and is let stand farther out bit
by bit after a lap (a wall takes up a side). Held off for 3 s it goes the
other way round, then looks for its way again (shoved past a doorway),
then stops there (never on the lip of a ledge). With some come to rest at its
spot, those at another as near as twice their crowd's reach count as its
crowd: two crowds side by side are walked round as one. Those a body's height
or more above or below are on another floor and count for nothing. One held up against others on their way too (a jam at a
door) is not given up for a minute, and keeps less room to the others each
time, until it is 3 m on. One at rest shoved up to a drop steps
back in. One striding has the same four tries with others
by it; alone it is stuck at once (its way would be the same again). A walk pushed about by others walking keeps 0.3 of its pace along
its way, or a line of them along a wall would shove one another into it
for good. The ground is what physics has under its next stride (`Underfoot`:
short rays, so any floor will do, one that moves or floats too), looked for only near a drop: once each
0.75 m the nav map is asked whether there is ground without one 1.75 m each
way. Cost, release: 500 walkers 1.2 to 2.5 ms a step (the most while half of
them stand in one crowd and half circle it), 300 0.8 to 1.8 ms; one circling
looks for a place every fourth step. Walker poses go to the drawing in a map of their
own (`scene_frame`'s `walkers`). Known limits: a
walker is drawn in the cell the scene puts it in (one walking far may be
culled with that cell); in a crush on a ledge one may be squeezed over it;
one given its way over a deck with a floor under it loses that way when held
up (the map has the lower floor); no animation is chosen for its pace yet; a stuck
walker's new search waits for frames (not step_physics).

## People (living-world plan LW1a)

The people who live in the world are world data of their own
(`giant/world/people.h`, the types in `scene.h`), not entities: thousands
of small records the scene keeps whichever cells are loaded, since people
cross cells. Three lists:

- `Place`: a named spot people go to (a home, a workplace, a bench) with a
  position, a radius, the way one stands there and up to 8 tags saying what
  it is for. At most 65536.
- `PersonLook`: how a kind of person looks: a skinned mesh file, a height,
  a material, parts' looks, hair and matched clips, exactly what an entity
  drawn for one is given. Many people share one, so a crowd costs a few
  meshes. At most 1024. A look's mesh is among the meshes a scene or a
  world imports on opening.
- `Person`: an id (its own for good: `next_person_id` only rises, and
  undoing a command does not lower it, since a save made meanwhile may
  hold the person), a name, a look, a home (a place, or none), where it
  starts, and a seed telling it from others of its look. At most 65536,
  kept by rising id, so one is found by halving.

`check_place`, `check_person_look` and `check_person` check one;
`check_people` checks them together (names unique, every look and home
there, ids rising under the next). Loading keeps the same limits, so a
loaded scene is one the commands could have made.

Saved in the scene's text and in a world's world.json under `places`,
`person_looks` and `people`; only what is there is written, so older files
read and write the same. People are many, so each is a row
(`[id, name, look, home, x, y, z, yaw, seed]` in `people.list`, beside
`people.next_id`), not an object. The world's streaming carries the
lists (and the routines' and behaviours' below) between the index and the scene as it does water, and counts a
change to them as an unsaved setting.

The commands (`people_commands.cpp`): `create_place` / `set_place` /
`remove_place` / `get_places`, `set_person_look` (which takes a look from a
dressed entity, so every way of dressing a character serves people too) /
`remove_person_look` / `get_person_looks`, and `create_people` (up to 4096
a call) / `set_person` / `remove_people` / `get_people`. An undo step
keeps what its command changed (the place or look at its index, the people
taken out and put in, swapped in one pass through the list), never a copy
of the lists: 65536 people copied twice a command would not do.
Commands run outside the history (C# scripts) may have changed the lists
since a step was recorded, so a step finds its place or look by name (the
index only says where one is put back) and leaves undone what would break
the scene: taking out a place or look people still have, bringing back
people whose look is gone (one whose home is gone comes back without one).

### Routines (LW3 part 1)

What people do through the day is world data too: `world::Routine` (a
name and 1 to 24 `RoutineEntry`s), at most 1024 in `Scene::routines` and
`WorldIndex::routines`, and `Person::routine` names one ("" for none). An
entry begins at an hour (`from`, 0 to under 24, rising through the list)
and holds until the next; the last holds over midnight until the first
(`routine_entry_at(routine, hour)` gives the one that holds,
`routine_entry_ends` when it ends). It says what one does then
(`activity`, a word as a place's tag is) and where (`at`): `stay` where it
is, its `home`, the `place` named, or a place with a `tag` (each person
its own: the nearest to its home), going there at `speed`. This part only
keeps them; part 2, below, has people act on them.

`check_routine` checks one, `check_people` that names are unique and each
person's routine is there. A place a routine names need not be there (a
place may be removed under it: the people stay where they are then), but
`set_routine` refuses one that is not there when it is set, so a typing
slip is told. An undo that would put back one more place, look or
routine than a scene keeps is left undone. Saved as `routines` in the
scene's or the world index's text (an entry's `at` and `speed` only when
not `stay` and 1.4); a person with a routine has it as a tenth field of
its row, one without is written as before, so older files read and write
the same.

The commands: `set_routine` (makes or replaces one whole) /
`remove_routine` (refused while people have it) / `get_routines` (with
`hour`: the entry of each that holds then), and `routine` on
`create_people`, `set_person` and `get_people`. Undo keeps the routine
before and after, as for a place or a look; people put back whose routine
is gone come back without one. An entity standing for a person is not
made again when only its routine changes.

### Following routines (LW3 part 2)

`PeopleRoutines` (`editor/src/people_routines.h`) has people act on their
routines while the physics simulates. Each frame, after
`PeopleTravel::update`, it looks at the next 512 people of the scene's
list (`looked_a_frame`). For one with a routine it takes the entry that
holds at the person's own hour: the time of day shown (`ClockState`),
late by the person's share of `spread_minutes` (default 20; by its id,
the same every day), so a village sets off over twenty minutes, not in
one frame. When what that entry says to the person (where to be and how
fast to go there, with its home for `home` and `tag`: a hash kept in a
slot beside the person's place in the list) is another than what it last
acted on, it acts: `stay` stops the trip the routine began for it;
otherwise the place is found (its home, the place named, or for a tag
the place with it nearest its home, nearest where it starts for one with
no home) and a spot of the person's own within 0.8 of the place's
radius, and `PeopleTravel::send` sends it there at the entry's speed,
unless it stands within the place or is on its way to that spot already.
The next entry at the same place is nothing new: the activity changes,
nobody is sent. At most 32 are sent or stopped a frame (`sent_a_frame`,
at most 128); the rest wait their next turn. One that cannot be sent (no
home, no such place, no road within `within`, or its way not found after
all: its trip's `failed` phase, seen when it is next looked at) stays
and is marked `failed`, told once, and is tried again when the places
change, the route graph is built again (`PeopleTravel::builds`) or its
entry changes.

A person sent by hand (`send_person`) is left to it until its routine
next says something else, and `stay` does not stop a trip the routine
did not begin (the slot keeps its trip's serial). Known limits: a place
moved after someone set off for it is not followed until that person's
next entry; `spread_minutes` changed while running has each act on the
entry its new hour gives.

Slots lie beside the people in the order of their ids. When people are
made or removed the slots are matched to them again by id in one pass
(an edit's cost), so the others keep what they acted on and are not sent
again.

Places are found by halving in two lists of (hash, place index) sorted
by hash: one of names, one of tags. The hash is seeded per editor, so a
scene's names cannot be made to share one. No copy of the places is
kept: every find is checked against the scene as it is (the name is the
same, the tag is there), so a list out of date finds too little and
never the wrong place. The lists are made again when the number of
places changes, or when one of the 256 places looked at that frame no
longer has the name, tags and position it had (a 32-bit sign of each is
kept): an edit's cost, like the route graph's. They are kept from one
run to the next. Until they are made again a place just changed may be
missed, or for a tag one taken that is no longer the nearest. The places
with a tag are listed in the order of their x, and the nearest is looked
for outward from the person's home both ways until x alone is farther
than the nearest found, so few are measured however many have the tag.
The answer is kept by (home, tag) in 1024 slots, so those of one home
measure once; at most 16384 tagged places are measured a frame, the rest
of the people waiting a frame. `doing` gives the place a person was sent
to (its name's hash is kept in the slot and found again in the list),
not where its entry would send it now.

`send` called this way (`in_frame`) takes the routes as `update` last
saw them: `PeopleTravel::update` now compares a stretch of the routes
every frame while simulating (not only while a search waits) and builds
the graph again when they differ, and a run starts by comparing them
whole (roads edited while stopped). Its refusals in a frame are a few
words (no memory taken); a trip that is sent takes memory for its way
and its place in the lists (a few small pieces each, at most
`sent_a_frame` trips a frame: a known cost). `RouteGraph::nearest`
looks square by square in rings outward, only among the squares that
have nodes, and stops at the first ring past the nearest found, so a
person by a road costs a few squares however far `within` reaches;
`within` here is at most 1000 m.

So that a village's morning costs one search, `PeopleTravel` keeps the
last 256 ways found (from one graph node to another; `Way`): a trip
between the same two nodes takes a copy of the way kept instead of
searching (`reused` in `get_travel`), without spending a search slice
for up to 256 trips and 8192 nodes a frame (past that, slices by its
length). Building the graph again
forgets them. Ways not kept are still searched for one at a time: many
people sent at once to places far apart wait their turn (a known limit;
`PeopleTravel::Settings::search_work_a_frame` is the budget).

Stopping the simulation, another run or another scene empties every
slot: everyone is back where the scene has them and begins its routine
afresh. `get_people` gives `doing` (the activity, the place sent to, and
`failed`); `set_routine_settings` sets and reads the settings with
`following`, `sent`, `stayed` and `failed`. Not saved, not undone.

Known limits (the next parts): the time of day only moves in play,
and people travel in real seconds whatever the clock's speed, so at 60
game seconds a second a ten-minute walk takes ten game hours; game saves
keep neither trips nor what each was doing; everyone with one home and
one tag shares a place.

### Activities shown (LW3 part 3)

A person look says what its people show while they do an activity:
`world::PersonLook::activities`, up to 32 `LookActivity` (`activity`, a
routine's word; `clip`, one of the look's file; `speed`; `loop`), each
activity once, saved with the look and set whole by `set_person_look`.

`PeopleState::act` (each frame, after `walk`) goes through the people
that have an entity. One that is where its routine has it (no trip, no
walker walking, not lying as a ragdoll; its entry acted on and not failed, and
either a `stay` or the person within the radius, and 6 m, of the place
it was sent to: `PeopleRoutines::activity`, which gives nothing while
routines are off or the world is stopped) and whose look names a clip
for that activity plays it: `AnimationState::play`, as a command's
play, fading in over 0.3 s. It takes over from the motion matching,
which is given back (`AnimationState::restart_saved`) at once when the
person walks again, does something its look has no clip for, or the
world stops. At most 8 clips are begun a frame (each poses its
character at once), at most 2 of them on entities not animated yet
(each makes its copy of the character, beside the animation's own few
a frame); ending one is never put off. A clip the file does not have (`AnimationState::playable`,
asked before playing so that no error text is made) is not tried again
that run, or until the look's list changes; with the file not read yet
it is tried again after 2 s. A play taken away (`set_animation` on the
entity by hand, the file read again) is seen the next frame
(`by_command` gone) and begun again after 2 s; a clip played on it by
hand (`play_animation`) is not told from the routine's and is left
until what the person does next changes.
`set_people_settings` reads `acting`: how many play their activity's
clip now.

What one does is the entry it last acted on: a person whose turn to be
sent has not come yet still does the last entry's activity (so nobody
eats at the mill for the frames before it sets off). An entity made
again under the same id (its last deleted, or taken when the world
stopped and made again the same frame) starts from its saved animation,
not from what the last one played. A change to a look's `activities`
alone leaves the entities standing: those playing a clip are matched
again and begin the new list's.

Known limits: going from the matcher to a clip and back is a cut (the
matcher's pose is not the player's to fade from); a person given back
to the matcher shows its rest pose until the matcher takes it up, 16 a
frame (`matches_per_frame`), so hundreds ending together (the world
stopped, routines turned off) take some frames; a place list edited
can end and begin a clip again within a few frames (the lists catch
up); nobody sits down or
turns to face anything first (the place's `yaw` is not used yet); what
is played is the look's, not the place's (a bench and a bed play the
same `rest`); an entity made again (the camera gone and back) begins
its clip from the start, a once-only one too.

### Game saves keep the people (LW4 part 1)

A game save made while the world simulates has a `people` section: for
each person that is not where the scene has it (`at`: x, y, z, yaw), is
on a trip (`trip`: `to`, `speed`, `within`, the `place` asked for by
name), and for those what each had acted on of its routine (`did`: what
it acted on, `said`, a hash of the entry's words; the `entry`; the
`place` it was sent to; `failed`; `own_trip`, the trip being the
routine's), in the order of their ids. One that has not left home
this run is not written (its routine looks at it afresh and finds it
where it should be); everyone that has travelled is, at every save and
autosave. A save with nobody still writes the section, empty, so that
a slot saved again never loads the people it had before. The list is gathered on the frame as plain
structs (`GameSaves::SavedPerson`: one pass over the scene's people,
two lookups each and, for those written, the names of the places they
go to copied; counted in `gather_ms` with the rest of the gathering)
and made into text on the save's job.

A load starts the simulation again (a new run: everyone is where the
scene has them, the routines begin afresh) and then puts the people
back, `GameSaves::people_per_frame` (1024) a frame, of them at most
`people_sent_per_frame` (64) that are sent on (each a trip made, its
ends looked for among the road's nodes), in
`GameSaves::place_people`: `PeopleTravel::put` stands one where it was,
`PeopleTravel::send` (the in-frame kind: the roads as last seen) sends
it on to where it was going, the way looked for again from there, and
`PeopleRoutines::restore` tells its routine what it had acted on, so
that the routine neither sends it a second time nor takes its trip for
somebody else's (it is told nothing when the entry says something else
now: the routine changed since, and is acted on afresh). One whose
routine's trip cannot be sent again (the roads are others) is left to
its routine, which sends it afresh; one whose own trip (a command's)
cannot is still told what its routine had done; one whose routine says
something else now has the routine's trip stopped where it is. A
person on the roads may be part way along a long stretch, farther
from the road's nodes than the `within` it was sent with:
`PeopleTravel::send` looks for the node it joins at within
`k_join_within` (4096 m) for one going along the roads, one stopped
part way along them, and one a loaded game put back (the others, at
home or where a trip ended, keep `within`). While any wait,
`PeopleRoutines::hold` and `PeopleState::hold` are set: nobody is
looked at by the routines (one not put back yet would be sent from its
home) and nobody has an entity (one would stand at home and then be
elsewhere). A person gone from the world since is skipped; the
simulation stopped before all are back skips the rest. A save made
while some still wait writes those as the save they came from had
them. A section that is not as written (ids not rising, a place out of
the world, a speed no trip may have, an entry no routine may have) is
refused with the whole load. `get_save` tells `people`,
`people_applied`, `people_skipped` and `people_waiting`.

The state of its behaviour a person is in is kept too (LW6 part 5):
`in` {`behaviour`, `state` (by name), `seconds` in it, `settled`},
and `did.own` when what it had acted on was the state's own. One in a
later state than the first, or doing what a state says, is written
though it stands where the scene has it; one at home in its first
state still is not (a loaded game begins it there, and tells of it
as beginning; one in its first state that moved is written, and goes
on in it). Loaded, it is in
that state with the seconds it had (one hiding for a minute hides the
rest of it), its trip is the state's again, and nothing is told of it
as beginning. A behaviour that has no state of that name now, or a
person given another behaviour since, begins afresh, and a trip that
was the state's is not gone on with. What it had done not put back
(its routine or the state says something else now, or its trip could
not be sent again), it is in its state still and acts on it again,
neither arrived nor failed until then. A save without `in` (an older
one) loads as before. What alarmed people is not kept: a loaded game
is calm.

Known limits: a trip is sent again from where the person was, to the
nearest road node, so one saved in the middle of a long stretch walks
straight to the nearer end of it first (back, if that is nearer), and
one more than 4096 m from every node (a stretch over 8 km with no node
between) cannot be sent on and stands where it was; with 65,536
people all away from home the gathering copies as many place names on
the save's frame (`gather_ms` tells); one that was waiting for its way, or
whose way had failed, is where it set off from; a person whose routine
or its entries changed between the save and the load is told nothing
(its routine sends it afresh); what the hours' spread had not yet sent
is sent at its own time as before; the clips people play (LW3 part 3)
begin again from their start.

### What people hear (LW5a)

`PeopleSenses` (`editor/src/people_senses.h`) is the people's hearing.
While the world runs, a noise (`noise(at, loudness, kind)`: where, its
level at 1 m on the audio's scale, and what it was) spreads at 343 m/s
and is heard by every person it is loud enough for where the person is
(`PeopleTravel::where`: near the camera or a kilometre off, with an
entity or without). The level falls with the distance as the audio's
does; under `hear_loudness` (0.2) nobody notices, so a rifle's report
(100) is heard to 500 m and a shout (3) to 15 m.

What one heard raises its alarm, 0 to 1: a noise at `alarm_loudness`
(2) or over alarms fully, a quieter one in proportion, and each takes
its share of what calm is left (1 - (1 - a)(1 - b)), so a few far
shots add up. The noise that alarmed most is remembered (`kind`,
where it came `from`, its `level` at the ears). Alarm eases back in a
straight line, a full one over `calm_seconds` (30), worked out from
when it was last raised: nothing is done a frame for the calm.
`get_people` gives `alarm` and `heard`; what people do about it is
LW5c.

Noises come from the shots fired by command (the report at the muzzle,
as loud as the listener's: `AudioState::shot_loudness`), and through
`connect_senses` from bullets striking (`on_hits`), blasts
(`on_impact`: 10 times the root of the push, a push of 100 N s as a
rifle) and splashes (`on_splashes`), and from `make_noise`.

Cost: at most 64 noises are kept (a louder one pushes the quietest
out); while any spreads, `looked_a_frame` (512, at most 16,384)
people are gone through a frame (5,000 people in ten frames: on the
owner's PC 4,096 a frame cost 0.6 ms a frame for as long as a shot
spread, the living-world gate's whole budget for the people), each against the noises kept (a
distance each; 262,144 such tests a frame at most, so fewer people
when `looked_a_frame` is set over 4,096 and many noises spread at
once), and none when it is quiet. Each
time through the list a person hears the noises whose front reached
it since the time before, so each hears each once whatever the list's
length, up to two passes late (a front that arrives just after a
pass began waits for the next: 20 frames for 5,000 people, a third of
a second at 60 fps, and 256 frames for 65,536, over four seconds:
worlds that full want `looked_a_frame` raised, or people kept by place,
which the crowds stage may bring); a pass
begins only once time has passed, so the first noise after quiet is
heard on the first pass. A noise is made by the clock as it is then:
the commands and the physics' hooks bring the clock up first
(`sync_senses`), so one made in a run's first frame or within a
`step_physics` is not lost. What each heard is a slot beside the scene's
people (matched again when people are made or removed), so hearing
takes no memory on the frame. Stopping the simulation calms everyone.

Known limits: nothing stands in a sound's way (a hill or a wall lets
it through; only the listener's own ears have the audio's bending and
muffling); weather neither carries nor drowns it; footsteps and
voices make no noise yet (LW5c gives people voices); alarm is not in
game saves; a person made while a noise spreads may miss it; where a
noise has reached goes by where a person is when looked at, so one
moving fast towards it may miss it and one moving away hear it twice
(about its speed over sound's: under half a percent for a walker);
`connect_blows` called after `connect_senses` takes the hooks back
(connect the senses last).

### What people see (LW5b)

`PeopleSenses` also keeps what there is to be seen: the player
(`PeopleSenses::player`, set by the editor each frame to the camera,
its eyes, while playing: a place of its own, never crowded out) and up
to 16 named things, each a point (`watch` / `unwatch`;
`show_to_people` and `hide_from_people`). While there is any,
`seen_a_frame` (1024) people's eyes are looked through a frame, in
turn: a person sees a thing within `see_distance` (60 m, at most 300)
of its eyes, within `see_angle` (120 degrees across) about the level
way it faces (a cone: something high above or far below is out of
it), or within arm's reach (1.5 m) whichever way it faces, and with
nothing between. Its eyes are 1.6 m over the ground where it stands
(the terrain's height there, as its entity stands; its own height
where there is no terrain).

What stands between is asked of `PeopleSenses::blocked`, set by
`connect_senses`: a ray through the physics' bodies (characters let
through: its own, the player's) and then the terrain. The ray stops
the thing's `clearance` short of it (0 for the player and by default;
about a body's half size for a thing shown at the middle of its own
body). At most `rays_a_frame` (32, at most 128) rays are cast a frame,
and none where seeing could change nothing (a thing that would alarm
less than one already seen this look, or than a person who holds
nothing by sight is alarmed already); when they run out the look stops at that person and thing
and goes on from there next frame.

Seeing alarms by nearness: fully within a fifth of the distance,
falling to a tenth at its end. The alarm is held there (`Slot::held`)
until the person is next looked through and no longer sees the thing,
however long a round of looks takes; from then it eases as after a
noise; seeing only something less alarming than what it saw, it
eases from where it was down to that. Seeing never lowers an alarm at
once. What was seen is remembered as what
was heard is when it alarms more than the noise remembered
(`get_people`: `heard` with kind `sight`, `from` where the thing was,
`seconds` since it was last looked at and seen).

Cost: while playing (or while anyone's alarm is still held),
`seen_a_frame` people are gone through every frame (where each is, and a distance to each thing; the facing and
the ground under it only for one with something near enough), plus
the rays. What is shown is forgotten when the simulation stops or
starts again, with another scene, and when the senses are turned off.

Known limits: one point a thing (a body half behind a wall is seen or
not by its point); a person given an entity is looked through from
where its trip has it and the way its path goes, not where its
walker has stepped aside or turned, and one lying as a ragdoll still
sees; with many people facing the player a round of rays takes long
(2000 people in view at 32 rays: about a second before the last
notices); light and weather do not shorten sight; far from the camera
the physics holds no bodies, so only the terrain hides things there;
a person does not see other people or bodies yet.

### What the alarmed do (LW5c)

A routine says what its people do while alarmed as it says what they
do through the day: `world::Routine::alarmed`, up to 8
`RoutineAlarm`s, each an alarm `over` (over 0, to 1, rising through
the list) and what one does then (`does`: a `RoutineEntry` but for
its hour: an activity, and stay, home, a place or a tag, at a speed).
Saved with the routine (`alarmed`, written only when there are any);
`set_routine` takes it.

`PeopleRoutines::update` is given the senses. For a person whose
routine has any, it asks the person's alarm (`PeopleSenses::alarm_at`,
the slot beside the person: no search) and, when it is at or over one,
takes the last such in place of the entry the hour gives. From there
nothing is new: what it says is acted on as any entry is (a trip sent,
or the routine's own trip stopped for `stay`), its activity is what
the person does (`get_people`'s `doing`, the look's clip for it), and
when the alarm has eased under it the hour's entry says something
else again, so the person goes back to its day. So `{over 0.2, watch}`
and `{over 0.6, flee, at home, speed 5}` has one stop and watch at a
noise, run home from a shot or the player close by, stop when it has
calmed some, and set off to work again when calm.

One on an alarmed entry leaves it only when its alarm is 0.05 under
the entry's `over` (`k_alarm_margin`), so an alarm hovering about an
`over` does not have it start and stop. An alarmed entry with nowhere
to go (no home, no such place) is acted on as `stay`, not told as
failed (and not tried again while it holds, should such a place be
made); one that cannot be sent (no road near, no way) is told as
failed and stops the routine's own trip, so it does not walk on with
its day. Staying says nothing of a speed (`said`), so going from one
`stay` to another only changes what the person does.

Game saves keep a person on an alarmed entry as any other (the
entry's number counts on past the day's). Alarm itself is not saved,
so a loaded game is calm: the hour's entry is then something else to
act on, and the trip the alarm began is the routine's to stop or
turn.

Bounds: none of its own. People are looked at in their turn
(`looked_a_frame`, 512) and acted on within `sent_a_frame` (32): each
change of what an alarm has one do takes one of those, and when a
frame's are spent the look waits there. So a shot heard by 5,000
people with alarmed entries takes about 2.6 s to reach the last of
them, and holds up the hour's changes of those after them meanwhile;
each `over` crossed on the way back to calm costs the same again.

Known limits: one does not turn to face what alarmed it; there is no
taking cover (a place with a tag is the nearest thing: `at tag`); a
person with no routine does not react; an alarmed entry that sends
one somewhere takes the place of a trip sent by hand (`send_person`),
`stay` leaves such a trip be, and calm again the hour's entry calls
the person back to its day; one that fled and turned its back on the
player calms, walks back, sees the player and flees again (about
every 25 s while the player stands there); a look's clip for the
alarmed activity plays where the routine has the person be, so one
that has run home goes on playing `flee` there while still alarmed
(name a clip that suits both, or none).

### The People panel (LW6a)

The editor's People window lists the scene's people, filters them,
shows what one does and why, and has the camera follow one. It is
made of three things in `editor/src/people_list.h`, and the commands
give the AI the same.

`PeopleList` finds the people that match a filter: text (in a name, a
look, a home, a routine or a behaviour, letters' case aside, or a
whole id), only
the alarmed, only those on a trip (one that failed is not). A scene
has up to 65,536 people, and who is alarmed or travelling changes as
the world runs, so the list is gone through 4,096 a frame, again and
again, while the window is open: what is shown is the last whole time
through (the first 1,024 that match, ids rising, with how many match
in all), so it is a frame behind for up to 4,096 people and half a
second or so for the most a scene holds, and never costs more than
its share. Each frame goes on from the id last looked at, so people
removed or put back meanwhile neither hide nor double anyone.
Another filter or scene begins again at once, and so does a window
that was closed or behind another tab. Two vectors kept at their full
size swap; the list allocates nothing a frame.
`get_people` takes the same filter (`text`, `alarmed`, `travelling`)
through the same `PeopleList::matches`.

`person_why` says in words what a person does and why: what alarmed
it and how long ago (a noise's kind, or what it saw), what its
routine says (the hour's entry and when it began, or the alarmed
entry and the alarm it holds over, or that it could not be sent), and
where its trip has got to (looking for its way, so far along, or why
it failed). What the routine says is what it last acted on, so just
after an alarm rises or eases the two may differ until its turn
comes. The panel shows it for the one picked (made anew a few times a
second); `get_people` gives it as `why`. It is for reading: the fields beside it (`doing`,
`alarm`, `heard`, `trip`) are the ones to act on.

`follow_person` has the viewport camera follow a person:
`EditorState::follow` (the person, the scene it is of, a distance),
and `follow_person_camera` each frame, once the people's trips have moved
on for it (so the camera is where the person is in the frame drawn,
a screenshot's too), puts
the camera that far behind the person, 1.5 m over the ground under
it, along the way the camera looks, and never under the ground; so turning the camera (the mouse,
`set_camera`'s yaw and pitch) looks round the person and a position
given is not kept. Following ends when the person is removed, another
scene is taken up, a game is loaded or play starts (the `play`
command lets go itself, so a play begun and stopped between two
frames ends it too; it does not come back when play stops). It is view state, as the camera is.

### Behaviours as data (LW6 part 2)

A behaviour says what the people who have it do as things happen to
them, as a small state machine kept as world data:
`world::Behaviour`, a name and up to 16 `BehaviourState`s. One with
the behaviour is in one of its states, the first to begin with. A
state says what one does while in it as a routine's entry does (an
activity, and stay, home, a place or a tag, at a speed), or nothing
of its own, and then the person's routine says (the hour's entry, or
an alarmed one). It has up to 8 `BehaviourTransition`s, each naming
another state and taken when all of its 1 to 4 `BehaviourCondition`s
hold, the first such in the order written:

| `is` | holds when |
| --- | --- |
| `alarm_over`, `alarm_under` | its alarm is at or over, or under, `value` (over 0, to 1) |
| `sensed` | what alarmed it most of late is of `kind` (shot, impact, blast, splash, voice, other or sight: no other word is taken) |
| `arrived` | it is where the state sent it (or the state sends it nowhere) |
| `failed` | it could not be sent where the state says |
| `after` | it has been in the state `value` seconds of the simulation |
| `hour` | the time of day is from `value` to `until` (over midnight when `until` is the less) |

So a `day` state that goes to `flee` on a shot, a `flee` state
(activity flee, at home, speed 5) that goes to `hide` on arriving,
and a `hide` state that goes back to `day` after two minutes once
its alarm is under 0.1 is a villager who runs home from gunfire and
comes out again when it is quiet. A routine's `alarmed` entries are
the short form of this for "while this alarmed, do that"; a behaviour
is for what has an order to it.

`Person::behaviour` names one ("" for none). A scene or a world keeps
up to 256 (`Scene::behaviours`, `WorldIndex::behaviours`), saved as
`behaviours` and only when there are any; a person's row has its
behaviour's name after its routine's (the routine's "" when it has
none), and only for one that has a behaviour, so files without
behaviours read and write as they did. `check_behaviour` checks one
(names, what each state does, each transition to another state of
it, each condition with what it needs and nothing else) and
`check_behaviours` the lot with the people; a file that fails either
is refused, saying where. A state's named place need not be there,
as a routine's need not.

Commands: `set_behaviour` (make or replace), `remove_behaviour`
(refused while people have it), `get_behaviours`; `create_people`
and `set_person` take `behaviour`, `get_people` gives it and filters
by it. All undoable through the same `PeopleChange` as places, looks
and routines, with the same care for commands run outside the
history.

### People act on their behaviours (LW6 part 3)

`PeopleRoutines` follows behaviours as it follows routines, in the
same pass (a share of the people a frame), since what a state has
one do is done the way an entry is. A person is followed when it has
a routine or a behaviour. Its slot keeps the state it is in (the
first, on each run) and when it entered it.

When one is looked at, the transitions of its state are gone through
in order and the first whose conditions all hold is taken: one a
look, so a chain of states takes a look each (people are looked at
many times a second). What each condition asks:

- `alarm_over`, `alarm_under`: the senses' alarm for it now.
- `sensed`: what alarmed it most of late (`PeopleSenses::heard`,
  asked once a look and only when a condition wants it); calm,
  nothing is.
- `arrived`: the state has been acted on and no trip begun for it is
  still under way. One the state sent nowhere, or that was there
  already, has arrived.
- `failed`: the state has been acted on and it could not be sent
  (no such place, no home, no road near), or its trip found no way.
- `after`: the simulation's seconds since it entered the state.
- `hour`: the person's own hour (late by its share of
  `spread_minutes`, as its routine's hours are).

Then the state says what it does. One with its own activity is acted
on as an entry is, in place of whatever the routine says, alarmed or
not: sent to its home, a place or a tag's nearest place, or stopped
where it is. One without leaves it to the routine, the hour's entry
or an alarmed one, as if it had no behaviour; with no routine either,
its own trip (one a state or its routine began, not one sent by
hand) is stopped and it stands. A state's own that cannot be done
does not leave one walking on with what came before: the trip is
stopped, and `failed` holds for a transition to catch.

A state's own is acted on before the state is left: while its turn
to be sent has not come (`sent_a_frame`), its transitions wait. It
is acted on each time the state is entered, though it says what was
last acted on, so states that fail into each other go round a look
each, and each tries again. When the places or the roads change,
one that had failed is acted on again, and neither `arrived` nor
`failed` holds until it has been.
One that goes from a state's own to a state whose routine entry
cannot be done does not walk on with the state's trip either.

`get_people` tells the state (`state`: its name, its place among the
behaviour's, seconds in it) and whether what it does is the state's
own (`doing.own`); `person_why` and the People panel say it in
words; `set_routine_settings` counts `behaving` and `changed`. The
look's clip for the state's activity plays as for any activity.

A behaviour replaced while the world runs: one in a state whose place
in the list is still there stays at that place, else begins again in
the first. Another behaviour removed or added does not disturb it.
A game save keeps the state (LW6 part 5, below).

### Scripts hear what people do (LW6 part 4)

So that a game adds its own to what people do, what happens to a
behaviour is told: a person began one (in its first state), or went
from a state to another.

- `PeopleRoutines` keeps the last 16384 in a ring made once (person,
  behaviour, the states by their places and their names' hashes, the
  simulation's seconds), each with a serial that counts on for as
  long as the editor runs. Nothing is allocated when one happens. The
  names are found when one is asked for: one whose behaviour is gone
  since, or has other names for those states now, or of another
  scene, is not told.
- `get_person_events {after, limit}` lists them oldest first, with
  `after` to go on from, `latest` (the last that happened) and
  `oldest` still kept: what the AI, or a tool, polls.
- C# scripts are told the same as `Script.OnPersonEvent(in PersonEvent)`
  before the frame's `OnUpdate`, in order, from when they were loaded:
  at most 256 a frame (many at once are told over the frames after, so
  a crowd that flees does not make one long frame; when more than the
  ring keeps are waiting, the oldest are not told, and a warning says
  so once). The script host
  copies the names before any script runs (a script may run commands
  that change the behaviours), and the C# side keeps each name's
  string and gives the same one again, so telling allocates nothing
  once the names have been seen.

A script answers by commands, as ever: `send_person`, `set_person`,
`set_behaviour`, a sound. A person whose behaviour is taken away is
not told of (there is no state it went to). A game save does not keep
the events.

### The chat with Claude (LW6b part 1)

The editor's own assistant: the person writes what they want, Claude does
it with the editor's commands. Three pieces, each knowing as little as it
can of the others:

- **The conversation** is C# (`scripts/Giant.Chat`, built to
  `managed/chat` with the libraries it brings), because the official
  client for Claude's service is a C# library and the engine has no HTTP
  of its own. `Conversation` keeps what is sent to Claude (the person's
  messages, Claude's replies handed back whole, thinking included, and the
  tools' results) and the lines the person reads, and works one message at
  a time on pool threads: a request, then the tools the reply asks for,
  then the next request, until Claude has no more to do, the person stops
  it, or 40 requests have gone (`MostSteps`). It asks for Claude Opus 5.5
  at medium effort, 16,000 tokens a reply, with the request's unchanging
  start cached and the service's own fallback for declined requests.
- **The tools** are C++ (`editor/src/chat_commands.cpp`): `find_commands`
  scores every command by the words asked for (found where a word of the
  command starts with one: "rain" in "rainfall", not in "terrain"; one in
  the name counts four times one in the description; words under three
  letters and "the", "and" and the like find nothing), `describe_command` gives one
  command's description and schema, `run_command` runs one through
  `CommandRegistry::execute` as a button would, so it is checked against
  its schema and lands on the undo history. Three tools instead of several
  hundred: the commands' descriptions alone would be most of every request.
  The chat's own commands and `quit_editor` are neither found nor run.
- **The bridge** (`editor/src/chat_bridge.cpp`) joins them through the
  script host's .NET (`ScriptHost::function` finds a static method of
  another assembly, which loads apart from the scripts with its own
  libraries). .NET and the chat start with the first message; reading,
  stopping or clearing a chat that never started answers without them.

Threads: commands may only run on the main thread, and a request to
Claude takes seconds. So the conversation never calls the editor: a tool
call waits in a queue, and `ChatBridge::update`, once a frame after the
scripts (and while the window is minimised), runs one (one a frame: a
command may take a while) and hands the result back to the waiting task.
Everything the editor calls returns at once. A stop reaches a waiting call
before it is taken; one the main thread has taken runs to its end and its
true result goes back.

What keeps a conversation whole whatever happens: Claude's reply and the
results of every tool it asked for are added to it together, after the
last tool, or not at all. Tools run only for a reply that ended by asking
for them: one cut off (at the length limit, or any other way) may have a
tool's arguments cut short, so none of its tools run and it is not kept;
words alone that were cut are kept, so "go on" works. A reply with nothing
to hand back (thoughts alone, empty text) is not kept. A reply the service
declined is not used at all: the person is told, and when it was the
message itself that was declined (no tool had run yet) the message is taken
back too, or it would be sent, and declined, again with every later one.
Stopped work answers the calls not yet run as "not run". A cleared
conversation is a new object: the old one's late lines and tools go
nowhere.

#### The person's say over Claude's changes (LW6b: ask before changes)

A command may come from Claude in the chat, from an MCP client or from a
script, and a person who is not a programmer cannot judge a command by its
name. So two things are theirs to allow, in the editor's window and by no
command (the same rule as a mod's scripts, LW7 part 3d):

- **Claude's changes.** `ChatGate` (`chat.h`; `EditorState::chat_gate`)
  holds the person's setting `asks` (the Chat panel's box; on with a
  window, off with `--hidden`, where no one could answer and whoever drives
  the editor has every command anyway; `--chat-asks` forces it on for the
  tests of the waiting). While it asks, `run_command` for a command that is
  not read-only checks the arguments against the schema (the person is not
  asked about what could not run), then holds the command instead of
  running it: `run_chat_tool` answers `held`. The panels show the question
  (`draw_questions`: the command, its description's start, the arguments up
  to 16,000 bytes with the count of what is left out). The buttons call
  `ChatGate::answer`; nothing runs there. `finish_held_chat_tool` then runs
  the command if it was allowed, exactly as it would have run, or gives
  Claude "the person did not allow this". "Allow everything for this
  message" lasts until the message's work ends, is stopped or cleared, or
  another is sent (`ChatGate::chat_asked` and `chat_updated`, which the
  bridge calls). Read-only commands, searching and describing never ask.
  `load_scripts` is let through only when it would do nothing but ask in
  its own window (`ChatGate::asks_itself`: a file not yet allowed, in an
  editor that asks); where it would load at once (a file allowed before,
  `--allow-scripts-by-command`) the gate asks as for any change.
- **Between the two sides.** The C# conversation still never calls the
  editor: `RunTool` returns 2 for "held", the conversation keeps that one
  call (`_held`) and each frame asks `HeldTool(0)` whether the person has
  answered (an integer compared: no strings cross while it waits), then
  `HeldTool(1)` for the reply (`held_chat_tool`). Nothing else of that message runs
  meanwhile. A held call can be stopped like one still waiting: Stop and
  Clear cancel it, the editor drops the question at once (`ChatBridge::ask`)
  and the conversation confirms on its next turn (`HeldTool(2)`); a stop
  that arrives while the editor is deciding to hold is caught when the
  hold is recorded. Once the person has answered and the main thread has
  taken the call, it runs to its end as any taken call does. `get_chat`'s
  `asking` tells an MCP client what is being asked.
- **Script files.** `load_scripts` (`script_commands.cpp`) loads a file
  only when `EditorState::scripts_consent` is `by_command`
  (`--allow-scripts-by-command`, automated runs), or the file, by where it
  really is on the disk (`script_file_key`: links resolved, so a link
  pointed elsewhere is another file), is in `scripts_allowed`: the files
  the person allowed in this run of the editor (64 at most, the oldest
  asked about again) and the one given with `--scripts`. Otherwise it sets
  `scripts_request` and answers `asked`; `answer_scripts_request`, the
  window's button, loads it. With no window (`none`) it refuses. The list
  is not kept between runs: a build's output is a file that changes, and
  one question per file per session is the price.

One question is shown at a time (a mod's scripts, then a script file,
then Claude's change), in one window helper (`question_window`): it does
not take the keyboard or a click as it appears, and its yes can be pressed
only a moment after it appeared (1.5 s for scripts, 0.5 s for a change),
so a click already on its way is not an answer; a question asked again
after it was answered waits anew.

Known limits: the setting is not kept between runs (it is on at every
start); `capture_screenshot` is read-only, so it is never asked about,
yet writes a picture into the `screenshots` folder; arguments longer than
16,000 bytes are shown from their start only (JSON keys are in alphabetical
order, so a long early field can push later ones out of view: the window
says how much is left out); a script file is allowed by where it is, not
by what it holds; "Allow everything for this message" covers file-writing commands
too; the question shows the arguments Claude gave, not what the command
will do with them (a path is shown as written); what the person allowed
runs against the scene as it is when they answer, not as it was when they
were asked.

#### Pictures (LW6b part 4)

A command's pictures (`CommandResult::images`: a screenshot) go to Claude
with its result. `execute_for_claude` keeps those Claude's service takes
(PNG or JPEG, at most 4, each at most 3.5 MB: the service's limit is 5 MB
as base64) in `ChatToolReply::images` and tells Claude how many it left
out. The bytes do not go through the reply's JSON: the bridge keeps the
last tool's pictures, and the C# side copies each (`ChatApi::tool_image`)
right after the call that ran the tool, the held one's finish included.
The conversation hands a result with pictures back as a list (its text,
then an image block for each); one without stays a string. Every request
carries the whole conversation, so its pictures are bounded
(`Conversation.MostImages` 6, `MostImageBytes` 8 MB): when a new result
goes over, the oldest results that carry pictures are written again as
text with a note that a picture was there (`LetOldPicturesGo`), down to
half of each bound, so that it happens once in several pictures and not
with every one. One result's pictures are held to `MostImageBytes` too
(the later ones are left out and Claude is told), so the newest result
always fits. That rewrites earlier messages, so the service's cache of the
conversation is read only up to the first of them once, each time it
happens; and since a thinking block's signature holds only for the
conversation as it was when Claude thought it, the rewrite takes all
thinking so far out of the conversation as well (`Talk.Unthought`: what
was said and the tools called stay). When the service refuses a request
(`AnthropicApiException`), every picture is taken out the same way: a
picture the service will not take must not refuse each message after it.
A failed command's pictures are not sent. The Chat panel and `get_chat`
say that a picture came, never its bytes. A screenshot's PNG is packed
(`giant/core/png.h`: a filter chosen per row, one deflate block of fixed
codes), which keeps a window-sized one well under the bounds.

#### Replies as they are written (LW6b part 5)

A request asks for the reply as a stream (`CreateStreaming`); the SDK's
own aggregator (`BetaMessageContentAggregator`) makes the whole message of
it, which is handled as before (one without a stop reason, a stream that
ended early, is thrown as broken). Meanwhile each text delta is appended
to the talk's `Writing`, which `get_chat` gives as `writing` and the Chat
panel draws under the lines; a delta moves the stamp, so the panel reads
again only in frames in which words came, and it asks only for the words
it does not hold yet (`writing_id` names the answer, `writing_from` is
how much of it the reader has: a long answer is not written out whole
with every word). The words become the `claude`
line in one step with `writing` being emptied, so nothing shows twice or
is missing for a frame. A declined reply's words are withdrawn (nothing
of it is kept). When the work ends otherwise before the reply is whole (a
stop, a broken connection, an error), what had come stays as a line
ending in " …" and the note after it says Claude will not remember it:
it was never part of what Claude is sent. The panel follows what Claude
adds (the growing reply, and its lines) down only while its view is at
the end; the person's own message always scrolls there.

The key (`Keys`) is read from `ANTHROPIC_API_KEY`, else the first line of
`claude_key.txt` in the person's own settings folder, with every message
sent (so a corrected key is used at once). It is handed to the client
library and nowhere else: not logged, not in `get_chat`, never in the
project. The library sends it to Claude's service, or to the address in
`ANTHROPIC_BASE_URL` when that variable is set (the tests set it, to
their stand-in). The chat is no part of a game: it lives in `managed/chat`
apart from the scripts' API, for game packaging to leave out when there
is such a thing.

Tests: the conversation against a stand-in for the service inside the
process (`editor/tests/managed/ChatTests`: what is sent, tools on the
calling thread, results together, declined and cut replies, stopping,
clearing, the step limit, errors, another model taking over), the tools
and commands without .NET
(`editor/tests/test_chat.cpp`), and the editor end to end against a local
stand-in server (`tools/chat_smoke.py`: no key, the key file, a corrected
key, a command found, described, run and undone, what the service was
sent). None of
them reaches Claude's real service.

The Chat panel (`EditorPanels::draw_chat`, LW6b part 2) keeps its own
copy of the lines (`ChatView`) and reads `get_chat` only when
`EditorState::chat_stamp` moved: the bridge bumps it when the C# side's
stamp (a count of the lines added and the words arrived, and whether
Claude is working, returned by its per-frame update) changes, and on every send, stop and clear, refused
or not (`ChatStamp`; never on a read, or the panel would read every frame).
A frame
in which nothing happened costs the panel one comparison. New lines are
read from the view's cursor, a few pages a frame; lines the conversation
no longer keeps (cleared, or older than its 2,000) leave the view too. It
draws the newest 300 (wrapped text is measured as it is drawn). Sending,
stopping and clearing are the chat's commands.

### Mods (LW7 part 1)

A mod is a folder beside a world, `<world>/mods/<id>/`, with a manifest
`mod.json` (`docs/mods.md` is the guide for people who make them).
`giant/world/mods.h` is the manifest (`world::Mod`: id, name, version,
author, description, `needs` with a least version each, `after`), its
strict text form (`load_mod`, `save_mod`: unknown keys are errors, as for
scenes), the world's list of the mods that are on (`load_enabled_mods`,
`save_enabled_mods`: `<world>/mods/enabled.json`), and the load order
(`order_mods`). The order puts each mod after all it needs and all it asks
to come after, and breaks every other tie by id, so the same mods load the
same way on every machine. A mod that is on and cannot load is left out
with one reason (a need that is missing, off, too old or itself left out;
a circle of mods waiting on each other, each circle named by its own mods;
a second mod of an id): nothing is left out silently, nothing that needs a
mod left out is loaded, and one that only asked to come after it is. What
a mod is told does not depend on the order of the list given.

The editor reads the folders only when asked (`editor/src/mods.h`:
`read_mods`, `set_mod_on`, behind `list_mods` and `enable_mod`), never in a
frame. A folder's name must be its mod's id; folders that are no mod are
listed with why (links to folders among them; names beginning with `.` or
`_` are passed over), and a mods folder that cannot be read through is
said, not shown as empty. Names and descriptions hold no control
characters: they are shown to people and to Claude. A list of enabled mods that cannot be read turns none on
and is never overwritten. At most 256 mods, manifests of at most 64 KB.

A mod's `world.json` (format `giant-mod-world`, LW7 part 2:
`world::ModWorld`, `load_mod_world`) holds places, person looks, routines
and behaviours, read by the same readers as a world's own.
`world::apply_mod_worlds` lays the mods over a world's lists in the load
order: by name, a thing there already is replaced whole, any other added.
Each change is recorded (`ModChange`: added, replaced the world's, or
replaced an earlier mod's, which is a clash), and a mod goes in whole or
not at all: after each mod the lists are checked as a world's are
(`check_people`, `check_behaviours`), and a mod that fails is undone and
given a problem.

A mod's people (part 3) are only added. Their ids are not the mod's to
choose: a mod's file numbers them from 1, and in the world number n of
the mod in slot s is `mod_person_id(s, n)`, from `k_mod_person_base`
(2^30) on, 65,536 ids to a slot. A slot is a mod's for good
(`world::ModsOn::slots` in `enabled.json`, given by `enable_mod` when a
mod is first turned on and kept while it is off), so the same person has
the same id whatever else is on and in whatever order mods load, which
is what a game save needs to find it again. The world's own ids stay
under the base: `check_people` holds `next_person_id` past the world's
own people only and never over the base. `apply_mod_worlds` puts each
mod's people among the world's in id order and refuses the mod, whole,
when it has no slot, when the world already has a person in its range,
or when its people use what is not there. At save, `world_own_people`
leaves out the people mods brought (by id) and names those changed;
`world_own_people_are` answers "anything unsaved?" without copying
65,536 people.

A mod's kits (part 3c) are laid by name like the other things
(`ModThing::kit`): one the world has is replaced whole, so its
placements build the mod's pieces; any other is added. `world_own` tells
the world's own kits at save, the save lists only their meshes
(`open_world` imports the mods' kits' meshes itself), and it is refused
while a world's own entity (of a loaded cell; the others are as their
files have them, saved when this held) or scatter layer places a kit
only a mod brings (a scatter layer placing it would stop the world
loading; an entity would place nothing). When no mod brought a kit, the
scene's kits are the world's as they are, in the scene's order. A
placement's damage is recorded by piece number, so a mod's pieces are
kept out of the world's records: `keep_damage` leaves the broken
placements of a mod's kit as they were (`mods_kits_not_kept` counts
them), and `GameSaves::world_identity` hashes the mods' kits after the
world's own, so a game saved with a mod's kit is told as another world's
without it (and the other way round). Known limit: damage the world kept
on its own kit is shown on the pieces of a mod's kit that replaces it,
by number.

A mod's own files (part 3b) are named `mod:<path in its folder>` in its
`world.json` (a look's or a kit piece's mesh, a look's hair's file, their
materials' maps and skin detail). A mod may be anyone's, so it is not trusted with the rest
of the machine: `check_mod_file_path` holds every path a mod names, its
own or not, inside its folder (no `..`, `.`, empty part, backslash or
colon, so no root, drive or server whose opening alone would tell it of
the player; nothing Windows reads as something else: a part ending in a
dot or space or beginning with a space, a device's name, `< > " | ? *`;
no control character), and `load_mod_world` refuses a file that breaks
it. When a mod that names files of its own is laid, the editor looks
through its folder without following anything and leaves the mod out if
there is a link in it (a link could lead a file, or a glTF's buffer or
image beside it, anywhere), then `resolve_mod_files` turns each into the path the editor opens
(`<world>/mods/<id>/<path>`), so the scene only ever holds ordinary
paths and a mod folder can be copied whole. A path without `mod:` is one
from the folder the game runs in, under the same rules. (A glTF's own
buffers and images were already held to its folder; `gltf_buffer_files`
now leaves out any outside it too, so none is even looked at.) Known
limits: on Linux a world folder with a backslash in its name has its
mods' own files looked for under another spelling and not found (the
editor writes every path with forward slashes); a look or kit a mod brought, kept by `close_world` and saved as a new
world's own, has the resolved path, which breaks if that folder moves.

The editor lays the mods when a world is opened (`lay_mods`, from
`WorldStreaming::open`), over the scene only: `WorldStreaming`'s index
stays what `world.json` holds. So that saving with mods on keeps the
world's files its own, the things mods set are kept as they left them for
as long as the world is open (`ModsLaid`), and `world::world_own` tells
the world's own from the mods' by name: a name a mod set is the mods',
whatever was done to the thing since (the file's own of that name is kept
as it was, and a change to the mods' thing is reported, not saved); every
other name is the world's, as it is now. So what a save writes depends
only on the scene, never on the saves and undos before it, and a mod's
thing can never become the world's by accident. `save_world` writes
those, lists the world's own looks' meshes and not the mods' (`open_world`
imports the mods' looks' meshes itself), refuses when the world's people
would need what only a mod brings (the world must load without its mods),
and `unsaved_settings` compares the world's own so found with the file's
(for kits, the scene's own when no mod brought one, as the save writes).
Laying keeps an undo list per mod instead of copies, and the mods are
laid before the old world is closed. Turning a mod on or
off changes only the list: the scene changes when the world is next
opened (`list_mods` reports `reopen`, also when a mod's `world.json` was
written since), which keeps the undo history honest. Known limits: game
saves do not record which mods were on (only the mods' kits are part of
what tells a save's world); a world closed with `close_world`
keeps the mods' things as plain ones (people among them, under their
mod ids: saved as a new world's own, the same mod then finds its ids
taken and is left out with that reason).

A mod's scripts (part 3d) are a C# assembly its `mod.json` names
(`Mod::scripts`: a `.dll` by a path in its folder, under
`check_mod_file_path`). The script host runs several assemblies side by
side: the one `load_scripts` loaded and those added
(`ScriptHost::add_scripts`, `unload_added_scripts`), each in its own
collectible load context with its own `await` queue, updated and told of
people's events one after another. A script is a program with the
person's rights, which a `world.json` is not, so the editor runs a mod's
scripts only when they were allowed on this machine:
`world::ModScriptsAllowed` (the world's whole folder path and the mod's
id) kept in the editor's settings folder (`mods_scripts_allowed.json`
beside the chat's key), never in the world, so a world from someone else
runs nothing until allowed. `open_world` finds what runs (`mods_scripts`:
the mod loaded and not left out, allowed, no link in its folder, the
assembly there) into `EditorState::mods_scripts` with the world's session,
and the main loop's `ScriptRunner` adds those assemblies while that
opening's world is the scene's (`mods_scripts_key`: the session and a
stamp) and unloads them when it is not (closed, opened again, or the
scene replaced), from a copy of the list, since a script may run
`open_world` as it starts (a load broken off that way is done again the
next frame). `load_scripts` refuses a file in the open world's mods
folder (`in_mods_folder`), so the allowance cannot be walked around
that way. Who may allow is `ScriptsConsent`: in the
editor with its window, `enable_mod` with `scripts: true` only leaves a
request (`EditorState::mods_scripts_request`) and the panels ask the
person, whose button writes the list (`answer_mods_scripts_request`).
One question at a time: a request for another mod while one waits is
refused, so what the person reads is never changed under them, and the
window takes no keyboard focus and enables its Allow button only after a
moment on screen. That answer is on purpose not a
command (the one exception to rule 7): a command may come from the chat's
AI, an MCP client or a script, and a mod's own text could talk an AI into
it. `--allow-mods-scripts-by-command` lets the command allow, for
automated runs; a hidden editor without it allows none. Forbidding
(`scripts: false`, or turning the mod off) needs no asking, writes the
list and takes the mod out of what runs at once
(`forbid_mod_scripts_now` moves the stamp: the rest are loaded again).
Known limits: allowing is by folder and id, not by the assembly's bytes
(a mod once allowed stays allowed when its files change, or when another
world with a mod of that id is put in the same folder); one assembly per
mod; the scripts are loaded on the frame after the world is opened, on
the main thread; mods' scripts added beside the world's own hear the
people's events those have yet to be told, a little from before they
started. `load_scripts` is under the person's say too (LW6b, "The
person's say over Claude's changes" above): a file a command names is
loaded once they allowed it in the window.

Whole text files are read and written by `giant/core/text_files.h`
(written beside and renamed over); game saves keep their own writer, which
also flushes to the disk.

Not yet: Claude's words arriving as they are written
(replies come whole), shortening a long conversation (clear it when
Claude's service says it is too long), and counting the tokens of requests
another model took over (`get_chat` counts the answering model's). A C#
script can still run the commands Claude may not (scripts are the
person's own code).

### Nobody appears close by in view (LW4 part 2)

`PeopleState` is told what the camera sees (`PeopleState::view`, set by
the editor each frame from the camera's turn, its field of view and the
picture's shape: `view_of`; a cone about the way it looks, to the
picture's corner). With it:

- One the camera sees (within the cone and 5 degrees) is given its
  entity only farther off than `embody_distance`, out to
  `view_distance` (200 m, `set_people_settings`); so are those up to 26
  degrees outside the picture, which a turn would show next. Whoever is
  walked or looked towards is there long before it is near.
- While the world runs, one nearer than 0.85 of `embody_distance` is
  given its entity only while unseen (`unseen` counts those waiting to
  be out of sight). Stopped, nobody moves: what appears is an edit's
  doing, and is made at once.
- An entity the camera looks towards (to 34 degrees outside the
  picture) stays until it is `view_distance` and the gap between
  `release_distance` and `embody_distance` away; any other goes past
  `release_distance`, as before, out of sight.
- When what is seen changes at a stroke anyway (a scene taken up, the
  simulation stopped or a game loaded so that everyone was put back,
  the camera put more than 50 m off in a frame, the people turned on,
  a look made or removed, `most` raised), the list is gone through
  once with those near made whether seen or not; a pass in which
  someone near still waited for its ground is not that pass (for 600
  frames at most).
- One whose entity went by an edit to it or its look, by being
  deleted, by `most` being lowered or with its ground is made again
  where it stands, seen or not: that one, nobody else.
- When `most` entities are held, the farthest held gives its up
  (`swapped`) for someone near, if it is beyond `embody_distance`, or
  for someone 20 m nearer than it: those held are the nearest there
  are, so a crowd far down the road never keeps the people beside the
  camera from being there, and those walked towards have theirs before
  they are near. Those held are looked through once a frame and once
  more after each that gave its up, at most `made_a_frame` a frame.
- What those rules let through is counted: `appeared_in_view` and
  `vanished_in_view` are the entities made and taken away close by in
  the camera's view while the world runs (nearer than 0.85 of
  `embody_distance`). The living-world gate flies its town and passes
  only if neither rose.

A person given its entity part way along its trip does not start from
a standstill: `WalkerState::walk_to` takes how it moves already
(`moving`: along the way at its pace), for the first walk of an entity
made within the last second whose trip was under way (it is at its
pace from the first step; from rest it takes three).

Known limits: what stands between is not asked (one behind a wall
counts as seen); a fast turn can show people being made at
`embody_distance` and beyond, two a frame, and the view is the last
frame's, so a turn of over 300 degrees a second can show one being
made near; with tens of thousands of people the list takes up to 64
frames to go through, and one that comes within 0.85 of
`embody_distance` in view before its turn waits to be unseen; a
camera flown at over 3 km/s counts as put somewhere each frame; one made in view is made at
`embody_distance` at the nearest, where it is some 30 pixels tall in a
1080-line picture (0.85 of it for one that crossed before its turn): there is no fade yet (it would need a dither in the
visibility pass, not history); a mirror or water showing what is
behind the camera shows those made there; the clip a walking person
begins with is the matcher's choice for its pace, not a set phase.

### People near the camera (LW1b)

`PeopleState` (`editor/src/people_state.h`) gives the people within
`embody_distance` of the camera (60 m) an entity each, made from the
person's look where the person stands (on the ground there, when the
scene has a ground tile): its mesh, the look's height as its scale,
material, parts' looks, hair and matched clips, no body, and the person's
id in `Entity::person`. Its entity id is the person's own
(`world::person_entity_id`: 2^52 + the person's id), the same every time
the person is given one, and outside the ids the scene hands out, so
looking round a world never changes the `next_id` it saves; the scene
keeps such entities after all others in its list, so the others' places
(what an undo puts back, the order a scene is written in) never depend on
who happened to be near. Past `release_distance` (80 m) the entity is taken
away (those let go together leave the scene's list in one pass). One of
the scene's own entities added while people stand costs the same as
before: the first person's entity goes last and the new one takes its
place. The scene's own ids stop at 2^52 - 1 (files holding more are
refused), people's entities have those from 2^52. So is one whose person was removed or changed, or whose look changed
(it is made again from what is there now), and one in a cell whose ground
is still on its way from the world's files. Each frame it looks at 1024
people (the list is gone through over frames), makes at most 2 entities
and holds at most 256 (those near enough beyond that are counted as
`waiting`); looks are compared one a frame.

Most of a wide world's people are far from the camera, and asking
where each is (its trip found, its place along its way worked out)
every time the list comes round is the larger part of what this costs
with the living gate's 5,000 (measured there: the pass took several
times what the entities held and walked did). So one found more than
16 m beyond where an entity would be made is passed over from then on,
by a compare in a list as long as the people's: until the camera has
moved half of the gap beyond where an entity is made (counted frame to
frame; a camera put elsewhere counts as having moved that far) or the
travel's clock has run long enough for the person to cover the other
half at the fastest anyone was yet sent (`PeopleTravel::fastest`; a
clock run fast shortens the wait as it should). Between the two nobody
can have come within reach. What moves a person at a stroke ends the
wait: its position edited (compared), another run or scene, a person
put somewhere (`PeopleTravel::puts`: a loaded game's people), someone
sent faster than anyone was, the people turned off and on, or entities
made at another distance.
`passed_over` (`set_people_settings`) counts those passed over in the
last frame.

An entity with `person` set is the editor's, not the world's data: scene
text and cell files leave it out (the person is saved), and the world's
streaming does not count it among a cell's entities (no unsaved edit, no
file loaded for it, not unloaded with the cell). It is not in the undo
history, and `set_entity` refuses it (the person and its look are what to
change). One deleted by hand is made again; one an undo brings back when
nobody is held for its person (the person gone since) is taken away (only
the entities changed since the last frame are looked at); another scene (new, loaded, brought back by
undo) starts with none held and any that came with it removed.
`set_people_settings` sets the distances and budgets and reports the
counts; `get_people` names each person's `entity`; `get_entity` its
`person`.

Known limits (the next parts of the plan): people stand where they start
(routes LW2, routines LW3) and are not walkers yet; an entity may be made
or taken away in view (LW4: out of view or behind the fade); the distance
is from where the person starts; with more than `most` near enough, those
earliest in the list are made, not the nearest; an entity stands at the
ground's height as it was when made (ground sculpted under it since does
not move it until it is made again); a person's `seed` changes nothing
yet; a look whose mesh file is not imported draws nothing; places and looks cannot be renamed; the
lists are whole in world.json, not in chunks by cell (10 to 12 MB for 65536
people as the file is written, indented).

## Routes (living-world plan LW2a)

The world's roads and paths are a coarse graph the scene keeps beside the
people (`world::Routes` in `scene.h`, checked by `giant/world/routes.h`):
`RouteNode`s (an id that only rises, a point on the ground; at most 65536,
by rising id) and `RouteLink`s between two of them (the lower id first, a
pair once, by rising pair; a width and a kind, `path` or `road`; walked
both ways; at most 262144). It is for travel farther than the walkable
tiles that are loaded: people far from the camera will move along it by
the clock, people near walk the ground from node to node. Saved in the
scene's text and a world's world.json under `routes` (`next_id`, and a
short list a node `[id, x, y, z]` and a link `[a, b, width, kind]`: the
text gives a number a line, about 25 MB with every node and link there can
be, rewritten whole by a save); only when there is anything, so older
files read and write the same. The world's streaming carries it between the index and the scene and counts a change as an
unsaved setting.

`giant/nav/route.h` finds the way. `RouteGraph` is built once through the
nodes and links: every link an edge from both its ends, filed by node, and
the nodes by the 64 m square they are in for `nearest`. An edge costs its
length times its kind's pace (a road 1, a path 1.3 a metre) plus 3 a metre
risen or fallen (`RouteSettings`). `RouteSearch` is A* over it in bounded
slices (`advance(budget)`: rule 9; the budget counts nodes taken up and
links looked along, and a slice allocates nothing but the way's list when
found: the open list's room is taken when the search is made; costs are
summed in doubles), the straight line at the quickest pace
as its guess, which never overestimates, so the way found is the cheapest.

The commands (`route_commands.cpp`): `create_route` lays a node at each
point and links them in order (a point within `join` metres of a node
there already, or of an earlier point of the call, uses it: roads laid one
after another meet at crossings), `link_route_nodes` / `unlink_route_nodes`,
`set_route_node`, `remove_route_nodes` (with their links), `get_routes`
and `get_route` (from and to a point or a node). An undo step keeps the
nodes and links its command took out and put in, never the lists, and
after one is done or undone no link is left whose end is gone (commands
run outside the history may have removed it), and a step that would leave
more nodes or links than a scene may hold does nothing. Undoing a change
to a node or link such a command has since removed brings it back as it
was before the change (a node without the links it had). A few nodes or
links changed are changed where they are in the lists; a command that
changes nothing makes no step.

Known limits: no links are made from the terrain itself; `get_route` and
`create_route` (to find the nodes its points join) build the graph within
the command, a few milliseconds with every node there can be, and
`get_route` searches whole there too; a search takes its lists' room when
made (three by node, one by link; `RouteSearch::start` begins another in
the same lists); a link is a straight line between its nodes whatever the
ground between.

### People travelling (LW2b part 1)

While the physics simulates, a person sent somewhere (`send_person`: a
place's name or a point) travels there along the routes. The editor's
`PeopleTravel` (`people_travel.h`) keeps one `RouteGraph` for everyone,
built from the scene's routes when a person is sent after they changed (a
command's cost), and one `RouteSearch` whose lists every search reuses.
`send` finds the nodes nearest the person and the goal at once (and says
so if there is none within `within` metres (4096 m for a person already
on the roads, who may be far along a long stretch), or if the two are in parts
of the roads nothing joins: `build` floods the graph once to number its
joined-up parts, so no search is spent on a goal that cannot be reached);
the way between them is
looked for over frames, one search at a time, `search_work_a_frame`
(default 4096) of search work a frame in slices of 256, the rest waiting
their turn in order. While any wait, the scene's routes are compared with
those the graph was built from (their numbers each frame, 2048 nodes and
links a frame) and the graph is built again when they differ: an editing
cost, never a running game's. A trip whose node went, or whose ends the
change left in parts nothing joins, fails saying so when its turn comes;
entries of trips stopped or sent again since are passed over without
spending a slice (256 a frame at most).

A trip is the way as points (where the person was, the nodes, the goal;
the first or last node left out when the next is nearer than the road's
own way to it) with the metres to each, a speed, and when it set off.
Where the person is at any time is worked out from the clock (`where`:
the stretch found by halving), so thousands travelling cost nothing a
frame; `looked_a_frame` trips (default 1024) are looked at a frame for
having arrived or their person having gone. One arrived (or stopped:
`stop_person`) stays there: `PeopleTravel` keeps where each person sent
since the simulation started is (a few buckets of that map are looked
through a frame for people since removed). Room for everyone's trip is
taken at the first send of a run and a person's place is made when it is
sent (the command's cost), so a crowd arriving in one frame allocates
nothing; a trip's way is allocated when found, a few a frame at most. The clock is the physics' simulated time
(steps counted), so `step_physics` moves people as it moves bodies and a
paused game holds them; a command brings the clock up to the physics' now
first (`sync`, from the one `clock_of` the frame uses too), so one sent straight after `step_physics` sets off from
then. The scene's `Person` is never changed: stopping
the simulation (another run, or another scene) puts everyone back.

`PeopleState` asks `where` for each person it looks at, so the entity of
one who has travelled is made where it has got to, facing along its way.
While a person has an entity its trip is held (`hold`): it no longer goes
by the clock but as far as the entity has walked.

### Walking the way (LW2b part 2)

Each frame `PeopleState::walk` looks at those it holds (at most 1024). One
on a trip is made a walker (`WalkerState::walk_to` with a path given, so
no search): its feet, the way's points ahead and the point 40 m on
(`k_walk_ahead`), straight between them. Roads are laid on the ground, so
the physics character keeps it there, out of walls and up steps, the
walkers step round each other, and a matched character's animation walks
as any walker's does. When it is within 6 m of that stretch's end the
next is given, before the follower slows (the walker keeps its speed);
16 walks are begun a frame at most. A trip has a serial: one sent
elsewhere while it walks is given its new way at once.

How far it has got is its feet's nearest point on the stretches that
begin within 3 m (`k_walk_reach`) of where it had got to: the one it is
on, and those a cut corner or a short link has it on already. It never
goes back, counts 3 m on a frame at most (a way that passes near itself
is not jumped along), and nothing when 20 m off its way. The trip is told
(`PeopleTravel::walked`), so `where`, `get_people` and the camera's
distance follow the entity. Within 0.3 m of the end along the way (and
3 m of it over the ground), or stopped by its follower on the way's last
stretch within 6 m of the end (others stand there already), the trip is
over where it stands (`arrive`). Only on that last stretch, within 3 m of
the end, does one standing in the way end a walk
(`nav::FollowSettings::pack`, `walk_to`'s `pack`): anywhere else it is
stepped round. A walker stopped anywhere else waits 2 s and is given its
way again.

A walker that failed (stuck four times; after the first it looks for its
way over the walkable map to the stretch's end) waits 5 s and is given
its way again; if its detour took it more than 20 m off the way it has
got no farther and tries the same stretch. (Stuck is judged by how much
less of a walker's path is left after 2 s against what it was steered to
go, not by how far it is from where it was: a way that turns back on
itself is walked through, and one shuffling on the spot is stuck.) One
sent elsewhere meanwhile takes its new way at once. One whose walker was taken (struck down as a ragdoll, its
entity hidden, `stop_walker`) waits 2 s, and none is given to one lying
or hidden. People leave the last 64 of the 512 walkers for `walk_to` and
for those getting up; one with no walker to be had stands and tries again
2 s on.

Whenever a walking person stops being a walker with its entity kept (it
arrived, `stop_person`), the scene's entity is put where the walker stood
(`stand`: `Scene::modify`, a change of that one entity), so nothing jumps
back to where the entity was made. An entity let go (the camera left) has
its walker stopped at once, since the next entity made for that person
has the same id; the trip then goes on by the clock from as far as it
walked. Stopping the simulation lets every walker go and puts everyone
back: an entity whose person was elsewhere, or that was put where it
walked to, is taken away and made again (`PeopleTravel::resets` tells),
the rest stay. Game saves leave out the walkers and the ragdolls of
people's entities, and a load places none an older save names (the
people themselves are kept: "Game saves keep the people").

Known limits (the next parts): the way between points is walked straight
(a road through a wall stops its walker: it looks for a way round to the
stretch's end, which one pressed against a wall often cannot start (no
walkable ground under it), and tries again every few seconds); a trip's height is the straight
line between its nodes for those not seen; one stopped by `stop_person`
is kept on its way's line, up to 20 m from where its entity stands; game
saves do not keep trips or where people have got to; nobody sets off by
itself (routines: LW3); everyone goes at one speed whatever the link's
kind, 20 m/s at most on foot; `send` compares the scene's routes whole
with the graph's (about a millisecond with every node and link there can
be: a counted revision when routines send many a frame); stopping the
simulation frees every trip in that frame.

## The living-world gate (living-world plan LW8)

`tools/living_gate.py` peoples the N3 gate's valley: the town's and the
hamlet's houses each a home, 56 villages down both sides of the valley
(eight houses, a well and a field each), roads joining them all, and
5,000 people with a home and a routine each (farmers and townsfolk:
sleep, work, a midday meal, home again; alarmed, they run home). It
opens that as a world, simulating with the clock running a day in ten
minutes (`simulate` with `clock`: the scene's clock moves on while
simulating as it does in play, a view flag in `EditorState` that
stopping by command forgets and a game save does not keep), and:

- before dawn reads everyone asleep at home;
- flies the N3 flight as the valley wakes and sets off, firing a shot
  in the town's street: 60 fps without micro stutter as the other
  gates; the people's share of the main thread (the frame phases
  `travel`, `senses`, `routines` and `people`, which main marks after
  each of the four updates; their medians summed) under 0.5 ms a frame
  in the flight's worst sample; nobody appearing or going close by in
  view (`appeared_in_view`, `vanished_in_view`: nearer than 51 m), and
  nobody far off giving its entity up for want of room (`swapped`,
  `waiting`);
- reads who of the townsfolk is out as the shot is fired (on their way
  or at the market), and that those run home (told to flee, and on
  their way home or there); calm again they are back at work for the
  morning's reading;
- mid morning reads everyone at work, saves the game, lets the day run
  to the midday meal, loads the save, and reads everyone where they
  were, doing what they did, at the hour it was.

A flight is so many frames and a day so many seconds, so the gate
measures the frames' pace before it flies and sets the clock's speed
for the flight alone so that the flight lasts the hour from 5.8 (at 60
fps about 120 game seconds a second, the day's own being 144): the
valley sets off, the townsfolk are out and the shot falls among them
at any frame rate. Each of the day's readings is taken again until it
holds or its hour is past (those late on their way arrive), and is
judged by routine, so the few townsfolk are not lost among the
farmers. A day in ten minutes is 25 seconds an hour while people walk
by the real clock, so the gate's fields and markets are within about
80 m of home and its people walk at 3 m/s. The clock moves by each
frame's real time and people by the simulation's steps (four a frame
at most), so under 15 frames a second the day runs ahead of them: a
machine that slow fails the midday reading. Off a real GPU
(CI) it runs the same day twice as long with four villages and a
shorter flight, and checks all but the speed and the people's budget.
The gate's own arithmetic (the valley's plan, the checks of the day, of
the people's cost and of a loaded game) is tested without an editor by
`tools/test_living_gate.py`.

What the gates set aside (all of them: `gate_common.py`): a frame held
by the desktop handling the window. Windows runs a window's messages
itself while its title bar is held or it is moved or sized, and the
editor's loop stands still inside `poll_events` until it lets go (five
seconds of one frame on the owner's first run of this gate). The window
says when it was itself handled (`Window::take_handled`: moved, sized,
minimised or restored, focus come or gone, or asked to be drawn again
twice or more in one poll, which SDL does every 10 ms while Windows
holds the messages, so a title bar held still shows), the frame's record keeps it
(`FrameTimes::window`, `window` on a slow frame of `get_engine_info`),
and a frame over 25 ms with that set and half or more of it in the
`events` phase is not one of the flight's: left out of its times, and
said with how long it was (the frames after it, catching up, still
count). It cannot hide the engine's own work, none of which runs in
`events`; it does set aside any stall of the desktop's that comes with
such a sign (a display change, a window taking the focus). One with no
sign still counts, and the report says what `events` means. With the 99th percentile over its limit the report
also tells the frames over that limit which are no hitches (their
phases, and the leg of the flight), whether or not there were hitches.

The trips' share: each trip looked at for having arrived finds its
person by where it was last found in the scene's list
(`Trip::person_at`), not by a search, while nobody is added or removed.

## Crowds (crowds plan)

Only people near the camera have a body: an entity with its own posed
copy of the character, a walker, senses (`PeopleState`). Everyone farther
is not drawn. The crowds stage adds a middle tier, "figures": no entity,
no skeleton, one instance of a baked pose each.

### Baked poses (CR1)

A baked pose is a skinned file held in one pose as a small plain mesh
(`giant/geometry/pose_bake.h`, `editor/src/pose_bakes.h`). Three steps
of plain data, on a worker:

- `simplify_skinned` cuts the file's bind mesh to a few thousand
  triangles once. The simplifier only drops vertices, so each one kept
  has its own place, normal, uv and skin weights, and the small mesh
  poses as the original does; every pose of the file is made from it.
  It works from the file's original triangles (its skinned clusters
  hold the coarser levels too: those of depth 0 groups are taken), with
  morph targets at their rest weights (`apply_morphs`). A file drawn in
  parts is cut part by part, each to its share of the triangles by
  size, with the corners where parts meet (`seams_between`) kept while
  the target can be reached with them; when it cannot (more than 1.25
  times the target left), seams and locks are let go and the smallest
  loose pieces dropped. Shape is what the cut keeps: normals count
  little and uvs not at all (a figure is seen small, by its outline;
  the weights `build_clusters` uses for meshes seen close cost a person
  several times the shape error). The pose's `error` is the
  simplifier's own measure in metres; it grows fast below a mesh's
  natural size, so the default 3,000 triangles is where a person of
  about 11,000 still reads a few millimetres.
- `bake_pose` moves that mesh into the pose: the clip sampled at the
  time, the joints' skin matrices, and each vertex as the renderer's
  skinning has it for a sound mesh (broken ones differ in detail: a
  tangent or normal that vanishes or is not finite) (`skin.slang`: the weighted sum, the normal made
  unit, the tangent kept perpendicular, a mirroring joint turning the
  bitangent, a place that is not finite left at bind). The pose is the
  clip's own, as `play_animation` shows it: a clip that moves its hips
  through model space bakes moved (its `center` says where), unless
  it is asked for in place (CR3, below).
- `build_clusters` makes it a mesh like any other, with its levels of
  detail.

`PoseBakes` keeps the poses (1,024 at most), by file, clip, time to the
millisecond, triangles and whether in place; the same asked for again is the same pose
(a failed one is tried again). A bake is a job on its two workers; the
file's figure cut down to a size is made by the first bake that needs
it (a mutex: the file's other poses wait for it) and kept for the
file's other poses of that size until no pose is of that file any
more. The main thread only hands finished meshes to the renderer,
`uploads_a_frame` (2) a frame and, after a frame's first, no more
than `triangles_a_frame` (8,000) triangles; a command's `wait` is the exception (a
tool's: the calling thread helps bake and everything is handed over at
once). A file imported again has its poses baked again from the new
file; one whose file has lost the clip or is no longer skinned fails
and says why. A file with many small parts can come out over the
triangles asked for (each part gets at least 16, and may stop at 1.25
times its share); `seams_kept` says whether every part reached its
share with its joins to the others in place. Commands: `bake_pose`, `get_baked_poses`,
`clear_baked_poses`. The figures below draw them.

Known limits: a clip's morph channels are not baked; the figure is cut
at bind, so a coarse triangle across an elbow bends as a flat one.

### Figures (CR2)

`PeopleFigures` (`editor/src/people_figures.h`) draws the people who
have no entity, out to `distance` (400 m): each a figure, the instances
of its look's baked pose put where the person is (where its trip has it
by the clock, on the terrain there where the terrain has a height),
with the look's materials and height. That is everyone farther off than
those with entities, and anyone near who has none (over `most` of
those, or waiting to be out of sight). A figure has no entity,
skeleton, walker or senses. A look's people stand in one pose: the
start of `clip` ("idle") of the look's file, its rest pose where the
file has no such clip, cut to `triangles` (1,500). The pose is asked
for once someone of the look is within `distance` (four poses a
frame, standing ones first), and its people are made figures once it
is baked.

A frame's work, bounded: the poses' meshes are taken as they are now
(a pose baked again, or forgotten, takes its figures' meshes with it
that frame: a mesh's id is never drawn after it left the renderer;
main hands finished poses over, then updates the figures, then builds
the frame, and commands run before all three); those given an entity
stop being figures (the entities held, 1,024 at most, are looked up
among the figures); 256 slots are checked for their person having left
the scene; and `scanned_a_frame` (1,024) people of the list are looked
at: one within `distance` with no entity and a pose is made a figure
(`made_a_frame`, 64, at most `most`, 4,096), one drawn and now past
`distance + keep` goes, one elsewhere than it was drawn (or whose
ground changed) is put there. One look of the scene's is compared with
what its figures were made from a frame. Only an edit does more at
once, each a pass over the slots (16,384 at most): a look changed,
`most` lowered. A pose baked (in play too, the first time it is
needed), baked again or forgotten has one pass a frame point the
figures showing it at what they show now, those alone sent again.

Figures keep their slots (the lowest free first, doubled from 256 as
more are needed), and `scene_frame` takes them as `FigureDraws`: the
slots, and a version for each chunk of 64. A chunk whose version
changed is built again whole into a cell of its own, placed among the
scene's cells like any other (as many instances a slot as the most
parts a figure in it has; holes where one draws fewer or nothing, put
where the chunk's first figure is, since the renderer keeps a cell's
instances as floats about its first). A look's instances in a pose are
made once a call by the same code as an animated entity's (the pose's
meshes in place of the file's, each part with its look) and copied to
each of its figures in that pose, so a chunk costs 64 copies and one
coming, going or moving re-sends 64 slots. The textures in use are
gathered again only when a chunk draws with other materials than it
did, not when one in it moved or changed pose. They are marked `render::Instance::moves`
(out of the voxel world; drawn as meshes at every distance), and their
materials are counted like any instance's.

On by default (`set_figure_settings`) since the crowd gate (CR6)
measured what they cost on the owner's machine; the setting is the
view's, saved nowhere, so a packaged game draws them too. Limits: changing
`triangles` or a clip leaves the poses asked for before in `PoseBakes`
(1,024 in all, `bake_pose`'s too) until `clear_baked_poses`; a pose
that could not be had is asked for again only after a file is imported
or the poses are cleared; poses are not cleared when another scene
or world is opened, so a long session over many worlds with other
looks creeps towards the 1,024 (past it a new look's far people are
not drawn: `looks_without`). A game's loading screen waits for the
poses being baked (`poses`), but a look's walk and activity poses are
first asked for when someone of it walks or acts, in play.

### Figures walk (CR3)

A look has up to 49 poses, each asked of `PoseBakes` when someone
within `distance` first needs it (4 a frame; standing ones before any
other, a walk's all together when its first walker sets off, and no
other pose is had while it would take the room kept for a standing
pose of each look that has none yet): standing, the walk's
(`walk_poses`, 8: `walk_clip` at even times through it, baked in
place), and one for each of the look's activities (the clip's start,
or its end for one played once). A figure points at the meshes of the
pose it is to show, or at the standing one's while that is not baked
or cannot be had (no such clip in the file, no room for more poses),
so it is never drawn as nothing for want of a pose; when a pose comes,
goes or is baked again its look's figures are pointed again in one
pass over the slots. `scene_frame` makes a look's instances once a
call for each pose met (by the list of meshes a figure points at).

In place: `PoseBakes` takes out of a pose what the clip has carried
the hips over the ground by its time, as a share of the clip's whole
travel (`PoseBakes::travel`: the hips at its end less at its start,
found by name as motion matching finds them), so the step's sway and
rise stay and the figure stays over its spot. That travel is also the
ground a round of the walk covers: a figure `gone` metres along its
trip shows pose `floor(frac(gone / (round * height)) * walk_poses)`,
so feet keep to the ground at any speed, a trip begun again begins the
round again, and nothing is kept for a walker but its slot. A clip that
goes nowhere (made walking on the spot) is given `stride` for its
round.

Those travelling are kept in a list and put on in turn, `moved_a_frame`
(2,048) a frame: where `PeopleTravel` has the trip by the clock, on the
ground there, facing along the way, in the pose it has come to. Each
chunk one is in is built again that frame (64 slots copied). One whose
trip is over is put where it ended and leaves the list. Whether one
is travelling, at an activity or hidden is seen when the list of
people comes round to it (the same pass that makes and removes
figures): `PeopleRoutines::activity` says what it does and where, and
it counts as there when told to stay, or within the place's radius and
6 m (`PeopleRoutines::there`, with the slack the entities' clips use:
a person shows the same as a figure and as an entity).
One at the `hidden` activity ("sleep") there is no figure.

Limits: a rig whose hips are not found by name is not baked in place
(its people stand as they go); a file imported with clips of another
length leaves the poses of the old times in `PoseBakes` until
`clear_baked_poses`; changing `walk_clip` or `walk_poses` makes
everyone a figure afresh; a figure turns at once at a bend of its way
and changes pose with no blend (far off, eight poses a round); one setting off or
arriving shows it up to a pass of the list late (a second with 65,536
people), jumping to where it is; with more travelling than
`moved_a_frame` each moves every few frames; every frame with one
moving gathers the frame's cells again and re-sends its chunks (with
a thousand walking that is in the crowd gate's frame times, CR6).

### A figure and its entity change places (CR4)

A person in reach of both is a figure or has an entity, never both.
Main updates the entities first (`PeopleState`), then
the figures, then draws: one given an entity stops being a figure in
that frame, and one whose entity was taken away
(`PeopleState::let_go`, the frame's) is made a figure in that frame,
where it is and as it is (walking its trip from where its entity had
walked to, or at what it does), not when the list comes round to it
(`taken_over` counts them). Neither only as anyone may be: one at the
`hidden` activity is not drawn, and one whose look has no standing
pose yet, or with `most` figures kept, waits for the list as before.
Those taken over are made beside `made_a_frame`: as many as were let
go that frame, which is a few as the camera moves and at most every
entity there was (`set_people_settings`'s `most`, 256, at most 1,024)
when the people are turned off or `most` is lowered, each a person
looked up, picked and put. An entity just made shows what its routine
has it do from its first frame: the activity's clip is begun in the
frame it is made (it stood so as a figure), where before it stood a
frame first. Clips are begun a few a frame (eight, two of them on
entities not animated yet, as new ones are), so with more entities
made a frame than that (`made_a_frame` over 2) the rest stand until
their turn, a frame or a few; one whose file is still being read, or
with no room to animate one more, stands until it can.

Where the two change places is `PeopleState`'s rule, unchanged (LW4):
near the camera only while unseen, in view only farther off than
`embody_distance` (60 m, out to `view_distance`, 200 m), given up past
`release_distance` or the kept view. With figures on
what that rule hides is smaller: a person waiting to be out of sight
for its entity, or over `most` entities, is drawn as a figure
meanwhile rather than not at all.

Limits: the pose is not carried over. A walking figure's pose is by
the distance gone and its entity's by the motion matching, so the step
may differ at the change (in view only past 60 m); an entity on a trip
is let go where it walked to, which may be a little to the side of its
way, where its figure stands. The entities' count and distances are as
they were: retuning them for the new tier waits for the crowd gate's
numbers from the owner's PC (CR6). Figures are on by default since
that run (below). `tools/living_gate.py` turns figures off all the
same, to measure what it measured before.

### Variety and what figures cost (CR5)

A look comes in colours: `PersonLook::tints` (at most 16, saved with
the look as `tints`, `set_person_look`) are the base colours its
people have, each person the one its `seed` gives
(`world::person_tint`: the seed modulo their number), in place of the
look's material's (`world::person_material`: what that material
draws, so of a file in parts the first part; the others keep the
file's materials or their own looks). Both tiers ask the same two functions, so a person is
the same colour as a figure and as an entity: `PeopleState::entity_for`
gives the entity that material, and a figure's slot points at it
(`FigureDraw::material`: `PeopleFigures` keeps each look's material in
each of its tints where it stays, since a material's textures are
looked up by where its maps are). `follow_figures` makes a look's
instances once a pose as before and gives a tinted figure's first part
the table's material for its tint, looked up once a call for each (a
look draws with at most 16 materials more).
A look's tints changed puts its figures again in their colours and has
its entities made again, as any change to what a look draws does; a
person's seed changed shows when the list comes round to it.

Several looks were there from CR2 (each look its own poses, up to
1,024 in all). Detail far off needs nothing new: a baked pose is a
cluster mesh like any imported one (`geometry::build_clusters`), so
the renderer's cut draws a figure 300 m off with the few triangles its
size on screen needs, whatever `triangles` the pose was baked with.

Not here: whether figures cast sun shadows. They do, as every
instance does, and nothing in the renderer leaves one instance out of
the shadow pages; what that costs with thousands of them moving the
crowd gate measured on the owner's machine (CR6: the GPU's passes
with the figures and without, `shadows` on and off, and the shadow
pages drawn, waiting and behind): 0.04 ms for 3,000, so there is no
switch.

### The crowd gate (CR6)

`tools/crowd_gate.py` fills a square within the N3 gate's town site
(40 m by 70 m, east of the houses) with 3,000 people: 2,000 standing in
nine blocks of three files, and 1,000 walking the ten lanes beside and
between the blocks. Each lane has a place at either end for each way,
0.4 m to that way's side of its middle; a walker's home is one, and
its behaviour (one a lane and a way: two states, each begun as the
other's trip arrives) has it walk to the place at the other end, home,
and across again without end. They start spread along their lanes, so
the lanes hold a steady stream both ways, the two passing side by
side, whatever the clock does. There are no roads: the trips go
straight. Three looks of five colours each, fifteen in
all.

With the figures turned on and everything else as it is by default
(256 entities, 60 m), it measures from 30 m over the square's edge
what the figures add on the GPU: the timed passes with the figures
and without, with the sun's shadows on and off (four states, three
rounds, medians), so that what of the figures' cost is their shadows
is told apart (what they add with the shadows on less what they add
with them off: the figures cast shadows like anything else, and
whether they should is decided by this number), and the shadow pages
drawn, waiting and behind a frame with them and without. The clock
runs at the world's own pace (a second a second): the sun turns the
quarter degree at which every shadow page is drawn again once a
minute, where a day run fast would have the gate measure that and not
the crowd. Then it flies in from 460 m (beyond where figures
are drawn), down a lane at head height between the two streams and
once round the square up to 80 m, turning from the lane's heading to
the square's middle over the first third of the round.

It passes at 60 fps with the other gates' limits over the flight and
each leg; all but a twentieth of the people drawn from the lane on
with no figure waiting for room; every pose asked for baked (each look's standing one and its walk's)
and a quarter of the walkers or more walking at once;
nobody appearing or going close by in view; the figures under 2 ms on
the GPU and no more shadow pages behind with them than without; the
people's four phases (picking and placing the figures is in `people`;
drawing them is in `render` and shows in the frame times) under 1 ms
of the main thread in the worst sample; and no overflow. The 2 ms and
1 ms are first budgets, set before any run on a real GPU. The first
run (RTX 5090, 2560x1440, 2026-11-20) passed: all 3,000 drawn, the figures
0.30 ms on the GPU (0.04 ms of it their shadows), the people's work
0.67 ms median and 0.75 ms worst, no hitches. On that, figures are on
by default; the entities' count and distances stay as they were.

On CI (the null device) 360 people are put through the same on a
shorter flight, without the speed and the costs. Its arithmetic (the
square's plan, the flight, the checks) is tested by
`tools/test_crowd_gate.py`.

## Sound

`engine/audio` (core only) hears the world. `Mixer` (mixer.h) plays a
sound as taps: copies of it each late by a delay, scaled, through a
one-pole lowpass and panned (equal power) from the side it is heard
from, plus a share into one reverb tail (four damped combs into two
allpasses an ear, Freeverb's lengths) whose length follows the latest
play. It renders on the audio thread; the game thread hands it work
(plays, sounds, the listener) under a lock the audio thread only tries
(if it cannot have it, it renders with what it has), and nothing is
allocated there once its sounds are in. 64 voices of 16 taps at most:
past that the one with the least still to play (its loudest tap not
over, or the tail it still feeds) fades out over 5 ms for a new one no
quieter, else the new one is refused; a play louder than 4 at the ear
is scaled down as a whole (its echoes keep their balance); samples are
bounded to 4, decaying states flush to 0 (no denormals), and a soft
limiter keeps the output under 1. Only a play that feeds the tail sets
its length.

`trace` (propagation.h) works out how a sound made at a point is heard at
the listener through a ray cast the caller gives (the world as sound
meets it: a hit's distance, normal and hardness, 0 to 1). The direct way
is late by its length over 343 m/s, falls as 1 / distance (and 0.5 dB a
100 m the air takes), loses its highs with distance (a lowpass falling to
about 4 kHz at 1 km, 1.5 kHz at 3 km: far shots rumble) and, when the
cast from the listener meets something first, is quieter and duller
(occluded). Echoes are first-order: rays from the source spread evenly
over the sphere (64 by default); each spot they hit that faces the
listener and that the listener can see sends back its diffuse (Lambert)
share, so a big cliff answers loud however far it is; echoes within 12 ms
are merged (one wall, not a flutter: grouped by the first of them) and
the loudest kept; nothing later than 60 s is kept. The tail
follows from the rays too: those that hit nothing are sky (absorbed),
their mean path is the place's size (Eyring's formula gives its length,
0.1 to 8 s) and its level grows with the hardness and the reflected
energy near the listener. Cost: the rays, plus one cast for each that
hits and one for the direct way (at most 513).

`sounds.h` makes sounds until there are recorded ones (a rifle's report,
a supersonic crack's N-wave, a click, a tone) and reads and writes WAV
(16-bit PCM or 32-bit float, any rate, resampled; mixed to mono).
`platform::AudioOutput` opens the speakers (SDL3, stereo float 48 kHz)
and pulls the mix from its own thread; with no device the caller renders
it itself.

The editor's `AudioState` (editor/src/audio_state.h) holds the mixer
(on the speakers when the editor is shown; hidden runs stay silent and
render the mix with the frames), the listener at the camera (the
player's eyes in play), named sounds, and the world as sound meets it:
the physics' ray within 1 km (bodies, kits, the ground made near, but
not characters: the listener stands in the player's capsule; each
surface as hard as it is made: concrete 0.9, wood 0.5, dirt 0.3, leaves
0.1, the ground harder the steeper) and the terrain marched past it
(steps of half the height over the ground, 0.5% to 2% of the distance,
halved onto the surface: a cliff 2 km off answers; the listener is the
camera as each command runs). `play_sound`, `record_audio` (the sound alone into a WAV),
`load_sound`, `stop_sounds`, `get_audio`.

Part 2. A blocked direct way bends over or round what blocks it: from just
off the face where the listener's ray met it, points 1/8 m to 256 m up or
to either side (doubling) are tried until one sees both ends, then the
reach is halved nearer the edge (at most 84 casts), and the shortest found
is heard from there, later by the detour and quieter by Maekawa's screen
(about 5 dB grazing, 13 dB at a 0.3 m detour, 23 dB at 3.4 m, at most 30)
and duller the longer it is (only the lows bend far). It is heard that
way when that is louder than through (`occluded_gain`, 0.02: about 34 dB,
a solid wall's, and dulled to 900 Hz); else, or with no way found, it is
heard through. `EchoSettings::air` counts distances that many times over
for what the air takes: the editor sets it from the weather shown (1 dry,
+1 in full rain, +2 in full snow, +1 in thick fog, at most about 4 in
practice), and snow lying on the ground takes up to 80% of what
upward-facing surfaces give back.

`shot.h` hears a shot's crack. The flight is taken straight along the aim,
slowing by the bullets' quadratic drag (v = v0 e^(-drag s), so a rifle
round stays supersonic for about 1.3 km). A resolved shot's flight ends
where it stopped or glanced off (what it went through does not cut it);
a flying one's where a ray along the aim meets something. The shock left
at each point reaches the listener at its time of flight plus the way
from there over the speed of sound; the first of those (a narrowed search:
the arrival is convex along the flight) is the crack, from where the Mach
angle holds (cos = c / v): before the report, and from upstream of where
the bullet passed. None when that is at either end (behind the shooter,
outside the cone, or past where the flight was cut). It falls as
distance^-3/4 (an N-wave) and with the air. The editor's `fire` (resolved
or not) is heard: the report at the muzzle (loudness 100 x sqrt(energy /
3100 J): a rifle 100, a pistol about 40) and the crack (60 x sqrt(mass /
8 g), muffled when the listener cannot see where it left the flight), both
reported in its result. Past 8 shots in a frame a report is traced with
the direct way only (no echoes, no bending). While simulating, each hit
taken (on_hits, after connect_blows's) knocks where it struck: at most 8
a frame, none past 1 km, each 16 echo rays within 300 m and no bending
(about 33 casts). Known limits: a crest narrower than the march's step
there (about 5 m a km off, near the ground) can be stepped over; echoes
are first order only (no flutter between two walls, no echo of an echo);
diffraction takes one edge (not a way over two ridges) and the crack does
not bend; the flight's drop under gravity is left out of the crack, and a
flying shot's flight is cut at the first thing its aim meets (a thin
board it would go through, or a glance off, are not followed; a resolved
shot is); the far ground past the terrain's tiles is not met; there is no
Doppler, and wind does not carry sound.

Look zones (Unity's local Volumes; `world/look_zone.h`, editor
`look_zone_commands.cpp`): a box or sphere with a picture look of its own
(`ZoneLook`: white balance, lift, gamma, gain, vignette, grain, exposure
stops, saturation, contrast, each "nothing" by default), kept with the
scene or the world's index as text (only what is not a default written).
Each frame main asks `world::look_at` for the looks at the camera: every
zone's weight (0 outside, rising over `blend` metres in, `strength` at
most; a reach test first, so far zones cost a few multiplies) and the
looks laid one over the other as sums and products, so their order does
not matter and vignettes and grain never pass 1 (a vignette begins at
the zones' starts weighed by their vignettes; the whole is held to what
one zone may ask). `lay_zone_look` puts the result over a copy of the
view's render settings for the frame, held to their ranges;
`render_settings` itself is never written. A look's exposure stops are
not a setting: `zone_exposure` multiplies the frame's
`Lighting::exposure`, so they apply at once, with auto exposure on or
off and past its limits (it measures the light before exposure, so it
does not fight them). Nothing is made
or kept: 256 zones all round the camera cost a few microseconds.

Sound emitters and reverb zones (s&box's sound points and Steam Audio
reverb, Unity's AudioSource and AudioReverbZone; `world/soundscape.h`,
kept with the scene and the world index, set by `set_sound_emitter` and
`set_reverb_zone`). An emitter is a sound played round and round from a
place or an entity (where it is drawn, plus an offset). Each frame
`AudioState::set_soundscape` (after the water, before `update`) weighs
every emitter at the camera: its loudness by `distance_gain` (the air's
share counted as for plays), faded out over the last fifth of its reach,
times its `through` when it was last found occluded; the 12 loudest go to
the mixer's ambience slots 7 to 18 (4 to 6 are the weather's) (`Mixer::set_ambience`, eased on the
audio thread), each keeping its slot while it stays among them (a slot
handed on fades the old sound out first). Occlusion is one ray from the
listener (`ray_cast`: bodies, then the terrain marched; characters let
through, and the emitter's own entity's bodies), stopping `size` (at least
0.5 m) short of the emitter; blocked, it is heard at `through`
(default 0.15, about 16 dB) with its highs over 900 Hz gone. Rays a
frame: the 12 heard, then those never looked at, then the rest in turn
from where the last frame stopped, 16 in all (1024 emitters among walls
cost about 22 us a frame in a release build). Within `size` (and from
1 m to 2 m of any) a slot is spread all round, so walking through one
does not swing it from ear to ear. Whether one may be heard goes by its
level in the open (so one found behind a wall is still looked at again,
and one gone out of hearing is found afresh when it comes back); which
are heard goes by the level as last found; one whose sound is not loaded
takes no slot. What is kept for each (slot, occlusion) is matched by
name, so adding or taking one away does not move the others. A game may
switch one for its play (`play_sound_emitter`, on the key list; kept in
a game save, forgotten when play stops).

A reverb zone is a box or a sphere with a tail `seconds` long and `wet`.
The one the listener is most in (`reverb_zone_weight`: depth over its
`blend`, ties to the smaller: a room in a hall) shapes every play sent
meanwhile (`AudioState::send`, through which all of the editor's plays
go): its send and its tail's length move from the traced ones toward
`wet` times its loudest tap and the zone's length by the weight. From
half way in, the mixer's `set_room` holds the tail at the zone's length
(plays no longer set it; sent only when it changes), and the emitters' slots send `wet` times the
weight of their level into it (`Ambience::reverb_send`), so a stream heard
in a cave rings with it. Limits: one ray an emitter (no way round an
edge, no thickness: one wall or ten muffle alike), emitters of the same
sound in two slots start their loops together, a zone's tail is the whole
mix's (no two rooms heard at once), and sounds made inside a zone the
listener is not in are traced as before.

The water's sound (water plan W5d). The mixer plays up to 16 sounds round
and round (`Mixer::set_ambience`: a slot's sound, gain, lowpass, the way
it is heard from and how spread round it is), set each frame by the game
and eased on the audio thread over about a quarter of a second (a slot
given another sound, or none, or stopped by `stop_all`, fades the old
one out in about a quarter second, then the new comes in from silence),
and can muffle the whole mix through one lowpass (`set_muffle`, eased
over a tenth of a second). `sounds.h` makes the water's loops (their
ends cross-faded into their starts): little waves lapping (8 s), a river
running (6 s: rushing noise and bubbles), under water (6 s: a low rumble
and a bubble now and then). The editor's `WaterHearing` looks round the
camera each frame, 2 of 16 ways out (all 16 on the first frame and after
a jump of over 8 m: another world, a game loaded; 13 places along each to 48 m, 1 m
apart near and 9 m far, so a pond a few metres across 30 m off can be
missed: it would be faint; the rest kept from earlier frames and heard
again from where the camera is now) through the physics' water
(`PhysicsWorld::water_at`: its index of the bodies, the sea with the
swell now; kept in step with the scene whether simulating or not, so it
is heard while editing) and the terrain (dry where the ground is over
the water: an island): a lake's or the sea's shore where water meets land
along a way (a river's banks looked past), heard by 1 over the distance
to it (2 m at least) and louder with the wind and the body's `waves` (the
sea more), the nearest river each way by its speed ((speed / 2 m/s)^1.5),
and lapping all round when the camera is on the water (not in a room just
under it). `AudioState::set_water` plays them with the muffle in one call
(one lock; slots 0 to 3: lapping, the sea's own lapping
duller, the river, under water) from where they are, dulled by the
weather's air, and under the surface (where the water reaches: not in a
room under it) the whole mix is muffled to 400 Hz with the deep's
rumble. Under is the camera 5 cm below the physics' surface there (the
swell's crest counted where it is now); the picture's under-water view
switches on the renderer's own test, so near the surface in a swell the
two can part by a few centimetres. The weather is heard the same way
(`AudioState::set_weather`, slots 4 to 6, made loops `rain`, `rain_roof`
and `wind` from `synth_rain`, `synth_rain_roof` and `synth_wind`): rain
falling in the open by the square root of how hard it rains (snow falls
silent), rain drumming on the roof by how much cover the listener is
under (main: a physics ray up at the camera and at four places 2 m round
it, against what stands still only, eased over half a second; the roof
drums only where the cover is within 6 to 15 m overhead; under cover the
open rain is a quarter and dulled to 1.5 kHz), and the ground wind from
2 m/s up to a gale's 20,
from where it blows, fainter and duller under cover; under water all
three nearly gone. The shelter is `editor::WeatherShelter` (5 rays up, and
16 level ways of which 2 are looked along a frame, 4 while catching up
after coming under cover: a way is open when the sky is over its end, 20 m
on or just short of what it meets, so a door facing a house across the
street counts and a room's own wall does not); by the square root of its
open share the rain and wind come in as outside (an open door: a quarter;
a porch: all). Thunder (`AudioState::thunder`, the made `thunder` from
`synth_thunder`) follows each new lightning strike (`StormCell::strike`,
the newest lit): from where it flashed in the cloud, or for the one in
four that comes down (`to_ground`) from its foot, late by its distance
(3 s a kilometre, none past 20 km). Strikes wait in `AudioState` (8 at
most, the nearest kept, 2 met a frame) and are given to the mixer half a
second before they are heard, as one voice of four taps (the roll), so a
far one holds no voice and sets no reverb while it travels; the air takes
its crack with distance. `get_audio` reports `rain_heard`, `roof_heard`,
`wind_heard`, `thunders`, `thunders_waiting` and the last `thunder`.
`stop_sounds` stops what is playing;
the water carries on (perhaps after a brief dip), set again each frame
from the water still there.
`get_audio` reports `ambience`, `muffle` and the `water` heard. Rain on
the water is not heard yet.

Splashes (water plan W5e). The physics notes what goes into water in
each step (`PhysicsWorld::water_entries`, `sim::WaterEntry`): a dynamic
body seen awake and dry the step before (none of its own shape, as
turned, under the surface: 12 bytes a body, by its id's index; one in a room
under the water is not dry) and wet
now, or a character whose feet went under, going down at 1 m/s or more
both by itself and against the surface (`k_entry_speed`: a sea's swell
falls and rises). A body asleep is not seen, so one woken wet, pushed
down, or made under water makes none; riding a falling swell or met by a
rising one, none; a character walking down stairs or a slope into it,
none (its own fall speed counts, not how a step down moved it, nor a
lift or sinking raft it stands on); held or
carried in and let go, none. A body that splashed does not again for
half a second; a sea steeper than seas stand (2 m waves 40 m long) throws
a light raft clear now and then, and it slaps down about once a wave.
Each entry has where it broke the surface (the middle of what is under
so far: a log end first, at that end), its speed down (against the
surface) and across, mass and size. Not yet: kinematic bodies, a
character held or carried in. The editor's `PhysicsState` passes them on
after each step (`on_splashes`), and `AudioState::splashes_from` plays at
most 8 of a step's and 16 a frame, the loudest where the listener is first (energy over
distance squared): a splash (1.2 s: the slap, the spray falling back, the
low thump of the hole closing, bubbles) or, for something small (under
2 kg or 0.25 m), a plop, as loud as 0.25 sqrt(m v^2 / 2) (v^2 the speed
down squared and a quarter of the speed across squared: a 300 kg crate
from 4.5 m about 29, a person off 2 m about 9.9, a stone about 1), with a
knock's echoes (16 rays within 300 m), none past 1 km. `get_audio`
reports `splashes` and the last one's `splash_loudness` and
`splash_plop`. Spray and rings on the water wait for the effects part.

Wetting (water plan W5f). The physics lists what had some of it under
water in each step (`PhysicsWorld::in_water`, `sim::InWater`: dynamic
bodies awake, and characters, with the surface's height over each), and
gives a body's bounds in its own frame (`local_bounds`) and a
character's description (`character_desc`). The editor's `WetThings`
(in `PhysicsState`, after each step) remembers each with how far up it
got wet: a body along the side of it that was up as it went in (a crate
floating level is wet to its waterline; one turned over in the water,
that side no longer up, all over), a character to the water's depth over
its feet. Out of the water it dries over 90 s of play, the line kept
(back in within 9 s of coming out, the line kept too; later, from the
new waterline); a
body asleep is as it was (sunk to the bed or floating in a lake: still
in the water). 256 at most, the driest out of the water making way;
cleared when simulating stops. Each frame every one is a wet decal (a
box in its frame from just under its bottom, or just over a character's
feet so the ground is left out, up to the line with the fade above it,
following it as drawn), after the scene's decals; not the player (no
body to see). The shading pass takes the most of the wet decals over a
pixel and wets it with the rain (the wetter counted, not both), after
the voxel cones' dry roughness is taken (the cones follow the dry
roughness: wetting adds none; `wet_surfaces` off leaves wet decals on).
`get_physics` reports `wet`. Not yet: drips, wet voxel colours,
kinematic bodies; what stands near a wet thing inside its box (the
ground under a crate's corner) is wetted with it.

Drop-in lip sync. `AudioState::load` gives a sound with no `.lipsync`
beside it (and `auto_lips`, at most 120 s) lip sync of its own on a
one-worker `JobSystem`: the worker reads the WAV's bytes once, looks for
`giant_cache/lipsync/<path hash>-<bytes hash>.lipsync` under the working
folder (FNV-1a of the whole path in UTF-8, then of the file's bytes and
the cache's version, so a take edited to the same size and time still
bakes again), else decodes and bakes (`audio::bake_lipsync`, no text) and
writes the entry as a temp file renamed into place, removing the same
path's older entries and any temp file over an hour old (a file over
256 MB is not baked, and says so). Results land under
a mutex counted by an atomic, so `update()` takes no lock on frames with
none; one set meanwhile by `bake_lip_sync` wins. A `.lipsync` beside the
sound always wins and is read at load. A face with neither Character
Creator visemes nor ARKit mouth shapes speaks with a jaw joint found by
name (`find_jaw`, lip_shapes.h), turned about model x up to 12 degrees by
how open the visemes are, the way that drops its chin (its child joint
ahead, else the way it sits ahead of its parent, else model +z), read
from the rest pose at each `speak`.

## Game saves (E4 part 1a)

A game save is what a play made of the world, kept apart from the world:
save_world's files (world.json, cells, kept damage) are never written by
it. `engine/save` (core only) keeps slots; it knows nothing of the world,
only text chunks by section name and by cell.

A slot is a folder. `save.json`, its manifest, names the world it is of
(its name and a 64-bit FNV-1a hash of its index), when it was saved, the
play's own seconds, its generation G, and a chunk file for each section
(`sections/<name>.<G>.json`: the player, the weather) and for each cell
that holds anything (`cells/<x>_<z>.<G>.json`). A big world's save holds
only the cells play reached, and a save after a load or a save writes only
the chunks that changed; the rest are carried by name.

A commit writes its chunks under a generation past every one the folder
holds (so no name a manifest uses is ever written again), keeps the old
manifest as `save.prev.json`, then writes `save.json` beside and renames
it over: the rename is the commit. A crash at any point leaves the last
whole save (with only partial or unnamed files more). Each file is
flushed to the disk before it is renamed (fsync, FlushFileBuffers and a
write-through move), and the folders after, so a power loss cannot leave
a manifest naming chunks the disk never got. The manifest is read back
before anything is written: a commit never writes one its own loader
refuses. Opening falls back to `save.prev.json` when `save.json` is
missing or bad, but never past a newer engine's save, which is not
written over either. After the commit,
files neither manifest names are cleaned away, and so are partial files.
A base older than the slot (a stale writer) is refused, and so is a base
from another slot (its files are not there). The manifest is strict:
unknown keys, a newer format, numbers that are not whole or not in
range, bad names (lowercase letters, digits, '-' and '_', so folders that
ignore case cannot make two one, and no Windows device names), and file
names outside the
slot's folders or naming another cell are errors, so a save from
elsewhere can never reach outside its folder. Commits, opens and reads
block on the disk: the caller runs them on a job (rule 9). Limits: 2^20
cells and 256 sections a slot, 64 MiB a chunk.

The world's side is the game's damage layer (`Scene::set_game_damage`,
`game_damage_in`, `clear_game_damage`, `shown_damage_in`): damage by cell,
shown over the kept damage (a cell the game holds is the game's, whole),
never saved with the scene or a world, copied and moved with the scene.
`kept_kit` finds the game's records first, then the kept records of cells
the game holds nothing of; the forest's feed and its follower read
`shown_damage_in`, so a game's felled trees lie and its broken buildings
stand broken exactly as kept damage does, within the same budgets.
Holding or freeing a cell marks its kept records' placements changed too
(they are hidden or shown again). An empty cell is not held: a game breaks
more than the world kept, never less. Streaming is untouched: it reads and
compares the kept damage only, so a cell with game damage unloads as usual
and the game's stays held. keep_damage and clear_damage are refused while
a game's damage is shown (what the bodies and trees show is not the
world's then); get_physics counts the game's apart (`kept.game`).
`save_cell_damage` / `load_cell_damage` and `save_weather` /
`load_weather` give a cell's damage and the weather as text of their own
(a save's chunks).

Part 1b: the editor's `GameSaves` (editor/src/game_saves.h) keeps slots
beside the open world, in `<world>/saves/<slot>/`; streaming never reads
there. A save gathers at once, as copies, what to keep: by cell, the
damage shown (`PhysicsState::game_damage_now`: the game's layer with what
the bodies broke and the forest felled now, gathered as keep_damage
gathers them, touching nothing; a cell they add to starts from what it
shows, so the world's kept records there are kept with it, and records
whose placement moved since go), and sections `camera` (where it is,
where it looks, and whether play is on) and `weather` (the weather it is
going to, not a blend under way, and the ground now). Its job makes the
text and commits it; a save to the slot last saved or loaded (the same
world session and scene) writes only the cells whose damage changed, and
drops the cells that hold none now; after a failed save, or the base slot
deleted, the next is whole. A world is named by its folder and a hash of
what the records depend on (its kits, scatter and ground samples, not its
lighting, weather, cells or next id), so a save of a world whose kits or
scatter changed is refused unless forced. A load's job opens the slot and
reads and checks every chunk (cells must hold only what is in them); then
play and simulating stop (what they broke since goes), the game's damage
is cleared and the save's set, 64 cells a frame, and last the camera
(where it was and looked; the fly speed stays), the weather (shown over
the scene's own until set_weather, clear_weather, an undo of them, or
close_game) and its ground come back, and play starts again if it was
on. One save, load or delete runs at a time, each on the job; a result
begun for another scene or world session is dropped, and a new scene or
another world forgets the game (and its play seconds).

Part 2a: the ground a game dented. A save's cell chunk also holds, as
`heights` (rows of exact text, as terrain tiles have them), the whole tile
of each cell whose ground a game shows dented (`PhysicsState::ground_now`:
a simulation's dents and a loaded game's ground). Loading presses each in
(`PhysicsState::press_game_ground`, a second `GroundDamage` under the
simulation's: its tiles as authored kept aside), at most 8 tiles a frame
before that cell's damage; a tile not in the scene yet waits and is pressed
in as it streams in (256 waiting looked at a frame). Dents simulated over
the game's ground go back to it on stopping. `GroundAsSaved` lifts both
layers (dents first) for every write of the world (save_world, save_scene,
terrain edits and their undo), and nests; a tile edited otherwise since
(a sculpt, an undo) is the world's again and leaves the game.
`close_game`, another load, a new scene or world put the ground back as
authored with its versions. keep_damage and clear_damage are refused while
a game's ground is shown or waiting. Known limits: a game tile keeps its
cell loaded, and its far chunk's saved tiles with it (as dents do while
simulating, but for the whole game); get_world counts game tiles as
unsaved cells (save_world and open_world's check do not); each terrain
edit lifts and puts back every game and dented tile; a forced load of a world with other ground
samples skips its ground (`skipped`); a tile the world no longer has waits
until close_game; ground_now copies each dented tile on the frame.

Part 2b: the bodies and autosave. A section `bodies` holds whether it was
simulating and, while simulating, each dynamic entity the simulation
moved (`entity`, `position`, `rotation`) with where the scene had it
(`of`): stale poses (an entity edited since) are not saved, and a
loaded game's not put back yet are saved as they were. Loading simulates
again if it was (or plays), then puts them back with
`sim::ScenePhysics::place` (the body there at rest, posed), 4096 a frame
round-robin over 8192 looked at, once no bodies wait to be made (at most
120 frames held so: a body knocked about meanwhile is still put where the
save had it); one whose
entity is not in the scene yet, has no body yet, or whose ground (the
tile, or a game's still waiting) is not in yet waits, one moved in the world since (its transform not
`of`) or not dynamic any more is skipped, and all of them go if that
simulation stops. Autosave: while playing, every `autosave_seconds` of
play (300; set_autosave, 0 off), a save to slot `autosave`, not while a
save or load is under way or the player is being put down;
bodies still waiting are saved as they were; it has its own base (a save to
the user's slot after it is still of changes), it shows in get_save's
`slot`, `doing` and the last save's numbers as any save, its errors are `autosave_error` (apart from `error`), and each
save's gathering on the frame is timed (`gather_ms`). Known limits: a
waiting body's entity that never streams in (or was deleted from the world
since) waits until the simulation stops, counted in `bodies_waiting`; past 4096 bodies a frame, those put back
first may land among those not yet; a body fallen past 1e8 m is not
saved; a save made playing loads playing, and stopping play then stops
simulating (whether it was on before play comes with the player, 2c); autosave's gathering is the same as a save's (every game cell,
every dented tile copied on the frame).

Part 2c: the player. While playing and put down, a section `player` holds
its `feet`, `velocity`, `climbing` (the wall's normal, or null; not while
pulling itself up a ledge), `carried_by` (an entity, or null), and what
stopping goes back to (`returns_to`, the camera, and `was_simulating`).
Loading starts play with `PlayState::start(..., SavedPlayer*)`: held as
play starting is until what it stands on is in (at its feet, not the
camera), then put there (`set_character_position`), moving as it was
(`sim::PhysicsWorld::set_character_velocity`), on its wall again
(`take_hold`: as walking into it, the wall it faces out of) or carried
again (the carrier's body, if made by then; a carrier whose saved pose is
put back later carries it again from its saved feet once it is); stopping
play after a load goes back where the saved game's play began. A save made
while a load's player is still being put down holds that load's player. Known limits: a carrier whose body is not made yet is
not taken hold of again; a jump asked for, the eased eye height and the
input held (keys, set_player_input) are not saved.

Part 2d: the walkers. While simulating, a section `walkers` holds each
walker's entity, `feet`, `yaw`, `velocity` (its character's), `target`,
`speed`, `phase` (searching, walking, arrived, failed), `reason` and `of`
(where the scene had its entity: one moved in the world since is not this
save's). Loading lets every walker go with the simulation, then, once
simulating again, makes each again where its feet were
(`WalkerState::resume`), at most `walkers_per_frame` (64) a frame and 1024
looked at, each once its entity has been in the scene a frame (its cell's
bodies and ground seen by the physics), the ground under its feet is in
(a game's too) and no bodies are being made or put back (that held at
most 120 frames of it being in). A walker that was searching or walking looks for
its way again from there; one arrived or failed stands there as it was.
One given a body, hidden, moved in the world or sent walking since is
skipped; a section naming one twice is refused. Known limits: a walker
whose feet stand on terrain not streamed in at all is not held for it (as
walking is not); the path it was following is not saved (looked for
again: it may take another way round), nor how often it was stuck.

Known limits: inventories and the clock are not saved (neither is in the editor yet); damage
in a cell that streamed out while playing is not in the save (the
simulation lets it go there too); a save gathers every cell the forest
knows at once (a frame's cost grows with the cells loaded); list_saves
reads each slot's manifest on the frame.

## Game UI (E5 parts 1 to 4)

The game's own UI, apart from the editor's ImGui panels: `engine/ui`
(core, rhi; nlohmann_json privately). Part 1: fonts, text and the canvas.
Part 2: screens from data. Part 3: HUD pieces. Next: menus (pause, save
and load, settings), which also route the real mouse and keys to screens.

- **Fonts** (`ui::Font`): TrueType bytes (stb_truetype, the copy Dear
  ImGui ships, compiled static in `font.cpp`) made into signed distance
  glyphs, packed (stb_rect_pack) into one RGBA8 atlas: white, the alpha a
  distance, 0.5 on the outline, `spread` pixels (8 at the 40 px it is made
  at) to 0 or 1. Basic Latin, Latin-1, Latin Extended-A and a few symbols
  (dashes, quotes, bullet, ellipsis, euro, arrows, minus, times): 330
  glyphs of the default font, 1024 x 512, about 150 ms, once, when it is
  loaded (never mid-frame). A character it lacks draws as '?'. Kerning:
  the font's kern table between the glyphs held, plus GPOS between Basic
  Latin's. A 4 x 4 solid block in the atlas lets rectangles share the
  text's draw call. The default font is Roboto Medium (Apache 2.0, from
  ImGui's misc/fonts), built into the engine (`embed_file.cmake`). Only
  fonts the project ships are loaded: stb_truetype trusts its input.
- **Text** (`ui::measure`, `Canvas::text`): UTF-8 read strictly (bad
  bytes, overlongs and surrogates as U+FFFD), kerned, line breaks, wrap at
  the last space within a width (a word wider than it broken where it
  stops fitting), align left, centre or right, line spacing, outline and
  drop shadow. The baseline is snapped to a pixel.
- **Canvas** (`ui::Canvas`): rectangles, frames, lines, images and text
  in pixels into one `rhi::UiDrawList`; consecutive draws with the same
  texture, shade, outline and clip share a command; a clip stack; at most
  2^18 vertices a frame.
- **RHI**: `UiDrawCommand::shade` (`UiShade::plain` or `sdf`), `outline`
  (distance units, 0 to 0.5) and `outline_color`; ui.slang turns the
  distance into coverage over `fwidth` of it (an edge about a pixel wide
  on screen at any size) and lays the outline under the fill.
- **Editor** (`GameUi`): drawn over the scene, under the panels, while
  playing; its screens, toasts and subtitles laid out in the viewport's
  free area between the docked panels (`EditorState::view_area`, set by
  the panels each frame; a game uses the whole window), so a HUD anchored
  to a corner is not hidden under a panel. The crosshair stays at the
  window's middle, where the view aims (`set_game_ui` "always": in the editor too, for screenshots;
  "never"). One UI unit is a pixel at 1080 lines high (scaled by height /
  1080). For now: a crosshair while playing (dark-edged), toasts at the
  bottom ("Saved" or "Autosaved" when a save is written; `show_toast`), a
  "Saving…" or "Loading…" mark while one is under way. `get_game_ui`
  reports vertices, draw calls, build_ms and the font. It is built after
  the frame's commands, so a command's change (set_game_ui, show_toast)
  shows from the next frame: a screenshot wants a frame between.

- **Screens** (`ui::Screen`, part 2): a tree of widgets loaded from JSON
  (the format is in `screen.h`): panels, text, bars, images and buttons.
  Loading is strict: an unknown key, a wrong type, a colour that is not
  `#rrggbb[aa]`, a button with no id or two widgets with one id is
  refused, saying where (`screen.children[2] ("hp"): ...`); at most 4096
  widgets, 32 deep. Laid out (only when the values, size or scale
  changed since it last was) in two passes, both linear in the widgets: sizes up from the leaves (text measured, a row or column the
  sum of its children with gaps and padding, `size` 0 fitting what it
  holds), then places down from the root: by `anchor` (a point of the
  parent), `pivot` (its own point put there) and `offset`, or stacked in a
  `row` or `column` (across which the anchor still says where, and
  `stretch` fills). The root fills the screen. Units are pixels at 1080
  lines (times the scale), so a screen fits any window and aspect. Text
  filled in is at most 4096 bytes a widget and 64 KB a frame across all
  screens (the rest not shown), which bounds a frame's measuring and
  drawing however a screen is written. `visible` names a value (`!name`:
  while it is not); a hidden widget hides all it holds (not drawn,
  clicked or focused, and takes no room in a row or column).
- **Values** (`ui::Values`): numbers, text and flags by name, set by the
  game; text fills `{name}` and `{name:2}` from them (`{{` a brace), a
  bar's `value` and `max` are numbers or names. At most 4096.
- **Input**: `click` and `point` find the top button shown (within any
  clipping parents); `move_focus` goes through the buttons shown in the
  order written, round the ends; `activate` says the focused one. A
  button is drawn in its `hover` colour while pointed at or focused. A
  shown widget with a background takes a click from the screens under it
  (a menu over the HUD).
- **Editor screens** (`GameUi`): named screens (at most 32, 16384 widgets
  in all), drawn by layer between the crosshair and the toasts, filled
  in from `GameUi::values`; images by name from textures game code gives
  (`set_image`; nothing in the editor gives any yet, so image widgets
  draw nothing over MCP). A screen loaded after the first frame is laid
  out at once, so it is clicked as it will be drawn. Clicks, presses and activations are queued as events
  `{screen, id}` (at most 64; the oldest go) for the game to take. Over
  MCP: `ui_load_screen`, `ui_remove_screen`, `ui_set_values`, `ui_click`,
  `ui_key`, `get_ui_events`, `get_ui_screen` (every widget's rect as laid
  out). In play, the window's mouse and keys reach screens through the
  menus (part 4); otherwise MCP and code click them.

- **HUD pieces** (part 3, `hud.h`): `ui::View` (the eye: position,
  orientation, fov) and `project` (world to screen pixels, doubles to the
  camera); headings and bearings in degrees clockwise from north (north
  -Z, east +X). `ui::Markers` (at most 256): a diamond, label and
  distance at a point in the world; off the screen or behind, clamped 48
  units inside the edge with an arrow the way (unless `clamp` is off);
  hidden past `max_distance`, fading over its last tenth. A `compass`
  widget draws the heading (its `value`), ticks every 15 degrees,
  letters at 45, and the markers by bearing (past its `span`: dimmed at
  its edge). Any widget may `fade` in and out over seconds as its
  `visible` changes (`Screen::advance` each frame; it fades in from its
  first frame; a button is clicked once half in; fading out it is drawn
  where it was last laid out, even if the screen resized, not clicked
  but still covering what is under it, its text still counted in the
  budget). Health and stamina bars and interact
  prompts are screens (bars, and text shown by a value). In the editor,
  markers draw under the screens, a whole-screen fade (`fade_to`) over
  them, and each frame (after the camera moved, so markers meet the scene
  drawn) sets `heading` (smooth: show it as `{heading:0}`), `playing`, and
  while playing `player.speed` (to 0.1), `player.on_ground`,
  `player.climbing`. A screen lays out again only when a value its layout
  read (its texts and `visible`s) changed: bars and compasses read theirs
  as they draw, so a compass turning lays nothing out. Widget fades and
  markers stop while the game UI is hidden; the whole-screen fade goes on
  (drawn when it shows again).

- **Menus** (part 4, editor `game_menus.h`): screens made as JSON in code
  (`menu.pause`, `menu.saves`, `menu.settings`, layer 900) and driven by
  values. In play, Esc no longer stops play (`PlayState::escape_stops`
  off): it opens the pause menu (resume, save, load, respawn, photo, controls,
  settings, quit to editor). Controls (`menu.controls`, from the main menu too)
  lists the player's own keys and, beside them, the world's binds that
  have a `label` (world::KeyBind), by key, 24 at most and the rest
  counted. Its words, the moves' names, the keys' names (`key.<name>`)
  and what it says (kept as a string key and its parts, PlayerKeys'
  refusals by `KeyRefusalCode`) are strings of the player's language,
  said again when the language changes.
- **Languages** (editor `translations.h`, world::Language): the world
  keeps its text in languages (code, name, strings by key; the game's own
  first; in the file as `[key, text]` pairs, which this JSON reads in
  linear time where an object of thousands of keys took minutes). The
  game UI shows a string with `{#key}` (ui::Values::set_strings: a
  template's `{#key}` is the text, its own `{name}`s filled in, a missing
  key shown as the key) in screens, subtitles and toasts. `Translations`
  lays the player's pick over the game's own over the engine's English
  (its menus' words), made again only when a command counts
  `Scene::languages_revision` up, a new scene comes or the pick changes
  (a frame otherwise: two comparisons); then every `{#...}` lays out
  again. The pick is a setting (`language`), the settings menu's Language
  goes through the world's. Every key there can be rebound (Godot's InputMap): click it,
  press the new key (Esc leaves it), and what had that key takes the old
  one (`PlayerKeys` in `player_keys.h`: each move has two slots, a bind
  takes no modifier, Esc is the menus'). The world keeps the keys its
  binds were authored with; the player's choice is a setting (`keys`,
  `moved_keys` in the game's settings file, only when changed), pushed
  to `PlayState` (held keys per key, so a move with two keys stays held
  while either is) and `KeyBinds` (a move's key runs no bind; a press
  looks the bind up in a few dozen comparisons). While a menu is open over play, `GameMenus::game_seconds` is 0:
  the frame loop gives that to the player, physics (bullets and dust
  with it), walkers, animation, cloth, swings, weather, scripts and the
  play clock (audio and the UI's own fades keep real time), the mouse is
  released, and the window's input is the menu's: the pointer (points
  times pixels per point) points and clicks, Up/Down/W/S/Tab move the
  focus, Enter or Space presses, Esc goes back or resumes. Keys held when
  a menu opens are let go; a key repeating (`InputEvent::repeat`) does
  not press, toggle the pause menu or jump again; a menu opens with no
  focus. Menus take the window's input only over play and only while the
  game UI is shown (with it hidden, Esc stops play as before). The saves
  menu reads the slot list on a job when it opens ("Reading saves..."
  until it is in): slots newest first, at most 8 rows, the autosave left
  out when saving, a slot of an older world or one that cannot be read
  not loaded; "New save" takes the next `save-N`. A load or save that
  fails on its job, after the menu closed, is a toast. Screens named
  `menu.*` are the menus': MCP cannot load or remove them, clearing all
  screens keeps them, and `get_ui_events` leaves their presses. Settings (UI scale 0.5 to 2, vertical FOV 40 to 110, look
  speed 0.25 to 4, fullscreen, vsync) last while the editor runs (a
  game keeps them: below) and apply at once, but fullscreen and vsync,
  which are a game's: a game takes fullscreen at once and vsync when it
  next starts (the swap chain is made with it), the editor only shows
  them and leaves its own window and frames alone. Only
  the menus' own screens' events are taken; the game's stay queued for
  `get_ui_events`. MCP: `get_menu`, `open_menu`, `set_game_settings`, and
  `ui_click` on the menu screens.
- **Run as a game (N7 part 1).** `giant_editor --game <world folder>` is
  the same program with `EditorState::game_mode` set: the world is opened
  before the first frame (the program ends with an error if it cannot
  be, or if the game UI has no font to draw its menus with), no editor
  panel, camera or brush runs, the game's UI always shows, and the menus
  lead. Outside play the main menu stands (`Menu::main`, screen
  `menu.main`, titled with the world folder's name) and takes the input:
  Continue (the newest save a load would take: of this version of the
  world and of this folder's name, looked for among all the slots when
  the menu opens, on the job; shown when there is one), New game (the
  game closed, `GameSaves::close`, so the world is as authored, and play
  started at the world's player start, or with none from the view the
  program opened with), Load, Settings, Quit (`quit_requested`). The pause menu's
  Quit reads "Quit to menu" and leads there, as does play stopped any
  other way; Back and Esc from the saves and the settings lead to the
  main menu (to the pause menu in play), and Esc does nothing on it. A
  game loaded from a menu is watched until it is in (`m_loading`), behind
  the loading screen (below): one saved in play goes on when its world
  is in, one saved outside play is started then,
  and one that fails on its job leads back to the main menu, which says
  why (`notice`, `menu.message`; in play the game goes on and the saves'
  toast says it). The editor has no main menu (asking for it there closes
  the menus). Nobody can be asked a question in a game (the editor's
  question windows are its panels'), so script files and mods' scripts are
  treated as with no window at all: not loaded unless allowed on the
  command line. Not yet: the game's own
  screens show behind the main menu, and scripts run there too. Tested by
  `editor/tests/test_game_menus.cpp` and end to end by
  `tools/game_smoke.py` (ctest `editor_game`).
- **A game's settings last (N7 part 2).** A game keeps the settings
  menu's values between runs as text (`settings_text`: JSON, a key a
  line, numbers to three places: `ui_scale`, `fov`, `look_sensitivity`, `fullscreen`, `vsync`,
  `window` [width, height] in points), in `game_settings.json` in the
  person's settings folder (%APPDATA%\Giant, or the XDG config folder),
  or the file `--player-settings` names (tests: never the machine's
  own). `main` reads it before the window is made, since the window's
  mode and size and the swap chain's vsync are taken there, and hands
  it to the menus (`GameMenus::keep_in`). A key left out or of the
  wrong kind keeps its default (the wrong ones are logged), values are
  clamped, and a file that is no JSON gives the defaults: a broken file
  never stops the game. A file with anything wrong in it is copied to
  `game_settings.json.bad` before the game writes over it, so what a
  person wrote by hand is not lost; keys the game does not know are not
  written back. A setting changed is written on the menus' job
  (`write_text_file`: beside, then renamed over; no wait on the disk on
  the frame): one write at a time, each the newest text asked for
  (`GameMenus::Keeper`, since a thread waiting on the jobs runs them
  too). As the program ends what is not written yet is, a write that
  failed is tried again, and the window's size goes with it (noted each
  frame while it is a plain window, not fullscreen or maximised, never
  a reason to write by itself; that it was maximised is not kept).
  `--no-vsync` wins for its run without changing the setting:
  `get_menu`'s `vsync_now` and `fullscreen_now` say what the program
  has. Fullscreen is borderless over the
  window's screen at the desktop's resolution
  (`platform::Window::request_fullscreen`): no display mode is changed,
  so there is no resolution to choose. The editor itself keeps none of
  this (`kept_in` empty): its menus' settings last while it runs.
- **A game's loading screen (N7 part 4).** A game does not begin play
  into a world still arriving. `GameMenus::begin_play` (a new game) and
  `GameMenus::load` (a game loaded from a menu, from the moment it is
  asked for, so the world it replaces is never shown half gone) show the
  screen `menu.loading` on a layer of the game UI no screen a game
  loads can have (`GameUi::k_top_layer`; the world's name,
  "Loading...", a bar; opaque from its first frame), and play begins
  when nothing has been coming for `k_quiet_frames` (10) frames in
  which streaming looked at the world (`WorldStreaming::updates`: a
  frame that could not be drawn says nothing of what is to come). What is coming is counted each frame (`GameMenus::Loading`,
  `get_menu`'s `loading`): the saved `game` itself while it is read and
  put in; the `cells` streaming is bringing for where the camera is
  (`WorldStreaming::coming`: within the load radius, or touched by an
  edit, and not read yet, being read, or read and waiting for their
  frame's budget; not one whose file failed); the `textures` waiting to cook, cooking, waiting
  to upload or reading finer levels (`TextureLibrary::pending`); the
  `ground` tiles whose mesh is still to build (not those built and
  waiting for room in the renderer's geometry pool: those are the
  GPU's own, below; a loaded game's dented
  tiles are put in as their cells come and built then; those waiting
  for cells far off, which never come, are not counted); the cells
  whose `scatter` is waiting to be placed or being placed
  (`ScatterStats::building`); the `far_ground` chunks to be read, being read or
  built (the same); the `poses` being baked (`PoseBakes::baking`: those the
  far-off people are drawn in, asked for once someone of a look is
  near); and, once all of those are in and unless the game is playing
  already, the `bodies` the player would stand on or in (entities'
  bodies, ground, trunks: `PlayState::world_waits`), for at most
  `PlayState::k_most_placing_seconds` (5, as play itself waits for
  them), and the GPU's own as the last frame's `RenderStats` say it:
  `voxels` (`voxel_pending`: the far world) and `light` (`gi_waiting`;
  neither while the voxel world is off, whose counts stay as they
  were), `shadows` (`shadow_behind`: pages never drawn or long behind,
  not the backlog of what moves on them, which may never end) and
  `geometry` (cluster groups asked for and not loaded, `waiting`, and
  the ground's tiles waiting for room), for at most `k_most_gpu_seconds` (5, of the clock rather than of
  frames) with none of the voxel world built or lit meanwhile (a pool
  too small may never let it all be done) and `k_most_gpu_seconds_in_all` (30) in all (on a
  software device a frame takes seconds); play then begins with a line
  in the log saying what was left, and the bar still ends full. While
  the screen stands nothing is played, so the frame's shares are a
  loading screen's (main.cpp): plants are placed 128 cells at once and
  65,536 instances swapped in a frame (4 and 4,096 in play), the
  ground's tiles meshed and put up 256 a frame (8), cells read 1,024 at
  once and put in the scene 65,536 entities a frame, and the voxel
  world has 12 ms a frame and more workers (up to half the cores, eight
  at most, beside the two to four of play). The cells' reader, the
  ground's builders and the plants' placers each get more threads too
  (`MoreWorkers`, more_workers.h: a quarter of the cores each, one to
  six, started the first time a loading screen asks and given nothing
  in play, where they sleep once what the screen left them is done;
  jobs take turns between them and the system's own one or two, so
  play's threads and its frame are as they were; cells read in one
  frame join the scene in the order they were asked for, whichever
  thread was done first). `game_gate` prints
  the frames each loading screen stood beside its seconds. Before
  that wait, once the bodies are in, the view is moved to where the
  player's eyes will be (`PlayState::eye_at_start`: a new game's view is
  the world's player start, or wherever the world's was left; its player stands on the ground under
  it), so what the GPU makes round the view (the voxel world's window
  above all) is made for play's first frame: otherwise the window moves
  as play begins and a slab of bricks at each level is built again
  (about 1,500 on the valley). The view found is kept: the eyes are
  worked out from it each frame (a roof may come in after its ground),
  play starts from it and returns to it, and it is put back if the
  screen goes without play. (`busy` saves count as `game` too: one being written while
  the screen stands.) So a game starts with ground to stand on
  and with its first cells and textures already in, not arriving over
  the first seconds of play (rule 9). A loaded game that was saved in
  play is playing the moment it is in: the screen stands over play as a
  menu does, so the game is held still (`paused`, and `main` gives the
  frame the load lands in no game time either) and goes on when its
  world is in. The bar is the share of all that was ever to come that
  has come (`progress`, never back: more found to come, as a cell in
  brings its textures, holds it where it is); the last tenth is the
  quiet frames after the first two. After `k_most_loading_seconds` (120) seconds of frames
  (each counted as at most a tenth of a second, so a window put away
  costs none, and not while the game itself is read: a read that never
  returns, as from a drive gone away, holds the screen as it would have
  held the load) play begins
  whatever is still to come, with a warning in the log saying what was
  (a world that cannot come in must not hold the game for ever). Esc
  does not leave the screen; another menu opened by a command, or play
  begun or ended by one, ends a new game's loading (a game being read
  keeps its screen through the play it stops and starts, and gets it
  again over a menu opened meanwhile once it is in: it is to be
  played). `loading.shown` counts the times the screen was put up; the
  other fields keep what they last said once it is gone. Not waited for: the nav tiles, people's
  entities, sounds. Toasts and `fade_to` still draw over
  the screen. No loading screen: the editor (play there begins at once,
  as before), the `play` command, and a game loaded by the `load_game`
  command or a script. Tested by `editor/tests/test_game_menus.cpp`
  (cells that stream in while the screen stands and the bar's way
  there, the longest wait, a cell that cannot be read, a game loaded in
  and outside play) and in `tools/game_smoke.py`.
- **The game gate (N7 part 5).** `tools/game_gate.py` builds the N3
  gate's valley in the editor, saves it and packages it (`package_game`),
  then runs the packaged program from another folder as anyone handed it
  would: New game from the main menu, the loading screen, the player
  running towards the town for 1200 frames (`set_player_input`), the
  game saved, left for the main menu and taken up again with Continue,
  and 1200 frames more, running back the way it came. The frames are counted from just before the
  loading screen went (`Editor.begin_frames`, `read_frames` and
  `end_frames` in `gate_common.py`, which `fly` is made of), so what the
  screen should have waited for shows as hitches at the start of play.
  It passes when the package is whole with nothing of the chat or a key
  in it, each run holds 60 fps without micro stutter (the gates' own
  limits), each loading stood once and ended with its bar full in under
  a minute with nothing it counts still to come, the player ran 20 m or
  more and ended on the ground, the game taken up again is where it was
  saved, and streaming never failed. The valley names a player start
  (on the river's bank, looking towards the town), and the new game is
  to begin on the ground there. It prints how long each loading
  took and what was behind when play began (the voxel world, its light
  and the shadows are waited for by the loading screen for at most
  30 s). On CI
  (null device, optimised builds: ctest `editor_game_gate`) all but the
  speed; its own arithmetic by `tools/test_game_gate.py`. Before the
  packaged game is run, the editor's camera (not the game's player: the
  editor's own streaming, the voxel world at play's 1 ms a frame) also
  flies down the valley towards the town, 12 m over the ground, at 30
  and 90 m/s (by the clock, so the same speed at any frame rate; 10 s
  each, 2 s on the null device), each from a standstill with nothing
  coming in (cells, ground, far ground, scatter, the voxel world, its
  light, the shadows; waited for at 8 ms a frame). For each it prints the
  frame times, the most work the voxel world had pending (bricks to find
  or build, changes) and what it had as the camera stopped, how many
  bricks it built of those marked in the frames sampled (every other
  frame, those the camera moved in), whole rebuilds, and how long after
  stopping everything had caught up with what came last: measured, not
  judged yet, except that on a real GPU it must catch up within 60 s. A
  flight that cannot be flown is a failure of its own, and the game is
  still run. After the flights the camera jumps 1.2 km
  (`set_camera`) to where nothing is in: the gate prints how long the
  world round it took and what came last, and fails if the editor did
  not say it was arriving, or still says so once it is in (on a real
  GPU, also if it is not in within 60 s). And the game taken up again
  ends with a fast travel (`travel_player`) to the far end of the
  valley, past what is loaded round the player, to a point in the air
  (the ground there is not read yet): the loading screen is judged as
  the other two, the player is to stand on the ground there, and 600
  frames of play after it are printed.
- **First and third person (sandbox part 2).** The player's view is
  through its eyes or from behind them (`PlayState::View`,
  `set_player_view`: `first`, `third`, `toggle`). Nothing but where the
  camera stands differs: the player walks and looks by the same yaw and
  pitch, and `PlayState::eyes()` is the eyes whichever it is (what the
  people see, what a save and `set_player_start` take for where the
  player is). In third the camera stands `view_distance` metres (4; 1
  to 300, `zoom` multiplies it: the trees' trunks and loose things are
  bodies only within some 380 m of the camera, so no further) back from
  the eyes along where they look and `k_view_rise` (0.5 m, less within a
  metre so it comes home to the eyes) up, so the body is under the middle
  of the picture and looking down raises the camera; it is never lower
  than `k_view_floor` (0.5 m) over the feet, so looking up brings it
  down behind the player and not into the ground. One ray a frame from
  the eyes to where it would stand, against the fixed world only
  (ground, walls), and a second while something carries the player,
  against the body it is on and that entity's other bodies (in a giant's
  hand or on her shoulder the camera is not inside her: `carry_on` is
  told whose a palm is, the seat is hers by `set_stand_in`; her walking
  character, which stands round a rider, is let through), keep it
  `k_view_clear` (0.3 m) off the face of what is in the way (further
  short of it along a line that meets it at a shallow angle, 1.5 m at
  most; what is further off than that is not in the way yet): at once
  when something comes in the way, gliding (`k_view_ease`) otherwise,
  as it glides between the two views. Nothing else that moves stops it
  (it would throw the camera about). In first person nothing of this
  runs (no ray). The player's body is an entity the game names
  (`figure`: body "none", of the scene it was named in): each frame
  `PlayState::place_figure` has the walkers draw it at the player's feet
  facing where it looks (`WalkerState::hold`: a pose among the walkers'
  own, so it is drawn, lit, shadowed and its hair placed as a walker's
  is, moved in place, the scene's own place for it untouched), from the
  camera being 0.6 m back until it is nearer than 0.4 m; nearer (first
  person: its head would be round the camera) it is left 10 km under
  where the player then stood, out of sight and not moved again, and it
  is let go when it is no longer the figure or play stops. One whose
  clips are matched walks and runs as the player does (main gives the
  animation `figure_pose().velocity` as a walker's is given). The view
  is the game's, kept through play stopped and begun, not saved: a key
  sets it (`bind_key` with `set_player_view`). Cost: first person, a
  compare a frame (with a figure, one pose that does not change); third,
  one ray (two while carried) and one pose. Nothing in it depends on
  there being one flat view (a headset would not use it). Left open: no
  shoulder offset; something thin and fixed crossing the line (a lamp
  post) brings the camera in at once; the camera is not kept out of
  what moves and does not carry the player (a giant standing behind);
  sound still takes the camera for the listener; the figure is of its
  scene cell (in a streamed world it goes when its cell does: keep it by
  the start) and is not saved, so a game names it again by a key or a
  script; a figure with simulated hair or cloth is moved 10 km in a
  frame as the view changes; the player casts no shadow in first person
  (that needs an instance drawn in shadows only); and at the player's 4
  and 8 m/s a figure's feet may slide if its clips walk slower.
- **The sample town (sandbox part 3).** `tools/sandbox.py` is a game
  written as any game on the engine would be: a script that speaks only
  commands (over MCP, as the gates do), nothing in the editor made for
  it. It builds two kilometres square of rolling ground (a sample a
  metre, so her feet leave prints from twenty times a person's size)
  with a flattened site, a street of twelve breakable kit houses (four walls, a roof
  and a door: her step brings them down from about ten times a person's
  size beside one, fourteen from the street's middle) with a
  swinging lantern (a lamp) and a cloth banner each, a square with four
  breakable stalls and loose crates, a pond, an open grove of
  broadleaves round the town (scatter layers from 75 m, 18 m apart) and
  a scattered forest of trees that snap round it (four strips,
  none nearer than 125 m; the trees are the ones made from rules, three
  broadleaves and two conifers as kits of wood and leaves, drawn as
  themselves to `scatter_radius` 384 m and as far tiles past it (768 m
  once she is 8 times a person and 1024 m, the forest's end, from 25
  times: from her eye the far tiles' blocks would show; the script sets
  it as she grows), `lod_error_pixels` 2, each
  item's `tree` giving its trunk for her step to snap), and ten townsfolk (`create_people` of a look
  kept from the stand-in person); the clock runs an hour every three minutes
  from late afternoon, so dusk comes after about ten. She stands
  across the square from the player (`--character FILE`: any rigged
  file, read where it is, remembered with its `--animations` in
  `tools/sandbox_last.json` beside the script, git-ignored, so a run
  that names none uses them again while their files are there:
  `--mannequin` the stand-in for one run, `--check` neither reads nor
  writes it; else `gate_person.py`'s stand-in, also the
  townsfolk's look and the player's figure, `--figure FILE` for
  another), her clips motion matched (standing in her idle, or her
  first clip, until they are read; a file with no clips stands in its
  rest pose, and its steps then strike nothing: the script says so).
  The keys (`key_plan`): G H grow and shrink by half again, 1 to 5 the
  sizes 1, 3, 10, 30 and 100, N stops a spurt, F X R the orders follow,
  stay and come (F is the order, not `follow`: only the order drops a
  stay), O P her hand down and back, E Z pick up and put down, Q J onto
  and off her shoulder, T her voice, V first or third person, Page Up
  and Down the camera's distance, K L the list of keys shown and hidden.
  A screen lists them under her size (`hud_screen`; values `her_size`,
  `her_height`, `note`, `keys_shown`). Limbs as bodies and footfalls
  are on by default and nothing is asked of them. The script then stays
  connected: four times a second while playing it reads her size, the
  last key's result, her order and her hand (five reads and one
  `ui_set_values`, nothing a frame) and writes under her size why a key
  did nothing (`note_for`: too small to hold the player, the hand out
  of reach, an order's or a hand's `why`, a refused key's own error; shown for
  eight seconds from when it comes up or a key is pressed: `Notes`); a command refused there (her
  entity gone with another scene) is passed over, and only the editor
  closing ends it. Nothing else is packaged or saved: a size, a hand, a ride
  and the figure are a run's own, and the keys name her by an entity id
  that only this scene has. `--check` builds the same town on any
  device, presses every key through `press_key` and follows each
  through (the view and its distance, G and H to the size, the note at
  a size too small, then at twelve times: come, the hand down and back,
  held before her chest, onto her shoulder, back into her hand, set
  down, her steps counted as she walks off, her voice lower): ctest
  `editor_sandbox` (null device, optimised builds, about a minute). The
  plan itself (houses, trees, stalls and crates clear of one
  another, the forest clear of the town, no key twice or the player's
  own, only commands a key may run, the note for each case) is
  `tools/test_sandbox.py` (ctest `sandbox_checks`). `--check` does not
  run the loop that stays connected, and nothing checks what is drawn.
  Cost: 1024 ground tiles, about a hundred entities, 12 lamps without
  shadows and a forest of some thirteen thousand scattered trees, all
  kinds the N3 gate measures many times over; what a frame costs is
  what the pieces it shows cost (her pose, her limbs' bodies from 0.5 m
  thick, a footfall a frame at most). Not measured: this scene on a
  mainstream card, and the dents, falling houses and felled trees of a
  giant walked through the town at once. The town and her systems do not depend on one flat view; the
  list of keys on screen and the keys themselves are a flat screen's. Left open: the stand-in has no fingers, face or hair, so
  the hand reads as a mitt and nothing of hair or skin shows without
  `--character`; the script must stay open (a world file cannot yet say
  "her": keys hold an id, and the figure is not saved), so this is not
  yet a packaged game; her steps do not strike loose crates (her limbs
  push them); the lanterns and banners are entities of their own and hang where
  they were when their house falls; the trees by the town are kits and
  never fall (the forest's do); she walks over houses still standing (onto what is no
  higher than her step); the keys are a US keyboard's by name; the
  townsfolk stand (no routine); no sound of the town itself; her voice
  is a tone.
- **Keys that run commands (sandbox part 1).** A scene or world may bind
  keys to commands (`world::KeyBind`, `Scene::key_binds`: a key by name,
  a command by name and its arguments as the text of a JSON object; by
  key, one a key, at most 64; in the text as
  `"key_binds": [{"key": "g", "command": "grow", "args": {...}}]`, only
  when there are some, in a scene's file and a world's `world.json`;
  sorted by key as they are read). `bind_key` sets one (undoable),
  `unbind_key` takes one or all away, `get_key_binds` reads them and
  `press_key` presses one as the player would. While playing with no
  menu open (`KeyBinds::handle_input`, called by main beside
  `PlayState::handle_input`), a bound key pressed runs its command
  through the registry as a game's own logic does (off the undo history,
  what it returns dropped): once a press, not as the system repeats a
  held key, not with ctrl, alt or super down (shift may be), not while a
  text field has the keys, and none after one whose command stopped play
  or opened a menu. A key runs only what a game does as it is played
  (`key_may_run`: grow, order, ride, speak, show_toast, save_game and
  the like, a fixed list), on a key the editor knows that is not the
  player's own or a modifier (`key_bind_refusal`). `bind_key` holds a
  bind to that, and so does every press: a world's file is data from
  anywhere, and what one binds that `bind_key` would refuse does not run
  (`get_key_binds` shows it as `refused`). So no key writes a file where
  it is told, swaps the scene, ends the program, spends the person's
  key on the chat or changes the binds. A press whose command fails is
  logged (once while it fails the same way) and shown by `get_key_binds`
  `last`. The command is looked up when the key is pressed, so a bind
  made in the editor works in a packaged game with nothing more (the
  world's `world.json` is the game's). `press_key` puts a press by for
  the next frame's keys (16 at most; dropped under a menu or when play
  stops), which is how the smoke test proves the main loop's part.
  With no key event it costs nothing a frame; a key event looks at the
  binds (64 names at most), and a bound key parses its arguments (2 KB
  at most) and runs its command in that frame, so what the command costs
  is that frame's (walk_to asks for a way, impact and dent_ground do
  their work, open_menu reads the saves' names). The arguments that have
  a command do all its work at once (`wait`, `force`, `resolve`: a save
  waited for, another world's save taken, a bullet flown to its end) are
  refused for a key, and the list has none that changes what the scene's
  file holds (set_time and set_weather would, with no undo step, and are
  left out). `get_key_binds` `commands` is the list, and the smoke test
  holds every name in it to a command there is. Left open: a
  command while a key is held, one key going through several commands
  in turn (a toggle is the command's own to offer), mouse buttons and
  gamepads, the player rebinding keys in a menu, showing the player what
  the keys are or that a press failed, binds by an entity's name (they
  hold ids), time and weather on a key, and sounds a key's `speak` names
  being there in a fresh game (load_sound is not saved with a world).
- **Use points.** A scene or world may hold spots the player can use
  (`world::UsePoint`, `set_use`): each frame of play `UseState`
  (`editor/src/use_state.h`) finds the one within its reach of the eyes and
  nearest the middle of the view (one pass over the points, an entity's
  drawn pose looked up for those on entities, at most 4 physics rays for
  what stands between), the game's UI shows its label beside the use key
  (`GameUi::set_prompt`, text made only when it changes), and the key
  pressed runs its actions as a trigger zone's are run (the same allow-list).
  Use is one of the player's moves (`PlayerAction::use`: E, a gamepad's X,
  rebound on the Controls page), the one move that shares its key: a
  world's bind on it runs while no point is shown. What a play did to the
  points (used, cooling, turned off) is forgotten when play stops or a
  game is loaded.
- **Checkpoints and respawn.** While a world is played, `CheckpointState`
  (editor `checkpoint_state.h`) holds the one checkpoint reached (a name,
  where the eyes would be, a yaw) and a count of respawns. It belongs to
  one play, told from the next by `PlayState::plays()` (a counter, so a
  stop and a start within one frame, as a load does, is still another
  play): `update` each frame forgets it when the play seen is another or
  none, except what `restore` set for this very play (a game load, which
  restores only when the load left a play running). A new game and a
  game closed call `reset`. `set_checkpoint` with no place takes where
  the player stands; in the air, on a wall or carried it takes where it
  last stood on ground (`standing`), so a checkpoint never puts the
  player back into a fall. `respawn_player` (the `respawn` command and
  the pause menu's button share it: a command may not run another)
  travels as `travel_player` does, then turns the view; the fade from
  black is skipped while the game has a fade of its own standing, and in
  a game the loading screen shows only for a respawn from more than 64 m
  (`k_near`), where the world may not be in. Game saves write a
  `checkpoint` section every time (none when not playing, so a slot
  saved over keeps no old one). Nothing is made per frame: `update` reads
  the player's state and writes three small values.
- **Falling out of the world.** A scene and a world's index may hold a
  `fall_limit` (`world::FallLimit`: a height and a fade; none by
  default, and then a player off the map falls on as before). Each
  frame after `CheckpointState::update`, `respawn_fallen` asks
  `CheckpointState::fell`: playing, not being put down, and the player's
  feet under the height. Then it is put back by `respawn_player` with
  the limit's fade, and `falls` counts it. One flag (`m_under`) keeps a
  bad setup from looping: once put back for a fall, the player is not
  put back again until its feet have been over the limit, so a
  checkpoint that lies under the limit, or a limit set over the whole
  map, costs one respawn and no more. While a menu, the loading
  screen or photo mode is up nothing is done; the fall is taken up when
  play goes on. Where a play began is not taken while the player is under
  the limit (a game loaded in mid fall), so with no checkpoint and no
  start there is nowhere to go back to and it falls on. A place that is
  no number counts as under any limit. Only the player: bodies that fall
  keep falling. The check reads one height a frame and makes nothing.
- **What a play has used, in game saves.** A save's `used` section keeps
  the use points and trigger zones of the scene that have anything to
  keep (`UseState::kept`, `TriggerState::kept`): that it fired (one that
  works `once` stays used after a load; until this a lever pulled or a
  one-time zone crossed worked again in a loaded game), its counts, what
  `enable_use` or `enable_trigger` said of it, the seconds left of its
  cooldown, and for a zone whether its enter had fired for who stood in
  it (`inside`). They are given back (`restore`) to the play a load
  starts, before its first frame; a save from before the section has
  none, as a new game, and a load that leaves nothing playing brings
  none back (a save made with nothing playing holds none). A zone
  restored with `inside` takes whoever stands in it at its first look as
  entered already: no second enter, and its exit fires when they leave.
  One saved without it (nobody in, or its enter kept back by a cooldown)
  enters anew. A point or a zone whose own commands were still running
  when the save was made (a camp that saves the game and then does
  more) is kept as not yet fired, so a load of that save runs them all
  again instead of losing the rest for good; which entities stood in a
  zone is not kept by name. A file with more entries than a scene may
  hold (1,024 each), an unknown key, a bad name or a number out of range
  is refused whole. Stress: a scene's full 1,024 points and 1,024 zones,
  each with its own counts, switch and cooldown, come back the same.
- **Trigger zones.** A scene or world may hold zones that run commands
  as things go in or come out while it is played (`world::TriggerZone`,
  `Scene::triggers`, Godot's Area3D and s&box's triggers): a box (sides,
  turned by a yaw about up) or a sphere, what it watches (the player's
  middle, the bodies physics moves, the people near, or up to 64 listed
  entities), up to 8 commands on enter and 8 on exit (each a command's
  name and its args as JSON text, as a key bind's; `"$other"` in the
  args stands for what went in or came out), `enabled`, `once`, a
  `cooldown`, and `each` (false: as a group, a door's first in and last
  out); at most 1024, by name in the order made, in the text
  as `"triggers": [...]` only when there are some, in a scene's file and
  a world's `world.json`. `set_trigger` makes or changes one field by
  field, `remove_trigger` takes one or all away (both undoable),
  `get_triggers` reads them with what each holds while playing, and
  `enable_trigger` turns one on or off for a play (game logic: a key or
  another zone may run it). While playing (`TriggerState::update`,
  called by main after the physics step and the cutscene, not under a
  menu), each zone finds what it watches inside it, sorted by id, and
  merges that with what it held: each one gone runs `on_exit` if its
  enter fired, each new one runs `on_enter` unless `once` already fired
  or the cooldown runs. The commands are held to what a key may run
  but `load_game` (a zone fires with nobody pressing: one at the
  player's start would load for ever) (`trigger_may_run`, plus no
  `wait`, `force` or `resolve`), checked again
  when they run since a world's file is data from anywhere, and run off
  the undo history, queued and at most 64 a frame (1024 waiting, 32 a
  zone a frame, more dropped and counted), the rest waiting when one
  opened a menu or stopped play; a zone turned off drops what it had
  waiting. Play stopping, a game loaded or another scene forgets what
  every zone held without exits, so things inside when play starts go
  in then. Cost:
  the bodies and the people are sorted once a frame into 16 m columns
  (only when an enabled zone watches them) and a zone looks at the
  columns under it (a zone wider than the points are many looks at each
  point once), with a zone's turn worked out once a frame. All zones
  together look at no more than 65,536 points a frame: past that the
  rest keep what they held and go first the next frame, so a hostile
  world (1024 zones 100 km wide over 5000 bodies) costs about 3 ms a
  frame in a release build, its zones each seen every 74 frames, rather
  than a quarter second. The stress test holds 1000 zones over 5000
  moving bodies to the same answers as looking at every body (0.8 ms a
  frame, release). Left open: zones drawn in the editor's view, a zone
  following an entity, filters on what a zone watches (by mesh or tag),
  saving what zones hold in a game save (a `once` zone fires again after
  loading), people gaining and losing entities as the camera moves
  counting as going in and out, and shapes other than boxes and spheres.
- **Accessibility.** A colour-blind filter is part of the picture's last
  pass (`post.slang` `colour_filter`, after the tone mapper and before
  the display's encoding): the colour is taken to cone responses, what
  the chosen eye loses is worked out (`render::colour_seen_by`) and that
  lost difference is moved into the channels the eye still has
  (`render::colour_filtered`), so greys stay grey and no extra pass or
  target is used; kind and strength ride in `PostPush::flags` bits 6 to
  15 (`colour_filter_bits`). `RenderSettings` holds the view's own; the
  player's (`GameMenus::Settings`, the Accessibility page opened from the
  settings menu) is laid over a frame's settings by
  `GameMenus::lay_colour_filter` while the game is played, never over a
  photo or an exported cutscene. The game's UI drawn over the picture
  (HUD, prompts, menus, a screen's images) takes the same filter: its
  draw list carries the kind and strength (`rhi::UiDrawList::colour_filter`,
  from `render::ui_colour_filter` of the frame's settings, so it is on
  exactly where the picture's is), and the UI's pixel shader runs the
  one function the last pass does (`colour_filter_by` in
  `giant/display.slang`) on the colour as light, before it is blended:
  tints, images, signed-distance text and its outlines alike, on an
  rgba8 or an HDR10 target. Off it costs a compare a pixel; the
  editor's own panels never take it. The same page holds the subtitles (on,
  size, band darkness, speaker names: applied to `GameUi::subtitles`,
  which `set_subtitles` also writes through) and run pressed once
  (`PlayState::run_toggles`: a press latches the run until the walk
  stops). All are kept in the settings text only where changed.
- **Gamepad.** `platform::Gamepad` (`engine/platform`, SDL's gamepad
  layer, so every common pad reads as one layout) is polled once a frame
  after the window's events. Its buttons are put among them as key events
  (`Key::pad_*`; the triggers past half way; Start as Esc), so the player's
  moves, the world's binds, the Controls page and the menus take a pad with
  no code of their own; in a menu the left stick's flicks count as the
  d-pad. The sticks are read as numbers past a round dead zone: in play the
  left walks (`PlayState::handle_sticks`, analog) and the right looks; in
  photo mode they fly the view. `rumble_gamepad` and a shaken view shake
  the pad unless the player's vibration setting is off. A pad plugged in or
  pulled out while the program runs is taken up or let go (what it held is
  released); none is looked for more than twice a second. A pad's buttons
  reach the program only while the world is played (the editor's own tools
  and panels take none), the sticks and the rumble rest while the window is
  not the one in front, and the rumble stops when the game is held (a menu,
  photo mode, play ended). Each move has a third key slot that is the
  pad's; `pad_a`, `pad_b` and `pad_ls` are kept from the world's binds. The
  look stick's speed and its inverted up and down are the player's settings.
- **Photo mode.** While the world is played, `set_photo_mode` (a game's
  key may run it; the pause menu has an entry) stops the game the way a
  menu does and gives the picture a view of its own, held by `PhotoMode`
  (`editor/src/photo_mode.h`): flown with the player's own move keys and
  the mouse within a reach of where it began, zoomed, tilted (a roll laid
  on the frame's view), given depth of field through `lay_shot_focus` (the
  same lens a cutscene's focus keys use), the game's UI hidden on request.
  The game's camera is never moved: `PhotoView` swaps the view in only
  while a frame is drawn, so streaming, sound, rigs and saves stay with
  the player and leaving has nothing to undo. `take_photo` draws the frame
  again without the editor's panels (in photo mode without the game's UI)
  and hands the pixels to `PhotoWriter`, which encodes and writes the PNG
  on a thread of its own; a picture asked for by key is taken between
  frames. Flying allocates nothing a frame.
- **Camera rigs.** A scene or world may hold camera rigs
  (`world::CameraRig`, `Scene::camera_rigs`; Cinemachine's virtual
  cameras, s&box's camera components): `follow` (an offset turned with
  what it follows), `orbit` (a distance, a yaw round and a pitch above,
  turning at a speed) or `fixed` (a place, looking at what it follows or
  along its own yaw and pitch); what it follows is an entity where it is
  drawn, or the player; with a look offset, position and look damping,
  a field of view, a handheld sway, and `collide`. At most 256, by name
  in the order made, `"camera_rigs": [...]` only when there are some, in
  a scene's file and a world's `world.json`. `set_camera_rig` and
  `remove_camera_rig` edit them (undoable); `use_camera_rig` and
  `shake_camera` are a game's logic (keys and trigger zones may run
  them). While playing, `CameraRigs::apply` runs after the player's
  camera is set and before a cutscene's: the rig in use sets where the
  view stands and looks (exponential lag; a follow rig lags what it
  follows' place and facing apart, so a quick turn swings it round the
  player rather than through it; the player is followed where it is
  drawn, between the physics' steps, so it does not jitter against it;
  offsets and distance grow with the target's size; a colliding follow
  or orbit rig casts one ray from what it looks at to itself against the
  fixed world, not its target's own bodies, and stands short of a hit
  at once, so it never goes through a wall, easing back out), blended
  from where the view was over the blend's seconds (smoothstep, the yaw
  the short way round chosen once for the blend, the sway and the field
  of view with it, handed back once the view is the player's again). The
  shake is trauma (0 to 1, fading linearly over its seconds) felt as its
  square through a few sines at unrelated rates, a phase moved on by its
  rate: smooth, no jumps, at most 4 degrees and 12 cm; it shakes the player's eyes or the rig in use, never a
  cutscene's camera (authored shots stay still). The player still walks
  and looks as ever, and its figure is shown while a rig has the view
  (`PlayState::seen_from_outside`). Play stopping or a game loaded
  forgets the rig in use and the shake; a game save keeps where the
  player looks and its own field of view, not a rig's. Cost: a few microseconds a frame
  and one ray; the stress test switches 256 rigs every 7 frames over 256
  entities, blending, colliding and shaking. Left open: rigs in the
  editor's view (outside play), rails and dolly paths, a rig's
  priority list or stack (the highest live one wins, as Cinemachine's),
  a group of targets framed together, look-ahead along velocity, a dead
  zone, roll (the camera has none), a mouse turning an orbit rig, moving
  the player along the rig's view rather than its own, a sphere cast
  (corners), and the rig in use kept in a game save.
- **A world's player start.** A scene or world may name where a game
  played in it begins (`world::PlayerStart`, `Scene::player_start`: a
  position, where the player's eyes would be, and a yaw; in the text as
  `"player_start": {"position": [x, y, z], "yaw": degrees}`, only when
  set, in a scene's file and a world's `world.json`). `set_player_start`
  sets it (from the view as it is, or by numbers; `clear` takes it
  away; undoable) and `get_player_start` reads it. As a game opens, the
  main menu stands over the view from the start (`GameMenus::
  view_from_start`: where the eyes will be, as far as what is under the
  point is in), so what a new game needs is coming in behind the
  menu already, and New game begins there (at the start as it is then:
  one changed or cleared meanwhile is followed): the player on what is under
  the point (a point under the ground with no floor under it counts as
  on the ground, as for any start: `PlayState::place_eye`), looking
  along the yaw, level. With none, a new game begins under the view the
  program opened with, as before (the save a game keeps of a player is
  the editor's `SavedPlayer`, another thing). The editor's own `play` still starts
  under the camera: it is for trying a place out.
- **A view that jumps (fast travel).** Flying or walking brings the world
  in a slab at a time, within play's shares of a frame (0.5 ms of ground
  uploads, 1 ms of voxel work, a few scatter cells). A view that jumps
  leaves all of it to come at once: measured on the valley (null device),
  a 1.8 km jump took 53 s to fill in, 41 s of it the ground. So a view
  that moves more than 64 m between two frames, and faster than 400 m/s
  (so that a flight in a frame that took long is none), is a jump
  (`ViewJump`, `editor/src/view_jump.h`: `set_camera`, a far person
  followed, a player moved or given the camera back): it turns on the
  loading screen's shares for the ground, the far ground, scatter, the
  voxel world and the cells read, until none of those has anything
  coming for 10 frames running (what the loading screen counts, less
  what may never come: tiles waiting for room in the geometry pool, the
  voxel world's count when it is off; textures and light are not waited
  for), for 20 s of frames at most (a frame counting 0.1 s at most). The
  same jump is then in after 16 to 19 s, the ground after 2.
  `get_engine_info` says `arriving` meanwhile, and `Editor.fly`
  (`gate_common.py`) waits it out, so the gates' flights are timed at
  play's shares. The frames are heavier while it lasts (a loading
  screen's are): the editor's choice for a view nobody is playing in.
  Flying the editor's camera faster than 400 m/s keeps it on. It is off
  in a game being played, where heavier frames are hitches (a game
  loaded by `load_game` without its menu, a carrier that moves the
  player far: the world comes at play's shares, as before). A game's
  fast travel is `travel_player` (`PlayState::travel`): the player put
  on what is under a point, still, off wall and carrier. The place may
  be past what is loaded, its ground not read: while the world is coming
  (`PlayState::world_coming`, set each frame from the loading screen and
  `ViewJump`) the player is held at the point, and put down once it is
  in, on the ground over the point should that be over it. In a game
  the command raises the loading screen (`GameMenus::player_travelled`),
  which stands as before a new game until the world round the new place
  is in, waits for the bodies there, puts the player down
  (`PlayState::land`) so that the GPU's part is made round where it
  stands, and play goes on. Keys held are let go; what
  `set_player_input` asked for goes on. It is refused under a menu or a
  loading screen. A loading screen standing ends a jump's own burst (it
  gives the same shares).
- **Graphics picked for the PC (render/graphics_quality.h).** A game
  looks, as it starts, at the PC it runs on: the graphics card (its name,
  maker, own memory and whether it has mesh shaders, from the device), the
  system's memory, the CPU's threads and the desktop size of the screen
  its window is on (`Window::screen_mode`; the desktop's, not the window's:
  players go fullscreen). The card is rated against an RTX 3060's 100 by
  its name (a table of NVIDIA RTX 20 to 50, GTX 10 and 16, Titans and the
  pro cards, AMD RX 500 to 9000, Intel Arc and the built-in graphics of
  both; a Ti, Super, XT or GRE the table has not is its plain card; a
  laptop's card is four fifths of its desktop namesake for the small ones
  down to a half for the biggest, whose chips are smaller; a card not in
  the table by its memory, but never above a 3060: an old card can have
  much of it; an AMD or Intel one that is no RX, Pro or Arc card is built-in
  graphics, whatever the BIOS sets aside for it). The level picked is the
  highest the card holds at 60 frames a second at the screen's size: Ultra
  needs 150, High 95, Medium 55 at 1080p, times (pixels / 1080p's)^0.75.
  Then held down by memory (on the card: Ultra 9.5 GiB, High 7, Medium
  3.5; in the system, built-in graphics' share counted with it: under 11
  GiB Medium, under 5.5 Low), threads (under 6 Medium, under 4 Low) and a
  card without mesh shaders (Medium: it draws geometry the slower way). So
  the most common Steam PC (an RTX 3060, 16 GB, 1080p) is High, the 3060
  at 1440p Medium, an RTX 5090 at 4K Ultra, built-in graphics and the Steam
  Deck Low. The pick is kept in the game's settings with the hardware it
  was made for (`graphics.picked_for`, which begins with the picker's
  version, `k_picker_version`): on Auto it is made once for each PC and
  again when the card, the memory, the threads or the screen change, or
  the engine's table or lines do. The settings' Graphics page steps a
  level by hand (- and +, one level from the one in use: each change draws
  the shadow pages again and remakes the mirrors' images, once; never
  through the levels between) and Detect again (Auto); it says when a
  level by hand is not what the PC is recommended. `get_graphics` (also
  for any PC given, as a dry run), `set_graphics`.
  The levels change what frames cost, not how the world is made to look
  (`lay_graphics_quality`, laid over the world's own render settings each
  frame): High is the world as authored (for the RTX 3060 at 1080p);
  Medium and Low only lower budgets, reaches and steps (cloud steps,
  mirror sizes and reach, GI and shadow updates a frame, plants' and
  hair's detail and reach, swaying's reach, the far field's start, the LOD
  error; Low also leaves out water's mirror and skin relief, and what
  poses only for it), a value the world has lower staying and a limit of
  0 (none) capped; Ultra only raises them, a 0 that is a choice (nothing
  sways, no GI time cap, always the far mesh) staying. Light, colour,
  exposure, tone, ambient occlusion and the light in the air are never
  touched; no level draws smaller than the screen and scales up, or
  blends frames; supersampling is never picked. The editor's play lays a
  level only when one is picked by hand (Auto there: the world as
  authored); exported cutscenes never. game_gate sets High, so its
  numbers stay the world's as authored.
- **A game as a folder (N7 part 3).** `package_game` writes the open
  world, as saved, as a game into a new folder (`editor/src/game_package.h`;
  never over anything: the folder must not be there, or be empty): the
  program copied under the game's name, the `D3D12` folder and
  `d3d10warp.dll` beside it where they are, `managed/` with the C# API
  alone, `world/` (the world's folder with its mods, without its saves),
  every file the world names at the path it names it by, `scripts/` (the
  scripts' assembly, its `.deps.json` and `.runtimeconfig.json`, the
  libraries beside it) and `game.json` (text: `giant_game` 1, `name`,
  `version`, `world`, `scripts`). The program started with a game's
  `game.json` beside it is that game (`take_packaged_game` in `main`):
  its working folder becomes its own, so the world's paths, which are
  from the working folder, hold wherever it is started from (paths on its
  command line are made whole first: they are from where it was started);
  it opens the world as `--game` does, loads the scripts as `--scripts`
  does, unasked, takes the game's name as its window's title and keeps
  its settings in `games/<name>/game_settings.json` of the person's
  settings folder. `--game` on its command line wins; a `game.json`
  without `"giant_game": 1` is some other program's and is let be; a
  game's with something wrong in it ends the program with an error. As
  it runs the game writes into its own folder: `world/saves/` and
  `giant_cache/` (it must be able to write there). The files a world
  uses are found in its text (`world_files`): every string in its JSON
  files that names a file under the working folder is one, read as the
  program reads a name (`MeshLibrary::normalize`), and a `.gltf` is read
  for the files it names in turn. That needs no list of the fields that
  hold paths, which would fall behind; the price is that a name that
  happens to be a file's path is copied for nothing. A file named by an
  absolute path or one outside the working folder cannot go in at its
  path: the command refuses and names them. A name on another machine
  (`//server/...`) is never looked for: text from a world or a mod must
  not make the editor call out. What scripts load by name as they run is
  not in the world's text: `include` names it. Everything that goes in
  is planned before anything is written, so every refusal leaves nothing
  made: two files for one place (two spellings of a path, on Windows two
  cases; one file twice is once), a file under what would be a file, a
  name that is the package's own (`world`, `managed`, `scripts`, `D3D12`,
  `giant_cache`, a Windows device), a world's JSON that cannot be read.
  Never in it, refused by name wherever found: the chat's library and
  what it brings, and any file named as the chat's key is (names ending
  in a dot or space, or with `~`, are refused too: Windows reads them as
  other files'). Not taken along: the saves, the textures' cache,
  symbols beside the program and the scripts, the editor's own files.
  `notes` says what one might miss: links not followed, a mod's scripts
  (they do not run in a game yet: no one is there to allow them), how
  many files came from the scripts' folder, that scripts need .NET. It
  waits on the disk for as long as the world is large, as `save_world`
  does: a command the person asked for, not while playing, with no
  progress shown yet. Not yet: the textures' cache (a game cooks its
  textures the first time it runs), .NET itself, what a `.glb` names
  outside itself, a `.gltf`'s names written with percent signs, an
  install folder that cannot be written to. Tested by
  `editor/tests/test_game_package.cpp` and end to end by
  `tools/game_smoke.py`, which runs the packaged folder, moved, from
  another working folder.
- **The water sandbox.** `tools/water_sandbox.py` builds the valley
  gate's recipe on its own floor (a 16 m fall, an 11 m fall, the basin's
  lake, the river cut at the sea's level where it meets it, the land
  falling under a sea), six boulders in a gentle stretch, and a pond dug
  by `sculpt_terrain` (live water leaves the recipe's own water alone).
  Its keys are bound to `show_toast` only; the script sees each press in
  `get_key_binds` (`presses`, `last`) and runs what the key means
  itself (places by stopping and starting play under a camera put
  there, crates, `set_water_rocks`, `set_water_falls`, `dent_ground`,
  the pond's level raised and lowered with play stopped, `set_time`,
  `set_weather` with `ice`), so keys can do what `bind_key` would not
  let a world file do. Two presses within a poll (0.2 s) run once.
  ctest `editor_water_sandbox` presses every key on the null device;
  there nothing settles, so the pond's bakes are checked on a real GPU
  only.

Known limits: one font, no scripts beyond Latin (no CJK, Arabic or
Cyrillic yet: the atlas would grow, or glyphs be made on demand on a
job); no colour emoji; text shaping is per character (no ligatures or
GPOS beyond Basic Latin's kerning).

## The editor's window (editor UI plan, piece 1)

- **One list of panels** (`editor/src/editor_layout.h`, `EditorState::layout`):
  each panel is a `PanelSpec` (name, Window-menu group, a line on what it is
  for, the slot it docks in: left, left_bottom, right, right_bottom, bottom or
  floating, and a draw function for its contents). The panels draw every open
  spec in its own window, the Window menu lists them by group, the layouts
  (`LayoutPreset`: Default, Big viewport, World building, Debug) open and dock
  them, and `list_panels`, `show_panel` and `set_editor_layout` drive the same
  list. A new feature is one `add_panel` call. The toolbar's + Add places
  `Placeable`s (create_entity arguments by group) the same way.
- **Kept with the layout**: the open panels, the layout picked and the UI's
  size are a `[GiantEditor][Layout]` section of ImGui's layout file. A file
  without it is from before these panels: the Default layout is docked anew.
- **Sharp at any size**: the ImGui layer supports
  `ImGuiBackendFlags_RendererHasTextures`, so ImGui rasterizes Roboto Medium
  (built into the engine, `ui::default_font_ttf`) at the size and pixel
  density it is drawn at. Its textures are made empty (nothing waits) and
  what ImGui changed is copied inside the frame that draws it
  (`ImGuiLayer::upload_textures`, staged; usually a few kilobytes, a whole
  atlas only when the UI's size changes); after the UI is drawn its textures
  go back to their common state so the next frame can write them. The UI's
  size is automatic (the window's height in points over 1200, 1 to 2.5, in
  twentieths: 1.8 on a 4K screen at 100%; followed once a resize has held
  still 0.3 s) or set (0.5 to 3).
- **Unsaved changes** in the status bar come from `CommandRegistry::changes()`
  (each command that recorded a change, each undo and redo) against the count
  when the world was opened or last saved (`WorldStreaming::saves`), not the
  world's own diff, which costs too much each frame. The Outliner's search
  is redone when the search, the scene's size or that count change, at most
  four times a second.

## The viewport's mouse and keys (editor UI plan, piece 2)

A click in the viewport (pressed and let go there, moved under 4 points,
not on the handles, the brush off) runs `pick_entity`; the outliner runs
`select_entity` and, on a double click, `focus_entity`. W, E and R switch
the handles (ImGuizmo, pinned: third_party/README.md) between move, turn and
size; F frames the picked entity, Delete deletes it, Ctrl+D copies it
(`duplicate_entities`). The keys are routed as global shortcuts, so they
work with a panel focused but not while typing. Every handle change is a
`set_entity` run in one merge group a drag; `set_entity` keeps one change a
step and updates what it redoes to (`CommandContext::merging`), so a long
drag is one undo step holding one change, not one a frame.

Picking (`viewport_pick.h`) walks the scene once a click: a ball round each
entity rejects it unless it can be nearer than the nearest hit so far, then
built-in shapes are met by their form, imported meshes by their coarsest
triangles (kept at import, at most 20,000 a mesh; past that, its box), kits
by their pieces placed as the renderer places them, cloth by its sheet's own
size. A convex shape is not met from inside it, and a mesh whose box is hit
but none of its triangles is a miss, so a click through a doorway or
branches finds what is behind. Picking sees entities where the scene puts
them, not as simulated, swung, grown or posed. The handles work relative to
the camera (rule 3) and take the pointer only over the viewport itself (no
window hovered: the dock space's central node lets it through), not while
flying.

## The asset browser (editor UI plan, piece 3)

The Assets panel shows the files under the working folder (UTF-8 paths, as
entities and materials name them) as coloured tiles or a list: folders on
the left (those holding assets), a search box (every word in the path, any
case), a kind filter, sub-folders on or off. What it shows is
`EditorState::asset_view`, which `show_assets` sets too (rule 7: the AI can
"show the rocks folder"). Kinds of asset are one list (`AssetTypes`,
asset_index.h): a name, file endings, a colour, a badge, a marker file that
makes a folder one asset (a world: world.json), and the command
double-clicking one runs with its arguments (a model: `create_entity` ahead
of the camera; a world: `open_world`). A new kind is one `add` (data, no
switch to extend); `AssetScanner::add_type` takes more until the first look.
Build trees, caches, saves, dot folders, links and junctions are not looked
into; at most 200,000 assets and 50,000 folders.

Nothing heavy runs on the main thread (rule 9): the files are walked on a
worker of the scanner's own (when the panel opens, every 30 s while it is
open, and on `rescan_assets`); a look that finds the same files is not
swapped in, only the newest asked for runs, and old lists are freed on a
worker. Searches run on a second worker (`ask`), each answer carrying the
list it indexes, so the panel draws the last answer until the next lands.
The tiles, the list and the folder tree draw only the rows in sight
(ImGuiListClipper). Commands: `list_asset_types`, `list_assets` (folder,
below, search, type, offset, limit; it starts a first look if none was
asked), `rescan_assets` (wait: for scripts and tests; the editor pauses) and
`show_assets`.

Known limit: placing a model imports it on the main thread the first time
(as + Add's "Model from a file" does, "Frame budget"); a big model pauses
the editor then.

## The editor's look and tooltips (editor redesign, piece 1)

The editor's colours, spacing and fonts come from one place
(`ui/theme.h`, data only, and `ui/look.h`, the look in use): a theme is
twelve greys (app, panel, raised, field, chip, picked, two lines, three
text greys and the tooltip's), with one accent and a density over it.
Dark (the default), Midnight (near black) and Light; six accents in the
View menu, or any `#rrggbb`; Comfortable or Compact (padding only, never
the text). Every theme's text, labels and hints pass 4.5:1 on each
surface they sit on, and a filled accent button is darkened (at most 40%)
until white text on it does (tests/test_theme.cpp). It is kept with the
layout (`Theme=`, `Accent=`, `Density=` lines in the layout file), set by
the View menu or `set_editor_theme`, reported by `list_panels`, and taken
by the UI layer at the next frame: the style is made again only when it
changed. A panel never names a colour for a part of the UI: it asks
`look()` (text, text2, text3, accent, accent_fill, on_accent, field,
raised, line) or the fixed meanings in theme.h (ok, warn, error, the X, Y
and Z axes), so a new panel matches every theme by itself.

Fonts: Roboto Regular for text and Roboto Medium for titles (Apache 2.0;
its digits are all one width, so columns of numbers line up), each with
Lucide's icon font merged in (ISC, MIT for its Feather icons), all built
into the editor (`editor_fonts.h`; licences copied to `licenses/` beside
it). An icon is a character of any text (`icons.h`: `icons::play` and the
others, one square wide so labels line up), for the buttons, tabs and
lists of the pieces that follow; its glyphs are rasterised only when first
drawn, at the size drawn. A test checks each icon `icons.h` names is in
the font.

Tooltips: `item_help` on the item just drawn shows a card once the
pointer has rested on it a moment (0.12 s still, then 0.25 s; disabled
items too, so a greyed button says why): a bold title, the shortcut as a
key chip, and the explanation wrapped at a reading width. A tooltip text
ending in a shortcut, "Undo (Ctrl+Z)", gets the chip by itself
(`split_help`: modifier keys, F1 to F12, named keys, or one capital letter
or symbol; "Height (m)" and "Copy (2)" stay text). Names and paths from
data are shown as they are (`item_note`), never parsed. Every panel's tab (or title bar) shows the panel's name
and what it is for (`PanelSpec::about`), so a panel added later explains
itself; the View and Window menus explain each choice.

## The editor's bars (editor redesign, piece 2)

The menu bar carries the menus, a Find anything box in its middle (a
click runs `show_find_anything`, as Ctrl+P does) and, at its right, the
open world's folder name with an amber dot while it has changes not
saved. The toolbar under it has three groups: on the left how the
viewport's mouse works (Pick, Move, Turn and Size, keys Q, W, E and R;
World or Local axes; Snap and its step) and Add; in the middle Play,
Simulate, Pause (F7) and Step (F8); on the right Undo, Redo, Mute, Save
and the layout. Buttons are icons with a tooltip card each; the middle
group stays centred, and as the window narrows no group is drawn over
another (`ui/bars.h` `place_bar_groups`, tested), so a button added to a
group moves the rest instead of hiding them.

The tool is view state in `EditorState::tool`, set only by
`set_viewport_tool` (the toolbar and the keys both run it); Pick shows no
handles. Pause is `EditorState::pause`, set by `pause_game` (refused
unless playing or simulating, forgotten once both stop): while paused the
game's seconds are 0 (scripts too, and in play the mouse is the
editor's, so settings can be changed), and each step lets one frame of
1/60 s through (`GamePause::take`, steps capped at 600); paused in play,
the player takes no keys or mouse. F7 and F8 are read from the window's
keys in main, as in play the panels get none; a world that binds either
in play (`bind_key`) keeps it, and a cutscene export's frames drop the
pause.

While playing or simulating the viewport's edge is lit (amber in play,
the accent simulating) with a banner at its top saying which and how to
stop or pause, over the scene and under the panels, so play is never
mistaken for editing. The status bar shows what is picked, how many
things, saved or not, and at its right the panels' time on the main
thread, the GPU's frame, video memory used of the budget, the frame
averaged and frames a second (`frame_numbers_text`; refreshed twice a
second so it can be read; what the device does not know is left out).

## The side rail and the Details cards (editor redesign, piece 3)

A thin rail down the window's left edge has a button for every panel
registered (`EditorLayout::panels`), in the Window menu's groups with a
short line between: the panel's icon (`PanelSpec::icon`; its first letter
when it has none), lit while open, with an accent bar while its tab is
the one shown, and the panel's card (its name and what it is for). A
click opens a closed panel or brings it to the front, and closes one
already in front (`show_panel`). A panel added later is on the rail by
itself; more than fit scroll with the wheel.

The Details panel is a column of cards (`ui/cards.h`): Transform, Shape,
Look, Light, Physics, Effect and Hair (for what can wear it), each a
raised, rounded group with its icon and title in bold, folding when the
title is clicked. A "Find a setting" box over them keeps only the cards
whose title or settings hold every word typed, any case
(`setting_matches`, tested), shown open; Esc empties it. A setting that
differs from its default (rotation, scale, colour, roughness, metallic,
emissive, glass, visible, body) has a dot in its card's margin: a click
puts the default back, one undo step through `set_entity`. Any panel can
use the same cards.

## Details cards any system adds, and automatic settings (editor redesign)

A system with settings on a picked thing (destruction, surface detail,
roads, effects) adds its own card to the Details panel instead of editing
it: `EditorState::details_cards.add(DetailsCardSpec)` (details_cards.h)
with a unique title, a Lucide icon, what it is for (the header's hover tip),
its settings' names (so Find a setting finds the card), an order, which
things it shows on, and a draw function. Added cards come after the
built-in ones. Their controls change the thing only through commands:
`DetailsEdit::set` runs set_entity on the picked thing (a drag is one undo
step) and `DetailsEdit::run` any other command. list_details_cards lists
them, all or those a thing shows.

Most settings work themselves out and can be changed on one thing.
`Cards::auto_float`, `auto_choice` and `auto_check` draw such a setting
dimmed with "Auto" beside it (a choice reads "Auto (High)") until it is
changed; a changed one gets the reset dot, which puts it back to automatic.
The hover tip says the automatic value either way. The command's field
takes the value, or null for automatic.

## The Outliner's kinds (editor redesign, piece 4)

Each row of the Outliner starts with an icon for what the thing is, in a
colour (`ui/entity_kinds.h`): a person, a light, an effect, a prefab's
part, then by shape (a model, a kit, a decal, cloth, a rope; planes,
spheres and cubes in grey); the first kind that fits is shown. Colours
are hues fitted to the theme and accent so they stand off its panel,
fields, cards and a picked row at 3:1 or more (tested), worked out once
per theme. A hidden thing's icon and name are dimmed, and an eye at the
row's right (shown while the row is hovered, or always while hidden;
none on a person, whom `set_person` changes) hides or shows it
(`set_entity` visible). The row's card names its kind and prefab. A kind
is one table entry with a test of what it fits; a feature adds its own
with `add_entity_kind`, tried before the plain shapes.

## Asset thumbnails (editor UI plan, piece 4)

Tiles show a 128-texel picture of the asset where its kind has a maker
(`Thumbnails::add_maker`, asset_thumbnails.h): models are drawn by a small
software rasteriser on the thumbnails' own worker (imported as the editor
would; each triangle its material's base colour times its colour map's
average, glass and other see-through shells left out; a three-quarter view
from the front, right and above with its outline fitted to the picture; a
key light and the sky; drawn at twice the size and averaged down), images
are shrunk keeping their shape. The worker runs a step behind the engine's
other threads (`defer_this_thread`). A picture is made only when its tile is
in sight, the newest asked first (at most 256 waiting; the oldest asked are
forgotten and asked again when seen), and kept on disk in
giant_cache/thumbnails, one file per version of an asset (its project
folder, path, size and time hashed; written beside and renamed), so the next
session reads it back; the cache is cut back to 192 MB, oldest first, when
it passes 256 MB.

On the GPU the pictures share a sheet of four pages, each one picture wide
and 128 tall (8 MB a page, made the first time it is needed with no texels,
so nothing waits). A finished picture is written into a free slot with
`write_texture` inside the frame, at most 8 a frame, once a frame (a
screenshot's second pass writes none); a full sheet gives the least lately
drawn picture's slot (never one drawn this frame or the last). No texture is
made or freed while browsing. Files over 64 MB, and ones that cannot be read
(an FBX or glTF the importer refuses, a broken image), keep their kind's
badge. A fresh layout shows the first panel of each place in front (the
Assets tab under the viewport).

## Dragging assets into the world (editor UI plan, piece 5)

Any tile or list row of the Assets panel can be dragged out (ImGui drag and
drop, payload `GIANT_ASSET`: the path and its kind's name). Over the
viewport (no panel under the pointer, no menu open) it shows where it would
land: a ring on the nearer of the first entity the pointer's ray meets
(`pick`) and the ground (`terrain_ray_hit`; not where a ray from under the
ground starts), else the level y = 0 within 2 km, else 10 m ahead
(`drop_point`; those last two are "in the air" where there is ground
elsewhere). The ring is half a metre round, wider far off so it stays about
12 points across; beside the pointer, kept inside the viewport, it says
what letting go does: green, amber (in the air), or red with why not (and a
"not allowed" pointer). Esc cancels the drag. The ray is cast again only when
the pointer, the window, the camera, the asset, the scene (the commands'
change count, the scene's generation) or the loaded meshes changed, and
always on the frame it is let go.

Letting go runs the kind's drop command (`AssetType::drop`, data like its
double-click command: one more kind is one function), one undo step, and
selects what it made. A model is `create_entity` with `stand`: lifted so
its lowest point (its file's box, turned and sized) rests where it lands. A
texture is `set_entity` on the thing it lands on, as the map its file name
says (`texture_map_for`: the last word, sizes and variants like _4k, _1001,
_gl skipped; _albedo/_diff colour, _nrm/_nor normal with DirectX ones
(_dx) green down, _arm/_orm packed roughness-metal, _roughness, _metallic,
_ao, _opacity; height, displacement, specular, gloss and emissive images
refused; an unknown name is a colour map), the plain value it multiplies set
to 1 so it shows as painted; a separate roughness or metal map replaces a
packed one. People (set_person_look), kits (their pieces have their own
looks), decals and cloth (maps kept, not drawn) and meshes with no uvs are
not painted; a mesh drawn in parts gets it on its main part (said so).
`plan_asset_drop` gives an AI agent the same: what a drop at a point of the
view (or along a ray) would do and the command to run, changing nothing.
Known limit: picking walks every entity (a ball test each), so on very
large scenes a moving pointer costs a little each frame; the first drop of
a model not yet imported reads it on the main thread, as a double-click does.

`show_panel` and `show_assets` bring the panel's tab to the front of its
place (`EditorLayout::show`), over a fresh layout's own choice there. The
keyboard focus moves with it only when it was in that place (a tab bar keeps
the focused window's tab chosen) and nothing is being typed in or dragged;
elsewhere the tab is chosen without taking the focus.

## Finding leaks: live-object snapshots

Something made on every load, stomp or reload and never let go does not
show in a frame time; it shows hours later as a full card or a stutter
when the OS starts paging. `take_snapshot` (editor/src/live_snapshot.h,
snapshot_commands.cpp) records what is alive now and `compare_snapshots`
lines snapshots up, in the spirit of Unity's Memory Profiler diff:

- GPU: `Device::live_resources()` walks the buffer and texture pools and
  groups them by name and kind (bytes: buffer sizes and `texture_bytes`,
  the driver's padding not counted); `live_pipelines()`; and
  `video_memory()` (DXGI `QueryVideoMemoryInfo`, what the driver counts
  for the program, and its budget). All buffers and all textures are rows
  too: a leak of resources each named apart (a cell's, an entity's) only
  shows in the sum. Mesh geometry lives in the shared cluster pool, a
  buffer of fixed size, so `Renderer::live_counts()` (meshes, skinned
  meshes, textures) is added as well. A `BufferDesc`/`TextureDesc` name is the caller's
  pointer, which may die with a `std::string`: the device now keeps its
  own copy of each different name (`rhi/src/labels.h`, at most 4096,
  then "(more names)"), so `describe()` hands out names that stay good too.
- The program's memory: `platform::process_memory()` (Windows: working
  set and private bytes, `K32GetProcessMemoryInfo`; Linux: `/proc/self/status`
  RssAnon + VmSwap, so memory never touched counts on Linux only once used).
- C# scripts: `ScriptHost::memory()` (managed `MemoryReport`: GC heap,
  committed bytes, bytes allocated, assemblies loaded, and unloaded
  assemblies not gone: every `ScriptSet.Unload` registers a weak
  reference, so a context something holds, a static, an event handler, a
  thread, shows on every path, failed loads too). .NET's numbers are the
  whole process's (the scripts, Giant.Scripting, the chat). Never starts .NET.
- The editor's systems add rows through `report_live(LiveReport&)`
  (meshes, textures, physics, effects, people; container bytes are their
  elements' own size, not what those point to; hair, nav, animation's
  copies), plus the scene's lists and the undo steps. What grows by design
  (caches kept for the session, the capped undo steps, the streamed pool)
  is added with `add_by_design`/`cache`: shown, never marked.

The method: take a snapshot, repeat one action several times taking a
snapshot after each, compare them all. A row that grew at every step and
never fell (`grew_every_step`) is the likely leak; with four or more,
`grew_most_steps` (never fell, grew at all steps but one) catches a leak
on most repeats. Churn (made and let go) does not show, and `totals` move
with everything so are never marked. Two snapshots can mark nothing: the
command says so. Between the first and last, `managed_allocated_bytes_per_frame`
checks the C# side of rule 9.
Taking a snapshot walks every resource and makes JSON: it is a tool, not
something for every frame (rule 9).

## Bringing assets in, favourites, tags and renaming (editor UI plan, piece 6)

Files and folders dropped on the editor's window from Explorer (SDL's file
drop, `InputEvent::file_dropped`) are copied into the folder the Assets
panel shows (`import_assets`), on the importer's own worker at a lower
priority (`AssetImporter`, `defer_this_thread`): a folder of 4K maps never
holds a frame. Each file is written beside and renamed; a name taken gets
" (2)"; a glTF's own .bin and images (relative uris inside its folder) come
with it; links are not followed and build trees are left out; a drop stops at
20,000 files or 16 GB. Files already under the working folder are shown, not
copied. When a copy finishes (`take_imports`, once a frame) the list is
looked at again and the first file picked.

Favourites and tags (`AssetNotes`) are text in giant_assets.json in the
working folder (rule 8; hidden from the browser), changed by
`set_asset_favorite` and `tag_assets` (undoable, written beside and renamed
on each change). Searches run on the scanner's worker, so each change makes
a new snapshot the next search takes (`AssetScanner::ask(query, notes)`). A
tile's star toggles its favourite; "Favourites" and each "#tag" sit above
the folders; a search word matches paths and tags ("#rock": tags only).

`rename_asset` renames or moves a file or folder (F2, the menu, or a tile
dragged onto a folder row) and everything the open world names under it
follows (`rename_asset_paths`: meshes, material, part, skin and ground maps,
"file.glb#image" paths, hair, kits, scatter items, people's looks,
characters' animation files), as do its notes and the panel's view; undo
renames back. Worlds not open keep the old names (said in its description).
`make_asset_folder` and `reveal_asset` (the folder in Explorer, through
SDL_OpenURL) finish the panel's menus. A renamed mesh is imported again
under its new name the next time it is drawn (as any mesh first used).

Safeguards: names Windows keeps for devices (CON, NUL, COM1...) are refused;
the editor's own files (giant_cache, giant_assets.json, the layout) and the
open world's folder stay put; a rename that only changes case goes through a
name of its own first (Windows sees both as one file); links that lead out
of the working folder are refused; folders made for a move that fails are
removed again; undo and redo move a file back only if it is still the one
renamed (size and time), never a new file made at that name since. A
giant_assets.json that cannot be read is kept aside as .bad, not written
over. Cells of the open world not loaded keep the old names too.

The panel says "Copying... N files" while a drop is copied, then shows the
folder it went into with every filter cleared. The rename box picks the name
without its ending (as Explorer) and stays open saying why a name is refused.
The list view has a star column; right-clicking empty space offers New
folder, Show in Explorer and Look again; F2 renames only an asset in sight.

A tool or plugin adds its own right-click command for some kinds of asset in
one call, `AssetTypes::add_action({label, command, args, kinds})`, "{path}"
in args becoming the asset's path; `list_asset_types` lists them, so the AI
sees what the menu offers.

## Find anything, the asset drawer and the preview pane (editor UI plan, piece 7)

Ctrl+P opens one box over the top of the viewport that finds, as letters are
typed, things in the scene (picked and framed), assets (shown in their folder
and picked in the Assets panel), panels, layouts, what the Add menu places
(made ahead of the camera) and every command (run when it needs no
arguments, else the Commands panel). Letters match in order ("rkbig" finds
rock_big.glb), each word must match, whole words and name starts count
most; a word naming a kind ("add cube", "panel log") puts that kind first.
Up and Down pick, Enter chooses, Esc closes.

Each kind is a `FindSource` in `EditorState::find_sources` (find_anything.h):
a count, a name by index, a version that changes with its items, and the hit
an item makes, whose `steps` are commands (rule 7). A feature adds its own
with one `add_find_source`. The search runs a little each frame
(`FindAnything::step`, under a millisecond, the clock read every 256 items,
the short lists first), so 200,000 assets never hold a frame; the best 50 so
far show meanwhile, and a source whose version changes (the scene's things
go by `Scene::list_edits`, which streaming and people move too) is searched
again alone. `find_anything` gives the same hits to the AI in one go (known
limit: tens of milliseconds over 200,000 assets, as list_assets);
`show_find_anything` opens the box.

Ctrl+Space (or `show_asset_drawer`) opens the asset drawer: an Assets panel
of its own sliding up over the foot of the viewport, as Unreal's content
drawer, sharing the panel's view (`show_assets` with open_panel false, so
the docked panel is not opened). It closes on Esc, Ctrl+Space, a click
elsewhere, or an asset dropped in the world; once an asset dragged from it
leaves it, it fades and lets the pointer through (let go over it then, the
asset lands in the world under it; a drag kept inside, onto one of its
folders, moves the file as in the panel).

The Assets panel has a preview pane on the right (when the panel is wide
enough; "Preview" turns it off): the picked asset big (its thumbnail, so a
128-texel picture drawn larger), its kind, size, date, path, tags, and
buttons for its kind's command, star, tags, rename, Explorer and the tools'
own actions. It can be dragged into the world as its tile can.

## Window events (known limit)

`Window::poll_events` drains SDL's single, process-wide event queue and drops
events for other windows. That is fine while the editor has one window. Before
a second OS window exists (floating panels, a game preview), events move to one
central pump in `platform` that hands each window its own events.

## The shared voxel world

One sparse voxel copy of the world (brick map in camera-centred clipmaps) is
used for far geometry, global illumination, rain and snow occlusion, NPC sight
lines and far-ring destruction. It is owned by `world` (edits) and mirrored on
the GPU by `render` (drawing and lighting).

Done in N2 part 2:

- `engine/voxel` holds the plain-data pieces: bricks of 8x8x8 voxels (an
  occupancy bit per voxel, then colour and normal packed in one u32, then a
  stand-in bit per voxel (part 3); 2176 bytes, the GPU's layout too), a conservative triangle-box test to
  voxelize surfaces without holes, and the clipmap. Level 0 has 0.25 m
  voxels; each of the 11 levels doubles them, so level 10 (256 m voxels)
  reaches about 30 km out. Each level is a window of 32 bricks per axis,
  moved in whole bricks once the camera is more than a brick from its
  centre; a brick's slot in its level's table is its coordinate modulo 32,
  so moving only fills the slabs that came into view.
- `render` builds it (src/voxel_scene.h) from the frame's instances,
  materials and cluster meshes: per brick, each instance over it adds the
  clusters of a LOD cut at half a voxel of error (so a dense mesh voxelizes
  from few triangles at coarse levels), skipping clusters whose bounds miss
  the brick. It keeps its own copy of the instances (bounds from the
  meshes' cluster spheres, resolved colours) in a 32 m grid, and each frame
  compares the frame's instances with it. A moved, changed, added or
  removed instance (one contiguous run removed counts as removals) rebuilds
  the bricks under where it was and is; a recoloured material or an added
  or removed mesh counts as a change to the instances using it. Changes
  wait gathered by 64 m square (a box wider than two squares waits on its
  own): each square becomes one job per level over its boxes' bricks (the
  old boxes' built bricks, every brick under the changed instances; at a
  level whose bricks are 128 m or wider, where the box around the whole
  region is 8 bricks or fewer, each of those once, not once per instance), so thousands of scatter placements arriving are a
  few hundred jobs, not a rebuild. When the renderer's meshes change
  (streaming adds some most frames), only meshes it had found missing are
  looked up again: a removed one is reported by `forget_mesh`, and a mesh
  never changes once added. What may have changed is not all looked at
  in the frame it comes: the instances of the cells that changed (every
  instance at once with no cells to go by, as before), those of a
  material row that looks different and those of a mesh that came are
  owed a look (`m_owed`, a bit each), and each frame compares its share
  of them with the copies, 1,024 at least or 64 that did differ (about a
  tenth of a millisecond either way) and then for a quarter of the
  frame's voxel budget, going
  round from where the last frame stopped so that a cell changing every
  frame keeps none waiting for ever. One looked at later is compared with
  the instance as it is by then. The workers are made to stand back only
  once an instance does differ, so a frame in which nothing changed
  takes nothing from them. Until this, a row of cells streaming in was
  compared and taken in whole in its frame, thousands of instances at
  once, and more than an eighth of the scene changing copied every
  instance again and built every window again: 2 to 8 ms of a frame on
  the development machine for the first and 20 to 35 ms for the second,
  3.5 ms of the worst frame in a flight at 90 m/s on an RTX 5090 PC.
  A mesh that went or came is looked up again at once all the same (its
  instances wait their turn): a worker that met one never looked up over
  a brick builds the brick without those instances (`partial`); the main
  thread looks their meshes up as it places it, and the brick is built
  again whole ahead of its level's queue. (Handing the brick back to the
  main thread to look them up first, `set_most_sent_back`, cost the main
  thread a fifth more in a stress test of meshes streaming out under a
  90 m/s flight: off by default. Until 12-16 the brick went back twice,
  then the main thread began it itself, whole, in one frame:
  `begun_here`, 4.3 ms of the worst frame of a flight at 90 m/s on an
  RTX 5090 PC.) `voxels.partial` counts such bricks placed in a frame,
  and `voxels.begun_rescued` the bricks of `begun_here` taken because
  the workers had finished none for 30 frames; game_gate's flight lines
  say both.
  `voxels.owed` counts the instances waiting (part of `pending`, so a
  loading screen waits for them, and the far field leaves one a mesh
  until it is looked at) and `voxels.looks` those compared this frame.
  A cell of more instances than a frame's looks whose version changes
  every frame is owed again each frame, so `pending` never reaches 0
  while it does (none does today: things that move every frame change
  only their part of a cell, or are in cells of their own).
  More than 256 changes taken in in one frame (or an eighth of the
  instances: a frame with the time for that many is behind a loading
  screen, so how often it happens depends on the machine; the result
  does not), over 4,096 squares waiting, or a list that shrank other than by one
  run (which is still seen at once, every index having moved: the
  editor's cells keep their places, so its list shrinks only when it is
  laid out afresh) rebuild
  every window, one rebuild at a time (another waits for it rather than
  restarting it, so constant changes still settle); `voxels.rebuilds`
  counts them. Big searches (coarse bricks, whole windows) look through
  the grid's 512 m coarse cells, not every 32 m cell.
- All the work is queues worked through under
  `RenderSettings::voxel_ms_per_frame` (1 ms, at least one step a frame):
  finding bricks in resumable steps (a time check every 256 marks), then
  building, bricks never built first (coarse levels first), then those
  built already whose contents changed, oldest first whatever their level
  (else a 2 km brick that scatter streaming in keeps changing goes back
  before everything nearer, again and again). A brick whose window moved
  off it is forgotten where its slot is taken (`enter`, a slab's own
  cells) and dropped from its queue as it is popped, so nothing walks a
  queue each time the windows shift: at travel speed they hold tens of
  thousands, and the walk itself took up to 6 ms of a frame on the
  development machine. A queue grown past twice the bricks waiting (and
  a level's worth) has its stale and repeated keys taken out, so a long
  flight cannot grow one without end and the walk is paid for by the
  keys it removes. `voxels.cpu_ms` and where it went (`shift_ms`
  the windows following the camera, `changes_ms` taking the scene's
  changes in, `find_ms` finding bricks, `bricks_ms` placing, uploading,
  starting and building them, with `begun_here` begun by the main
  thread) are reported for finding what takes a frame over its budget. Bricks are prepared and
  built on worker threads (a quarter of the cores, two to four), up to
  512 under way at once: the main thread only hands the workers the
  bricks, 16 a job, and copies each finished brick into the pool (one
  with nothing in it just frees its slot). A worker finds what is over
  its brick and copies it out (the instances' places, colours and
  meshes) while it holds a share of the scene (`m_scene_lock`: the
  instance copies, the grid they are filed in, the water's boxes), a few
  microseconds a brick. With none held it then rules out the instances
  with no triangle near (each mesh of up to 32,768 triangles keeps a grid
  of 16 cells a side saying where its triangles are, made the first time
  a brick asks (`may_touch`), and a brick's box, two voxels wider for the
  simplified cuts and turned into the mesh's space, is looked up in it:
  nine bricks in ten under a terrain tile's bounds are air or earth),
  picks the rest's LOD cuts (meshes and cuts held, so a mesh removed
  meanwhile stays until the build is done) and builds. The main thread
  takes the whole scene for the part of `update` that changes it
  (`see_changes`, on frames in which an instance looked at differs), for `set_water` and `set_stand_in_radius`, and the
  workers take no new share while it wants it (`m_writing`), so it waits
  only for the shares held then: each one brick's finding and copying
  out, which lets go past 2,048 instances found or 32,768 looked at (a
  wait on other threads all the same: see "Frame budget"). A brick over
  more (a coarse one over a forest: 2,000 to 32,000 instances in the
  valley at 90 m/s) is taken in as many shares, each let go before the
  next: the grid's lists are walked in the same order while the scene is
  not written, so a share skips the entries the ones before it passed
  (whole lists at a time) and holds the scene only for what is new to
  it. Written between two shares (`m_writes`), the walk starts over,
  passing those already seen. An instance filed in several cells is
  copied once, and all of them are put in the instances' order, so the
  brick is built the same however it was taken. A change over the brick
  between two shares builds it again, as any change over a brick under
  way does.
  The mesh cache's map, cuts and grids are under `m_mesh_mutex` (its
  entries shared, so one a worker looks at outlives `forget_mesh`). Water
  over a brick is the worker's too (it keeps the bodies over the brick
  while it holds its share, and takes each triangle once from the pieces
  it is filed in). Only a mesh never looked up is the main thread's: the
  worker names every such mesh over the brick, the main thread looks
  them up (a pass over a mesh's clusters) and the brick goes back to the
  workers, twice at most before the main thread begins it itself (a
  mesh forgotten again each time). The main thread also begins, its own
  way, a brick over more than one share finds that it takes from the
  workers itself (helping behind a loading screen, or with them
  starved): a brick's whole search is not its to do in a frame. Until
  then bricks with water over them and bricks over more than 2,048
  instances were the main thread's to begin, and the search over a
  coarse brick's thousands of instances, which is not split, took 8 to
  13 ms of a frame on the development machine and 10 ms on an RTX 5090
  PC: the one slow frame left in a flight at 90 m/s (`begun_here`
  counted them; a flight begins none now, and the brick part of the
  voxel world's frame took 3.6 ms at worst in flights there, null
  device, where it reached 13). Handing a brick's batch to the workers
  takes no lock: `JobSystem::submit` pushes the job onto a list with an
  atomic compare-and-swap and wakes a sleeping thread, and the threads
  that run jobs (the workers, and a thread in `wait` or `parallel_for`)
  take the list in under the queue's lock, held for a few pointers'
  work: the job is moved out and its node freed after. Behind the queue's
  lock, as it was, the main thread stood still whenever a worker holding
  it was off its core: up to 9 ms of a frame on the development machine
  (4 cores, null device), and the likely cause of a 13 ms frame at
  30 m/s on an RTX 5090 PC whose voxel step passed 7.6 ms with 7.1 of
  them not running (not proven there). On Windows a thread woken from
  a wait is boosted for a moment, and with every core busy may take the
  core of the thread that woke it: the job workers turn that boost off
  (`no_wake_boost_for_this_thread`) and the frame's thread runs one
  step ahead of them (`prefer_this_thread`, above normal; not proven
  to matter there either). `stalled_ms` and `handoff_ms` in the frame's
  voxel figures say what of its time the main thread spent not running,
  and submitting bricks; the game gate prints them for the frame
  sampled in which the voxel world took longest. The main
  thread still begins every brick with `set_preparing_on_workers(false)`
  (tests): a few hundred instances copied between looks at the clock,
  one over at most 16 instances and water triangles built there too
  while such builds average under 0.05 ms. Preparing on the main thread was what kept the voxel world
  from keeping up at 90 m/s: about 40 bricks a frame of the 440 marked,
  against 350 to 400 with the workers preparing (null device, 4 cores,
  1 ms; what is left is the marking's half of the budget). A
  change over a brick under way builds it again once it is done (waiting
  its turn with the other rebuilds), unless no thread has read the scene
  for it yet (it is built from what is there after; a frame's thousands
  of changes look only at the builds that have); builds not yet taken by a worker
  whose bricks leave the window are dropped. With a budget of 4 ms or
  more (a game's loading screen gives it 12 ms) the main thread builds
  bricks too (the smallest copied, else the last handed to the workers,
  in the first half of the budget; in play it prepares one itself only
  when one has waited 30 updates and the workers have finished none in
  as long) and
  otherwise waits on the workers' (yielding) for the rest of the budget,
  which `cpu_ms` counts. Something far smaller than a voxel (its sphere at
  most a quarter of one: a grass tuft at 4 m voxels, a tree at 64 m) is
  added as one point where its middle is, as its triangles would have
  added it (`BrickBuilder::add_point`), not triangle by triangle: by the
  brick its middle is in, its area from its largest scale, its facing its
  triangles' summed (a canopy's shortened, not bent out per triangle).
  Until a brick is rebuilt the old one stays; a slab that just came into
  view reads "unbuilt" and the next coarser level stands in. Bricks live in
  a fixed GPU pool (`RendererDesc::voxel_bricks`; 0, the default, by the
  GPU's memory, `voxel_bricks_for`: 32768 = 68 MiB under 10 GiB, 49152
  under 20 GiB, 65536 from there: inside a block of nine 40-storey towers
  full of rooms about 48,000 are wanted round the camera) with one
  u32 slot table per level (only the changed range is copied, with no CPU
  wait); bricks that do not fit wait for room (`missing`). `probe_voxels`
  reads a CPU copy of the occupancy. The gate scene (town and 10,000
  trees: 20,000 instances) takes about 7,700 bricks and some 2.3 s of CPU
  time over about 2,100 frames (the coarsest bricks lie under every
  instance); in release builds its frames stay near the
  1 ms budget, at worst a few ms (a search over a whole window is not
  split), even with every tree moving each
  frame, except the first (copying the instances and opening every
  window, about 7 ms; a teleport costs the same).
- Known costs left: comparing the instances is a pass over all of them each
  frame (about 0.2 ms for 20,000), and a full rebuild copies them all in one
  frame; world streaming (N3) will hand over changes instead.
- The voxels debug view marches each pixel's ray through the levels,
  skipping empty space with per-level bounds and empty occupancy words.
- Not yet: `world` owning edits (destruction carving it, N4); textures
  (colour is the material's base colour); GI and reflections that read it
  (part 5). (Building on worker threads came later, with big worlds.)

Done in N2 part 3, the far field:

- Past `RenderSettings::far_field_distance` (3 km by default) the voxel
  world stands in for small instances: the CPU leaves out every instance
  whose bounding sphere (radius at most `far_field_max_radius`, 50 m) lies
  wholly beyond the distance and that the voxel world already holds, so
  they cost no culling, streaming or raster work at all. Larger instances
  (terrain, mountains, big buildings) stay meshes at every distance,
  cluster LOD keeping them cheap. `RenderStats::far_culled` counts the
  ones left out.
- Voxels remember what they stand in for: voxels touched by an instance
  of at most `far_field_max_radius` (a stand-in) carry a stand-in bit, and
  take that instance's colour and facing over the big surfaces sharing the
  voxel (a far tree stays green over the ground it stands on). Changing
  the radius rebuilds the voxel world.
- The shading pass (`shaders/resolve.slang`) marches the voxels for every
  pixel whose mesh hit (if any) is past the distance, from the distance up
  to that hit, with the march the voxel view uses
  (`shaders/voxel_march.slang`), seeing only stand-in voxels. So meshes
  still drawn (terrain, mountains, buildings) are never covered or fattened
  by their own voxels, and small things left out show on top of them. The
  voxel's colour and normal are lit like a mesh (a rough dielectric). A
  stand-in voxel is up to a voxel larger than its object, so it can poke
  out in front of a mesh just before it. Where a stand-in is still drawn as
  a mesh (straddling the distance, moving, or not in the voxel world yet)
  the march ignores the voxels within two voxels of its bounding sphere,
  so its own voxels never cover it while others in front of it still
  show (other than ones that close to it: a far tree just before a moving
  car shows the car there).
- The march is kept cheap: levels flag whether they (or a coarser level
  standing in for their unbuilt slots) have stand-in bricks, so with none
  a ray skips the level, and with none anywhere there is no march at all;
  a brick without stand-in voxels is crossed in one step.
- Lit view only, and only while the voxel world is kept up to date (a
  frozen one would show stale far geometry). The levels are written once a
  frame for the far field and the voxel view.
- How sharp it is: each level window is 256 voxels across, so wherever a
  level takes over its voxels are about 7 to 14 pixels wide at 1080p
  (60 degree view). A far tree reads as a blob of a voxel or two; finer
  far detail needs more bricks per axis (`RendererDesc::voxel_clipmap`,
  64 halves the voxel width for some four times the bricks) or the
  proxies of part 5 and N3.
- An instance is left out only once the voxel world holds it as it is
  (`VoxelScene::holds`): every brick under it, on every level, built from
  it, none waiting to be found, rebuilt or for room in a full pool. So a
  scene still building, an instance just added or moved far out, a slab
  just come into view or a full pool keep meshes, never holes. Checking
  costs a few lookups per far instance and frame.
- Not yet: fading between mesh and voxels
  at the distance (the switch can show). A stand-in still drawn as a mesh
  also has its voxels around it (a halo up to a voxel wide against what
  is behind), and one that moves leaves them behind for a few frames until
  rebuilt; something far that changes every frame (a vehicle) is never
  left out and shows both. Stand-ins could drop their bit while they keep
  changing.

## Sun shadows

Done in N2 part 4: virtual shadow maps for the sun (`src/shadow_pages.h`,
`shaders/shadow_pages.slang`), drawn from the same clusters and culling as
the view, so every mesh casts at the detail its shadow texels need.

- The sun's view is a clipmap of 12 square levels in light space, centred
  on the camera: level 0 is 16 m across, each level twice the one before
  (level 11 is about 33 km). Each level is a window of 16 x 16 virtual
  pages of 128 x 128 texels, so texels run from 8 mm near the camera to
  16 m at the edge. A window moves once the camera is more than a page
  from its middle (so a camera bobbing on a page edge does not move it
  back and forth); a page keeps its slot (its coordinate modulo 16) while
  it stays in the window.
- Depth spans 40 km along the light, measured from a fixed anchor near
  the camera, not the camera itself, so a cached page stays right while
  the camera moves; the anchor moves (and every page is drawn again) only
  once the camera is 10 km from it along the light.
- Only pages something on screen needs are kept. Shading picks, per pixel,
  the finest level whose window holds the point with room for the filter
  and whose texels are no finer than the pixel; it asks for that page with
  a bit in a request buffer (and, while the page is not drawn yet, for
  each coarser page it falls back to, until one is drawn, and for the
  level above the one it uses, so a fallback is there when a new sun makes
  pages draw again, coarse levels first; and for the pages soft edges
  read, below). The bits are
  read back two frames later, with the windows they were made in: a slot
  whose page has changed since is dropped. Each page asked for gets room
  in the pool (2048 pages, a 128 MiB atlas of u32 depths,
  `RendererDesc::shadow_pages`, at most 8192: room for two views of what
  is on screen, as a step of the sun needs; measured in the sandbox's
  town on the owner's 5090, 12-04: about 320 pages in use with a low sun
  and 700 at noon, and with 1024 every step at noon ran the pool dry,
  up to 376 pages asked for finding no room). When the pool is full the
  page asked for longest ago makes room, never one asked for this time;
  pages that leave their window are freed.
- But for 27 cover pages (`RendererDesc::shadow_cover`, `ShadowDesc::cover`):
  the 3 x 3 pages about the camera on levels 4, 6 and 8 (12.5 cm, 50 cm and
  2 m a texel: at least 16, 64 and 256 m every way) are kept whether
  anything on screen asks for them or not. Requests come back two frames
  after a pixel is first seen, and a step of the sun keeps only the pages
  asked for lately, so ground that came into view just after a step (a
  turn of the head, at 4K where near pixels use the finest levels' small
  pages) found no page on any level and showed lit for the frames until
  its own arrived: on the owner's 5090, 12-04, the near shadows blinking
  off for a frame, in bursts a step apart (read from his clip; scripted
  screenshots, which turn slowly, did not show it; the cause is inferred
  from the code, not seen on a GPU). With cover it finds a coarse page, in
  both views of a step. They take free room only, are never given up for
  another page, and go with a view over a step. While nothing on screen
  asks for one it is a stand-in: drawn again for what moves over it only
  every 30 frames (`k_cover_frames`), and not for what sways. Cost: 27
  pages of the pool; at a step, 27 more pages in three passes; under a
  crowd about the camera, at most 27 pages every 30 frames; a camera at
  90 m/s, about 22 new ones a second. Not measured on a GPU yet.
- A drawn page is cached until what casts onto it changes. Each frame the
  CPU compares the instances with its copy (position, rotation, scale,
  mesh, and whether it is drawn as a mesh this frame: one left to the far
  field casts nothing) and dirties the pages under the old and new bounds
  of each that changed, on every level (a shadow lies under its caster
  across the light). Dirtied boxes are gathered by 32 m square (a wider
  box keeps its own), and many squares at once (over max(256, an eighth
  of the instances)) dirty everything. The copy is kept by index, so removing an instance
  early in the list reads as all the rest moving (everything is redrawn).
  A mesh shows its coarsest groups first and loads finer ones as they
  are asked for, and a page drawn meanwhile would keep the coarser shape
  (a tree's leaves loaded after its pages were drawn kept the merged
  crown's shadow while no wind redrew them). So the streamer reports the
  meshes whose groups came to show, each with the largest error of what
  stood in for them (`GeometryStreamer::take_shown`), and the pages under
  those meshes' casters are drawn again on the levels whose detail error
  (the LOD threshold times `detail_texel`) is no larger than that error
  times the instance's scale: the levels that may draw the new groups
  (the soft levels' far pages go by the view's coarser error and may not)
  (`Renderer::follow_shown_groups`, `ShadowPages::finer`). A mesh's first
  groups redraw every level. Groups that were shown before, evicted and
  loaded again redraw only pages drawn since they went (older pages hold
  them), and casters off the windows of those levels (far trees) redraw
  nothing. Many squares at once redraw every page on those levels and
  tell local lights everything changed. Skinned meshes are left out: they
  are posed again for new groups, and their shadows follow the pose.
- A new sun direction (taken up in steps of a quarter of a degree, so
  time of day redraws now and then, not every frame) or depth anchor
  starts a new view (lights part L1b): light space turns about the
  world's origin, so the old pages do not fit the new grid, but they are
  kept as the previous view (its axes, windows, depths and table, after
  the current's in the same buffers: `ResolveExtras::shadow_prev_*`).
  The previous view is shown whole while the new one is drawn behind it:
  shading takes the previous view's page on a level first, the new
  view's only where the previous has none, before a coarser level.
  (Handed over page by page as each was drawn, which this did until the
  owner's sandbox play of 12-04, a shadow the step had moved showed part
  at its old place and part at its new for a few frames, cut along page
  edges: with a running clock and a low sun, whose quarter degree moves
  a 10 m house's shadow by over a metre, squares of shadow blinked in
  open ground and shadows on trees and walls flickered every 3 s.)
  Only the pages shading asked for in the last 30 frames are kept in the
  previous view (the rest are freed at the step: nothing on screen uses
  them, and both views of what is have to fit in the pool).
  The pages used lately are asked for again in the new view at once
  (about the camera's page as before; into free room only), drawn coarse
  levels first. Once none of the pages the new view began with (those
  given room in its first `k_step_frames`, 6: asked again at the step or
  by shading's first requests in it; a moving camera's later ones do not
  hold it up) waits to be drawn for the first time,
  shading fades from the previous view to the new one over
  `ShadowPages::k_fade_frames` (8): both are looked up and mixed by
  `ShadowPages::current_weight` (`shadow_prev_x.w` - 1), two views of the
  world's shadows and no frame's image kept (rule 2), at twice the
  lookups for those frames only; then the previous view's pages go back
  to the pool. What moves in those frames (a walking person, a swaying
  tree) keeps its old shadow in the previous view until the fade (about
  a tenth of a second in all, which is why the fade is short). A step
  during a fade starts from the view that was fading in. A new depth
  anchor's view (the same sun) has no fade: the old one goes as soon as
  the new one is whole. A previous view kept over a thinner one (below)
  is older than a step and only stands in page by page (weight 1), or a
  fast clock or a dragged time of day would hold the shadows at an old
  sun for as long as the steps went on. They also go back up
  to the page budget a frame (coarse
  levels first, as the new view draws them) when shading asks for pages
  and the pool is dry, or after 600 frames. A new view that drew less
  than the previous one holds (two steps close together, a fast clock)
  leaves that one in place.
  The pages are drawn for the stepped sun, but shading looks them up for
  the real one (`shadow_lean`, shadow_pages.slang): a point is looked up
  where the real sun's ray from it crosses what casts on it, with the
  caster h metres along the light h times the real sun's lean across the
  view's axes to the side, along the point's surface. The shadows move
  with the sun all the time and a new step's view shows what the one
  before did. (Looked up as drawn, every edge stood still for a step and
  then jumped a pixel or two at once, every 3 s under the sandbox's
  clock: the owner still saw shadows flicker on 12-04 with the views
  handed over whole.) h is the mean of what four texels about the point
  hold over its surface on the level above the soft edges' search (0.5 m
  a texel; its page is asked for), which see a shadow coming from
  further than it leans. A page holds only what is nearest the sun and
  coarse texels the tallest thing about, so two looks on the point's own
  level keep a tall caster's lean off a low one's shadow: what shades
  the point itself, where under half as far, is the caster; and where
  the leant lookup would land in the shadow of something under half as
  far, the point stays where it is (open ground beside a stone's shadow
  is not leant into it by a tower near).
  Of the two views only the one asked first leans (the previous while it
  shows whole and as the one faded from, else the current), from its own
  axes. Limits: no further than `k_shadow_lean_reach` (8 cm across the
  light: a caster over 18 m along the light at a full step; the rest of
  its step still jumps, in an edge the sun's width has made soft); what
  stands under 0.3 m along the light over the surface (1.1 m under a
  grazing sun) is not leant (under 5 mm); within a coarse texel or two
  of a tall caster's shadow, a low one's edge the sun moves outwards
  waits for the step (under a centimetre); a lean over
  `k_shadow_lean_most` (0.57 degrees: the time of day set, an old view)
  is not followed, fading out before it; hair, particles (`soften`
  off), the air's shadows (`sun_in_air`), skin's thickness and pixels as
  coarse as half a metre follow the stepped sun (a 100 m tower's shadow
  lags by up to 0.4 m there); an area newly in view leans once its
  coarse page is drawn. Cost (not measured on a GPU): a level and a
  table read a sunward pixel; while the sun is off its step 4 taps, and
  8 more within a coarse texel or two of a shadow.
- Soft edges by distance (contact hardening, shadows part 1;
  `RenderSettings::shadow_softness`, 0.5 by default, 1: the real sun, 0: hard
  as before, up to 4; MCP `set_render_settings`). A shadow's edge is as
  wide as the sun looks from the ground (0.53 degrees: 9.3 mm a metre)
  times the distance to what casts it, at most 0.5 m
  (`k_shadow_soft_reach`): a post's shadow is sharp at its foot and soft
  at its top's. Under a giant it is wider: when the frame's largest
  skinned instance is tall enough to cast a wider edge (the ball round
  it, twice its radius times the sun's width: from about 54 m tall),
  points inside that ball's circle across the light search a second
  time, on a coarser level (`shadow_giant_level`: the one whose texel is
  her edge's width or up to twice it), which sees only what casts from far above them, and
  take filters up to that wide, 4 m at most (`shadow_soft_reach`,
  `ResolveExtras::shadow_giant`, `last_frame.shadows.soft_reach`): a
  woman 300 m tall casts an edge some 2.8 m wide from her shoulders,
  sharp at her feet. Where the second search finds no edge wider than
  the first can show, the first's answer stands, and the wide answer
  comes in over the next half metre of width; what casts from nearer
  than the first search reaches keeps its darkness in it, though within
  a coarse texel or two of her outline a tree's own soft edge gives way
  to hers. What is not under her is shaded exactly as without her. Only
  the largest giant of a frame has it, and the width is her height's
  with the sun overhead (narrower than true with the sun low). Cost: 4 more taps under her, and the wide
  filters' in her edge; not measured on a GPU. Nothing is blended over frames and nothing is noisy
  (rule 2): the clipmap's coarser levels are the wider filters.
  `shadow_soften` reads how far the casters are on one coarse level
  (level 5: 2 x 2 texels of 0.26 m, bilinear, which sees what is about
  to shade the point as well as what does; the width narrows to nothing
  as the last caster leaves those texels, so soft meets hard without a
  step), takes the level whose 3 x 3 filter is as wide as the edge
  (between two levels, so the width changes smoothly; level 4 at most,
  whose filter reaches no further than the search sees: edges of 0.26 m
  at the widest), and keeps the sharp filter's answer for what casts
  from too near to be soft (its edge under a texel of the point's own
  level, or nearer than the wider filters' margin; fading out to twice
  that far, so a leaning post's sharp shadow runs into the soft one), so
  a pebble under a tree's soft shade keeps its crisp shadow. The levels
  the soft edges read together must hold the same shapes: each level is
  drawn at the view's detail error in its own texels, so on the search
  level a crown's leaves were merged pieces and its single outer leaves
  were gone; their shadows found no caster far before them and stayed
  razor sharp beside the soft shadows of the leaves about them (the
  owner's PC, 2026-12-11: pics/shadow1 to shadow4 on
  `claude/woods-pics`; reading the distance on a finer level instead
  left the shards and put stair steps in the soft parts). So up to the
  search level every level's casters go by one rule: the view's own
  detail where they stand (the error it allows at that distance from
  the camera), and 6 cm at the finest (`ShadowPages::detail_texel`,
  `draw_shadows`); coarser levels go by their own texels. A far page
  of those levels so draws no finer than the view does, and keeps no
  fine groups loaded.
  Where the widest filter finds all dark the pixel is dark, whatever
  its own filter says: a gap only the fine levels draw used to stand
  cut out along that filter's texels (pale diamonds in a tree's shade).
  The narrower filter of the two blended is held to four times the
  wider's answer, so it goes dark with it and no step shows where the
  wider settles.
  Two debug views show what the soft edge did at each pixel
  (`DebugView::shadow_search`: the edge's width, how much of a caster
  the search held, the point's own level; `shadow_filter`: the widest
  filter's level, whether it settled the pixel, the point's own
  filter's answer).
  The pages are drawn again when `lod_error_pixels` changes. Known and
  left: a tree the camera has not been near casts from the coarse
  groups loaded (the shadow passes ask streaming for nothing), so its
  shadow's shape is coarser until then.
  Casters are
  drawn half a texel fatter on every level ("Growing"): the wide
  filters take that back (`grown`), or every soft edge would sit half a
  coarse texel out and a wire high up would cast a band a third as dark
  as a wall's; with it a thin far thing's shade is its width over the
  edge's, as it should be. Coarser
  levels are looked up with the point's own level's push off the surface
  (a coarse level's own would move the edge by a texel of it) and a
  wider depth margin. Pages: every lit-facing pixel nearer than the
  search level's own distance (some 250 m at 1080p) asks for its level 5
  page (33 m square: a few tens in view), and pixels with far casters
  for the one or two levels of their filter; until those are drawn the
  finer answer stands (hard, then soft a few frames after a shadow first
  shows). They are live pages like any other: what moves on them draws
  them again within the page budget. While a previous view stands in
  (the sun stepped), its own coarse pages soften its answer, so edges
  stay soft through the hand-over. Cost, in taps of two reads each
  beside the 16 of the hard filter: 4 where nothing far is before the
  point; 20 well inside a far caster's shadow or well clear of it (the
  wider filter says all dark or all lit, as the point's own does); up to
  52 in the edge itself. None where the pixel's own level is as coarse
  as the search's, on what faces away from the sun, for hair strands and
  particles, for the other surfaces of a multisampled edge pixel (its own
  surface alone takes the soft edge; they hold a share of the pixel each),
  or with softness 0. One filter body in a loop (the shader
  is inlined wherever the sun is looked up). Known limits: the ground
  and skinned meshes are not grown, so their soft edges sit half a
  coarse texel in; in a far caster's soft edge, ground at the foot of a
  kerb or wall a hand higher can take a faint shade from it (the wide
  filter's texels land on the higher surface), and under a sun within
  some 6 degrees of grazing the wide filters see the ground itself. Not
  measured on a GPU.
- Drawing is budgeted: at most `shadow_pages_per_frame` pages a frame (64
  by default, at least one when any wait), drawn pages only if asked for
  in the last 30 frames: pages never drawn first (coarse levels first), then the
  pages dirty longest, so every level gets its turn however often things
  change (a giant walking through dirties pages on every level each
  frame). A dirty page keeps its old content until redrawn, so a moving
  caster's shadow may lag a few frames when many pages wait. Things that
  move all the time (cloth and swinging lanterns in a storm) dirty their
  pages again every frame, so pages always wait there; the stats count as
  `behind` only pages never drawn or dirty over 30 frames, which is what
  the gates wait on (four quiet samples in a row). With the pages one view
  uses (some 300 to 700 in a town, of the pool's 2048) and the budget (64
  a frame), pages drawn in turn are redrawn within some 5 to 11 frames, so `behind` is in effect pages never drawn, or drawn
  pages starved by a stream of never-drawn ones (the pool thrashing). (The
  N3 gate's street, its banners and lanterns blowing in the storm, always
  had pages waiting on a real GPU, so it never counted as caught up.) Right after
  the camera jumps (or a new scene) pages are missing for the few frames
  their requests take, and shading falls back to coarser ones or lit.
- Per level with pages to draw: the pages are cleared, then culled and
  drawn like the view's first pass (no occlusion) with their own lists:
  the frustum is the pages' rectangle across the light plus a plane half
  the depth range towards the sun; LOD picks clusters by their error in
  shadow texels. The raster pass has no targets (the graphics layer's
  `RenderPassDesc::width`/`height`), is scissored to the rectangle and its
  pixel shader (`raster.slang` `ps_shadow`) keeps, with an atomic max, the
  depth nearest the sun in the page's place in the atlas, only for pages
  being drawn this frame. Both faces cast. Shadow culling marks the
  groups it uses (they stay loaded) but asks streaming for nothing: it
  draws what is loaded.
- Shading offsets the point along its normal by 1.5 texels, adds a depth
  margin of a texel (more where the sun grazes the surface) and filters 3
  x 3 texels with bilinear weights (16 taps; a tap on a page not drawn
  does not count). Points past the far end of the depth range are lit.
  Page requests are made once per wave where the whole wave wants one
  page. Far voxels are shadowed through the same lookup.
- Lit view with GPU culling only (the CPU path and the debug views are
  unshadowed). `RenderStats` (and `last_frame.shadows` over MCP) report
  the pages resident and drawn, those waiting, those asked for that found
  no room (as of the newest requests), and the raster passes. The work is
  timed as "shadows".
- Casters left to the far field (small things past 3 km) are in no page.
  They shade what is drawn there (the ground, big buildings) through
  their voxels instead (shadows part 3, `resolve.slang`): a sunlit pixel
  between `far_field_distance` and three times it marches the voxel world
  towards the sun, seeing stand-in voxels alone, as far as the tallest
  stand-in's shadow reaches with the sun that high (three of
  `far_field_max_radius` over the sun's height, six at most: 300 m, so
  with the sun under 20 degrees far shadows end short). A hit takes
  `RenderSettings::far_field_shadows` of the sun's light (0.7 by default),
  times: 48 m over the voxel's size where it is larger (voxels are 32 m
  from 3 km, 64 m from 4.1 km, 128 m from 8.2 km: a lone tree's 64 m
  voxel is not a 64 m tree); the voxel's size over the pixel's footprint
  on the ground where that is larger (so a shadow smaller than a pixel
  tends to a mean and does not blink as the camera moves); a fade over
  the second half of the reach; and a fade to nothing from twice the
  distance to three times. The march begins on the level that holds the
  pixel, and is not made where no level has a stand-in, under full
  cloud or in a page's shadow (the sun under 2%), at night with no moon,
  or for surfaces facing away from the sun. A stand-in still drawn as a
  mesh skips its own voxels, and the ray leaves out the part of it within
  two radii past the distance, where a thing may still be drawn and in
  the pages (one whose sphere crosses the distance is), so nothing there
  shades twice (and a thing left to the voxels inside that band casts
  nothing). The shadows are as blocky as the far field is (a wood darkens
  the ground beside it; a lone far tree's is a voxel wide) and step where
  a voxel level takes over, as the stand-ins themselves do; where the
  pixel is on a coarser level than what shades it, the shadow is as wide
  as the coarser voxel. Not shaded this way: stand-in voxels by one
  another, water, particles, hair, the light through thin surfaces, and
  anything nearer than the distance by what is past it. A stand-in past
  the band that is still drawn (one that moves, or that the voxel world
  does not hold yet) shades both ways. The march is part of the shading
  pass ("resolve"), with no timing of its own.
- A character whose pose changed dirties the pages (and lamps' tiles)
  under the box round all of it. A big one (its instance's ball 4 m or
  more in radius, `k_skin_ball_radius`: over about 8 m tall; drawn once
  in the frame; no more than 512 joints, so not a large cloth) is
  followed joint by joint instead, so a giant who turns her head does
  not have the pages under hundreds of metres of her drawn again. Each
  joint has a ball round the vertices it weighs on (`skin_ball`: posed,
  placed, its radius times the most the joint and the instance stretch a
  length, wider by what the face shapes, morph targets, on its vertices
  add at their weights). A joint counts as moved by the furthest anything
  in its ball may have gone since its pages were last dirtied: its
  centre's move, what a turn or a change of size in place does to a
  point of its sphere, and what shapes on it changed (their changes add
  up against it). One that moved gives two boxes, round where it and the
  joints sharing triangles with it were and where they are
  (`joints_beside`, `moved_balls`: a blended vertex lies between where
  its joints alone would put it, a triangle between its vertices).
  The sun's levels are followed in four tiers of three (the last takes
  the rest), each with its own kept balls: a tier's pages are dirtied
  once a joint is half a texel of the tier's finest level from where
  that tier last saw it (3.9 mm for levels 0 to 2, 31 mm for 3 to 5,
  0.25 m for 6 to 8, 2 m beyond; a page is so never more than a texel
  of its tier's finest level behind her). So the pages by her foot follow every
  move, and the coarse ones she is seen in from a kilometre off are not
  drawn again for a breath (`ShadowPages::invalidate` on some levels).
  Lamps' tiles go by the first tier (over 32 boxes: by one round them).
  Over 256 boxes from a tier in a frame they become one. A frame her
  instance is moved, turned or sized, every joint moved and all of her
  is dirtied on every level (the pages' own tracking of instances does
  that too): what is saved is saved while she stands and moves her
  body, not while her instance walks. Shown at another level of detail,
  drawn twice, or posed while the pool could not take the pose: the one
  box as before, a texel of the coarsest tier wider.
  `last_frame.shadows.giants` and `giant_joints_moved` count them. CPU:
  one ball a joint and four compares each frame she is posed (some
  0.1 ms for 300 joints); no GPU work added. The pages her joints dirty
  are marked hers (`invalidate(..., giant)`, the frame of her move; her
  whole box too, where she was and where she is, when she is taken
  whole): past the frame's budget `plan` draws up to
  `giant_shadow_pages_per_frame` (96) more of them, of those drawn before
  and dirtied by her within 30 frames, finest levels first, longest dirty
  first within a level. With the
  budget alone a walking giant left 50-80 pages waiting, about 300 while
  she grew (64 a frame), so her shadow near the camera was drawn piece
  by piece frames apart and showed seams that moved with her
  (`last_frame.shadows.giant`: those drawn past the budget). GPU: up to
  that many more pages a frame, only while she moves; they sit on the
  fine levels near the camera, and a level's pages are rasterized in one
  rectangle round all of them, so a budget page far from her on the same
  level widens what is drawn (not yet measured on a mainstream card). At load: which joints
  share triangles is found on the thread that adds the mesh, over every
  triangle of every level (see the frame budget's known gaps).
- Not yet: finer geometry streaming in does not redraw the pages it falls
  on; a shadow culling list that overflows leaves holes in its pages
  until they are next drawn. (Lamps' shadows: "Local lights".)

## Global illumination

Light bouncing off the scene, and the sky's light shut out by it, from the
lit voxel world (N2 part 5; `src/voxel_light.h`, `shaders/voxel_light.slang`,
`shaders/voxel_gi.slang`). No ray tracing hardware, no noise on the screen and no
history of the picture (what is averaged and what builds up is in the
voxels, in the world), so the image is as sharp moving as standing still.

- Every filled voxel has a light word in the light pool, a buffer beside
  the brick pool in the same pool indices (two u32 slots per voxel, 4 KiB a
  brick, 128 MiB for 32768 bricks and twice that for 65536, made on the first
  frame with GI; the second slot only a thin voxel's, its back face's light): the
  bounce and sky light reaching it (RGB, 9-bit mantissas over a
  shared exponent, `voxel::pack_light`) and a bit for whether the sun
  reaches it. A word of 0 means "not lit yet".
- The GPU lights up to `gi_bricks_per_frame` bricks a frame (256 by
  default, at least one; a 256-thread group per brick, its filled voxels
  listed first (in order within a wave; a thin voxel's two faces as two) and lit one a thread, two at most (four for a brick of thin voxels), so
  a brick takes a voxel's or two's time rather than up to eight in turn: a forest's full bricks with long
  marches made the frame wait on the slowest brick however few were lit), fewer where they cost more than `gi_ms_per_frame` (1.5 ms by
  default; 0: no cap) allows: the renderer takes the "gi" GPU timing a
  frame or two late against the bricks lit then and fits it as a fixed part
  and a part a brick (least squares, newer frames weighing more:
  `VoxelLightBudget`; 4 frames in every 64 light half the bricks, so the fit
  sees more than one count, and a time over 1.25 times the fit's is put
  down to the bricks at once, the fit starting again), and lights what fits
  the time, all of them where the fixed part alone is over it and they add
  little (on a big GPU the bricks are lit side by side, so the pass takes
  about its slowest brick's time however few: a time split evenly over the
  bricks held a forest at 32 bricks and 5.3 ms on an RTX 5090), never under 32 bricks (twice that while over four times as many new
  bricks wait to be lit, flying into new ground; the new bricks'
  clears, a plain fill, are left out of the "gi" timing, and a timing is taken only where
  the last two frames lit about as many bricks, within 5%, as it is a
  frame or two late). A forest's bricks are full of leaf voxels, a
  town's are surface shells, so the same 256 bricks cost several times as
  much there (7.9 ms against about 1.9 on an RTX 5090); the cap holds the
  pass on a mainstream card, and light follows the sun and changes more
  slowly there instead. `last_frame.gi` has `allowed`, `ms_per_brick` and `fixed_ms`. For each filled voxel: a march through the voxel world towards
  the sun (from its own level up) sets the sun bit, and five cones (half angle's tan 0.3) over the
  hemisphere around its normal (a sunflower's spiral, each for the same
  share of the light by its cosine) gather the light. Each voxel's set is
  turned about its normal and drawn in or out by a hash of its place, and
  each face's gather is then averaged with those round it on the same
  surface, two voxels each way (`surface_average`; the brick's own of this
  round, the next bricks' of the last; one with something standing on it,
  the floor under a wall, is left out and takes its neighbours' instead,
  the darker more): together they see as with many
  more cones, for the price of five and a few loads. (With one set for
  all, a room's window was hit by a cone from here and missed from there,
  and its walls were lit in blocks.) A cone steps
  out through the clipmap, sampling the level whose voxels are about half
  its width, or up to 2 m finer (never under a quarter: at the 2 m level a
  whole room is solid, and light from its window or a hole in its wall did
  not cross it), by no more than a voxel beside anything (a longer step
  half missed a wall a voxel thick) and one and a half through empty air on a coarser level than the voxel's own (at two, walls between two samples let the sky into shut rooms). What is met
  stops the cone by an optical depth a voxel, `k_depth_across` head on and
  `k_depth_along` for a surface the cone runs beside (which else stopped it
  sample after sample: the foot of every shaded wall was about 0.6 as light
  as it should be), and no sample takes the cone past the part of it that is
  filled plus how far what it meets faces it (`most_stopped`: the street
  under a cone that climbs slowly takes its share once, not again at every
  step; adding them up shut out most of the low sky). A cone 95% stopped ends and sees no sky (the few
  hundredths left lit shut rooms). A sample on the lit voxel's own level
  is the voxel it falls in (its neighbours' samples sit in the grid as its
  own do, a voxel over); on a coarser level it is the 2 x 2 x 2 voxels
  around the point, weighted by distance (`voxels_around`; the nearest
  voxel within half a voxel of the level's window edge), so the light
  changes smoothly from one voxel to the next (the nearest coarse voxel
  alone gave neighbours whose samples fell in different coarse voxels
  light a third apart: squares on a shaded road). `gi_smooth_cones` off
  takes the nearest alone, cheaper. Voxels straddling the surface the
  cone leaves (centre less than half a voxel above its plane, taken a
  voxel above the lit voxel's centre: a surface on a voxel boundary fills
  a voxel on each side) are left out, as coarse voxels are fuller than what they hold (the sun march
  leaves them out the same way), but not one that faces the cone
  (`own_surface`): that is a wall across from it, never its own. What a voxel sends back is lit as
  shading lights a Lambert surface: its colour times the sun over pi
  (when its bit says the sun reaches it) plus its own light word, so
  light bounces once more each time a brick is lit again. A solid voxel's
  light is its lit face's (its sun bit and light word were found on the
  side its normal faces): the bounce light's cones (the voxels' gather)
  take all of it meeting it from its front or
  side on (a diffuse face is as bright seen grazing as head on, and a wide
  cone meets flat ground side on far off), none from a little past side on
  (dot with its normal over 0.1), an occluder only (`voxel_seen_lit_face`).
  A thin voxel (a wall, floor or roof thinner than the voxel: its faces'
  normals cancel to under 0.3 of their weight, `voxel::pack_thin_voxel`, a
  normal code of its own per axis, the one its faces' normals mostly lie
  along, unpacked as that axis) is lit for each face, its back face's light
  in its second slot (each face is listed as one to light: a thin voxel
  costs two gathers). The bounce light's cones take the face on the side
  of the cone's origin and then treat it as a solid voxel facing that way;
  shading's lookup the face on the side of the point (out along its
  normal); reflections, the far field and the voxel view the face towards
  the eye (`face_slot`, `face_normal`, `seen_normal`): a room's thin wall
  gives the room its inner face's light, the street its sunlit outer
  face's. (With one word, found facing up and given only to cones coming
  down on it, a wall a coarse voxel thick was an occluder to the street
  beside it, and the shaded street's bounce light stepped where the levels
  changed.) Voxels whose faces faced nowhere (crowns added as points) are
  not thin. (A cut at side on for every voxel darkened open outdoor
  walls 2.7 times: their horizontal cones met the sunlit street black.) A
  solid voxel facing away with the cone's sample on its front side is one the
  cone has passed by, not met from behind: a coarse sample is wider than
  the gap above the surface the cone leaves (the ground under a cone going
  up from a wall's foot), so it fades to nothing a quarter voxel in front
  of its centre (`voxel_met`); as an occluder there it lit the foot of a
  big shaded wall about half as much as with no facing at all.
  Reflections take it whichever way they meet it
  (`voxel_seen`). Before this the
  inside of a shut box was lit by its sunlit roof and walls about two stops
  under open daylight, whatever their
  thickness (`tools/indoor_outdoor_probe.py`, 2026-12-24). What
  gets through comes from the sky (`ambient_light`: the physical sky's
  table, or the sky and ground colours by direction).
- `VoxelLight` picks the bricks on the CPU: a brick just put in a pool
  index is first cleared to "not lit" (what the index held was another
  brick's), then lit before anything else, as is a brick built again in
  place (it keeps its old light meanwhile); the rest are lit again in
  turn, round the pool, with a quarter of the budget always kept for the
  round (so it goes on while the camera flies and new bricks keep
  coming). So a moving sun or a change nearby reaches every brick within
  (bricks / budget) frames, about (4/3 x) that while new bricks keep
  coming (a few hundred frames for a full pool at the default). Turned off
  and on again (or after a debug view without it), the bricks put in the
  pool meanwhile are cleared (the voxel world numbers its placements);
  the rest keep their light until the round reaches them. If a frame's
  clears are lost (out of memory), the next frame clears them again.
- Shading looks the light up per pixel (`voxel_bounce`): on the finest
  level that holds the point, the 2 x 2 x 2 voxels around it (at the
  point itself, so a surface on a voxel boundary gets the same weight
  whichever way it faces), weighted by distance and by how far each faces
  the same way as the surface (a wall's other side and the
  floor under it do not count; nor, on a solid surface, a voxel turned past
  18 degrees with a filled one before it: where a wall meets a roof the
  voxels face between the two and see what is behind the other). Where
  those are not enough, a solid surface takes the same surface's voxels up
  to two away on each blend's first level, none with something standing
  between (`bounce_along`: a wall just under its
  ceiling; the coarser levels there hold the outside too, and drew a bright
  line along a room's edges), then the next levels up; over the last
  brick before a window's edge it blends with the next level up, so the
  windows moving show no seams. The light replaces the flat sky and ground
  colours for diffuse, and dims the sky in reflections as much as the sky
  is hidden (for surfaces too rough for traced reflections). With nothing lit around (a
  brick just built, things the voxel world does not hold) it falls back to
  the flat colours. A solid surface (no leaf, blade, strand or puff) whose
  levels' voxels do not face its way (the ground at a trunk's foot) takes
  what trust is missing from the lit voxels side on to it, each blend's
  first level's (those facing away stay out: not a wall's other side), and
  no brighter than the sky's light it takes the place of, so
  shaded ground there is not lit by the sky. Far voxels use their own light word.
- Lit views (and the voxel view, which then shows voxels with their own
  light) with `voxel_world` on; the debug view `lighting` is the lit view
  in plain white-grey, the light alone. (The voxel view without GI keeps
  its simple, brighter sun term.) `RenderStats` (and
  `last_frame.gi` over MCP) report bricks lit and cleared this frame and
  those new or rebuilt still waiting. Timed as "gi".
- Known limits: the light is only as fine as the voxels (0.25 m near the
  camera, doubling outwards), so small gaps and contact shadows are left
  to later small-scale occlusion; walls thinner than a voxel leak light;
  coarse voxels are fuller than what they hold, so cones far out see a
  little too much blocked; emissive surfaces do not light the voxels yet;
  light lags changes by up to a round of the pool.
- Characters are not in the voxel world (their pose changes every frame,
  which would keep it rebuilding); their bodies shade the light round them
  instead (characters plan C2a, `src/occluders.h`,
  `shaders/occluders.slang`): `FrameInput::occluders` are capsules (a
  segment and a radius, with a colour), of which 1024 in view are used:
  those within 150 m, a limb thicker than a quarter metre from as much
  farther as it is thicker (a giant's shade on the ground shows from
  kilometres), chosen by how near they look (distance over that size,
  so a crowd at her feet does not take her places) and listed nearest
  first by distance itself (a tile keeps the first 64 that touch it). A compute pass after contact shadows (timed
  "character occlusion", only with some in view; the capsules go up in
  view space) lists per 8 x 8 pixel tile those whose reach (a sphere round
  the capsule and 4 radii round it) touches the tile's box of points, in
  their order, so with more than 64 a tile keeps the nearest 64 (the same
  every frame), then per pixel takes each listed capsule as a sphere on its
  axis (nearest the point lifted along its normal by the axis's distance,
  so a leg over the ground shades it from above) and the share of the
  cosine-weighted sky it hides, cos x (r / d)^2, faded over the last
  quarter of the reach, at most 0.9 of it (a point inside a capsule, where
  body parts overlap at a joint or a sunk capsule reaches under the ground,
  is shaded less the deeper it is: (depth from the axis / r)^2). Shading multiplies the ambient diffuse light (and
  the reflections' occlusion) by what is let through and adds half the
  hidden share back in the capsules' colour, as light bounced off them.
  Nothing is kept between frames, so it follows the pose exactly.
  `RenderSettings::character_occlusion`, `RenderStats::occluders`. The
  texture (full size, rgba8) is made the first frame with occluders and
  freed after 600 frames without. The editor (C2b, `character_occluders` in
  `editor/src/hit_targets.h`) hands over every visible skinned entity's
  bone capsules (those bullets meet, posed as drawn, frozen ones in the
  rest pose; walkers and other bodiless characters too), placed where it
  is drawn (moved by physics, walking, swinging, or where it stands, as
  the scene frame draws it), for those within 150 m of the camera, in the
  colour it is drawn in (its base colour times its base colour map's
  average, by its alpha cutoff, once that is ready), each frame the
  setting is on.

- Characters in the bounce light (`gi_characters`, `src/voxel_bodies.h`,
  voxel_light.slang): the same capsules are handed to the bricks lit each
  frame, as lamps are. A brick takes at most 12: those standing between
  it and the sun first (small ones looked for 64 m towards it, capsules
  a metre thick or more however far), then those within 8 radii that
  cover most of its sky; a capsule thinner than a quarter of the brick's
  voxels does not count there, so far, coarse bricks only take giants.
  Small capsules are found through a 16 m grid, big ones are looked at by
  every brick. For each brick the GPU first finds whether each listed
  capsule is in the sun itself (one march from its end nearest the sun
  through the voxel world at its finest; a capsule at least twice as
  wide in the way, a giant's leg, shades it too), then each filled voxel:
  - loses its sun bit if a capsule crosses its ray to the sun, so the
    ground in a character's shadow bounces no sunlight, and cones and
    voxel reflections that meet it see it dark (the far field's own
    shadows do not read the bit: a giant's shadow on far ground is the
    shadow maps' and the far field's as before);
  - has its gathered light dimmed by the share of its hemisphere each
    capsule hides (the cosine times the solid angle of a ball on the
    capsule's axis nearest it), but only past the pixels' pass: that
    pass shades within 4 radii, exact every frame, fading over its last
    radius, so the voxel light's share comes in from 3 to 4 radii and
    goes out again from 6 to 8. Nothing is shaded twice, and the pixels'
    pass is as it was. Half of what is hidden comes back in the
    capsules' colour, as in that pass;
  - gains the sunlight the capsule sends on: its colour times the
    sunlight on a matt ball seen from the voxel's side (none from its
    dark side, none if it stands in shade), over the same share out to
    8 radii. Capsules one behind another (a body's parts) hide the same
    sky, so their light is scaled to count once.

  One march towards the capsule hiding most checks that no wall stands
  between: if one does, the voxel is neither shaded nor lit by them.

  Bricks with no capsule near cost nothing more. So that the light
  follows what moves, each body is held each frame against where it was
  last noted: one that moved more than a quarter metre from there (or
  a quarter of its radius, if more: a giant's breath is no change either),
  grew or shrank by a quarter, came or went gives a box round what it reaches and the nearer part of its
  shadow (8 m down-sun and 6 times its size; the far end of a long
  evening shadow is the round's), one box a cell, kept for 90
  frames after the last change (32 boxes at most; past that the oldest
  makes way: the smallest body's if smaller than the new one's, else
  the oldest of its own size, else, while larger bodies hold more than
  half the places, the oldest of theirs; boxes of the frame itself are
  not taken by their like, so a change may be left to the round). A
  cell is 32 m
  for a person and doubles until twice the body's length fits (128 m
  for a limb 50 m long with its ends), so a giant's limbs of a size
  share a few boxes and not one each (giant-scale characters, part 12).
  The light's planner looks through 4,096 pool indices a
  frame for bricks in a box (with voxels the bodies count on) not lit
  in the last 8 frames, and lights them after the new bricks and before
  the round, with up to a quarter of the budget (none of a budget under
  four; the round keeps at least half its share). Bricks with voxels
  from half the radius of a body whose box they are in (coarse for it:
  all of a person's) have a quarter of that to themselves and the finer
  ones the rest, either taking what the other leaves: a giant's box
  holds more fine bricks than the share lights, and the coarse ones are
  few and all she is shaded with from 32 to 64 radii off and more (by
  the level: 256 m for a limb 10 m thick). Nearer than that her changes
  are the finer bricks', three quarters of what they had; people's
  bricks in her box share the coarse quarter. Of a share of one brick
  the two take turns. The two queues are deques that allocate as boxes
  fill them (an older gap, now two of them). A limb over 512 m in radius
  has no level coarse for it. Not measured on a GPU: the split is by
  count. A walking character's
  shade and tint so follow within a handful of frames near it where the
  budget allows; a crowd spread over many bricks, or a giant whose
  boxes hold more bricks than that share lights, follows more slowly,
  down to the round's pace. The pixels' own shadows and contact shade
  are exact meanwhile. Bodies standing still, breathing, give no boxes.
  `RenderStats::gi_bodies` (`last_frame.gi.bodies`): capsules taken by
  the bricks lit this frame. The editor hands over characters within
  150 m, further for big ones (times their thickest capsule over
  0.25 m).

## Reflections

Glossy surfaces reflect along the mirror direction, traced every frame
from this frame's data alone (AGENTS.md rule 2: no history), so
reflections are as sharp moving as standing still.

- Voxel cones (`trace_reflection` in `voxel_gi.slang`, with `gi` on),
  in shading (`resolve.slang`): a cone through the lit voxel world along
  the mirror direction, as wide as the highlight (tan of the half angle
  from roughness squared, 0.03 to 0.577). Samples are at least a sixth of
  their distance wide and steps an eighth of it or more, so 48 samples
  reach a hundred metres and more. An empty brick is crossed in one
  step, and a cone rising past the top of every window's filled bricks
  stops there, so cones through open air (the water's, over the sea)
  take a handful of steps, not 48. What they meet shines with its light
  word (as GI's cones do); the rest of the cone takes the hemisphere
  colours, dimmed by GI where the sky is hidden (so no sky indoors). The
  surface's own voxels are left out (a plane half a voxel above it), and
  with them coarse voxels further out holding its plane. Full weight up to
  roughness 0.45, none past 0.6; rougher surfaces keep the dimmed
  hemisphere.
- Screen space (`reflect.slang`, `screen_space_reflections`): shading
  writes radiance before exposure (rgba16 float), and for glossy pixels
  the reflection's weight (Fresnel times the roughness fades, 10:10:10)
  with the normal and roughness (octahedral 13:13 and 6 bits, rg32 uint) and the reflected light it used
  (rgba16 float). A full-screen pass then marches each glossy pixel's
  mirror ray against the depth buffer (32 steps, closer together near the
  surface, out to 200 m, then 6 halvings; surfaces taken to be
  0.3 m + 2% of their distance thick); where it hits a lit surface, that
  pixel's radiance replaces the reflected light shading used. It fades out
  at the screen's edges, for rays coming back at the camera and from
  roughness 0.35 to 0.5 (0.25 to 0.4 without blurry reflections, below). It adds them to the
  light before exposure, into a target of its own (`post_draws` counts
  it), timed apart from shading as "screen reflections" (photoreal part
  4d); with screen reflections off, shading writes the light alone
  (`ps_direct`). Either way the post pass then exposes and tone maps.
- Blurry reflections (`glossy_reflections`, on by default): a rough
  surface reflects a cone, not a ray. Before the pass above, this frame's
  radiance is halved six times (bloom's 13-tap pass into bloom's own
  targets, which bloom fills again later, so no memory more: lit texels
  only, each level's alpha the share of it lit, so the background never
  bleeds in; without bloom's cap on the brightest, so a lamp's streak on
  wet ground keeps its light). Where a pixel's ray lands, its
  highlight's cone (as the voxel cone's: the tangent roughness squared,
  0.577 at most) is so many pixels across, from the ray's length and the
  distance of what it hit; the light is read from the two levels whose
  texels are about half that wide, mixed (a cone under a pixel and a
  half across reads the radiance itself, as before). The lit share
  takes the place of that much of the reflected light shading used; the
  rest keeps it. A ray that misses and ends on screen in the open (past
  a thing's outline, into the sky) reads the levels where it ended the
  same way, when its cone is over 3 pixels there, so a blurred
  reflection is soft on both sides of its outline. Rays of surfaces
  rougher than 0.3 take 16 steps and 4 halvings, not 32 and 6; and a
  pixel whose screen reflection would weigh under a fiftieth (rough
  plastic or stone seen face on) is not traced at all, blurry
  reflections on or off. It is this frame's light alone: nothing is
  blended over frames, so a blurred reflection is as steady moving as
  still. Known limits, as in any blur of the screen: what stands in
  front of the reflected thing near where the ray lands is mixed in;
  the blur is round (not stretched at grazing angles); past the last
  level (some 128 pixels) it grows no wider, which at roughness 0.4 and
  over is the usual case for long rays, so those reflect sharper than
  they should (the fade to the voxel cone from 0.35 hides part of it);
  the coarsest levels are read with plain filtering, so a small bright
  thing reflected by a rough metal can show as a soft square that
  shifts a little as it moves; and the outside of an outline is blurred
  by the ray's length to where it ended, wider than the inside's. Off:
  every screen reflection mirror sharp, to roughness 0.4.
  `RenderStats::glossy_reflections` (`last_frame.reflections.glossy`).
- Targets: 24 bytes a pixel (about 88 MB at 1440p).
- Mirrors (planar reflections; `src/mirror.h`, `Renderer::raster_mirror`
  and `shade_mirror`, `planar_reflections`): what the two above cannot give, a sharp image of
  what is behind the camera or off screen. The game hands the frame its
  flat reflecting rectangles (`FrameInput::reflectors`: an entity's
  `mirror`, `world::Mirror`); one a frame gets a view, the one facing the
  camera, in view and within `planar_reflection_distance` (60 m, fading
  out over the last fifth) that covers most of the screen (last frame's
  keeps the view until another covers a quarter more, so two alike do not
  swap as the camera moves; `choose_reflector` is apart from
  `mirror_view`, so a frame with two eyes can choose once and make each
  eye its own view). The frame's
  camera is mirrored in its plane: an ordinary camera (turned, not
  flipped: a half turn about the plane's normal after one about its own
  right), with the frame's field of view, so the frame's pixel (u, v)
  finds its reflection at (1 - u, v) of the mirror's image, triangles
  keep their winding and the frame's own pipelines draw it (none made at
  run time, rule 9). Positions stay relative to the frame's camera, so
  the mirrored view's constants carry its eye (the w of `Frame::ray_x`,
  `_y`, `_z`; `eye_of` in `common.slang`: LOD, growing, the view vector,
  fog's distance and the lamps' cluster depth go by it), and its depth is
  cut at the reflector's plane, 5 mm in front (nothing behind a
  mirror, nor the mirror itself, is in its image): clip z = w - s d, with
  d the metres in front of the plane, which falls along every ray as
  depth must. It is culled on the GPU into lists of its own
  (`m_mirror_cull`) by the planes through the mirrored eye and the
  reflector's edges and the reflector's plane, and no further than
  `planar_reflection_far` from its eye (250 m; 0: no limit; `far_cut` in
  `common.slang`: nothing hides anything from this culling, so without it
  a mirror would draw all the world in its cone). With a far limit, what
  its image shows under 3 pixels across is left out anywhere, and past
  the limit all but what is big: 32 m in radius or more by its mesh's own
  bounds (no sway's or growth's reach: the ground's tiles, never a tree),
  while 12 pixels across (`cull.slang`'s `k_far_kept_*`): a lake mirrors
  its far hills sharp, where the voxel cone gave coarse square blocks
  (seen on the owner's PC, December 2026). The cluster groups and
  textures it needs are asked of the streamer with the frame's own (one
  request list, `CullPush::request_counters`), so what only the mirror
  shows loads as fine as what the camera sees. It is drawn into a
  visibility buffer of its own (one sample a pixel,
  `planar_reflection_scale` of the frame's size times the supersampling,
  20 bytes a pixel: 41 MB at 1080p, 74 MB at 1440p and 166 MB at 4K at the
  default 1, and about 18 MB of culling lists; made at the first lit frame
  with the setting on, not when the first mirror comes into view: rule 9)
  and shaded by `ps_direct` with the frame's own extras less what goes by
  the frame's pixels; both passes are scissored to the reflector's box on
  screen. Its cost: the culling of all instances once more (the frame's
  culls them twice), then the drawing and shading of its share of the
  screen once more, of what its cone holds within its far limit, which
  may be more than the camera's own view holds; a mirror filling the
  screen about doubles the frame's raster and direct shading (lower
  `planar_reflection_scale` where that is too dear: 0.75 is hard to tell
  from 1 on rough glass, and no number here is measured on the mainstream
  card yet). Lamps are binned a second time for the mirrored view's cone
  (`m_mirror_bins`, `mirror_frustum`), and those only it shades join the
  frame's own in the plan of the lamp shadows, the nearest first, so a
  lamp behind the camera lights and shadows what the mirror shows. Then the frame's
  shading: a surface within 2 cm of the plane (none from 4 cm), facing as
  it does (within about 8 degrees), inside the rectangle and smooth (all of the image up to
  roughness 0.1, none from 0.2) takes the image as its reflection in the
  voxel cone's place, and the screen's reflections leave it alone; every
  surface of a multisampled pixel does, so things in front of a mirror
  keep clean edges. In the image: meshes with their materials (the GPU
foliage too, as grown for the frame's own frustum), the sun and
  its shadows (the pages the mirrored pixels ask for come a frame later,
  as any do), lamps, global illumination, the sky and fog. Not in it: the
  grass's shade (its blades there a little lighter than the frame's), hair
  strands, particles, dust, rain and snow, water, decals, the ground's
  layers (terrain shows its flat colour), the far field's voxels,
  volumetric clouds and the air over the view (their targets are the
  frame's), ambient occlusion, characters' occlusion, hair's shade,
  contact shadows, light spreading under skin, the image's own
  multisampling, and reflections (a mirror in a mirror shows the sky's
  light). Timed as "mirror";
  `RenderStats::planar_reflection` (`last_frame.planar_reflection`) says
  one was drawn, `planar_reflector` which. Known limits: one reflector a frame (a second mirror in
  view falls back on the two above); its culling lists do not grow when
  they overflow, as the frame's do (1M clusters: what overflows is not
  in the image); nothing hides the reflector or
  anything in its view from the culling (a mirror behind a wall is still
  drawn; the far limit alone bounds it); the image's depth is as fine as
  an ordinary view's with a near plane at about 0.6 of the camera's
  distance from the glass, so far things can flicker against each other
  in it (surfaces closer than about 6 cm at 1 km, seen from 1.7 m off;
  worse nearer the glass, and the far limit keeps most of it out); a
  moving mirror rebuilds its cell each frame.
- Water as a mirror (`planar_water`; `Reflector::water`): a lake's still
  surface (the rectangle round its shore at its level, from the editor's
  `WaterMeshes::reflectors`) and each sea's (a square under the camera
  the renderer makes itself, as wide as anything within the view's reach
  can be mirrored in) are reflectors like a mirror's, chosen with them:
  one view a frame, the one covering most of the screen. A water's
  rectangle says little of what shows of it, so it counts for no more of
  the screen than the water pass drew of such water a frame or two
  before (`Renderer::water_seen`: the pass counts one water pixel in 64,
  the seas' apart from the rest's, read back as the culling's counts
  are), and gets no view while none shows: inland, indoors or behind a
  hill a sea costs nothing, and a wall mirror keeps its view from a sea
  glimpsed through a window. A reflector the camera stands on covers the
  screen up to its far edge or horizon only (its outline is cut at the
  near plane, `measure` in `mirror.cpp`), and one partly off screen is
  culled by the mirrored camera's view through its box on the screen,
  not by the planes through its far edges (which, for a sea, would keep
  everything over the water all round). Water has its own distance
  (`planar_water_distance`, 150 m; for a sea, the camera's height over
  it), its own reach (`planar_water_far`, 500 m from the mirrored eye;
  past it, as past a mirror's, only what is big: see below) and its
  own reach for the GPU foliage grown for the frame
  (`planar_water_foliage`, 60 m; a mirror's image shows none: what it
  sees behind the camera was never grown)
  and its own, smaller targets (`planar_water_scale`, a half: waves blur
  the image; 5 bytes a frame's pixel more, 10 MB at 1080p, 18 MB at
  1440p, 41 MB at 4K, made with the setting and dropped with it; half
  the height also draws about one level of detail coarser). Shading
  leaves it alone (`planar_on` 2); the water pass (`water.slang`) looks
  the image up for a point 20 m down the wave's mirror direction,
  mirrored in the plane and projected by the frame's own camera (still
  water: its own pixel, flipped; a wave's lean moves it), kept inside
  what was drawn this frame (`planar_box`), for water on the plane (a
  lake within 0.1 m, none from 0.2 m, so a river beside it takes none of
  it; a sea within 1 m, none from 2 m: its swell rides about the plane)
  and no further from the mirrored eye than the view drew. The four
  texels round the place are weighed by hand, only those the mirrored
  view drew something in (its depth says): where all four hold
  something, in still unfaded water, that is the water's mirror and
  neither the screen's ray nor the voxel cone is traced for the pixel;
  where none does (its sky, or past its reach) the water's own sky, the
  screen's ray and the cone stand as before, so far hills still show;
  between, the image lies over them by its share. The cone need not
  look where the view saw nothing: along the still surface's mirror
  direction (a ray running on from the mirrored eye through the point)
  the four texels round it are looked up again, and the cone starts at
  0.9 of the reach the view had left past the point
  (`trace_reflection`'s `start`) times the empty texels' bilinear share
  squared, by how close the waves' mirror direction is to the still one
  (all within 4 degrees, inside the cone's own sample width; none from
  8) and by how much the point is on the plane, so no seam where any of
  them changes. Its first metres, a voxel or less a step through the water's
  own bricks, were most of a lake's water pass (4K valley, RTX 5090:
  3.6 ms, 1.7 of it the cone). Known limit: the cone no longer catches
  what the view left out within its reach (a mesh still streaming, a
  thing thinner than the image's texels). Not for rivers (their
  surfaces slope) nor from under water (the surface reflects on its
  upper side). Known limits: the image is that of still water at the
  reflector's level (high swell shifts it against the waves); one
  distance down the mirror direction for every wave (near things shift a
  little too much, far ones too little); the image has no ground
  textures (a shore's terrain shows its flat colour in it), nor the
  other things a mirror's image lacks; over open sea with nothing in
  reach the view is still culled and its sky shaded, for nothing (no
  count of what it drew is read back yet); a sea in view takes the box
  below the horizon whatever of it is water; the counts are a frame or
  two late, so water's image comes in two frames after the water does;
  not measured on any GPU, the mainstream card least of all: "mirror" in
  the timings is the number to watch on a coast.
- Known limits: reflections in mirrors show what shading gave the
  reflected point (a mirror in a mirror shows the voxel reflection, not a
  second sharp one); water's and glass's own screen reflections are
  mirror sharp; voxel reflections are only as fine as the voxels they
  meet (coarse further out, and they lose the foot of distant things
  standing on the reflecting plane), miss emissive light and leak through
  thin walls; far voxels (the far field) do not reflect.

## Profiler

The profiler (`editor/src/profiler.h`, Debug > Profiler, `get_profiler`,
`set_profiler`, `save_profile`; Unity's and Godot's profilers) keeps the last
600 frames whole in a ring made up front: each frame's main-thread phases
(the same `FramePhaseMs` the frame times keep: the loop's phases, the
renderer's CPU sections, the terrain's parts), its GPU passes (the device's
timestamps, which are of the newest finished frame, a frame or two before;
pass names interned once, at most 255, the rest counted as "other"), the main thread's
CPU time and the device's waits. A frame over the hitch line (1.5 times the
median and 2 ms over it, the median found again every 60 frames; or a line
set) is a hitch: it is kept apart with the 2 frames before it and the 2
after it (the GPU's numbers come a frame or two late, so the hitch's own GPU
work is in those), the newest 16, in room made up front (a hitch allocates
nothing), so a stutter can be looked at after it scrolled away. Paused, nothing is
added; the frame times the gates read are not touched. A frame's record
costs a few microseconds with 48 GPU passes (a pass's name is looked for
where it was the frame before first). The panel draws the frames as bars
split six ways (render recording, simulation, world, editor, GPU waits and
present, the rest), lines at 60 and 30 frames a second, hitches capped red;
a click shows a frame's phases and passes, longest first. `save_profile`
writes a Chrome trace: the phases laid end to end in their order inside each
frame (their times are measured, their order within the frame is the loop's
order, not measured), GPU passes on a track of their own.

## Frame budget (1440p, 60 fps, reference GPU, High preset)

Frame pacing counts as much as the average (AGENTS.md rule 9). Performance
gates check the 99th percentile frame and count hitches (frames half again
over the target frame time). They run in a visible window (a `--hidden` one
idles between frames); with `--background` after the editor's path the
window is drawn and timed as usual but never takes the keyboard's focus
(`SDL_WINDOW_NOT_FOCUSABLE`), and on Windows it opens under the other
windows and stays there when the gate sizes it, so a gate can run on
someone's machine beside their own work (it has no taskbar button there,
so it is left alone rather than minimised; the gates print when their
window is such a one, as Windows may give it less time than one in front). Where it stands:

- Not measured yet: skin relief ("skin relief" in the GPU's timings for
  its lists; its draw is part of "raster"). Free without a skinned skin
  look within a few metres of the camera at a person's size (hundreds of
  metres of a giant). Capped at `RendererDesc::relief_triangles` small
  triangles a frame (2^18), coarser alike past it. By estimate up to
  about 1 ms on the mainstream card with a giant's skin filling the
  screen (see Animation, "Skin relief"). To be timed there.

- Known edit cost (road meshes, roads piece 2): a road step changed works
  its road out again on the main thread in the frame the recipe changes
  (its spline and the tiles it lies over: about 5 ms for a 65 km road,
  1,024 points; 0.4 ms for a look alone, whatever the roads). The others
  keep theirs. It comes with a set_ground_recipe call, whose own ground
  work is far more; moved to a worker if it ever shows on its own. Each
  frame after: under 0.3 ms reading heights (`start_ms_per_frame`), two
  workers making meshes (about 3 ms a 64 m tile of a 12 m road, most of
  it build_clusters), nearest the camera first.
- Known cost (stomped roads, roads piece 3): a footprint or crater on a
  road rebuilds its cell whole once (it gained a scar and chunks; a forest
  cell's scatter is made again with it), not capped by a count a frame as
  fallen trees are. Scars laid again by later dents are made again in
  place. A crater's frame of 64 dents into a pile of scars: about 2 ms of
  settling on the main thread (release, before the fits were limited to
  the decals a dent reaches); a per-cell index is the next step if it
  shows.
- Known cost (worn roads, roads piece 5): a tile's wear is made on the
  main thread within 0.25 ms a frame, a piece of a path at a time (a tile
  of one road at full wear is a few dozen decals, about 16 us at -O2,
  each box fitted from 26 height reads; 64 paths over one tile, the most
  a recipe has, about 1.9 ms, spread over frames). A worn cell gaining or
  losing wear is rebuilt whole (its scatter's instances emitted again),
  at most 4 a frame; flying fast along a worn road rebuilds a cell or two
  a frame as tiles come within 320 m. A crater on a worn road makes the
  tiles it reaches again (0.2 ms for a 64-dent frame). Moving a path's
  point works out every surfaced path and its tiles again, here as in
  the road scars, the dense-foliage mask and the paint (about 5 ms each
  for a 65 km road): a shared cache of them, kept up by changed tiles,
  is the fix if long roads are edited live. Not measured yet: the GPU's
  share (each wear decal box is listed in the screen tiles it covers;
  at full wear a screen tile near the reach may list 20 to 50, and ruts
  and potholes seen close march as hole decals).
- Known wait (voxel bricks prepared on workers): once a frame
  `VoxelScene::update` takes the scene's lock whole to apply the frame's
  changes, and waits for the workers holding a share of it. Each share is
  one brick's finding and copying out, or one share of a brick over many
  (microseconds, capped at 2,048 instances found and 32,768 looked at
  for the first time; three waits over 0.3 ms in a flight at 90 m/s on
  the development machine), but a worker the system took off its core while it
  held one is waited for too. Not seen in the gates; if it shows as
  hitches on a machine with every core busy, the fix is fewer voxel
  workers there, not a longer hold.
- Not measured yet: hole decals (part of "resolve" in the GPU's timings).
  A pixel inside a hole stamp takes up to 20 shape lookups (a splat's are
  an atan2 and 3 sines each), and fewer the smaller the hole is on screen.
  The worst case is a large crater splat filling a 4K screen, estimated
  at 1.3 to 2 ms on an RTX 3060 for each overlapping hole; road wear
  (piece 5) keeps its potholes small and few per tile. To be timed on the
  reference GPU and the mainstream card with a screen-filling crater.
- Known edit costs (roads piece 7, a command, never while playing):
  `bake_path` places each along layer twice per cell of the stretch's
  corridor on the main thread (about a second for a few kilometres of
  road; bake a stretch at a time with `next` for long roads), and the
  frame a bake changes RoadWear bins every path's baked decals again (a
  few ms at tens of thousands). `keep_damage` with baked roads looks each
  baked thing up against the dents of its 32 m square.
- Not measured yet: a mirror's view ("mirror" in the GPU's timings). It
  culls every instance once more and draws and shades its share of the
  screen again within `planar_reflection_far`; a mirror filling the
  screen is the worst case for a mirror, and a coast is the everyday
  case for water (a sea or lake in view: the box below the horizon at
  half size, within `planar_water_far`). No gate times it yet. To be timed on the reference GPU and the
  mainstream card with a full-screen mirror before a default below 1 for
  `planar_reflection_scale` is ruled out.
- Not measured yet: characters in the bounce light (part of "gi" in the
  GPU's timings; the CPU's part in "gi plan" and the frame's light
  step). Bricks with no capsule listed cost what they did. A brick with
  some: one march a capsule, and per filled voxel a ray test and a few
  dozen operations a capsule (12 at most) and at most one march more.
  Dearest standing under a giant, where every brick lit lists capsules,
  and with bodies on the move, when up to a quarter of the budget goes
  to bricks near them instead of the round. On the CPU: the listing
  looks through the grid for the bricks lit that frame (256 by default;
  each capsule a metre thick or more is looked at by every one of
  them, and a brick by a packed crowd looks at each of its capsules:
  some 10 microseconds a brick by a thousand, by estimate), the
  tracking holds each capsule against its anchor, and the planner
  looks at 4,096 pool indices a frame while any box lasts. To
  be timed on the reference GPU and the mainstream card.
- Not measured yet: blurry reflections (part of "screen reflections" in
  the GPU's timings). Six compute passes over a third of the frame's
  pixels in all, 13 taps each (bloom's cost over again; the first level
  is most of it), then two filtered reads more a glossy pixel. Screen
  reflections now also trace surfaces of roughness 0.4 to 0.5, which in
  a scene of worn materials can be many more pixels than before, though
  at half the steps and not where the reflection would weigh under a
  fiftieth. By estimate, with most of the screen tracing, 1 to 2 ms on
  the mainstream card at 1080p to 1440p, and twice that for two eyes:
  that share is the number to watch, and `glossy_reflections` off gives
  the old cost back. A cheaper first level (16 reads a texel for 52) is
  the next step if the chain measures dear.
- Not measured yet: glass ("glass" in the GPU's timings). Free in
  frames with no glass instance's bounds in the view. With glass, one more pass of the glass
  clusters' visibility, and one full-screen pass that shades each glass
  pixel once more (as a surface is: sun shadow, lamps, reflection) with
  one to nine lookups of the frame behind; other pixels are a copy. A
  window filling the screen is the worst case: about the cost of
  shading the frame's surfaces again. To be timed on the reference GPU
  and the mainstream card.
- Not measured yet: the far field from where the scatter's budget ends
  (part of "shading" in the GPU's timings). In a forest too dense for
  the budget (`tools/forest_gate.py`: ten million trees) the far
  field begins about 350 m off, not at 2 km: its rays start on the
  4 m voxel level over most of the screen and its far shadows
  reach three times that distance only. The forest gate prints the
  GPU's time by pass; to be timed on the reference GPU and the
  mainstream card. The levers if it is over: a larger instance budget
  (more trees drawn, the far field farther off), or sparser scatter.
- Not measured yet: the main thread with the scatter's budget full
  (524,288 instances, as in `tools/forest_gate.py`). Each frame the
  renderer chooses what is drawn ("render/instances"), plans the
  shadows' pages ("render/shadow_plan") and writes the frame's tables
  ("render/tables"): by cell now (see "The renderer looks only at cells
  that changed"), about 35, 12 and 4 ms on the build machine's slow
  core with the camera low over the gate's forest (on the null device,
  whose "render/shading", "render/sky" and "tail" are its own clearing
  of targets, not a GPU's work). That is still about twice a 60 fps
  frame's 16.7 ms on that core, so the full budget is not yet a 60 fps
  budget there; whether a mainstream desktop CPU (faster per core) holds
  16.7 ms is not known; the forest gate prints a typical frame's CPU time by
  phase for it. What is left is the cells about the far field's
  distance, whose instances are each asked whether the voxel world
  holds them; the lever there is the scatter's budget.
- Not measured yet: the light in the air ("air light" in the GPU's
  timings): up to 921,600 froxels a frame (fewer: a ray stops at what
  its froxel shows), each a shadow lookup of four taps
  and its cluster's lamps (each lamp with a shadow four taps more). Its
  cost does not depend on the screen's size. Dearest in a street of many
  shadowed lamps in fog. To be timed on the reference GPU and the
  mainstream card; fewer slices or froxels is the lever if it is over
  0.5 ms there.
- Done: no shader compiles at run time (shaders are built ahead) and every
  pipeline is created at load (`Renderer::init`, the device's UI pipeline).
  The C# GC runs in background, sustained low latency mode, and the script
  host does not allocate per frame.
- Done in N2 part 1: resources created with initial data inside a frame
  (the streamer growing its usage table, meshes added with
  `Renderer::add_mesh` mid-frame) are staged and copied on the GPU before
  the frame, with no CPU wait; terminal
  cluster groups load within the streamer's per-frame budget like
  everything else (a mesh draws once all of its are in, a few frames after
  many are added at once); the GPU times its passes, so budgets can be
  checked against measurements (`get_engine_info`, the Engine panel).
- Done in photoreal part 4d: the light's extras are timed pass by pass,
  "gi", "ambient occlusion", "contact shadows" and "screen reflections";
  the voxel cones and GI's light looked up in shading stay inside
  "shading" (a pass of their own would read the G-buffer again), and the
  N2 gate (`tools/n2_gate.py`) times shading with and without
  reflections (their share: the cones and writing the screen
  reflections' inputs), then without any of the light's extras (GI's
  light, AO and contact shadows looked up there), and holds the sum under
  4 ms at three stops, printing each part. The N3 gate's weather cost
  adds the screen reflections wet ground brings.
- Known gaps: adding a skinned mesh of up to 512 joints finds which joints
  share triangles on the caller's thread, over every triangle of every
  level (some tens of milliseconds for a character of millions of
  triangles): at load, a hitch if a character is first added mid-game
  (to move to where its clusters are built). The 32 MiB per frame streaming budget is set by hand, not yet
  tuned from those GPU timings; what callers create in one frame is not
  budgeted by the device, so a big batch of meshes added mid-frame uploads
  all their metadata (clusters, groups, LOD tree) in that frame (the
  world's cell streaming spreads it, N3); the streamer's zero-filled usage
  table, when it grows, is uploaded outside the streaming budget (rare: on
  doubling, and small); the editor's mesh import runs between frames (its
  buffers no longer wait for the GPU once frames run, see Uploads; a
  texture made there still does), and
  it reads and clusters files on the main thread (editor only today; a
  streamed world imports every mesh it lists when it opens, so cells never
  import while streaming; moving imports onto jobs is still to come).
  The editor's material textures (photoreal part 3a-3c) cook on workers
  under a per-frame upload budget and go up from their tails (part 3b-2),
  finer levels streamed rows at a time; a texture whose sides stop
  halving into multiples of 4 has a larger tail (up to all of it), which
  goes up in the frame it is taken, staged through a buffer made that
  frame if larger than the device's 8 MiB per-frame staging. Cooks are
  capped at 4096 a side for cook memory. Textures are
  asked for when a cell is built, so a cell streamed in draws plain values
  until its textures are ready.
  World streaming (N3 part 3): unloading cells is one `Scene::remove_many`,
  a pass over the scene's entities (a few milliseconds at tens of
  thousands of entities, once every `unload_every` frames that unloads
  anything; entities should stay in the tens of thousands per loaded
  area, with scatter for the rest), and a
  cell joining or leaving relays out the instance list (see "World
  cells"). `save_world` and `open_world` are commands, not frames: they
  wait for reads in flight and read or write files on the main thread.
  Terrain (N3 part 4): `create_terrain` makes its heights between frames
  (spread over the terrain's workers; about half a second for 4096
  hilly tiles of 64 samples, the most a command may make), and a mesh
  that arrives for a cell with nothing else in it re-sorts the cell order
  (every frame of a first build). Terrain streaming (N3 part 4b): each
  tile set or freed costs about 6 to 20 us (64 to 128 samples) within
  the budgets above, and the two mesh workers build about 115 tiles of 64
  samples a second: on opening a world at the default radius the ground
  is all drawn after some 16 s, and flying faster than about 50 m/s at
  that radius outruns them (late full tiles, not stutter: the far ground
  draws until they are in). Far ground (N3 part 4c): about 800 level-1
  and 200 level-2 chunks at the default radii (4 KB of heights each),
  read on a worker and meshed on each level's two workers; what draws is
  worked out for changed chunks only (a level-2 chunk looks at its 64
  children, a level-1 chunk at its 64 cells: hash lookups).
  Physics (N4 part 1): at most four fixed steps a frame on physics' own
  workers (the main thread waits for them). A frame's sync looks at no
  more than 1024 entities, a body counting each of its parts (1024 cubes
  or 25 kit placements of 40 pieces, about a millisecond, made in one
  batch; an eighth kept for dynamic entities, which have a queue of their
  own, so an edit to one never waits behind a stream of fixed ones), and copies out no more than 16
  terrain tiles, whose height fields (0.2 to 0.8 ms each at 64 to 128
  samples) are made on a worker of their own (one thread, kept) and
  swapped in when ready, the old tile holding the ground meanwhile; the
  rest waits for the next frame, so opening a big world builds its bodies
  over a few seconds, not in one frame. A new dynamic entity's body waits
  until no fixed one is waiting and the ground round it is in, so nothing
  falls through. A new scene (new, load, open, and their undo) starts a
  fresh physics world (about 4 ms on the main thread, sized for 262,144
  bodies) and lets the old one's bodies and the follower's tables go on
  threads of their own (tens of milliseconds for 60,000 bodies, off the
  frame; at most two old worlds at once); with the follower's own
  clear-up and first scan that frame takes 10 to 20 ms in all for a
  50,000-entity scene on 4 cores (a scene swap: the renderer rebuilds
  everything that frame too), and the scene's entities are then looked
  at a share a frame. Every body
  that moved rebuilds its cell's instances that frame (as any edit does;
  cost grows with what else is in the cell). Kits are compared whole each
  frame (as the renderer does). `raycast` and `step_physics` finish
  whatever waits first (commands, not frames; `step_physics` of a minute
  runs 3600 steps, about half a second among 50,000 fixed bodies), and
  `get_physics` counts every body (a few milliseconds in a big world).

| GPU work | Budget |
| --- | --- |
| Geometry: culling, clusters, visibility buffer | 3.0 ms |
| Materials, decals, terrain | 3.0 ms |
| Shadows | 2.0 ms |
| GI and reflections | 3.5 ms |
| Weather, clouds, particles | 1.5 ms |
| Water, where it is seen (its pass, its share of shading and the voxel world; from the headroom) | 1.5 ms |
| Hair | 1.0 ms |
| Post and UI | 1.0 ms |
| Headroom for destruction spikes | 0.1 ms (1.6 ms where no water is seen) |
