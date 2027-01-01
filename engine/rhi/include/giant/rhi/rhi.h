// The thin graphics layer. Everything above it (render, editor) talks to the
// GPU only through these types, so a Vulkan backend can be added later.
//
// Model (N1):
// - Resources (buffers, textures, pipelines) are handles into the device.
//   Shaders reach buffers and textures bindlessly: every shader-visible
//   resource has a descriptor index (shader model 6.6 descriptor heaps), and
//   draws pass those indices in push constants. There is one global layout,
//   so pipelines need no per-shader binding setup.
// - Work is recorded into the frame's CommandList between begin_frame and
//   end_frame. Frames in flight live on the device: the CPU records frame N+1
//   while the GPU runs frame N, and destroying a resource is deferred until
//   the GPU is done with it.
// - One thread records at a time (for now). Resource states are tracked per
//   resource; barrier() moves a resource to the state the next use needs,
//   render passes move their targets themselves.
//
// See docs/architecture.md, "Graphics layer".
#pragma once

#include "giant/core/types.h"

#include <array>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace giant::rhi {

enum class Backend {
    null,  // no GPU: validates calls, for tests and headless tools
    d3d12, // Windows
};

const char* to_string(Backend backend);

// The best backend this build supports on this platform.
Backend default_backend();

struct DeviceDesc {
    Backend backend = default_backend();
    bool debug_layer = false;      // GPU validation; slower, for development
    bool software_adapter = false; // D3D12: use WARP (CPU) instead of a GPU
};

struct AdapterInfo {
    std::string name;
    bool software = false;
    u64 dedicated_video_memory = 0; // bytes
    u32 vendor_id = 0;              // PCI vendor (0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel); 0: not known
    bool mesh_shaders = false;
    bool shader_model_6_6 = false;
    // D3D12: the runtime came from the D3D12 folder next to the exe (the
    // pinned Agility SDK), not the older one built into Windows.
    bool agility_sdk_runtime = false;

    // The engine's minimum spec (DirectX 12 Ultimate class). Ray tracing is
    // deliberately not required.
    bool meets_minimum_spec() const { return mesh_shaders && shader_model_6_6; }
};

struct Color {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 1.0f;
};

// --- Handles -----------------------------------------------------------------

// An index into one of the device's resource pools, with a generation so a
// stale handle to a destroyed (and reused) slot is caught. Zero is "none".
template <typename Tag>
struct Handle {
    u32 index = 0;
    u32 generation = 0;

    constexpr bool valid() const { return generation != 0; }
    constexpr bool operator==(const Handle&) const = default;
};

using BufferHandle = Handle<struct BufferTag>;
using TextureHandle = Handle<struct TextureTag>;
using PipelineHandle = Handle<struct PipelineTag>;

// "No descriptor": what descriptor queries return for a resource without
// that kind of view. Shaders never see it for resources they are given.
constexpr u32 k_no_descriptor = 0xFFFF'FFFFu;

// Fixed samplers, by their index in the sampler heap (SamplerDescriptorHeap
// in shaders).
enum class Sampler : u32 {
    linear_clamp = 0,
    linear_wrap = 1,
    point_clamp = 2,
    anisotropic_wrap = 3, // 8x
};

// --- Resources ---------------------------------------------------------------

enum class Format {
    unknown,
    r8_unorm,      // one channel (a font's distances)
    rgba8_unorm,   // gamma-space colour as stored (UI)
    rgba8_srgb,    // colour in linear space, stored sRGB-encoded
    rgba16_float,  // HDR colour
    rgb10a2_unorm, // the HDR10 screen: 10-bit PQ (SMPTE ST 2084) encoded BT.2020 colour, 2-bit alpha
    rgba32_float,  // sums that outgrow 16-bit floats (render target, blendable)
    r32_float,
    r32_uint,
    rg32_uint,     // e.g. a visibility buffer: cluster and triangle ids
    depth32_float, // reverse-Z depth: 1 is near, 0 is infinitely far
    // Block compressed (4x4 texel blocks; sampled only, made with their
    // contents): material textures, cooked offline.
    bc1_unorm, // RGB (and 1-bit alpha), 8 bytes a block
    bc1_srgb,
    bc4_unorm, // one channel (roughness, height, a mask), 8 bytes a block
    bc5_unorm, // two channels (a normal map's x and y), 16 bytes a block
    bc7_unorm, // RGBA, high quality, 16 bytes a block
    bc7_srgb,
};

u32 bytes_per_pixel(Format format); // 0 for block-compressed formats
bool is_depth(Format format);
bool is_block_compressed(Format format);
u32 block_bytes(Format format); // bytes per 4x4 block (0 for other formats)
// Bytes of one mip level `width` x `height` texels (blocks rounded up), rows
// packed tight, and the bytes of one row of it (of blocks: 4 texel rows).
u64 level_bytes(Format format, u32 width, u32 height);
u64 level_row_bytes(Format format, u32 width);
u32 level_rows(Format format, u32 height); // texel rows, or rows of blocks
// A texture copied into a readback buffer (CommandList::copy_to_readback):
// its rows lie readback_row_pitch apart (D3D12's 256-byte pitch alignment),
// readback_bytes in all. Not for block-compressed formats.
constexpr u64 k_readback_row_alignment = 256;
u64 readback_row_pitch(Format format, u32 width);
u64 readback_bytes(Format format, u32 width, u32 height);

