# Third-party libraries

Only permissive licences (MIT, BSD, zlib, Apache 2, Boost). Every library is
pinned to an exact version and listed here before it is used.

| Library | Version | Licence | Used by | Added in |
| --- | --- | --- | --- | --- |
| [SDL3](https://github.com/libsdl-org/SDL) | 3.2.24 (`a8589a8`) | zlib | platform (windows, input) | N0 part 2 |
| [nlohmann/json](https://github.com/nlohmann/json) | 3.12.0 (`55f9368`) | MIT | ai (commands, MCP server), editor through ai | N0 part 3 |
| [Dear ImGui](https://github.com/ocornut/imgui) (docking) | 1.92.9b (`b48d1af`) | MIT | editor (panels) | N0 part 3 |
| [ImGuizmo](https://github.com/CedricGuillemet/ImGuizmo) (`ImGuizmo.cpp` only) | `5b473bc` (2026-11-24) | MIT | editor (move, turn and size handles in the viewport) | Editor UI piece 2 |
| [meshoptimizer](https://github.com/zeux/meshoptimizer) (with `demo/clusterlod.h`) | 1.3 (`9e1f07b`) | MIT | geometry (clusters, simplification, cluster LOD) | N1 part 2 |
| [cgltf](https://github.com/jkuhlmann/cgltf) | 1.15 (`360db1a`) | MIT | geometry (glTF 2.0 import) | N1 part 2 |
| [ufbx](https://github.com/ufbx/ufbx) | 0.21.2 (`6ecd617`) | MIT or public domain | geometry (FBX import) | Character Creator import |
| [SMAA](https://github.com/iryoku/smaa) area and search textures | `71c806a` | MIT | render (edge anti-aliasing; the shader is our own port) | N1 part 6 |
| [three.js](https://github.com/mrdoob/three.js) `RectAreaLightTexturesLib.js` (the LTC fits of [selfshadow/ltc_code](https://github.com/selfshadow/ltc_code)) | r187 (`7e89746`, SHA-256 pinned) | MIT | render (rect lights' LTC table; the shading is our own) | looks part 3 |
| [Slang](https://github.com/shader-slang/slang) compiler | 2026.19 (release binaries, SHA-256 pinned) | Apache 2.0 with LLVM exception | build time: compiles shaders | N1 part 1 |
| [Jolt Physics](https://github.com/jrouwe/JoltPhysics) | 5.6.0 (`e77f175`) | MIT | sim (rigid bodies, collision, raycasts; double precision) | N4 part 1 |
| [DXC](https://github.com/microsoft/DirectXShaderCompiler) | 1.9.2609.5 (NuGet, SHA-256 pinned) | University of Illinois/NCSA (BSD-style) | build time: Slang's DXIL back end, Windows | N1 part 1 |
| [stb_image](https://github.com/nothings/stb) | 2.30 (`f58f558`, SHA-256 pinned) | public domain or MIT | texture (decodes PNG, JPEG, TGA, BMP for the cooker; Radiance HDR and the inflate tinyexr uses) | photoreal part 3a-3 |
| [libwebp](https://github.com/webmproject/libwebp) (decoder sources only: `src/dec`, `src/utils`, `src/dsp` without the encoder's files) | 1.6.0 (`4fa2191`) | BSD 3-clause (with Google's patent grant, PATENTS) | texture (decodes WebP for the cooker: glTF `EXT_texture_webp`, .webp files) | importer part 3 |
| [tinyexr](https://github.com/syoyo/tinyexr) | 1.0.12 (tag, SHA-256 pinned) | BSD 3-clause (with OpenEXR's BSD-licensed PIZ code) | texture (reads OpenEXR for the asset browser's pictures; inflate by stb_image, no miniz; writes nothing) | editor redesign piece 5 |
| [bc7enc_rdo](https://github.com/richgel999/bc7enc_rdo) (rgbcx, bc7enc, bc7decomp only) | `b943862` (SHA-256 pinned) | MIT or public domain | texture (BC1, BC4, BC5, BC7 block encoding; decoding in tests) | photoreal part 3a-3 |
| [zstd](https://github.com/facebook/zstd) (library sources only, no assembly) | 1.5.7 (`f8745da`) | BSD (dual BSD or GPLv2; used under BSD) | texture (.gtex levels compressed on disk) | smaller texture files |
| [Roboto](https://github.com/googlefonts/roboto) Regular and Medium (the editor's text) | 2.138 (`ab4876f`, SHA-256 pinned) | Apache 2.0 | editor only (never shipped in a game) | editor redesign piece 1 |
| [Lucide](https://github.com/lucide-icons/lucide) icon font (`lucide-static`) | 1.96.0 (npm archive, SHA-256 pinned) | ISC (the OpenBSD licence, equivalent to two-clause BSD), and MIT for the icons it took from Feather | editor only (icons for buttons, tabs and lists) | editor redesign piece 1 |

Their licence texts are copied to `licenses/` beside the editor and packaged with it.

The editor's chat with Claude (`scripts/Giant.Chat`, C#; the editor only,
never part of a game) takes these from NuGet, pinned by exact version and
by the content hashes in `packages.lock.json`. Their licence texts go
with them (`managed/chat/licenses`):

| Library | Version | Licence | Used by | Added in |
| --- | --- | --- | --- | --- |
| [Anthropic](https://github.com/anthropics/anthropic-sdk-csharp) (the official C# SDK for the Claude API) | 13.10.0 (NuGet) | Apache 2.0 | the editor's chat (requests to Claude's service) | LW6b part 1 |
| [Microsoft.Extensions.AI.Abstractions](https://github.com/dotnet/extensions) | 10.5.1 (NuGet; the Anthropic SDK depends on it) | MIT | loaded with the SDK, not used directly | LW6b part 1 |

Platform runtimes (Microsoft redistributables, not open source; shipped next
to the executables like a system component, never compiled into engine code):

| Runtime | Version | Licence | Used by | Added in |
| --- | --- | --- | --- | --- |
| [DirectX 12 Agility SDK](https://devblogs.microsoft.com/directx/directx12agility/) | 1.620.1 (NuGet, SHA-256 pinned) | Microsoft redistributable | rhi: D3D12 runtime and headers | N1 part 1 |
| [WARP](https://www.nuget.org/packages/Microsoft.Direct3D.WARP) | 1.0.22 (NuGet, SHA-256 pinned) | Microsoft redistributable | tests and `--software` only | N1 part 1 |

Planned, from the plan's reuse table: D3D12 Memory
Allocator (MIT), Tracy (BSD), miniaudio (MIT-0),
Steam Audio (Apache 2), Recast and Detour (zlib), .NET 10 runtime (MIT),
ufbx (MIT), DirectStorage (Microsoft redistributable).

METIS from the plan is not needed: meshoptimizer's `meshopt_partitionClusters`
groups clusters for the LOD hierarchy.