enum class Memory {
    gpu,      // fastest for the GPU; filled through uploads or by shaders
    upload,   // CPU writes (always mapped), GPU reads. The GPU may still be reading
              // it up to k_frames_in_flight frames later: for per-frame data use
              // CommandList::allocate, or keep one buffer per frame in flight.
    readback, // GPU writes (copies), CPU reads after a wait
};

// Bit flags; combine with |.
enum class BufferUsage : u32 {
    none = 0,
    shader_read = 1u << 0,  // ByteAddressBuffer in shaders
    shader_write = 1u << 1, // RWByteAddressBuffer in shaders
    index = 1u << 2,        // 32-bit index buffer
    indirect = 1u << 3,     // arguments for indirect draws and dispatches
};

enum class TextureUsage : u32 {
    none = 0,
    sampled = 1u << 0,       // Texture2D in shaders
    shader_write = 1u << 1,  // RWTexture2D in shaders
    render_target = 1u << 2, // colour attachment
    depth_target = 1u << 3,  // depth attachment
};

constexpr BufferUsage operator|(BufferUsage a, BufferUsage b) {
    return static_cast<BufferUsage>(static_cast<u32>(a) | static_cast<u32>(b));
}
constexpr bool has(BufferUsage set, BufferUsage flag) {
    return (static_cast<u32>(set) & static_cast<u32>(flag)) != 0;
}
constexpr TextureUsage operator|(TextureUsage a, TextureUsage b) {
    return static_cast<TextureUsage>(static_cast<u32>(a) | static_cast<u32>(b));
}
constexpr bool has(TextureUsage set, TextureUsage flag) {
    return (static_cast<u32>(set) & static_cast<u32>(flag)) != 0;
}

struct BufferDesc {
    u64 size = 0; // bytes, a multiple of 4
    BufferUsage usage = BufferUsage::shader_read;
    Memory memory = Memory::gpu;
    const char* name = "buffer"; // shows in GPU debuggers, errors and take_snapshot (from a fixed set: the device keeps a copy of each, 4096 at most)
};

struct TextureDesc {
    u32 width = 0;
    u32 height = 0;
    Format format = Format::rgba8_srgb;
    TextureUsage usage = TextureUsage::sampled;
    const char* name = "texture"; // as BufferDesc::name
    // Mip levels (1 to the full chain, each half the last, rounded down, at
    // least 1) and array layers (1 to 2048). Both above 1 only for sampled
    // textures; block-compressed ones are sampled only, their size a
    // multiple of 4.
    u32 mips = 1;
    u32 layers = 1;
    // Reads as a Texture2DArray (read_texture_array) whatever its layer
    // count, so a one-layer array keeps its shader-side type. More than one
    // layer needs it.
    bool array = false;
    // Samples a pixel: 1, or 4 or 8 for a multisampled target (a render or depth
    // target, sampled as well if shaders read it: as a Texture2DMS, each
    // sample on its own; one mip, one layer, never shader-written, made
    // without contents and not read back). Drawn into only by pipelines of
    // the same count, with targets of the same count beside it. A device
    // that cannot make one gives an invalid handle (logged).
    u32 samples = 1;
};

// The largest texture a device makes, all mips, layers and samples counted.
inline constexpr u64 k_max_texture_bytes = u64{4} << 30;

u32 full_mip_count(u32 width, u32 height);
// Bytes of a texture's contents: every layer, each with its mips from
// largest to smallest, each level packed as level_bytes. Meaningful for
// descriptions texture_desc_problem accepts.
u64 texture_bytes(const TextureDesc& desc);
// Where level `mip` of the first layer starts in those contents (mips:
// the first layer's size).
u64 level_offset(const TextureDesc& desc, u32 mip);
// Why the device would refuse the description, or nullptr when it is sound.
// Covers every shape rule, so bad loaded data is refused, never asserted.
const char* texture_desc_problem(const TextureDesc& desc);
// Why `contents_bytes` of initial contents would be refused for a sound
// description: neither empty nor texture_bytes. nullptr when they fit.
const char* texture_contents_problem(const TextureDesc& desc, u64 contents_bytes);
// Why Device::write_texture or copy_texture_levels would refuse these
// textures and ranges (the shape rules; the backends check the rest), or
// nullptr.
const char* write_texture_problem(const TextureDesc& desc, u32 mip, u32 first_row, u64 bytes);
const char* copy_levels_problem(const TextureDesc& dst, u32 dst_mip, const TextureDesc& src, u32 src_mip, u32 count);

// What a resource is used for next. barrier() switches between them.
enum class ResourceState {
    common,         // just created, or untracked (copies, uploads)
    shader_read,    // sampled or read in any shader stage
    shader_write,   // UAV; barrier() to shader_write again waits for earlier writes
    render_target,
    depth_write,
    depth_read,
    index_buffer,
    indirect_argument,
    copy_source,
    copy_dest,
    present, // swap chain buffers only
};

// --- Pipelines ---------------------------------------------------------------

// Compiled bytecode for this device's backend (DXIL for D3D12), as produced
// by the build (giant_shaders in cmake/GiantShaders.cmake). The null
// backend accepts anything, including empty code.
using ShaderCode = std::span<const u8>;

enum class CullMode { none, back, front };
enum class DepthMode {
    none,       // no depth test
    test_write, // nearer (greater, reverse-Z) wins and is written
    test_only,  // tested, not written (e.g. decals, transparents)
    write,      // not tested, always written (a pass that fills the depth itself)
    test_write_far, // farther (less, reverse-Z) wins and is written, over a depth cleared to 1 (the last surface in a pixel)
};
enum class BlendMode {
    opaque,
    alpha, // straight alpha: src * a + dst * (1 - a)
    // Weighted blended transparency's sums (McGuire and Bavoil 2013): the
    // first target adds (src + dst), the second keeps what shows through
    // (dst * (1 - src)).
    weighted_transparency,
    add, // src + dst on colour; the alpha kept as it was (dst)
};

constexpr u32 k_max_color_targets = 5;

// What feeds the rasterizer: a vertex shader (draw calls), or a mesh shader
// (dispatch_mesh; needs AdapterInfo::mesh_shaders).
enum class GeometryStage { vertex, mesh };

struct GraphicsPipelineDesc {
    GeometryStage geometry = GeometryStage::vertex;
    ShaderCode vertex; // for GeometryStage::vertex
    ShaderCode mesh;   // for GeometryStage::mesh
    ShaderCode pixel;
    std::array<Format, k_max_color_targets> color_formats{};
    u32 color_count = 1;
    Format depth_format = Format::unknown;
    DepthMode depth = DepthMode::none;
    CullMode cull = CullMode::back; // front faces wind counter-clockwise
    BlendMode blend = BlendMode::opaque;
    // Samples a pixel of its targets (TextureDesc::samples): 1, 4 or 8. With
    // more than 1 the pixel shader still runs once a pixel; each sample keeps what covers
    // it (and the shader may narrow that with SV_Coverage).
    u32 samples = 1;
    const char* name = "pipeline";
};

struct ComputePipelineDesc {
    ShaderCode compute;
    const char* name = "compute pipeline";
};

// One of a batch (Device::create_pipelines).
using PipelineDesc = std::variant<GraphicsPipelineDesc, ComputePipelineDesc>;

// How far a batch is, for a progress bar.
struct PipelineProgress {
    u32 done = 0;
    u32 total = 0;
    u32 threads = 0;       // it is made on
    float fraction = 0.0f; // 0 to 1, by how much code is made (with a guess for what is under way); never falls
    double seconds = 0.0;  // since it began
    bool stopping = false; // `progress` returned false: only what was under way is still waited for
};

struct PipelineBatchOptions {
    // Threads to make them on; 0: by the processor (all but one, 8 at the most).
    u32 threads = 0;
    // Called on the thread that asked: at once, then some sixty times a second, and when all are
    // done. It may draw frames with this device (a progress bar; nothing
    // that uses the batch's pipelines). Returning false stops the batch as soon as the ones
    // under way are done, which can take a driver many seconds.
    std::function<bool(const PipelineProgress&)> progress;
};

// Push constants: up to this many bytes per draw or dispatch, read in
// shaders from register b0 (see engine/rhi/shaders/giant/bindless.slang).
constexpr u32 k_max_push_constant_bytes = 128;

// --- 2D UI drawing (editor panels) ------------------------------------------
//
// Plain data, so the editor's UI library stays out of the graphics layer.
// Positions are in pixels from the top-left. UI colours and textures are
// gamma-space (as UI libraries and artists pick them) and are blended in
// gamma space, so they show exactly as chosen.

// A texture for UI drawing, as the UI library stores it; see ui_texture_id.
using TextureId = u64; // 0 = no texture

constexpr TextureId ui_texture_id(TextureHandle texture) {
    return (static_cast<u64>(texture.generation) << 32) | texture.index;
}
constexpr TextureHandle texture_from_ui_id(TextureId id) {
    return {static_cast<u32>(id & 0xFFFF'FFFFu), static_cast<u32>(id >> 32)};
}

struct UiVertex {
    float x, y; // pixels
    float u, v;
    u32 color; // RGBA8, red in the lowest byte
};

// How a UI command's texture is read.
enum class UiShade : u32 {
    plain = 0, // colour times the texture
    // The texture's red is a signed distance (0.5 on the edge, more
    // inside): text and shapes sharp at any size, the edge a pixel wide on
    // screen. `outline` (in distance units, 0 to 0.5) widens it outward in
    // `outline_color`.
    sdf = 1,
};

struct UiDrawCommand {
    u32 first_index = 0;   // into the list's indices
    u32 index_count = 0;   // a multiple of 3 (triangles)
    u32 vertex_offset = 0; // added to every index
    // Pixels outside this rectangle are not drawn.
    float clip_min_x = 0.0f, clip_min_y = 0.0f, clip_max_x = 0.0f, clip_max_y = 0.0f;
    TextureId texture = 0; // a live, sampled texture: rgba8_unorm (plain), r8_unorm (sdf)
    UiShade shade = UiShade::plain;
    float outline = 0.0f;  // sdf: how far out the outline reaches (distance units, 0 to 0.5)
    u32 outline_color = 0; // sdf: RGBA8, red in the lowest byte
};

struct UiDrawList {
    std::span<const UiVertex> vertices;
    std::span<const u32> indices;
    std::span<const UiDrawCommand> commands;
    // A colour-blind filter over all of it (a game's HUD and menus, as over
    // its picture): 0 none; bits 0-1 the kind (1 protanopia, 2 deuteranopia,
    // 3 tritanopia), bits 8-15 how much of it in 255ths (none of it: no
    // filter). Greys (and so most text) are left as they are. Other bits
    // are ignored.
    u32 colour_filter = 0;
};

struct UiFrame {
    std::span<const UiDrawList> lists; // drawn in order
    // Into an rgb10a2_unorm (HDR10) target: how bright the UI's white is,
    // nits (the game's paper white). Ignored for rgba8 targets.
    float paper_white_nits = 200.0f;
};

// --- Recording ---------------------------------------------------------------

enum class LoadOp { clear, load, discard };

struct ColorTarget {
    TextureHandle texture;
    LoadOp load = LoadOp::clear;
    Color clear{};
};

struct DepthTarget {
    TextureHandle texture; // none: no depth
    LoadOp load = LoadOp::clear;
    float clear_depth = 0.0f; // reverse-Z: 0 is the far plane
};

struct RenderPassDesc {
    std::array<ColorTarget, k_max_color_targets> colors{};
    u32 color_count = 1;
    DepthTarget depth{};
    // A pass with no targets (color_count 0, no depth) draws only for what
    // its shaders write (buffers): this is its size, pixels. Ignored when
    // there are targets (the pass takes their size).
    u32 width = 0;
    u32 height = 0;
};

// Per-frame scratch memory, written by the CPU and read by shaders during
// this frame only (instance lists, constants, UI vertices). Shaders read it
// as a ByteAddressBuffer through `descriptor`, starting at `offset`.
constexpr u32 k_transient_alignment = 256;              // every allocation starts here
constexpr u32 k_max_transient_allocation = 256u << 20; // bytes in one allocation
struct TransientMemory {
    BufferHandle buffer;
    u32 descriptor = k_no_descriptor;
    u32 offset = 0; // bytes, a multiple of k_transient_alignment
    u8* data = nullptr;
    u32 size = 0;
};

// Counts from the most recent frame (or offscreen submit); for tests, the
// editor's stats and budgets.
struct FrameStats {
    u32 draws = 0;        // draw calls (direct, indirect, mesh), including UI
    u32 dispatches = 0;
    u32 ui_draws = 0;     // UI draw commands submitted (empty clips skipped)
    u32 barriers = 0;
    u64 transient_bytes = 0;
    u64 upload_bytes = 0; // initial data of resources created inside the frame
    float wait_ms = 0.0f;    // begin_frame and end_frame waiting for the GPU to finish an earlier frame
    float release_ms = 0.0f; // and then freeing what the GPU was done with (on the CPU)
};

// Running totals since the device was made (take differences for a span of
// frames): resources created (buffers and textures), new memory of their
// own made for them or their heaps (d3d12: committed resources, heaps,
// staging chunks), and resources freed once the GPU was done with them.
// Making and freeing video memory is work the GPU's queue waits behind.
struct DeviceCounts {
    u64 created = 0;
    u64 allocations = 0;
    u64 released = 0;
    u64 heaps = 0; // d3d12: shared heaps for small buffers made (0: none, all committed)
    u64 frame_waits = 0; // d3d12: frames sent to the GPU only once the frame before was done there (all but the first)
};

// Live buffers or textures of one name (Device::live_resources). `bytes`:
// buffer sizes, or texture_bytes of the textures (the driver's alignment
// and padding not counted).
struct LiveResourceGroup {
    const char* name = ""; // the device's copy: good while it lives
    bool texture = false;
    u32 count = 0;
    u64 bytes = 0;
};

// The program's use of the GPU's own memory as the driver counts it (all of
// it: resources, heaps, the driver's own), and the budget Windows gives the
// program now. Zeros where unknown (the null device).
struct VideoMemory {
    u64 used = 0;
    u64 budget = 0;
};

// GPU time of one CommandList::begin_timing scope.
struct GpuTiming {
    std::string name;
    float ms = 0.0f;
};

// Timed scopes per frame; more are not timed (logged once).
constexpr u32 k_max_gpu_timings = 48;

class CommandList {
public:
    virtual ~CommandList() = default;

    // Moves a resource to `state` for its next use. Calling it with
    // shader_write when it already is shader_write waits for earlier writes
    // (a UAV barrier).
    virtual void barrier(BufferHandle buffer, ResourceState state) = 0;
    virtual void barrier(TextureHandle texture, ResourceState state) = 0;

    // Targets are moved to render_target / depth_write. Viewport and scissor
    // cover the first target. All targets must have the same size and the
    // same samples a pixel.
    virtual void begin_render_pass(const RenderPassDesc& desc) = 0;
    virtual void end_render_pass() = 0;

    virtual void set_pipeline(PipelineHandle pipeline) = 0;
    // Copied now; at most k_max_push_constant_bytes, a multiple of 4.
    virtual void set_push_constants(const void* data, u32 bytes) = 0;
    template <typename T>
    void push(const T& constants) {
        static_assert(sizeof(T) % 4 == 0 && sizeof(T) <= k_max_push_constant_bytes);
        set_push_constants(&constants, sizeof(T));
    }
    // Pixels outside this rectangle are not drawn, until the next pass.
    virtual void set_scissor(u32 x, u32 y, u32 width, u32 height) = 0;

    // Vertices are pulled in the shader (SV_VertexID); there are no vertex
    // buffers. SV_InstanceID starts at 0: pass a base in push constants.
    virtual void draw(u32 vertex_count, u32 instance_count = 1, u32 first_vertex = 0) = 0;
    virtual void set_index_buffer(BufferHandle buffer, u64 offset = 0) = 0; // u32 indices
    virtual void draw_indexed(u32 index_count, u32 instance_count = 1, u32 first_index = 0,
                              i32 vertex_offset = 0) = 0;
    virtual void dispatch(u32 groups_x, u32 groups_y = 1, u32 groups_z = 1) = 0;

    // Mesh shader pipelines: groups of the mesh shader, inside a render
    // pass. At most 65535 groups per dimension (and 2^22 in all).
    virtual void dispatch_mesh(u32 groups_x, u32 groups_y = 1, u32 groups_z = 1) = 0;

    // GPU-written arguments: `args` is a gpu buffer with BufferUsage::indirect,
    // barriered to indirect_argument; `offset` is a multiple of 4.
    //   draw_indirect:          4 u32: vertex count, instance count, first vertex, first instance
    //   dispatch_indirect:      3 u32: groups x, y, z
    //   dispatch_mesh_indirect: 3 u32: groups x, y, z
    // first instance does not offset SV_InstanceID (pass a base yourself).
    virtual void draw_indirect(BufferHandle args, u64 offset = 0) = 0;
    virtual void dispatch_indirect(BufferHandle args, u64 offset = 0) = 0;
    virtual void dispatch_mesh_indirect(BufferHandle args, u64 offset = 0) = 0;

    virtual void copy_buffer(BufferHandle dst, u64 dst_offset, BufferHandle src, u64 src_offset,
                             u64 bytes) = 0;
    // The first layer's largest level of `src` (not block-compressed, one
    // sample a pixel) copied into `dst`, a readback buffer of at least
    // readback_bytes, from its start, rows readback_row_pitch apart. `src`
    // is back in the state it was in after the copy (moved to copy_source
    // and back by the list). Outside a render pass. `dst` holds it once
    // Device::frames_finished() reaches this frame (frames_completed() + 1
    // while it records): nothing waits for it; read it after
    // Device::invalidate_readback. False (logged, nothing recorded): a dead
    // handle, a buffer too small or not a readback one, a block-compressed
    // or multisampled texture. TextureReadbacks keeps a ring of such buffers.
    virtual bool copy_to_readback(BufferHandle dst, TextureHandle src) = 0;

    // Scratch memory for this frame; see TransientMemory. 1 byte to
    // k_max_transient_allocation. Fails (data null, logged) only when GPU
    // memory or descriptors run out.
    virtual TransientMemory allocate(u32 bytes) = 0;
    TransientMemory upload(std::span<const u8> bytes);
    template <typename T>
    TransientMemory upload_array(std::span<const T> items) {
        return upload({reinterpret_cast<const u8*>(items.data()), items.size_bytes()});
    }

    // Draws UI over `target` (an rgba8 render target; the swap chain's is
    // fine). Uses its own pass: call it outside begin/end_render_pass.
    virtual void draw_ui(TextureHandle target, const UiFrame& ui) = 0;

    // Times the GPU work recorded until the matching end_timing, under
    // `name` (copied). Scopes may nest; each is reported on its own, in the
    // order begun, by Device::gpu_timings a frame or two later. At most
    // k_max_gpu_timings per frame; the rest are not timed. Every scope ends
    // before end_frame.
    virtual void begin_timing(const char* name) = 0;
    virtual void end_timing() = 0;
};

struct SwapChainDesc {
    void* native_window = nullptr; // HWND on Windows; ignored by the null backend
    u32 width = 0;
    u32 height = 0;
    u32 buffer_count = 3; // 2 or 3
    bool vsync = true;
    // HDR output where the screen the window is on is in HDR mode
    // (Windows' "Use HDR"): back buffers are then rgb10a2_unorm HDR10.
    // Elsewhere, or when the screen cannot, rgba8_srgb as without.
    bool hdr = false;
};

// What the screen the swap chain is on can show (SwapChain::display).
struct DisplayInfo {
    bool hdr_capable = false; // in HDR mode and able to take HDR10
    float peak_nits = 0.0f;   // its brightest (EDID); 0: not known
    float full_frame_nits = 0.0f; // the brightest it holds over the whole screen; 0: not known
};

// Destroy every swap chain before the device that created it.
class SwapChain {
public:
    virtual ~SwapChain() = default;
    virtual u32 width() const = 0;
    virtual u32 height() const = 0;
    // The back buffer to draw into this frame (an rgba8_srgb render target,
    // or rgb10a2_unorm while hdr()); valid between begin_frame and end_frame.
    virtual TextureHandle current_texture() const = 0;
    // Waits for the GPU and resizes the back buffers. A zero size (minimised
    // window) is ignored. Not inside a frame.
    virtual void resize(u32 width, u32 height) = 0;
    // HDR output: asked for (SwapChainDesc::hdr, set_hdr), and on now (the
    // screen can show it and the back buffers are HDR10).
    virtual bool hdr_requested() const { return false; }
    virtual bool hdr() const { return false; }
    // Asks for HDR output or not. When that changes what the back buffers
    // are, waits for the GPU and makes them again (as resize). Not inside
    // a frame. Cheap when nothing changes.
    virtual void set_hdr(bool /*on*/) {}
    // Looks again at the screen the window is on (it may have moved, or
    // HDR been switched on or off in Windows) and switches the back
    // buffers to suit: call it now and then (once a second), outside a
    // frame. True when they changed.
    virtual bool refresh_display() { return false; }
    virtual DisplayInfo display() const { return {}; }
};

class Device {
public:
    virtual ~Device() = default;

    virtual Backend backend() const = 0;
    virtual const AdapterInfo& adapter() const = 0;

    // Frames in flight: how many frames the CPU may record ahead of the GPU.
    static constexpr u32 k_frames_in_flight = 2;

    // --- Resources. Creation logs why it failed and returns an invalid
    // handle. Destroying is deferred until the GPU no longer uses the
    // resource, so it is safe at any time, even mid-frame.
    virtual std::unique_ptr<SwapChain> create_swap_chain(const SwapChainDesc& desc) = 0;
    // `initial` (optional) fills the start of the buffer. Outside a frame,
    // before any frame has run (load time), the copy is waited for; between
    // frames a device may leave it to the next frame (D3D12 does, up to a
    // limit, so an update before begin_frame does not wait for the GPU):
    // the buffer is ready for anything that frame records, and for a
    // read-back before it. Inside a frame (streaming) nothing
    // waits: the data is staged in per-frame memory and copied on the GPU
    // before the frame's work, so the buffer is ready for anything the frame
    // records. Uploads inside a frame are counted in FrameStats::upload_bytes;
    // the caller keeps them within its per-frame budget.
    virtual BufferHandle create_buffer(const BufferDesc& desc, std::span<const u8> initial = {}) = 0;
    // `initial` (optional): texture_bytes(desc), layer after layer, each
    // mip after mip from the largest, rows top to bottom (of blocks, for
    // block-compressed formats). Copied like create_buffer's (waited for only
    // outside a frame), all of it at once. Without it a texture's contents
    // are undefined until written (write_texture, copy_texture_levels, or
    // drawn into).
    // A description texture_desc_problem refuses, or contents
    // texture_contents_problem refuses, give an invalid handle (logged).
    virtual TextureHandle create_texture(const TextureDesc& desc,
                                         std::span<const u8> initial = {}) = 0;
    // Streaming a sampled texture's levels, inside a frame only: recorded
    // with the frame's uploads, so they land before anything the frame
    // records (like create_texture's initial data), and nothing waits.
    // Both take a sampled-only, single-layer, non-array texture in its
    // common state that no command list has moved this frame (the uploads
    // run before the frame's list). False (logged) for anything else,
    // outside a frame, or out of range.
    //
    // write_texture: `rows` texel rows (rows of 4x4 blocks when block
    // compressed) of level `mip`, from row `first_row`, packed as
    // level_row_bytes each; counted in FrameStats::upload_bytes. A level
    // can be written in pieces over frames.
    virtual bool write_texture(TextureHandle texture, u32 mip, u32 first_row, std::span<const u8> rows) = 0;
    // copy_texture_levels: `count` whole levels of `src` from `src_mip` into
    // `dst` from `dst_mip`, on the GPU. Each pair must have the same format
    // and size (a texture's smaller levels into a texture made at one of
    // them, or back).
    virtual bool copy_texture_levels(TextureHandle dst, u32 dst_mip, TextureHandle src, u32 src_mip, u32 count) = 0;
    virtual PipelineHandle create_pipeline(const GraphicsPipelineDesc& desc) = 0;
    virtual PipelineHandle create_pipeline(const ComputePipelineDesc& desc) = 0;
    // Many at once, in the order given: each as create_pipeline makes it, but D3D12 has the graphics
    // driver compile them side by side on several threads (one by one the renderer's took a fast PC
    // over two minutes the first time; the driver keeps them for the next start). One that fails is
    // logged and gives an invalid handle, as does one never begun (`progress` stopped it). The
    // shader code and names the descriptions point at must last until it returns. Not inside a frame.
    virtual std::vector<PipelineHandle> create_pipelines(std::span<const PipelineDesc> descs,
                                                         const PipelineBatchOptions& options = {});
    virtual void destroy(BufferHandle buffer) = 0;
    virtual void destroy(TextureHandle texture) = 0;
    virtual void destroy(PipelineHandle pipeline) = 0;

    // Descriptor indices for shaders (k_no_descriptor if the resource has no
    // such view: e.g. read for a buffer without shader_read usage).
    virtual u32 read_descriptor(BufferHandle buffer) const = 0;
    virtual u32 write_descriptor(BufferHandle buffer) const = 0;
    virtual u32 read_descriptor(TextureHandle texture) const = 0;
    virtual u32 write_descriptor(TextureHandle texture) const = 0;

    virtual const BufferDesc* describe(BufferHandle buffer) const = 0;   // null if dead
    virtual const TextureDesc* describe(TextureHandle texture) const = 0; // null if dead
    // CPU pointer of an upload or readback buffer (always mapped).
    virtual u8* mapped(BufferHandle buffer) = 0;
    // Before the CPU reads the first `bytes` of a readback buffer the GPU
    // wrote (its frame finished): makes those writes visible to the CPU
    // (d3d12: a Map with that read range, then Unmap; the buffer stays
    // mapped). False: it could not be (the device lost). Null: nothing.
    virtual bool invalidate_readback(BufferHandle buffer, u64 bytes) = 0;

    // --- Frames. begin_frame returns null when the frame must be skipped
    // (device lost, or the swap chain could not be resized); do not call
    // end_frame then. `swap_chain` may be null for offscreen work (tests,
    // screenshots); end_frame then submits without presenting.
    virtual CommandList* begin_frame(SwapChain* swap_chain) = 0;
    virtual void end_frame() = 0;
    virtual const FrameStats& last_frame_stats() const = 0;
    virtual DeviceCounts counts() const { return {}; } // (the null device keeps none)
    // The buffers and textures alive now (made, not yet destroyed; the back
    // buffers too), one group per name and kind, and the pipelines. For
    // finding what keeps growing (take_snapshot); walks every resource, so
    // not for every frame.
    virtual std::vector<LiveResourceGroup> live_resources() const = 0;
    virtual usize live_pipelines() const = 0;
    virtual VideoMemory video_memory() const { return {}; }

    // GPU times of the newest frame the GPU has finished (usually two
    // frames back; never waited for): each begin_timing scope in the order
    // begun, and the whole frame's GPU time (its uploads, gpu_upload_ms,
    // included; not the GPU's idle time between the two). Empty and
    // 0 until a timed frame finished. The null backend reports the scopes of
    // the last frame ended, at 0 ms.
    virtual std::span<const GpuTiming> gpu_timings() const = 0;
    virtual float gpu_frame_ms() const = 0;
    virtual float gpu_upload_ms() const = 0;

    // Waits for the GPU, then returns the pixels of the first layer's largest
    // level (width * height * bytes_per_pixel, rows top to bottom), or empty
    // on failure and for block-compressed and multisampled textures. For tests and
    // screenshots; not inside a frame. Frames read one after another without
    // the wait: TextureReadbacks.
    std::vector<u8> read_texture(TextureHandle texture) {
        std::vector<u8> pixels;
        (void)read_texture_into(texture, pixels);
        return pixels;
    }
    // The same into `pixels`, its storage kept (resized: no allocation when it
    // holds enough already, as for frames read one after another). False (and
    // `pixels` empty): none.
    bool read_texture(TextureHandle texture, std::vector<u8>& pixels) { return read_texture_into(texture, pixels); }
    virtual bool read_texture_into(TextureHandle texture, std::vector<u8>& pixels) = 0;
    virtual std::vector<u8> read_buffer(BufferHandle buffer) = 0;

    // Blocks until the GPU has finished all submitted work, and frees
    // destroyed resources.
    virtual void wait_idle() = 0;

    // Frames ended since the device was created (presented or not).
    virtual u64 frames_completed() const = 0;
    // Frames the GPU has finished (each frame's fence passed), at most
    // frames_completed(); frames are numbered as frames_completed counts
    // them (the first ended is 1). Never waits: a look at the fence.
    virtual u64 frames_finished() = 0;
    // Waits until the GPU has finished frame `frame` (one ended already).
    // False: it was never ended (0 included), or the device is lost. For
    // the end or the cancel of work read back frames later; a game frame
    // never waits. Not inside a frame.
    virtual bool wait_for_frame(u64 frame) = 0;
    // Test hook, the null backend only (elsewhere nothing): the next `polls`
    // calls of frames_finished see the GPU stuck where it is now, as a GPU
    // frames behind would be (wait_for_frame ends it).
    virtual void hold_gpu_for_polls(u32 polls) { (void)polls; }

    // True once the GPU was removed or reset (driver crash, update, TDR).
    // The device cannot recover; the caller must recreate it.
    virtual bool device_lost() const = 0;

    // Errors reported by the GPU validation layer since the device was
    // created. New ones are logged on each call. Always 0 when the debug
    // layer is off or unavailable.
    virtual u32 validation_errors() const = 0;
    // Whether the validation layer is really running.
    virtual bool validation_enabled() const = 0;
};

// A texture read back without the CPU waiting for the GPU (a video
// export's frames): a ring of readback buffers, each copied into in one
// frame (begin, recorded in the frame's command list) and read on a later
// one once the GPU finished that frame (try_finish, which never waits).
// The buffers are made by create, when the work starts (never on a frame's
// first use), and given back by release; the device defers that until the
// GPU is done with them, so release is safe with copies still in flight.
// One thread (the one recording frames).
class TextureReadbacks {
public:
    static constexpr u32 k_most_slots = 8;
    enum class Status : u8 { ready, pending, failed };

    TextureReadbacks() = default;
    ~TextureReadbacks() { release(); }
    TextureReadbacks(const TextureReadbacks&) = delete;
    TextureReadbacks& operator=(const TextureReadbacks&) = delete;

    // `slots` (1 to k_most_slots) buffers for textures of `width` x
    // `height` `format` (not block-compressed). Any made before are
    // released first. False (none kept): they could not be made.
    bool create(Device& device, Format format, u32 width, u32 height, u32 slots);
    // The buffers given back; the copies in flight are dropped.
    void release();

    // Inside a frame: `texture` (as create was told) copied into a free
    // slot. Its ticket (1, 2, ... in the order begun), or 0, nothing
    // recorded: every slot is in flight (or none made, the texture is not
    // that shape or multisampled, or the copy could not be recorded).
    u64 begin(CommandList& list, TextureHandle texture);
    // Ticket `ticket`'s pixels (width x height x bytes a pixel, rows top
    // down, packed) into `out` (its storage kept), its slot freed, once
    // the GPU finished its frame: ready. pending: not yet (`out` left).
    // failed: no such ticket in flight, or the device lost (its slot freed).
    // Never waits.
    Status try_finish(u64 ticket, std::vector<u8>& out);
    // The same, waiting for the GPU first (the end of the work, never in a
    // game frame). Not inside a frame.
    Status finish(u64 ticket, std::vector<u8>& out);

    u64 oldest() const; // the oldest ticket in flight, 0: none
    u32 in_flight() const;
    u32 slots() const { return m_slot_count; }
    // The buffers' bytes (each slot readback_bytes).
    u64 bytes() const { return u64{m_slot_count} * m_slot_bytes; }

private:
    struct Slot {
        BufferHandle buffer;
        u64 ticket = 0; // 0: free
        u64 frame = 0;  // the frame its copy was recorded in
    };
    Status take(Slot& slot, std::vector<u8>& out);
    Slot* find(u64 ticket);

    Device* m_device = nullptr;
    std::array<Slot, k_most_slots> m_slots{};
    u32 m_slot_count = 0;
    Format m_format = Format::unknown;
    u32 m_width = 0, m_height = 0;
    u64 m_slot_bytes = 0;
    u64 m_next_ticket = 1;
};

// Returns null (and logs why) if the backend is unavailable or fails.
std::unique_ptr<Device> create_device(const DeviceDesc& desc);

// Clears a small texture on the GPU and reads it back: proves the device
// really renders. Used by tests and the editor's startup check. Not inside
// a frame. Returns the colour read, or a negative colour on failure.
Color clear_and_read_back(Device& device, const Color& color);

// Draws `ui` over an offscreen rgba8_unorm image cleared to `color` and
// returns its pixels (width * height * 4), or empty on failure. `color` is
// stored as given (gamma space, like the UI). Not inside a frame.
std::vector<u8> render_ui_offscreen(Device& device, const UiFrame& ui, u32 width, u32 height,
                                    const Color& color);

} // namespace giant::rhi
