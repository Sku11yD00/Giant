// Direct3D 12 backend (Agility SDK runtime, shader model 6.6).
//
// Layout: one global root signature (128 bytes of root constants at b0, and
// direct indexing into one shader-visible CBV/SRV/UAV heap and one sampler
// heap), so every pipeline shares it and draws only push indices.
// Small buffers made with all their contents are placed in shared heaps
// (heap_ranges.h); everything else is a committed allocation.
#include "../backends.h"
#include "../heap_ranges.h"
#include "../labels.h"
#include "../pool.h"
#include "../spare.h"

#include "rhi_shaders.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <atomic>
#include <cstdio>
#include <cstring>
#include <set>
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace giant::rhi {

namespace {

using Microsoft::WRL::ComPtr;

constexpr u32 k_frames = Device::k_frames_in_flight;
constexpr u32 k_max_back_buffers = 3;
constexpr DWORD k_gpu_wait_timeout_ms = 10'000;
// The software adapter is no GPU that hangs: it compiles a shader the first time a frame uses
// it, on the CPU, and a frame that brings in the shading shader has taken over ten seconds on
// a CI runner. It gets two minutes before it is called lost.
constexpr DWORD k_software_wait_timeout_ms = 120'000;
// (Every mesh takes four, its clusters, groups, LOD tree and residency table: the biggest
// ground there may be, 16,384 tiles, ran out of 65,536 and tiles went missing.)
constexpr u32 k_max_shader_descriptors = 1u << 18;
constexpr u32 k_max_rtvs = 1024;
constexpr u32 k_max_dsvs = 256;
constexpr u32 k_sampler_count = 4;
constexpr u32 k_push_dwords = k_max_push_constant_bytes / 4;
constexpr u32 k_transient_chunk_bytes = 4u << 20;
// Transient chunks (cmd.upload, push data) made at init per frame slot:
// 32 MiB, the default streaming budget's worth, so a streaming burst does
// not create upload buffers mid-frame.
constexpr u32 k_transient_chunks_at_init = 8;
// Staging for initial data of resources created inside a frame (mesh
// metadata, small tables): made at init (k_staging_chunks per frame slot,
// 32 MiB), so steady state nothing is allocated mid-frame. Chunks grown
// past those stay until unused for k_staging_trim_frames frames.
constexpr u64 k_staging_chunk_bytes = 8ull << 20;
constexpr u32 k_staging_chunks = 4;
constexpr u64 k_staging_trim_frames = 120;
constexpr u64 k_staging_alignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT; // 512
// A buffer's data is split over chunks in pieces of at least this (or what
// is left), so a large buffer never needs a chunk of its own.
constexpr u64 k_staging_min_piece = 64u << 10;
// Timestamp queries per frame slot: the frame list's start and end, the
// upload list's start, then a start and end per timing scope.
constexpr u32 k_query_frame_begin = 0;
constexpr u32 k_query_frame_end = 1;
constexpr u32 k_query_upload_begin = 2;
constexpr u32 k_query_first_scope = 3;
constexpr u32 k_query_count = k_query_first_scope + 2 * k_max_gpu_timings;
constexpr u32 k_untimed = ~0u; // an open scope past the cap
// Flip-model swap chains cannot be created as sRGB, but their views can:
// the renderer writes linear colour and the view encodes it for the screen.
constexpr DXGI_FORMAT k_swap_chain_format = DXGI_FORMAT_R8G8B8A8_UNORM;

bool check(HRESULT hr, const char* what) {
    if (SUCCEEDED(hr)) {
        return true;
    }
    char code[16];
    std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
    log_error("rhi", std::string("d3d12: ") + what + " failed (" + code + ")");
    return false;
}

std::string narrow(const wchar_t* wide) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) {
        return {};
    }
    std::string out(static_cast<usize>(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring widen(const char* text) {
    std::wstring out;
    for (const char* c = text; c != nullptr && *c != '\0'; ++c) {
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*c)));
    }
    return out;
}

// --- Formats -----------------------------------------------------------------

// What the resource is created as: typeless where views differ in type
// (sRGB and UNORM views of colour, depth and float views of depth).
DXGI_FORMAT resource_format(Format f) {
    switch (f) {
    case Format::rgba8_unorm:
    case Format::rgba8_srgb: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case Format::rgba16_float: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case Format::rgb10a2_unorm: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case Format::rgba32_float: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case Format::r32_float: return DXGI_FORMAT_R32_FLOAT;
    case Format::r32_uint: return DXGI_FORMAT_R32_UINT;
    case Format::rg32_uint: return DXGI_FORMAT_R32G32_UINT;
    case Format::depth32_float: return DXGI_FORMAT_R32_TYPELESS;
    case Format::bc1_unorm:
    case Format::bc1_srgb: return DXGI_FORMAT_BC1_TYPELESS;
    case Format::bc4_unorm: return DXGI_FORMAT_BC4_UNORM;
    case Format::bc5_unorm: return DXGI_FORMAT_BC5_UNORM;
    case Format::bc7_unorm:
    case Format::bc7_srgb: return DXGI_FORMAT_BC7_TYPELESS;
    case Format::unknown: break;
    }
    return DXGI_FORMAT_UNKNOWN;
}

// The view format for sampling and render targets.
DXGI_FORMAT view_format(Format f) {
    switch (f) {
    case Format::rgba8_unorm: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case Format::rgba8_srgb: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case Format::depth32_float: return DXGI_FORMAT_R32_FLOAT; // for sampling
    case Format::bc1_unorm: return DXGI_FORMAT_BC1_UNORM;
    case Format::bc1_srgb: return DXGI_FORMAT_BC1_UNORM_SRGB;
    case Format::bc7_unorm: return DXGI_FORMAT_BC7_UNORM;
    case Format::bc7_srgb: return DXGI_FORMAT_BC7_UNORM_SRGB;
    default: return resource_format(f);
    }
}

// Unordered access cannot write sRGB; it writes the raw UNORM bytes.
DXGI_FORMAT write_view_format(Format f) {
    return f == Format::rgba8_srgb ? DXGI_FORMAT_R8G8B8A8_UNORM : view_format(f);
}

DXGI_FORMAT target_format(Format f) {
    return f == Format::depth32_float ? DXGI_FORMAT_D32_FLOAT : view_format(f);
}

D3D12_RESOURCE_STATES to_d3d(ResourceState s) {
    switch (s) {
    case ResourceState::common: return D3D12_RESOURCE_STATE_COMMON;
    case ResourceState::shader_read:
        return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    case ResourceState::shader_write: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case ResourceState::render_target: return D3D12_RESOURCE_STATE_RENDER_TARGET;
    case ResourceState::depth_write: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
    case ResourceState::depth_read: return D3D12_RESOURCE_STATE_DEPTH_READ;
    case ResourceState::index_buffer: return D3D12_RESOURCE_STATE_INDEX_BUFFER;
    case ResourceState::indirect_argument: return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    case ResourceState::copy_source: return D3D12_RESOURCE_STATE_COPY_SOURCE;
    case ResourceState::copy_dest: return D3D12_RESOURCE_STATE_COPY_DEST;
    case ResourceState::present: return D3D12_RESOURCE_STATE_PRESENT;
    }
    return D3D12_RESOURCE_STATE_COMMON;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}

D3D12_RESOURCE_BARRIER uav_barrier(ID3D12Resource* resource) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = resource;
    return barrier;
}

// --- Descriptor slots ----------------------------------------------------------

class DescriptorHeap {
public:
    bool init(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, u32 count, bool shader_visible,
              const char* what) {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = type;
        desc.NumDescriptors = count;
        desc.Flags = shader_visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE
                                    : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (!check(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_heap)), what)) {
            return false;
        }
        m_stride = device->GetDescriptorHandleIncrementSize(type);
        m_capacity = count;
        return true;
    }

    // k_no_descriptor when full (logged).
    u32 allocate() {
        if (!m_free.empty()) {
            const u32 slot = m_free.back();
            m_free.pop_back();
            return slot;
        }
        if (m_next >= m_capacity) {
            log_error("rhi", "d3d12: out of descriptors");
            return k_no_descriptor;
        }
        return m_next++;
    }
    void free(u32 slot) {
        if (slot != k_no_descriptor) {
            m_free.push_back(slot);
        }
    }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu(u32 slot) const {
        D3D12_CPU_DESCRIPTOR_HANDLE h = m_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(slot) * m_stride;
        return h;
    }
    ID3D12DescriptorHeap* heap() const { return m_heap.Get(); }

private:
    ComPtr<ID3D12DescriptorHeap> m_heap;
    u32 m_stride = 0;
    u32 m_capacity = 0;
    u32 m_next = 0;
    std::vector<u32> m_free;
};

// --- Resources -------------------------------------------------------------------

struct DxBuffer {
    ComPtr<ID3D12Resource> resource;
    HeapRanges::Range placed; // in a shared heap (small gpu buffers), or none: committed
    BufferDesc desc;
    ResourceState state = ResourceState::common;
    u32 read = k_no_descriptor;
    u32 write = k_no_descriptor;
    u8* mapped = nullptr;
};

struct DxTexture {
    ComPtr<ID3D12Resource> resource;
    TextureDesc desc;
    ResourceState state = ResourceState::common;
    // The frame (frames_completed() while recording) a command list last
    // moved it in: the frame's uploads run before its list, so a texture
    // moved this frame is not where the tracked state says when they run.
    u64 barrier_frame = ~u64{0};
    u32 read = k_no_descriptor;
    u32 write = k_no_descriptor;
    u32 rtv = k_no_descriptor;    // in the format's own view (sRGB for rgba8_srgb)
    u32 ui_rtv = k_no_descriptor; // UNORM view of rgba8 targets, for gamma-space UI
    u32 dsv = k_no_descriptor;
};

inline bool g_probe_skip = false;
LONG CALLBACK probe_exception(EXCEPTION_POINTERS* e);

struct DxPipeline {
    ComPtr<ID3D12PipelineState> state;
    bool compute = false;
    bool mesh = false; // a mesh shader pipeline
    std::array<Format, k_max_color_targets> color_formats{};
    u32 color_count = 0;
    Format depth_format = Format::unknown;
    u32 samples = 1;
};

// What a destroyed resource leaves behind until the GPU is done with it.
struct Retired {
    u64 fence = 0;
    ComPtr<ID3D12Resource> resource;
    HeapRanges::Range placed; // its range of a shared heap, freed with it
    ComPtr<ID3D12PipelineState> pipeline;
    std::array<u32, 3> shader_slots{k_no_descriptor, k_no_descriptor, k_no_descriptor};
    std::array<u32, 2> rtv_slots{k_no_descriptor, k_no_descriptor};
    u32 dsv_slot = k_no_descriptor;
};

struct TransientChunk {
    BufferHandle buffer;
    u32 size = 0;
    u32 used = 0;
};

// Persistent, mapped UPLOAD-heap memory for the initial data of resources
// created inside a frame, bump-allocated and reused once the frame finished.
struct StagingChunk {
    ComPtr<ID3D12Resource> resource;
    u8* mapped = nullptr;
    u64 size = 0;
    u64 used = 0;
    u64 last_used = 0;  // frames begun when last staged into
    bool kept = false;  // made at init: never trimmed
};

struct Frame {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12CommandAllocator> upload_allocator; // the frame's upload list
    u64 fence = 0;  // signalled when the GPU finished this frame's work
    u64 number = 0; // which frame that is (frames_completed once it ended); 0: none yet
    std::vector<TransientChunk> chunks;
    std::vector<StagingChunk> staging;
    // GPU timing (null without timestamp support).
    ComPtr<ID3D12QueryHeap> queries;
    ComPtr<ID3D12Resource> timing_readback; // k_query_count u64 ticks
    const u64* ticks = nullptr;             // timing_readback, mapped
    std::vector<GpuTiming> timings;         // this slot's scopes (names; ms once read)
    u64 timed_frame = 0;                    // frames begun when it was recorded; 0: nothing pending
    bool upload_timed = false;              // the upload list wrote k_query_upload_begin
};

class D3D12Device;

class D3D12SwapChain final : public SwapChain {
public:
    ~D3D12SwapChain() override;
    u32 width() const override { return m_width; }
    u32 height() const override { return m_height; }
    TextureHandle current_texture() const override { return textures[current]; }
    void resize(u32 width, u32 height) override;
    bool hdr_requested() const override { return hdr_wanted; }
    bool hdr() const override { return hdr_on; }
    void set_hdr(bool on) override;
    bool refresh_display() override;
    DisplayInfo display() const override { return screen; }

    D3D12Device* device = nullptr;
    ComPtr<IDXGISwapChain3> swap_chain;
    HWND window = nullptr;
    bool hdr_wanted = false;
    bool hdr_on = false;   // the back buffers are HDR10 now
    DisplayInfo screen{};  // the screen the window is most on, as last looked at
    HMONITOR monitor = nullptr;      // that screen's (looked at again only when it changes or the factory is stale)
    HMONITOR refused_on = nullptr;   // a screen whose HDR mode the swap chain could not present to (tried once)
    std::array<TextureHandle, k_max_back_buffers> textures{};
    u32 buffer_count = 0;
    u32 current = 0;
    bool vsync = true;
    bool allow_tearing = false;
    bool valid = false; // false after a failed resize: frames are skipped
    u32 m_width = 0;
    u32 m_height = 0;

    bool acquire_buffers();
    void release_buffers();
    void look_at_screen();    // fills `screen` from the output the window covers most
    bool match_buffers();     // HDR10 or sRGB back buffers as hdr_wanted and the screen say; true when changed
};

class D3D12CommandList final : public CommandList {
public:
    explicit D3D12CommandList(D3D12Device& device) : m_device(device) {}

    void barrier(BufferHandle buffer, ResourceState state) override;
    void barrier(TextureHandle texture, ResourceState state) override;
    void begin_render_pass(const RenderPassDesc& desc) override;
    void end_render_pass() override;
    void set_pipeline(PipelineHandle pipeline) override;
    void set_push_constants(const void* data, u32 bytes) override;
    void set_scissor(u32 x, u32 y, u32 width, u32 height) override;
    void draw(u32 vertex_count, u32 instance_count, u32 first_vertex) override;
    void set_index_buffer(BufferHandle buffer, u64 offset) override;
    void draw_indexed(u32 index_count, u32 instance_count, u32 first_index,
                      i32 vertex_offset) override;
    void dispatch(u32 x, u32 y, u32 z) override;
    void dispatch_mesh(u32 x, u32 y, u32 z) override;
    void draw_indirect(BufferHandle args, u64 offset) override;
    void dispatch_indirect(BufferHandle args, u64 offset) override;
    void dispatch_mesh_indirect(BufferHandle args, u64 offset) override;
    void copy_buffer(BufferHandle dst, u64 dst_offset, BufferHandle src, u64 src_offset,
                     u64 bytes) override;
    bool copy_to_readback(BufferHandle dst, TextureHandle src) override;
    TransientMemory allocate(u32 bytes) override;
    void draw_ui(TextureHandle target, const UiFrame& ui) override;
    void begin_timing(const char* name) override;
    void end_timing() override;

    // Starts recording into `list` (already reset) for frame `frame`.
    void begin(ID3D12GraphicsCommandList* list, Frame* frame);
    void end();
    ID3D12GraphicsCommandList* list() const { return m_list; }

private:
    void flush_push(bool compute);
    void check_graphics(bool mesh) const;
    ID3D12Resource* args_resource(BufferHandle args, u64 offset, u64 bytes);

    D3D12Device& m_device;
    ID3D12GraphicsCommandList* m_list = nullptr;
    ComPtr<ID3D12GraphicsCommandList6> m_list6; // for DispatchMesh; null without mesh shaders
    Frame* m_frame = nullptr;
    bool m_in_pass = false;
    u32 m_pass_width = 0;
    u32 m_pass_height = 0;
    PipelineHandle m_pipeline;
    bool m_pipeline_compute = false;
    bool m_pipeline_mesh = false;
    std::array<u32, k_push_dwords> m_push{};
    u32 m_push_dwords = 0;
    std::vector<u32> m_open_timings; // scope indices; k_untimed past the cap
    bool m_timings_logged = false;
};

class D3D12Device final : public Device {
public:
    D3D12Device() : m_commands(*this) {}
    ~D3D12Device() override;

    bool init(const DeviceDesc& desc);

    Backend backend() const override { return Backend::d3d12; }
    const AdapterInfo& adapter() const override { return m_info; }

    std::unique_ptr<SwapChain> create_swap_chain(const SwapChainDesc& desc) override;
    BufferHandle create_buffer(const BufferDesc& desc, std::span<const u8> initial) override;
    TextureHandle create_texture(const TextureDesc& desc, std::span<const u8> initial) override;
    bool write_texture(TextureHandle texture, u32 mip, u32 first_row, std::span<const u8> rows) override;
    bool copy_texture_levels(TextureHandle dst, u32 dst_mip, TextureHandle src, u32 src_mip, u32 count) override;
    PipelineHandle create_pipeline(const GraphicsPipelineDesc& desc) override;
    PipelineHandle create_pipeline(const ComputePipelineDesc& desc) override;
    void destroy(BufferHandle buffer) override;
    void destroy(TextureHandle texture) override;
    void destroy(PipelineHandle pipeline) override;

    u32 read_descriptor(BufferHandle h) const override {
        const DxBuffer* b = m_buffers.get(h);
        return b != nullptr ? b->read : k_no_descriptor;
    }
    u32 write_descriptor(BufferHandle h) const override {
        const DxBuffer* b = m_buffers.get(h);
        return b != nullptr ? b->write : k_no_descriptor;
    }
    u32 read_descriptor(TextureHandle h) const override {
        const DxTexture* t = m_textures.get(h);
        return t != nullptr ? t->read : k_no_descriptor;
    }
    u32 write_descriptor(TextureHandle h) const override {
        const DxTexture* t = m_textures.get(h);
        return t != nullptr ? t->write : k_no_descriptor;
    }
    const BufferDesc* describe(BufferHandle h) const override {
        const DxBuffer* b = m_buffers.get(h);
        return b != nullptr ? &b->desc : nullptr;
    }
    const TextureDesc* describe(TextureHandle h) const override {
        const DxTexture* t = m_textures.get(h);
        return t != nullptr ? &t->desc : nullptr;
    }
    u8* mapped(BufferHandle h) override {
        DxBuffer* b = m_buffers.get(h);
        GIANT_ASSERT(b != nullptr && b->mapped != nullptr,
                     "mapped: needs a live upload or readback buffer");
        return b != nullptr ? b->mapped : nullptr;
    }
    bool invalidate_readback(BufferHandle h, u64 bytes) override;

    CommandList* begin_frame(SwapChain* swap_chain) override;
    void end_frame() override;
    const FrameStats& last_frame_stats() const override { return m_last_stats; }
    std::vector<LiveResourceGroup> live_resources() const override { return group_live(m_buffers, m_textures); }
    usize live_pipelines() const override { return m_pipelines.live_count(); }
    VideoMemory video_memory() const override {
        DXGI_QUERY_VIDEO_MEMORY_INFO local{};
        if (m_adapter3 == nullptr ||
            FAILED(m_adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local))) {
            return {};
        }
        return {local.CurrentUsage, local.Budget};
    }
    DeviceCounts counts() const override {
        DeviceCounts total = m_counts;
        total.allocations += m_spare_heaps_made.load(std::memory_order_relaxed); // (made on the spare's thread)
        return total;
    }
    std::span<const GpuTiming> gpu_timings() const override { return m_gpu_timings; }
    float gpu_frame_ms() const override { return m_gpu_frame_ms; }
    bool read_texture_into(TextureHandle texture, std::vector<u8>& pixels) override;
    std::vector<u8> read_buffer(BufferHandle buffer) override;
    void wait_idle() override;
    u64 frames_completed() const override { return m_frames; }
    u64 frames_finished() override;
    bool wait_for_frame(u64 frame) override;
    bool device_lost() const override { return m_lost; }
    u32 validation_errors() const override;
    bool validation_enabled() const override { return m_info_queue != nullptr; }

    // For the command list and swap chains.
    ID3D12Device* device() const { return m_device.Get(); }
    DxBuffer* buffer(BufferHandle h) { return m_buffers.get(h); }
    DxTexture* texture(TextureHandle h) { return m_textures.get(h); }
    DxPipeline* pipeline(PipelineHandle h) { return m_pipelines.get(h); }
    D3D12_CPU_DESCRIPTOR_HANDLE rtv(u32 slot) const { return m_rtv_heap.cpu(slot); }
    D3D12_CPU_DESCRIPTOR_HANDLE dsv(u32 slot) const { return m_dsv_heap.cpu(slot); }
    PipelineHandle ui_pipeline() const { return m_ui_pipeline; }
    PipelineHandle ui_hdr_pipeline() const { return m_ui_hdr_pipeline; }
    ID3D12CommandSignature* draw_signature() const { return m_draw_signature.Get(); }
    ID3D12CommandSignature* dispatch_signature() const { return m_dispatch_signature.Get(); }
    ID3D12CommandSignature* mesh_signature() const { return m_mesh_signature.Get(); }
    FrameStats& stats() { return m_stats; }
    bool recording() const { return m_recording; }
    bool check_gpu(HRESULT hr, const char* what);
    void bind_globals(ID3D12GraphicsCommandList* list);
    TextureHandle add_swap_chain_texture(ComPtr<ID3D12Resource> resource, u32 width, u32 height, bool hdr);
    void remove_swap_chain_texture(TextureHandle texture);
    BufferHandle create_transient_chunk(u32 size);
    // Buffers decay to COMMON when the list that used them finishes (D3D12's
    // implicit state rules), so the tracked state follows after each submit.
    void track_decay(BufferHandle buffer) { m_decaying.push_back(buffer); }
    bool timing() const { return m_timestamp_frequency != 0; }

private:
    // Inside a frame: `bytes` of this frame slot's staging memory, or a null
    // resource (logged) when out of memory.
    struct Staging {
        ID3D12Resource* resource = nullptr;
        u64 offset = 0; // a multiple of k_staging_alignment
        u8* data = nullptr;
    };
    Staging stage(u64 bytes);
    // Like stage, but may give fewer bytes (at least k_staging_min_piece, or
    // all of `bytes` when less): `size` says how many. For buffers, whose
    // data can be copied in pieces.
    struct StagingPiece {
        Staging staging;
        u64 size = 0;
    };
    StagingPiece stage_piece(u64 bytes);
    // A new mapped chunk in `frame`'s staging; null (logged) on failure.
    StagingChunk* add_staging_chunk(Frame& frame, u64 size, bool kept);
    // Inside a frame: the frame's upload list, opened on first use; null
    // when the device is lost. Runs before the frame's own list.
    ID3D12GraphicsCommandList* upload_list();
    Frame& recording_frame() { return m_frame_slots[m_frame_index % k_frames]; }
    // Reads the timings of the newest finished frame, if newer than the last read.
    void collect_timings();
    bool init_timing();
    void decay_buffer_states();
    bool pick_adapter(bool software, ComPtr<IDXGIAdapter1>& out);
    bool init_globals();
    u64 signal();
    void wait_for(u64 value);
    void retire(Retired retired);
    void free_retired();
    // One-off work on its own list, outside frames only; submit waits until
    // the GPU finished it.
    ID3D12GraphicsCommandList* begin_immediate();
    bool submit_immediate();
    struct DeferredCopy;
    // The copies of m_deferred recorded on `list` (a frame's upload list, or the immediate one).
    void record_deferred(ID3D12GraphicsCommandList* list, bool in_frame);
    // Where to write `size` bytes to be copied by the next frame, `copy` filled in but for its
    // buffer; null when too much is held already (or no memory): wait for the copy instead.
    u8* stage_deferred(u64 size, DeferredCopy& copy);
    ComPtr<ID3D12Resource> create_committed_buffer(D3D12_HEAP_TYPE heap, u64 size,
                                                   D3D12_RESOURCE_STATES state,
                                                   D3D12_RESOURCE_FLAGS flags, const char* name);
    // A small gpu buffer placed in a shared heap (heap_ranges.h); null when
    // none could be made (the caller falls back to a committed one).
    ComPtr<ID3D12Resource> create_placed_buffer(u64 size, D3D12_RESOURCE_FLAGS flags, const char* name,
                                                HeapRanges::Range& range);
    // Another shared heap: the spare one if it is ready (the next is then
    // made, off this thread). `now`: with none ready, makes one here (start-up).
    // False: none yet (the buffer is committed), or none can be made.
    bool add_buffer_heap(bool now);
    // A heap for small buffers, or null. Called on any thread.
    static ComPtr<ID3D12Heap> make_buffer_heap(ID3D12Device* device);

    AdapterInfo m_info;
    ComPtr<IDXGIFactory6> m_factory;
    ComPtr<ID3D12Device> m_device;
    ComPtr<ID3D12CommandQueue> m_queue;
    ComPtr<ID3D12Fence> m_fence;
    HANDLE m_fence_event = nullptr;
    u64 m_next_fence_value = 1;
    ComPtr<ID3D12InfoQueue> m_info_queue; // set when the debug layer runs
    mutable u32 m_validation_errors = 0;
    bool m_tearing_supported = false;
    UINT m_factory_flags = 0; // to make the factory again when the screens change (HDR switched, plugged)
    bool m_lost = false;

    ComPtr<ID3D12RootSignature> m_root;
    // ExecuteIndirect layouts: one draw, dispatch or mesh dispatch each.
    ComPtr<ID3D12CommandSignature> m_draw_signature;
    ComPtr<ID3D12CommandSignature> m_dispatch_signature;
    ComPtr<ID3D12CommandSignature> m_mesh_signature; // null without mesh shaders
    DescriptorHeap m_shader_heap;  // CBV/SRV/UAV, shader-visible
    DescriptorHeap m_sampler_heap; // shader-visible, the fixed samplers
    DescriptorHeap m_rtv_heap;
    DescriptorHeap m_dsv_heap;

    // Shared heaps for small gpu buffers: made a few at a time and kept
    // (declared before the buffers, so they outlive what is placed in them).
    static constexpr u64 k_heap_unit = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT; // 64 KiB
    static constexpr u64 k_heap_bytes = 64ull << 20;
    static constexpr u64 k_placed_max = 4ull << 20; // larger buffers are committed
    static constexpr u32 k_initial_heaps = 4;
    std::vector<ComPtr<ID3D12Heap>> m_buffer_heaps;
    HeapRanges m_heap_ranges{k_heap_bytes / k_heap_unit};
    bool m_heaps_failed = false; // CreateHeap failed once: committed buffers only (logged)
    // The next heap, made ahead of need on a thread of its own (spare.h): a
    // heap made in the frame that found the others full held that frame.
    // (After m_device and the heaps: it is done before they go.)
    // Counted as memory made when it is made, not when it is taken (counts()).
    std::atomic<u64> m_spare_heaps_made{0};
    Spare<ComPtr<ID3D12Heap>> m_spare_heap{[this]() -> std::optional<ComPtr<ID3D12Heap>> {
        ComPtr<ID3D12Heap> heap = make_buffer_heap(m_device.Get());
        if (heap == nullptr) return std::nullopt;
        m_spare_heaps_made.fetch_add(1, std::memory_order_relaxed);
        return heap;
    }};
    DeviceCounts m_counts;  // running totals (counts())
    float m_wait_ms = 0.0f; // the last frame's waits for the GPU: begin_frame's and end_frame's (FrameStats)
    DWORD m_gpu_wait_timeout_ms = k_gpu_wait_timeout_ms; // how long the GPU may take over a frame before it is called lost
    float m_release_ms = 0.0f;
    ComPtr<IDXGIAdapter3> m_adapter3; // its video memory budget and use (video_memory)
    Labels m_labels; // before the pools: their descs point into it
    Pool<DxBuffer, BufferTag> m_buffers;
    Pool<DxTexture, TextureTag> m_textures;
    Pool<DxPipeline, PipelineTag> m_pipelines;
    std::deque<Retired> m_retired; // in fence order
    // Destroyed while a frame records: stamped with that frame's fence in
    // end_frame (the frame and its upload list may still use them).
    std::vector<Retired> m_retired_this_frame;

    std::array<Frame, k_frames> m_frame_slots;
    u64 m_frame_index = 0; // frames ended
    ComPtr<ID3D12GraphicsCommandList> m_list;
    D3D12CommandList m_commands;
    D3D12SwapChain* m_swap_chain = nullptr; // of the frame being recorded
    bool m_recording = false;
    u64 m_frames = 0;
    FrameStats m_stats;
    FrameStats m_last_stats;

    ComPtr<ID3D12CommandAllocator> m_immediate_allocator;
    ComPtr<ID3D12GraphicsCommandList> m_immediate_list;
    // read_texture_into's READBACK buffer, kept for the next read (frames read one
    // after another: none made each time); made again only when a larger one is needed.
    ComPtr<ID3D12Resource> m_texture_readback;
    u64 m_texture_readback_bytes = 0;
    // Copies of initial data for resources created inside the frame being
    // recorded (open while m_upload_open), on the slot's upload allocator.
    ComPtr<ID3D12GraphicsCommandList> m_upload_list;
    bool m_upload_open = false;
    // Initial data of buffers created between frames once frames run (a
    // character's copy, a cloth's mesh made by an update before
    // begin_frame): staged in chunks of their own and copied by the next
    // frame's upload list, before that frame's own list, so the main thread
    // does not wait for the GPU, which is busy with the frame before. An
    // immediate submit before then (a read-back, a write) submits them
    // first, so the order of what is done to a buffer holds.
    struct DeferredCopy {
        ComPtr<ID3D12Resource> to;
        ID3D12Resource* staging = nullptr; // of m_deferred_chunks
        u64 offset = 0;
        u64 size = 0;
    };
    // Shared by the copies (people coming near make a hundred small buffers in one update: one
    // allocation, not one each), mapped while held.
    struct DeferredChunk {
        ComPtr<ID3D12Resource> resource;
        u8* mapped = nullptr;
        u64 size = 0;
        u64 used = 0;
    };
    std::vector<DeferredCopy> m_deferred;
    std::vector<DeferredChunk> m_deferred_chunks;
    // The chunks are held until that frame (or the next immediate submit), and no frame may begin
    // for a long while (a minimised window): past this much or this many (a world opened or a big
    // mesh imported by a command between frames) the copy is waited for as at load time, which
    // copies and frees them all.
    static constexpr u64 k_deferred_max_bytes = 64ull << 20;
    static constexpr usize k_deferred_max_count = 256;
    static constexpr u64 k_deferred_chunk_bytes = 1ull << 20;
    static constexpr u64 k_deferred_alignment = 16;
    u64 m_deferred_bytes = 0; // of the chunks
    // Staging of copies an immediate submit recorded: let go once it has run.
    std::vector<ComPtr<ID3D12Resource>> m_immediate_staging;

    u64 m_timestamp_frequency = 0; // ticks per second; 0: no GPU timing
    std::vector<GpuTiming> m_gpu_timings; // of the newest finished frame
    float m_gpu_frame_ms = 0.0f;
    u64 m_timings_frame = 0; // the frame (frames begun) they came from

    PipelineHandle m_ui_pipeline;
    PipelineHandle m_ui_hdr_pipeline; // into HDR10 back buffers (made at init with the other)
    std::vector<BufferHandle> m_decaying; // gpu buffers moved out of COMMON

    friend class D3D12SwapChain;
};

// --- Device setup ------------------------------------------------------------------

bool D3D12Device::pick_adapter(bool software, ComPtr<IDXGIAdapter1>& out) {
    if (software) {
        return check(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&out)), "EnumWarpAdapter");
    }
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> candidate;
        if (FAILED(m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                         IID_PPV_ARGS(&candidate)))) {
            break; // DXGI_ERROR_NOT_FOUND ends the list
        }
        DXGI_ADAPTER_DESC1 desc{};
        candidate->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
            continue;
        }
        if (SUCCEEDED(D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_12_0,
                                        __uuidof(ID3D12Device), nullptr))) {
            out = candidate;
            return true;
        }
    }
    log_error("rhi", "d3d12: no GPU supports feature level 12_0");
    return false;
}

bool D3D12Device::init(const DeviceDesc& desc) {
    static const void* const handler = AddVectoredExceptionHandler(1, probe_exception);
    (void)handler;
    UINT factory_flags = 0;
    if (desc.debug_layer) {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
            debug->EnableDebugLayer();
            ComPtr<ID3D12DeviceRemovedExtendedDataSettings1> dred;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred)))) {
                dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                dred->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                log_info("rhi", "probe: dred on");
            }
            factory_flags |= DXGI_CREATE_FACTORY_DEBUG;
        } else {
            log_warning("rhi", "d3d12: GPU validation layer NOT enabled (d3d12SDKLayers.dll "
                               "missing from the D3D12 folder); continuing without it");
        }
    }
    if (!check(CreateDXGIFactory2(factory_flags, IID_PPV_ARGS(&m_factory)), "CreateDXGIFactory2")) {
        return false;
    }
    m_factory_flags = factory_flags;
    BOOL tearing = FALSE;
    if (SUCCEEDED(m_factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing,
                                                 sizeof(tearing)))) {
        m_tearing_supported = tearing == TRUE;
    }

    ComPtr<IDXGIAdapter1> adapter;
    if (!pick_adapter(desc.software_adapter, adapter)) {
        return false;
    }
    if (desc.software_adapter) m_gpu_wait_timeout_ms = k_software_wait_timeout_ms;
    if (!check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_device)),
               "D3D12CreateDevice")) {
        return false;
    }
    if ((factory_flags & DXGI_CREATE_FACTORY_DEBUG) != 0 &&
        SUCCEEDED(m_device.As(&m_info_queue))) {
        m_info_queue->SetMessageCountLimit(UINT64_MAX);
        log_info("rhi", "d3d12: GPU validation layer enabled");
    }

    // Which D3D12 runtime loaded: ours (exe folder\D3D12\D3D12Core.dll), or
    // Windows' own when the D3D12 folder is missing or its version differs.
    if (HMODULE core = GetModuleHandleW(L"D3D12Core.dll")) {
        wchar_t core_path[MAX_PATH] = {};
        wchar_t exe_path[MAX_PATH] = {};
        GetModuleFileNameW(core, core_path, MAX_PATH);
        GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
        const std::filesystem::path core_file(core_path);
        const std::filesystem::path exe_file(exe_path);
        std::error_code error; // equivalent() ignores case, 8.3 names and ".\"
        m_info.agility_sdk_runtime =
            std::filesystem::equivalent(core_file.parent_path(),
                                        exe_file.parent_path() / L"D3D12", error);
    }
    if (!m_info.agility_sdk_runtime) {
        log_warning("rhi", "d3d12: using the Windows D3D12 runtime, not the bundled Agility SDK "
                           "(is the D3D12 folder next to the exe?)");
    }

    DXGI_ADAPTER_DESC1 adapter_desc{};
    adapter->GetDesc1(&adapter_desc);
    m_info.name = narrow(adapter_desc.Description);
    m_info.software = (adapter_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
    m_info.dedicated_video_memory = adapter_desc.DedicatedVideoMemory;
    adapter.As(&m_adapter3); // (video_memory; none on very old DXGI: 0 then)

    D3D12_FEATURE_DATA_SHADER_MODEL shader_model{D3D_SHADER_MODEL_6_6};
    if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shader_model,
                                                sizeof(shader_model)))) {
        m_info.shader_model_6_6 = shader_model.HighestShaderModel >= D3D_SHADER_MODEL_6_6;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7,
                                                sizeof(options7)))) {
        m_info.mesh_shaders = options7.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options));
    if (!m_info.shader_model_6_6 || options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_3) {
        log_error("rhi", "d3d12: this GPU lacks shader model 6.6 bindless resources (resource "
                         "binding tier 3); the engine needs them. Update the graphics driver.");
        return false;
    }

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (GetEnvironmentVariableA("GIANT_PROBE_NO_TIMEOUT", nullptr, 0) != 0) {
        queue_desc.Flags |= D3D12_COMMAND_QUEUE_FLAG_DISABLE_GPU_TIMEOUT;
        log_info("rhi", "probe: queue without a GPU timeout");
    }
    if (HMODULE warp = GetModuleHandleW(L"d3d10warp.dll")) {
        wchar_t at[MAX_PATH] = {};
        GetModuleFileNameW(warp, at, MAX_PATH);
        log_info("rhi", "probe: warp " + narrow(at));
    }
    if (!check(m_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&m_queue)),
               "CreateCommandQueue")) {
        return false;
    }
    for (Frame& frame : m_frame_slots) {
        if (!check(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                    IID_PPV_ARGS(&frame.allocator)),
                   "CreateCommandAllocator") ||
            !check(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                    IID_PPV_ARGS(&frame.upload_allocator)),
                   "CreateCommandAllocator(upload)")) {
            return false;
        }
    }
    if (!check(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                IID_PPV_ARGS(&m_immediate_allocator)),
               "CreateCommandAllocator") ||
        !check(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                           m_frame_slots[0].allocator.Get(), nullptr,
                                           IID_PPV_ARGS(&m_list)),
               "CreateCommandList") ||
        !check(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                           m_immediate_allocator.Get(), nullptr,
                                           IID_PPV_ARGS(&m_immediate_list)),
               "CreateCommandList") ||
        !check(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                           m_frame_slots[0].upload_allocator.Get(), nullptr,
                                           IID_PPV_ARGS(&m_upload_list)),
               "CreateCommandList(upload)")) {
        return false;
    }
    m_list->Close();
    m_immediate_list->Close();
    m_upload_list->Close();
    m_upload_list->SetName(L"frame uploads");
    if (!check(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)),
               "CreateFence")) {
        return false;
    }
    m_fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (m_fence_event == nullptr) {
        log_error("rhi", "d3d12: CreateEvent failed");
        return false;
    }
    if (!init_timing()) {
        // Not fatal: frames run untimed.
        log_warning("rhi", "d3d12: GPU timestamps unavailable; GPU timings stay empty");
        m_timestamp_frequency = 0;
        for (Frame& frame : m_frame_slots) {
            frame.queries.Reset();
            frame.timing_readback.Reset();
            frame.ticks = nullptr;
        }
    }
    for (Frame& frame : m_frame_slots) {
        for (u32 i = 0; i < k_staging_chunks; ++i) {
            if (add_staging_chunk(frame, k_staging_chunk_bytes, true) == nullptr) {
                return false;
            }
        }
    }
    if (!init_globals()) {
        return false;
    }
    // After init_globals: transient chunks need the descriptor heaps.
    for (Frame& frame : m_frame_slots) {
        for (u32 i = 0; i < k_transient_chunks_at_init; ++i) {
            const BufferHandle buffer = create_transient_chunk(k_transient_chunk_bytes);
            if (!buffer.valid()) {
                return false;
            }
            frame.chunks.push_back({buffer, k_transient_chunk_bytes, 0});
        }
    }
    // The small buffers' first heaps, made now rather than while streaming.
    // GIANT_D3D12_COMMITTED=1 keeps every buffer committed (to compare).
    char committed[8] = {};
    if (GetEnvironmentVariableA("GIANT_D3D12_COMMITTED", committed, sizeof(committed)) > 0 && committed[0] == '1') {
        m_heaps_failed = true;
        log_info("rhi", "d3d12: GIANT_D3D12_COMMITTED: every buffer is its own allocation");
    }
    for (u32 i = 0; i < k_initial_heaps && !m_heaps_failed; ++i) {
        if (!add_buffer_heap(true)) {
            break;
        }
    }
    return true;
}

bool D3D12Device::init_timing() {
    UINT64 frequency = 0;
    if (FAILED(m_queue->GetTimestampFrequency(&frequency)) || frequency == 0) {
        return false;
    }
    D3D12_QUERY_HEAP_DESC desc{};
    desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    desc.Count = k_query_count;
    desc.NodeMask = 0;
    for (Frame& frame : m_frame_slots) {
        if (!check(m_device->CreateQueryHeap(&desc, IID_PPV_ARGS(&frame.queries)),
                   "CreateQueryHeap(timestamps)")) {
            return false;
        }
        frame.timing_readback = create_committed_buffer(
            D3D12_HEAP_TYPE_READBACK, u64{k_query_count} * sizeof(u64),
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE, "gpu timings (read back)");
        void* mapped = nullptr;
        if (frame.timing_readback == nullptr ||
            !check(frame.timing_readback->Map(0, nullptr, &mapped), "Map(gpu timings)")) {
            return false;
        }
        frame.ticks = static_cast<const u64*>(mapped);
        frame.timings.reserve(k_max_gpu_timings);
    }
    m_gpu_timings.reserve(k_max_gpu_timings);
    m_timestamp_frequency = frequency;
    return true;
}

bool D3D12Device::init_globals() {
    if (!m_shader_heap.init(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                            k_max_shader_descriptors, true, "CreateDescriptorHeap(shader)") ||
        !m_sampler_heap.init(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, k_sampler_count,
                             true, "CreateDescriptorHeap(sampler)") ||
        !m_rtv_heap.init(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, k_max_rtvs, false,
                         "CreateDescriptorHeap(rtv)") ||
        !m_dsv_heap.init(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, k_max_dsvs, false,
                         "CreateDescriptorHeap(dsv)")) {
        return false;
    }

    // The fixed samplers, at the indices rhi::Sampler names.
    const auto sampler = [](D3D12_FILTER filter, D3D12_TEXTURE_ADDRESS_MODE address, UINT aniso) {
        D3D12_SAMPLER_DESC s{};
        s.Filter = filter;
        s.AddressU = s.AddressV = s.AddressW = address;
        s.MaxAnisotropy = aniso;
        s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        s.MaxLOD = D3D12_FLOAT32_MAX;
        return s;
    };
    const D3D12_SAMPLER_DESC samplers[k_sampler_count] = {
        sampler(D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 1),
        sampler(D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP, 1),
        sampler(D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 1),
        sampler(D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, 8),
    };
    for (u32 i = 0; i < k_sampler_count; ++i) {
        const u32 slot = m_sampler_heap.allocate();
        m_device->CreateSampler(&samplers[i], m_sampler_heap.cpu(slot));
    }

    // The one root signature: push constants, and the heaps indexed directly.
    D3D12_ROOT_PARAMETER1 push{};
    push.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    push.Constants.ShaderRegister = 0;
    push.Constants.RegisterSpace = 0;
    push.Constants.Num32BitValues = k_push_dwords;
    push.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    root_desc.Desc_1_1.NumParameters = 1;
    root_desc.Desc_1_1.pParameters = &push;
    root_desc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                               D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3D12SerializeVersionedRootSignature(&root_desc, &blob, &errors))) {
        log_error("rhi", std::string("d3d12: root signature: ") +
                             (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"));
        return false;
    }
    if (!check(m_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                             IID_PPV_ARGS(&m_root)),
               "CreateRootSignature")) {
        return false;
    }

    // Command signatures for the indirect calls. Plain draw and dispatch
    // arguments change no root arguments, so they need no root signature.
    const auto signature = [this](D3D12_INDIRECT_ARGUMENT_TYPE type, UINT stride,
                                  ComPtr<ID3D12CommandSignature>& out) {
        D3D12_INDIRECT_ARGUMENT_DESC arg{};
        arg.Type = type;
        D3D12_COMMAND_SIGNATURE_DESC sig{};
        sig.ByteStride = stride;
        sig.NumArgumentDescs = 1;
        sig.pArgumentDescs = &arg;
        return check(m_device->CreateCommandSignature(&sig, nullptr, IID_PPV_ARGS(&out)),
                     "CreateCommandSignature");
    };
    if (!signature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, sizeof(D3D12_DRAW_ARGUMENTS), m_draw_signature) ||
        !signature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, sizeof(D3D12_DISPATCH_ARGUMENTS),
                   m_dispatch_signature) ||
        (m_info.mesh_shaders &&
         !signature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH, sizeof(D3D12_DISPATCH_MESH_ARGUMENTS),
                    m_mesh_signature))) {
        return false;
    }

    GraphicsPipelineDesc ui;
    ui.vertex = shaders::ui_vs();
    ui.pixel = shaders::ui_ps();
    ui.color_formats[0] = Format::rgba8_unorm;
    ui.color_count = 1;
    ui.cull = CullMode::none;
    ui.blend = BlendMode::alpha;
    ui.name = "UI";
    m_ui_pipeline = create_pipeline(ui);
    ui.color_formats[0] = Format::rgb10a2_unorm;
    ui.name = "UI (HDR10)";
    m_ui_hdr_pipeline = create_pipeline(ui);
    return m_ui_pipeline.valid() && m_ui_hdr_pipeline.valid();
}

D3D12Device::~D3D12Device() {
    if (m_queue != nullptr && m_fence != nullptr) {
        wait_idle();
        // Marked lost by a failed call while the GPU itself still runs (it
        // was not removed): wait, bounded, for the work already submitted
        // before releasing memory it may still read.
        const u64 last = m_next_fence_value - 1;
        if (m_lost && m_device != nullptr && m_fence_event != nullptr &&
            m_device->GetDeviceRemovedReason() == S_OK && last > 0 &&
            m_fence->GetCompletedValue() < last &&
            SUCCEEDED(m_fence->SetEventOnCompletion(last, m_fence_event))) {
            WaitForSingleObject(m_fence_event, m_gpu_wait_timeout_ms);
        }
    }
    // Everything is idle: release in any order.
    for (Frame& frame : m_frame_slots) {
        for (const TransientChunk& chunk : frame.chunks) {
            destroy(chunk.buffer);
        }
        frame.chunks.clear();
    }
    destroy(m_ui_pipeline);
    destroy(m_ui_hdr_pipeline);
    m_texture_readback.Reset();
    m_retired.clear();
    if (m_fence_event != nullptr) {
        CloseHandle(m_fence_event);
    }
}

LONG CALLBACK probe_exception(EXCEPTION_POINTERS* e) {
    static std::atomic<int> count{0};
    const EXCEPTION_RECORD* x = e->ExceptionRecord;
    if (x->ExceptionCode == 0x406D1388 || x->ExceptionCode == 0x40010006 || count++ >= 12) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    void* frames[40];
    const USHORT got = CaptureStackBackTrace(0, 40, frames, nullptr);
    char line[512];
    int n = std::snprintf(line, sizeof(line), "probe: exception %08lx thread %lu parameters", x->ExceptionCode, GetCurrentThreadId());
    for (DWORD k = 0; k < x->NumberParameters && k < 4; ++k) {
        n += std::snprintf(line + n, sizeof(line) - n, " %llx", static_cast<unsigned long long>(x->ExceptionInformation[k]));
    }
    std::fprintf(stderr, "%s\n", line);
    if (x->ExceptionCode == 0xE06D7363 && x->NumberParameters >= 4) {
        // The thrown type's name and its first words.
        const auto base = static_cast<uintptr_t>(x->ExceptionInformation[3]);
        const auto* info = reinterpret_cast<const int*>(x->ExceptionInformation[2]);
        const auto* types = reinterpret_cast<const int*>(base + info[3]);
        const auto* type = reinterpret_cast<const int*>(base + types[1]);
        const char* name = reinterpret_cast<const char*>(base + type[1] + 16);
        const auto* object = reinterpret_cast<const unsigned*>(x->ExceptionInformation[1]);
        std::fprintf(stderr, "probe:   thrown %.120s first words %08x %08x\n", name, object[0], object[1]);
    }
    for (USHORT k = 0; k < got; ++k) {
        HMODULE module = nullptr;
        char path[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<const char*>(frames[k]), &module)) {
            GetModuleFileNameA(module, path, sizeof(path));
        }
        const char* tail = std::strrchr(path, 92);
        std::fprintf(stderr, "probe:   %s+%llx\n", tail != nullptr ? tail + 1 : path,
                     static_cast<unsigned long long>(static_cast<const char*>(frames[k]) - reinterpret_cast<const char*>(module)));
    }
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

void probe_memory(const char* what, double ms) {
    PROCESS_MEMORY_COUNTERS_EX c{};
    c.cb = sizeof(c);
    K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof(c));
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof(m);
    GlobalMemoryStatusEx(&m);
    char line[256];
    std::snprintf(line, sizeof(line), "probe: %s %.0f ms, private %llu MB, peak %llu MB, free %llu MB, commit left %llu MB", what, ms,
                  static_cast<unsigned long long>(c.PrivateUsage >> 20), static_cast<unsigned long long>(c.PeakPagefileUsage >> 20),
                  static_cast<unsigned long long>(m.ullAvailPhys >> 20), static_cast<unsigned long long>(m.ullAvailPageFile >> 20));
    log_info("rhi", line);
}

bool D3D12Device::check_gpu(HRESULT hr, const char* what) {
    if (hr == DXGI_ERROR_DEVICE_REMOVED && !m_lost) {
        probe_memory("lost", 0.0);
        ComPtr<ID3D12DeviceRemovedExtendedData1> dred;
        if (SUCCEEDED(m_device.As(&dred))) {
            D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 out{};
            const HRESULT got = dred->GetAutoBreadcrumbsOutput1(&out);
            log_info("rhi", "probe: breadcrumbs " + std::to_string(static_cast<long>(got)));
            int nodes = 0;
            for (const D3D12_AUTO_BREADCRUMB_NODE1* n = out.pHeadAutoBreadcrumbNode; n != nullptr && nodes < 40; n = n->pNext) {
                const UINT32 done = n->pLastBreadcrumbValue != nullptr ? *n->pLastBreadcrumbValue : 0;
                if (done >= n->BreadcrumbCount) continue;
                ++nodes;
                log_info("rhi", "probe: list " + (n->pCommandListDebugNameW != nullptr ? narrow(n->pCommandListDebugNameW) : std::string("?")) +
                                    " done " + std::to_string(done) + " of " + std::to_string(n->BreadcrumbCount));
                for (UINT32 k = 0; k < n->BreadcrumbContextsCount; ++k) {
                    const D3D12_DRED_BREADCRUMB_CONTEXT& c = n->pBreadcrumbContexts[k];
                    if (c.BreadcrumbIndex + 14 >= done && c.BreadcrumbIndex <= done + 6) {
                        log_info("rhi", "probe:   at " + std::to_string(c.BreadcrumbIndex) + " " + narrow(c.pContextString));
                    }
                }
                for (UINT32 k = done > 5 ? done - 5 : 0; k < done + 4 && k < n->BreadcrumbCount; ++k) {
                    log_info("rhi", "probe:   op " + std::to_string(k) + " kind " + std::to_string(static_cast<int>(n->pCommandHistory[k])));
                }
            }
            D3D12_DRED_PAGE_FAULT_OUTPUT1 fault{};
            if (SUCCEEDED(dred->GetPageFaultAllocationOutput1(&fault))) {
                log_info("rhi", "probe: page fault at " + std::to_string(fault.PageFaultVA));
            }
        }
        if (m_info_queue != nullptr) {
            const UINT64 count = m_info_queue->GetNumStoredMessages();
            for (UINT64 i = count > 20 ? count - 20 : 0; i < count; ++i) {
                SIZE_T size = 0;
                m_info_queue->GetMessage(i, nullptr, &size);
                std::vector<u64> storage((size + sizeof(u64) - 1) / sizeof(u64));
                auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
                if (SUCCEEDED(m_info_queue->GetMessage(i, message, &size))) {
                    log_info("rhi", std::string("probe: message ") + message->pDescription);
                }
            }
        }
    }
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        if (!m_lost) {
            m_lost = true;
            char reason[16];
            std::snprintf(reason, sizeof(reason), "0x%08lX",
                          static_cast<unsigned long>(m_device->GetDeviceRemovedReason()));
            log_error("rhi", std::string("d3d12: GPU device lost during ") + what + " (reason " +
                                 reason + ")");
        }
        return false;
    }
    return check(hr, what);
}

u32 D3D12Device::validation_errors() const {
    if (m_info_queue == nullptr) {
        return 0;
    }
    const UINT64 count = m_info_queue->GetNumStoredMessages();
    for (UINT64 i = 0; i < count; ++i) {
        SIZE_T size = 0;
        m_info_queue->GetMessage(i, nullptr, &size);
        // u64 storage keeps the D3D12_MESSAGE header correctly aligned.
        std::vector<u64> storage((size + sizeof(u64) - 1) / sizeof(u64));
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        if (SUCCEEDED(m_info_queue->GetMessage(i, message, &size)) &&
            (message->Severity == D3D12_MESSAGE_SEVERITY_ERROR ||
             message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION)) {
            log_error("rhi", std::string("d3d12 validation: ") + message->pDescription);
            ++m_validation_errors;
        }
    }
    m_info_queue->ClearStoredMessages();
    return m_validation_errors;
}

// --- Fences and retirement ------------------------------------------------------

u64 D3D12Device::signal() {
    const u64 value = m_next_fence_value++;
    if (!check_gpu(m_queue->Signal(m_fence.Get(), value), "Signal")) {
        // Fence tracking is broken from here on: waits could no longer tell
        // when the GPU is done with memory, so stop using the device.
        if (!m_lost) {
            log_error("rhi", "d3d12: Signal failed; treating the device as lost");
            m_lost = true;
        }
        return 0;
    }
    return value;
}

void D3D12Device::wait_for(u64 value) {
    if (m_lost || value == 0 || m_fence->GetCompletedValue() >= value) {
        return;
    }
    if (!check(m_fence->SetEventOnCompletion(value, m_fence_event), "SetEventOnCompletion")) {
        // Without the wait, memory the GPU may still read would be reused.
        log_error("rhi", "d3d12: cannot wait for the GPU; treating the device as lost");
        m_lost = true;
        return;
    }
    // A healthy GPU finishes a frame in milliseconds. A hung one is treated
    // as lost so the editor can close instead of freezing.
    const auto probe_from = std::chrono::steady_clock::now();
    const DWORD probe_waited = WaitForSingleObject(m_fence_event, m_gpu_wait_timeout_ms);
    const double probe_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - probe_from).count();
    if (probe_ms > 1000.0) probe_memory(m_fence->GetCompletedValue() == UINT64_MAX ? "wait, REMOVED" : "wait", probe_ms);
    if (probe_waited != WAIT_OBJECT_0) {
        log_error("rhi", "d3d12: the GPU did not finish its work in time; treating it as lost");
        m_lost = true;
    }
}

void D3D12Device::wait_idle() {
    GIANT_ASSERT(!m_recording, "wait_idle inside a frame");
    wait_for(signal());
    free_retired();
    collect_timings();
}

void D3D12Device::retire(Retired retired) {
    if (m_recording) {
        // The frame being recorded may use it; it signals in end_frame.
        m_retired_this_frame.push_back(std::move(retired));
        return;
    }
    // Everything submitted so far signals at most this value when done.
    retired.fence = m_next_fence_value;
    m_retired.push_back(std::move(retired));
}

void D3D12Device::free_retired() {
    // A lost device never completes its fences; nothing it holds can be
    // freed safely, and nothing new runs, so keep it all until destruction.
    const u64 done = m_lost ? 0 : m_fence->GetCompletedValue();
    while (!m_retired.empty() && m_retired.front().fence <= done) {
        Retired& r = m_retired.front();
        if (r.resource != nullptr) {
            ++m_counts.released;
        }
        r.resource.Reset(); // before its heap range is handed out again
        m_heap_ranges.free(r.placed);
        for (u32 slot : r.shader_slots) {
            m_shader_heap.free(slot);
        }
        for (u32 slot : r.rtv_slots) {
            m_rtv_heap.free(slot);
        }
        m_dsv_heap.free(r.dsv_slot);
        m_retired.pop_front();
    }
}

ID3D12GraphicsCommandList* D3D12Device::begin_immediate() {
    // Only outside a frame (load time, read-backs): inside one, uploads go
    // to the frame's upload list and nothing waits for the GPU.
    GIANT_ASSERT(!m_recording, "an immediate submit inside a frame would wait for the GPU");
    m_immediate_allocator->Reset();
    m_immediate_list->Reset(m_immediate_allocator.Get(), nullptr);
    bind_globals(m_immediate_list.Get());
    if (!m_deferred.empty()) {
        // What was to be copied before this, first, in a submission of its own: the buffers copied
        // into decay back to COMMON when it ends, so this list may read them (a copy's source)
        // without a barrier, as their tracked state says. Same queue, so in order; the caller's
        // submit waits for both. (The list is reset on the same allocator: only the allocator must
        // not be reset while the GPU runs what it holds.)
        record_deferred(m_immediate_list.Get(), false);
        if (check_gpu(m_immediate_list->Close(), "Close(deferred copies)")) {
            ID3D12CommandList* lists[] = {m_immediate_list.Get()};
            m_queue->ExecuteCommandLists(1, lists);
        } else if (!m_lost) {
            // Buffers would be left without their contents: nothing drawn from here on can be trusted.
            log_error("rhi", "d3d12: buffers' contents could not be copied; treating the device as lost");
            m_lost = true;
        }
        m_immediate_list->Reset(m_immediate_allocator.Get(), nullptr);
        bind_globals(m_immediate_list.Get());
    }
    return m_immediate_list.Get();
}

void D3D12Device::record_deferred(ID3D12GraphicsCommandList* list, bool in_frame) {
    for (const DeferredCopy& copy : m_deferred) {
        // Buffers are in COMMON, which promotes to COPY_DEST for the copy and decays when the
        // list's submission ends (the frame's own list runs after its upload list's).
        list->CopyBufferRegion(copy.to.Get(), 0, copy.staging, copy.offset, copy.size);
    }
    for (DeferredChunk& chunk : m_deferred_chunks) {
        if (in_frame) {
            Retired r; // (freed once this frame's fence is reached)
            r.resource = std::move(chunk.resource);
            retire(std::move(r));
        } else {
            m_immediate_staging.push_back(std::move(chunk.resource));
        }
    }
    m_deferred.clear();
    m_deferred_chunks.clear();
    m_deferred_bytes = 0;
}

u8* D3D12Device::stage_deferred(u64 size, DeferredCopy& copy) {
    if (m_deferred.size() >= k_deferred_max_count) {
        return nullptr;
    }
    const u64 aligned = (size + k_deferred_alignment - 1) / k_deferred_alignment * k_deferred_alignment;
    if (m_deferred_chunks.empty() || m_deferred_chunks.back().size - m_deferred_chunks.back().used < aligned) {
        DeferredChunk chunk;
        chunk.size = std::max(aligned, k_deferred_chunk_bytes);
        if (m_deferred_bytes + chunk.size > k_deferred_max_bytes) {
            return nullptr;
        }
        chunk.resource = create_committed_buffer(D3D12_HEAP_TYPE_UPLOAD, chunk.size, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                 D3D12_RESOURCE_FLAG_NONE, "between-frames staging");
        void* mapped = nullptr;
        const D3D12_RANGE no_read{0, 0};
        if (chunk.resource == nullptr || !check(chunk.resource->Map(0, &no_read, &mapped), "Map(between-frames staging)")) {
            return nullptr;
        }
        chunk.mapped = static_cast<u8*>(mapped);
        m_deferred_bytes += chunk.size;
        ++m_counts.created; // (memory made on the frame's thread, as a frame's chunk is counted)
        ++m_counts.allocations;
        m_deferred_chunks.push_back(std::move(chunk));
    }
    DeferredChunk& chunk = m_deferred_chunks.back();
    copy.staging = chunk.resource.Get();
    copy.offset = chunk.used;
    copy.size = size;
    u8* const at = chunk.mapped + chunk.used;
    chunk.used += aligned;
    return at;
}

void D3D12Device::decay_buffer_states() {
    for (const BufferHandle handle : m_decaying) {
        if (DxBuffer* b = m_buffers.get(handle)) {
            b->state = ResourceState::common;
        }
    }
    m_decaying.clear();
}

bool D3D12Device::submit_immediate() {
    const bool closed = check_gpu(m_immediate_list->Close(), "Close(immediate)");
    if (closed) {
        ID3D12CommandList* lists[] = {m_immediate_list.Get()};
        m_queue->ExecuteCommandLists(1, lists);
    } else if (m_immediate_staging.empty()) {
        return false;
    }
    // (With the list not closed, still for the held copies begin_immediate submitted: their
    // staging and the allocator are not to be touched while the GPU runs them.)
    wait_for(signal());
    if (!m_lost) {
        // (The GPU is done with them; a lost device's are kept, as all it holds.)
        m_counts.released += static_cast<u32>(m_immediate_staging.size());
        m_immediate_staging.clear();
    }
    free_retired();
    return closed && !m_lost;
}

StagingChunk* D3D12Device::add_staging_chunk(Frame& frame, u64 size, bool kept) {
    StagingChunk chunk;
    chunk.size = (size + k_staging_alignment - 1) / k_staging_alignment * k_staging_alignment;
    chunk.kept = kept;
    chunk.last_used = m_frame_index;
    chunk.resource = create_committed_buffer(D3D12_HEAP_TYPE_UPLOAD, chunk.size,
                                             D3D12_RESOURCE_STATE_GENERIC_READ,
                                             D3D12_RESOURCE_FLAG_NONE, "frame upload staging");
    void* mapped = nullptr;
    const D3D12_RANGE no_read{0, 0};
    if (chunk.resource == nullptr ||
        !check(chunk.resource->Map(0, &no_read, &mapped), "Map(frame upload staging)")) {
        return nullptr;
    }
    chunk.mapped = static_cast<u8*>(mapped);
    ++m_counts.created;
    ++m_counts.allocations;
    frame.staging.push_back(std::move(chunk));
    return &frame.staging.back();
}

D3D12Device::Staging D3D12Device::stage(u64 bytes) {
    GIANT_ASSERT(m_recording, "frame staging outside a frame");
    Frame& frame = recording_frame();
    for (StagingChunk& chunk : frame.staging) {
        const u64 at = (chunk.used + k_staging_alignment - 1) / k_staging_alignment * k_staging_alignment;
        if (at + bytes <= chunk.size) {
            chunk.used = at + bytes;
            chunk.last_used = m_frame_index;
            return {chunk.resource.Get(), at, chunk.mapped + at};
        }
    }
    // Over what the chunks hold this frame (a burst, or a texture larger than
    // a chunk): a chunk more, kept for reuse until long unused.
    StagingChunk* added = add_staging_chunk(frame, std::max(k_staging_chunk_bytes, bytes), false);
    if (added == nullptr) {
        return {};
    }
    added->used = bytes;
    return {added->resource.Get(), 0, added->mapped};
}

D3D12Device::StagingPiece D3D12Device::stage_piece(u64 bytes) {
    GIANT_ASSERT(m_recording, "frame staging outside a frame");
    Frame& frame = recording_frame();
    const u64 least = std::min(bytes, k_staging_min_piece);
    for (StagingChunk& chunk : frame.staging) {
        const u64 at = (chunk.used + k_staging_alignment - 1) / k_staging_alignment * k_staging_alignment;
        if (at + least <= chunk.size) {
            const u64 size = std::min(bytes, chunk.size - at);
            chunk.used = at + size;
            chunk.last_used = m_frame_index;
            return {{chunk.resource.Get(), at, chunk.mapped + at}, size};
        }
    }
    StagingChunk* added = add_staging_chunk(frame, k_staging_chunk_bytes, false);
    if (added == nullptr) {
        return {};
    }
    const u64 size = std::min(bytes, added->size);
    added->used = size;
    return {{added->resource.Get(), 0, added->mapped}, size};
}

ID3D12GraphicsCommandList* D3D12Device::upload_list() {
    GIANT_ASSERT(m_recording, "the upload list belongs to a frame");
    if (m_upload_open) {
        return m_upload_list.Get();
    }
    Frame& frame = recording_frame();
    // The slot's upload allocator was reset in begin_frame, after its fence.
    if (!check_gpu(m_upload_list->Reset(frame.upload_allocator.Get(), nullptr), "Reset(upload)")) {
        return nullptr;
    }
    m_upload_open = true;
    if (timing()) {
        m_upload_list->EndQuery(frame.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                                k_query_upload_begin);
        frame.upload_timed = true;
    }
    return m_upload_list.Get();
}

void D3D12Device::collect_timings() {
    if (!timing() || m_lost) {
        return;
    }
    const u64 done = m_fence->GetCompletedValue();
    Frame* newest = nullptr;
    for (Frame& frame : m_frame_slots) {
        if (frame.timed_frame != 0 && frame.fence != 0 && frame.fence <= done &&
            (newest == nullptr || frame.timed_frame > newest->timed_frame)) {
            newest = &frame;
        }
    }
    if (newest == nullptr || newest->timed_frame <= m_timings_frame) {
        return;
    }
    const u64* ticks = newest->ticks;
    const double ms_per_tick = 1000.0 / static_cast<double>(m_timestamp_frequency);
    const auto span_ms = [ms_per_tick](u64 begin, u64 end) {
        return end > begin ? static_cast<float>(static_cast<double>(end - begin) * ms_per_tick) : 0.0f;
    };
    u64 start = ticks[k_query_frame_begin];
    if (newest->upload_timed) {
        start = std::min(start, ticks[k_query_upload_begin]); // the uploads ran first
    }
    m_gpu_frame_ms = span_ms(start, ticks[k_query_frame_end]);
    m_gpu_timings.resize(newest->timings.size());
    for (usize i = 0; i < newest->timings.size(); ++i) {
        const usize query = k_query_first_scope + 2 * i;
        m_gpu_timings[i].name = newest->timings[i].name;
        m_gpu_timings[i].ms = span_ms(ticks[query], ticks[query + 1]);
    }
    m_timings_frame = newest->timed_frame;
    // Older finished frames are superseded.
    for (Frame& frame : m_frame_slots) {
        if (frame.timed_frame != 0 && frame.fence != 0 && frame.fence <= done) {
            frame.timed_frame = 0;
        }
    }
}

void D3D12Device::bind_globals(ID3D12GraphicsCommandList* list) {
    ID3D12DescriptorHeap* heaps[] = {m_shader_heap.heap(), m_sampler_heap.heap()};
    list->SetDescriptorHeaps(2, heaps); // before the root signature, for direct indexing
    list->SetGraphicsRootSignature(m_root.Get());
    list->SetComputeRootSignature(m_root.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

// --- Buffers -------------------------------------------------------------------------

ComPtr<ID3D12Resource> D3D12Device::create_committed_buffer(D3D12_HEAP_TYPE heap_type, u64 size,
                                                            D3D12_RESOURCE_STATES state,
                                                            D3D12_RESOURCE_FLAGS flags,
                                                            const char* name) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = heap_type;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    ComPtr<ID3D12Resource> buffer;
    if (!check_gpu(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state,
                                                     nullptr, IID_PPV_ARGS(&buffer)),
                   name)) {
        return nullptr;
    }
    buffer->SetName(widen(name).c_str());
    return buffer;
}

ComPtr<ID3D12Heap> D3D12Device::make_buffer_heap(ID3D12Device* device) {
    D3D12_HEAP_DESC desc{};
    desc.SizeInBytes = k_heap_bytes;
    desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    // Not zeroed (all its buffers are made with their data); a runtime
    // without the flag (the Windows one, no Agility SDK) gets zeroed heaps.
    desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS | D3D12_HEAP_FLAG_CREATE_NOT_ZEROED;
    ComPtr<ID3D12Heap> heap;
    if (FAILED(device->CreateHeap(&desc, IID_PPV_ARGS(&heap)))) {
        desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
        const HRESULT result = device->CreateHeap(&desc, IID_PPV_ARGS(&heap));
        if (FAILED(result)) {
            // (Only said here: whether the device is lost is found by the next call on its own thread.)
            char code[16];
            std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(result));
            log_warning("rhi", std::string("d3d12: CreateHeap(small buffers) failed: ") + code);
            return nullptr;
        }
    }
    heap->SetName(L"small buffers");
    return heap;
}

bool D3D12Device::add_buffer_heap(bool now) {
    if (m_heaps_failed) {
        return false;
    }
    ComPtr<ID3D12Heap> heap;
    bool made_here = false;
    if (std::optional<ComPtr<ID3D12Heap>> spare = m_spare_heap.take()) {
        heap = std::move(*spare);
    } else if (now) {
        heap = make_buffer_heap(m_device.Get());
        made_here = heap != nullptr;
        if (heap == nullptr) {
            // (Start-up may wait: the spare being made, if it comes, is not left unused.)
            m_spare_heap.wait();
            if (std::optional<ComPtr<ID3D12Heap>> late = m_spare_heap.take()) heap = std::move(*late);
        }
    }
    if (heap == nullptr) {
        if (now || m_spare_heap.failed()) {
            m_heaps_failed = true;
            log_warning("rhi", "d3d12: could not make a buffer heap; small buffers are committed from now on");
        } else {
            m_spare_heap.want(); // (being made already, unless this is the first asked for)
        }
        return false;
    }
    m_buffer_heaps.push_back(std::move(heap));
    m_heap_ranges.add_heap();
    if (made_here) ++m_counts.allocations; // (a spare was counted when it was made)
    ++m_counts.heaps;
    m_spare_heap.want(); // the next, before it is needed
    return true;
}

ComPtr<ID3D12Resource> D3D12Device::create_placed_buffer(u64 size, D3D12_RESOURCE_FLAGS flags, const char* name,
                                                         HeapRanges::Range& range) {
    const u64 units = (size + k_heap_unit - 1) / k_heap_unit;
    range = m_heap_ranges.allocate(units);
    if (!range.valid()) {
        // Every heap is full: another (rare: 64 MiB at a time, never
        // given back, so a burst's room is there for the next). The spare
        // one, made ahead; while that is still being made, this buffer is
        // committed instead of the frame waiting for it.
        if (!add_buffer_heap(false)) {
            return nullptr;
        }
        range = m_heap_ranges.allocate(units);
        if (!range.valid()) {
            return nullptr;
        }
    }
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    ComPtr<ID3D12Resource> buffer;
    if (!check_gpu(m_device->CreatePlacedResource(m_buffer_heaps[range.heap].Get(), range.offset * k_heap_unit, &desc,
                                                  D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&buffer)),
                   name)) {
        m_heap_ranges.free(range);
        range = {};
        return nullptr;
    }
    buffer->SetName(widen(name).c_str());
    return buffer;
}

BufferHandle D3D12Device::create_buffer(const BufferDesc& desc, std::span<const u8> initial) {
    GIANT_ASSERT(desc.size > 0 && desc.size % 4 == 0, "buffer size must be a positive multiple of 4");
    GIANT_ASSERT(initial.size() <= desc.size, "initial data larger than the buffer");
    GIANT_ASSERT(desc.memory == Memory::gpu || !has(desc.usage, BufferUsage::shader_write),
                 "only gpu-memory buffers can be written by shaders");
    if (m_lost) {
        return {};
    }
    DxBuffer b;
    b.desc = desc;
    b.desc.name = m_labels.keep(desc.name);
    D3D12_HEAP_TYPE heap = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    if (desc.memory == Memory::upload) {
        heap = D3D12_HEAP_TYPE_UPLOAD;
        state = D3D12_RESOURCE_STATE_GENERIC_READ;
    } else if (desc.memory == Memory::readback) {
        heap = D3D12_HEAP_TYPE_READBACK;
        state = D3D12_RESOURCE_STATE_COPY_DEST;
    }
    const D3D12_RESOURCE_FLAGS flags = has(desc.usage, BufferUsage::shader_write)
                                           ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
                                           : D3D12_RESOURCE_FLAG_NONE;
    // Placed only when its contents are all given: a heap range is reused
    // memory (and the heaps are not zeroed), while a committed buffer comes
    // zeroed, which buffers made without data may count on. Streaming's
    // buffers (meshes, tiles, tables) are made with their data.
    if (desc.memory == Memory::gpu && desc.size <= k_placed_max && initial.size() == desc.size) {
        b.resource = create_placed_buffer(desc.size, flags, desc.name, b.placed);
    }
    if (b.resource == nullptr) {
        b.resource = create_committed_buffer(heap, desc.size, state, flags, desc.name);
        if (b.resource != nullptr) {
            ++m_counts.allocations;
        }
    }
    if (b.resource == nullptr) {
        return {};
    }
    ++m_counts.created;
    if (desc.memory != Memory::gpu) {
        void* mapped = nullptr;
        const D3D12_RANGE no_read{0, 0};
        if (!check(b.resource->Map(0, desc.memory == Memory::readback ? nullptr : &no_read, &mapped),
                   "Map(buffer)")) {
            return {};
        }
        b.mapped = static_cast<u8*>(mapped);
    }

    // Views first: once a copy into the buffer is recorded, a failure must
    // retire it (destroy) rather than drop it under the GPU.
    bool ok = true;
    if (has(desc.usage, BufferUsage::shader_read)) {
        b.read = m_shader_heap.allocate();
        ok = b.read != k_no_descriptor;
        if (ok) {
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = DXGI_FORMAT_R32_TYPELESS;
            srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Buffer.NumElements = static_cast<UINT>(desc.size / 4);
            srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            m_device->CreateShaderResourceView(b.resource.Get(), &srv, m_shader_heap.cpu(b.read));
        }
    }
    if (ok && has(desc.usage, BufferUsage::shader_write)) {
        b.write = m_shader_heap.allocate();
        ok = b.write != k_no_descriptor;
        if (ok) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = DXGI_FORMAT_R32_TYPELESS;
            uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            uav.Buffer.NumElements = static_cast<UINT>(desc.size / 4);
            uav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            m_device->CreateUnorderedAccessView(b.resource.Get(), nullptr, &uav,
                                                m_shader_heap.cpu(b.write));
        }
    }

    if (ok && !initial.empty()) {
        if (b.mapped != nullptr) {
            std::memcpy(b.mapped, initial.data(), initial.size());
        } else if (m_recording) {
            // Inside a frame: staged in the frame's memory and copied by its
            // upload list, which runs before the frame's own list. Nothing
            // waits. COMMON promotes to COPY_DEST for the copy and decays back
            // when the upload list's own submission ends, so the tracked
            // state (common) holds for the frame's list.
            // Large data goes in pieces, one copy each, so it fits the
            // chunks already there.
            ID3D12GraphicsCommandList* list = upload_list();
            ok = list != nullptr;
            u64 done = 0;
            while (ok && done < initial.size()) {
                const StagingPiece piece = stage_piece(initial.size() - done);
                ok = piece.staging.data != nullptr && piece.size > 0;
                if (ok) {
                    std::memcpy(piece.staging.data, initial.data() + done,
                                static_cast<usize>(piece.size));
                    list->CopyBufferRegion(b.resource.Get(), done, piece.staging.resource,
                                           piece.staging.offset, piece.size);
                    done += piece.size;
                }
            }
            if (ok) {
                m_stats.upload_bytes += initial.size();
            }
        } else {
            DeferredCopy copy;
            u8* const held = m_frame_index > 0 ? stage_deferred(initial.size(), copy) : nullptr;
            if (held != nullptr) {
                // Between frames: copied by the next frame's upload list (m_deferred). Nothing waits.
                std::memcpy(held, initial.data(), initial.size());
                copy.to = b.resource;
                m_deferred.push_back(std::move(copy));
            } else {
                // Load time (no frame yet), or too much held already: a staging buffer of its
                // own, and wait for the copy (and for those held, which begin_immediate submits
                // first).
                ComPtr<ID3D12Resource> staging =
                    create_committed_buffer(D3D12_HEAP_TYPE_UPLOAD, initial.size(), D3D12_RESOURCE_STATE_GENERIC_READ,
                                            D3D12_RESOURCE_FLAG_NONE, "staging");
                void* mapped = nullptr;
                const D3D12_RANGE no_read{0, 0};
                ok = staging != nullptr && check(staging->Map(0, &no_read, &mapped), "Map(staging)");
                if (ok) {
                    std::memcpy(mapped, initial.data(), initial.size());
                    staging->Unmap(0, nullptr);
                    ID3D12GraphicsCommandList* list = begin_immediate();
                    // Buffers start in COMMON, which promotes to COPY_DEST for a copy.
                    list->CopyBufferRegion(b.resource.Get(), 0, staging.Get(), 0, initial.size());
                    // Back in COMMON after the queue finished: that is our state.
                    ok = submit_immediate();
                }
            }
        }
    }
    const BufferHandle handle = m_buffers.add(std::move(b));
    if (!ok) {
        destroy(handle);
        return {};
    }
    return handle;
}

void D3D12Device::destroy(BufferHandle handle) {
    if (!handle.valid()) {
        return;
    }
    DxBuffer b = m_buffers.take(handle);
    // (Never copied into after all: its memory may be another buffer's by the next frame.)
    const auto pending = std::find_if(m_deferred.begin(), m_deferred.end(),
                                      [&b](const DeferredCopy& copy) { return copy.to.Get() == b.resource.Get(); });
    if (pending != m_deferred.end()) {
        m_deferred.erase(pending); // (its place in the chunk goes with the chunk)
        if (m_deferred.empty()) {
            // Nothing left to copy: the chunks, which the GPU never saw, go now (nothing else
            // would let them go until a copy came that was kept).
            m_counts.released += m_deferred_chunks.size();
            m_deferred_chunks.clear();
            m_deferred_bytes = 0;
        }
    }
    Retired r;
    r.resource = std::move(b.resource);
    r.placed = b.placed;
    r.shader_slots = {b.read, b.write, k_no_descriptor};
    retire(std::move(r));
}

BufferHandle D3D12Device::create_transient_chunk(u32 size) {
    BufferDesc desc;
    desc.size = size;
    desc.memory = Memory::upload;
    desc.usage = BufferUsage::shader_read;
    desc.name = "transient";
    return create_buffer(desc, {});
}

// --- Textures ------------------------------------------------------------------------

bool D3D12Device::write_texture(TextureHandle h, u32 mip, u32 first_row, std::span<const u8> rows) {
    DxTexture* t = m_textures.get(h);
    const char* problem = !m_recording ? "write_texture outside a frame"
                          : t == nullptr ? "write_texture: a dead texture"
                          : t->state != ResourceState::common || t->barrier_frame == m_frames
                              ? "write_texture: the texture is not in its common state (or was moved this frame)"
                                                              : write_texture_problem(t->desc, mip, first_row, rows.size());
    if (problem != nullptr) {
        log_error("rhi", problem);
        return false;
    }
    if (m_lost) {
        return false;
    }
    const D3D12_RESOURCE_DESC rd = t->resource->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT level{};
    m_device->GetCopyableFootprints(&rd, mip, 1, 0, &level, nullptr, nullptr, nullptr);
    const usize row = static_cast<usize>(level_row_bytes(t->desc.format, std::max(t->desc.width >> mip, 1u)));
    const u32 count = static_cast<u32>(rows.size() / row);
    const u32 block = is_block_compressed(t->desc.format) ? 4u : 1u;
    const u64 pitch = level.Footprint.RowPitch;
    const Staging staged = stage(pitch * count);
    ID3D12GraphicsCommandList* list = staged.data != nullptr ? upload_list() : nullptr;
    if (list == nullptr) {
        return false;
    }
    for (u32 y = 0; y < count; ++y) {
        std::memcpy(staged.data + static_cast<usize>(y) * pitch, rows.data() + static_cast<usize>(y) * row, row);
    }
    m_stats.upload_bytes += rows.size();
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = staged.resource;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Offset = staged.offset; // a multiple of 512, as placement needs
    src.PlacedFootprint.Footprint = level.Footprint;
    // The rows given (whole blocks; the footprint's height is the level's,
    // in whole blocks too).
    src.PlacedFootprint.Footprint.Height = std::min(count * block, level.Footprint.Height - first_row * block);
    src.PlacedFootprint.Footprint.Depth = 1;
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = t->resource.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = mip;
    const auto to_copy = transition(t->resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->ResourceBarrier(1, &to_copy);
    list->CopyTextureRegion(&dst, 0, first_row * block, 0, &src, nullptr);
    const auto back = transition(t->resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    list->ResourceBarrier(1, &back);
    return true;
}

bool D3D12Device::copy_texture_levels(TextureHandle dst_handle, u32 dst_mip, TextureHandle src_handle, u32 src_mip,
                                      u32 count) {
    DxTexture* d = m_textures.get(dst_handle);
    DxTexture* s = m_textures.get(src_handle);
    const char* problem = !m_recording ? "copy_texture_levels outside a frame"
                          : d == nullptr || s == nullptr || d == s ? "copy_texture_levels: a dead texture, or one into itself"
                          : d->state != ResourceState::common || s->state != ResourceState::common ||
                                    d->barrier_frame == m_frames || s->barrier_frame == m_frames
                              ? "copy_texture_levels: a texture is not in its common state (or was moved this frame)"
                              : copy_levels_problem(d->desc, dst_mip, s->desc, src_mip, count);
    if (problem != nullptr) {
        log_error("rhi", problem);
        return false;
    }
    if (m_lost) {
        return false;
    }
    ID3D12GraphicsCommandList* list = upload_list();
    if (list == nullptr) {
        return false;
    }
    const D3D12_RESOURCE_BARRIER before[] = {
        transition(d->resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST),
        transition(s->resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE)};
    list->ResourceBarrier(2, before);
    for (u32 i = 0; i < count; ++i) {
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = d->resource.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.SubresourceIndex = dst_mip + i;
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = s->resource.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.SubresourceIndex = src_mip + i;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    const D3D12_RESOURCE_BARRIER after[] = {
        transition(d->resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON),
        transition(s->resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON)};
    list->ResourceBarrier(2, after);
    return true;
}

TextureHandle D3D12Device::create_texture(const TextureDesc& desc, std::span<const u8> initial) {
    const char* problem = texture_desc_problem(desc);
    if (problem == nullptr) {
        problem = texture_contents_problem(desc, initial.size());
    }
    if (problem != nullptr) {
        log_error("rhi", std::string(problem) + " (" + desc.name + ")");
        return {};
    }
    if (m_lost) {
        return {};
    }

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = desc.width;
    rd.Height = desc.height;
    rd.DepthOrArraySize = static_cast<UINT16>(desc.layers);
    rd.MipLevels = static_cast<UINT16>(desc.mips);
    rd.Format = resource_format(desc.format);
    rd.SampleDesc.Count = desc.samples;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (desc.samples > 1) {
        // Asked first: a format this GPU cannot multisample is refused here,
        // not by the debug layer.
        D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels{};
        levels.Format = is_depth(desc.format) ? DXGI_FORMAT_D32_FLOAT : target_format(desc.format);
        levels.SampleCount = desc.samples;
        if (FAILED(m_device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels, sizeof(levels))) ||
            levels.NumQualityLevels == 0) {
            log_error("rhi", std::string("d3d12: this GPU cannot multisample the format of '") + desc.name + "'");
            return {};
        }
    }
    if (has(desc.usage, TextureUsage::render_target)) {
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    }
    if (has(desc.usage, TextureUsage::depth_target)) {
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        if (!has(desc.usage, TextureUsage::sampled)) {
            rd.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
        }
    }
    if (has(desc.usage, TextureUsage::shader_write)) {
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    DxTexture t;
    t.desc = desc;
    t.desc.name = m_labels.keep(desc.name);
    if (!check_gpu(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd,
                                                     D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                     IID_PPV_ARGS(&t.resource)),
                   "CreateCommittedResource(texture)")) {
        return {};
    }
    ++m_counts.created;
    ++m_counts.allocations;
    t.resource->SetName(widen(desc.name).c_str());

    if (!initial.empty()) {
        // Every subresource (layer after layer, each mip after mip), laid
        // out in the staging memory as the copy needs.
        const u32 subresources = desc.mips * desc.layers;
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(subresources);
        UINT64 total = 0;
        m_device->GetCopyableFootprints(&rd, 0, subresources, 0, footprints.data(), nullptr, nullptr, &total);
        // Inside a frame: the frame's staging memory and upload list, no
        // wait. Outside: a staging buffer of its own, waited for.
        ComPtr<ID3D12Resource> own_staging;
        ID3D12Resource* staging = nullptr;
        u64 staging_offset = 0;
        u8* data = nullptr; // at staging_offset
        ID3D12GraphicsCommandList* list = nullptr;
        if (m_recording) {
            const Staging staged = stage(total);
            list = staged.data != nullptr ? upload_list() : nullptr;
            if (list == nullptr) {
                return {}; // nothing recorded yet: the texture can go at once
            }
            staging = staged.resource;
            staging_offset = staged.offset; // a multiple of 512, as placement needs
            data = staged.data;
            m_stats.upload_bytes += initial.size();
        } else {
            own_staging = create_committed_buffer(D3D12_HEAP_TYPE_UPLOAD, total,
                                                  D3D12_RESOURCE_STATE_GENERIC_READ,
                                                  D3D12_RESOURCE_FLAG_NONE, "texture staging");
            void* mapped = nullptr;
            const D3D12_RANGE no_read{0, 0};
            if (own_staging == nullptr ||
                !check(own_staging->Map(0, &no_read, &mapped), "Map(staging)")) {
                return {};
            }
            staging = own_staging.Get();
            data = static_cast<u8*>(mapped);
        }
        usize from = 0;
        for (u32 i = 0; i < subresources; ++i) {
            const u32 mip = i % desc.mips;
            const u32 w = std::max(desc.width >> mip, 1u);
            const u32 h = std::max(desc.height >> mip, 1u);
            const usize row = static_cast<usize>(level_row_bytes(desc.format, w));
            const u32 rows = level_rows(desc.format, h);
            for (u32 y = 0; y < rows; ++y) {
                std::memcpy(data + footprints[i].Offset + static_cast<usize>(y) * footprints[i].Footprint.RowPitch,
                            initial.data() + from + static_cast<usize>(y) * row, row);
            }
            from += row * rows;
        }
        if (own_staging != nullptr) {
            own_staging->Unmap(0, nullptr);
            list = begin_immediate();
        }
        // Textures do not decay: back to COMMON explicitly, as tracked.
        const auto to_copy = transition(t.resource.Get(), D3D12_RESOURCE_STATE_COMMON,
                                        D3D12_RESOURCE_STATE_COPY_DEST);
        list->ResourceBarrier(1, &to_copy);
        for (u32 i = 0; i < subresources; ++i) {
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource = t.resource.Get();
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.SubresourceIndex = i;
            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource = staging;
            src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            src.PlacedFootprint = footprints[i];
            src.PlacedFootprint.Offset += staging_offset;
            list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        const auto back = transition(t.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                     D3D12_RESOURCE_STATE_COMMON);
        list->ResourceBarrier(1, &back);
        if (own_staging != nullptr && !submit_immediate()) {
            return {};
        }
    }

    bool ok = true;
    if (has(desc.usage, TextureUsage::sampled)) {
        t.read = m_shader_heap.allocate();
        ok = ok && t.read != k_no_descriptor;
        if (ok) {
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = view_format(desc.format);
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            if (desc.samples > 1) {
                srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
            } else if (desc.array) {
                srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                srv.Texture2DArray.MipLevels = desc.mips;
                srv.Texture2DArray.ArraySize = desc.layers;
            } else {
                srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                srv.Texture2D.MipLevels = desc.mips;
            }
            m_device->CreateShaderResourceView(t.resource.Get(), &srv, m_shader_heap.cpu(t.read));
        }
    }
    if (ok && has(desc.usage, TextureUsage::shader_write)) {
        t.write = m_shader_heap.allocate();
        ok = t.write != k_no_descriptor;
        if (ok) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = write_view_format(desc.format);
            uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            m_device->CreateUnorderedAccessView(t.resource.Get(), nullptr, &uav,
                                                m_shader_heap.cpu(t.write));
        }
    }
    if (ok && has(desc.usage, TextureUsage::render_target)) {
        t.rtv = m_rtv_heap.allocate();
        ok = t.rtv != k_no_descriptor;
        if (ok) {
            D3D12_RENDER_TARGET_VIEW_DESC rtv{};
            rtv.Format = target_format(desc.format);
            rtv.ViewDimension = desc.samples > 1 ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
            m_device->CreateRenderTargetView(t.resource.Get(), &rtv, m_rtv_heap.cpu(t.rtv));
            if (desc.format == Format::rgba8_srgb) {
                t.ui_rtv = m_rtv_heap.allocate();
                ok = t.ui_rtv != k_no_descriptor;
                if (ok) {
                    rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                    m_device->CreateRenderTargetView(t.resource.Get(), &rtv,
                                                     m_rtv_heap.cpu(t.ui_rtv));
                }
            } else {
                t.ui_rtv = t.rtv; // shared slot: freed once, see destroy
            }
        }
    }
    if (ok && has(desc.usage, TextureUsage::depth_target)) {
        t.dsv = m_dsv_heap.allocate();
        ok = t.dsv != k_no_descriptor;
        if (ok) {
            D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
            dsv.Format = DXGI_FORMAT_D32_FLOAT;
            dsv.ViewDimension = desc.samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
            m_device->CreateDepthStencilView(t.resource.Get(), &dsv, m_dsv_heap.cpu(t.dsv));
        }
    }
    const TextureHandle handle = m_textures.add(std::move(t));
    if (!ok) {
        destroy(handle);
        return {};
    }
    return handle;
}

void D3D12Device::destroy(TextureHandle handle) {
    if (!handle.valid()) {
        return;
    }
    DxTexture t = m_textures.take(handle);
    Retired r;
    r.resource = std::move(t.resource);
    r.shader_slots = {t.read, t.write, k_no_descriptor};
    r.rtv_slots = {t.rtv, t.ui_rtv != t.rtv ? t.ui_rtv : k_no_descriptor};
    r.dsv_slot = t.dsv;
    retire(std::move(r));
}

TextureHandle D3D12Device::add_swap_chain_texture(ComPtr<ID3D12Resource> resource, u32 width,
                                                  u32 height, bool hdr) {
    DxTexture t;
    t.desc.width = width;
    t.desc.height = height;
    t.desc.format = hdr ? Format::rgb10a2_unorm : Format::rgba8_srgb;
    t.desc.usage = TextureUsage::render_target;
    t.desc.name = m_labels.keep("back buffer");
    t.state = ResourceState::present;
    t.rtv = m_rtv_heap.allocate();
    t.ui_rtv = m_rtv_heap.allocate();
    if (t.rtv == k_no_descriptor || t.ui_rtv == k_no_descriptor) {
        m_rtv_heap.free(t.rtv);
        m_rtv_heap.free(t.ui_rtv);
        return {};
    }
    D3D12_RENDER_TARGET_VIEW_DESC rtv{};
    rtv.Format = hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    m_device->CreateRenderTargetView(resource.Get(), &rtv, m_rtv_heap.cpu(t.rtv));
    // (HDR10: the UI writes the same PQ values through the same view.)
    rtv.Format = hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    m_device->CreateRenderTargetView(resource.Get(), &rtv, m_rtv_heap.cpu(t.ui_rtv));
    t.resource = std::move(resource);
    return m_textures.add(std::move(t));
}

void D3D12Device::remove_swap_chain_texture(TextureHandle handle) {
    // Called after a wait for idle: free at once, the swap chain needs its
    // buffers released before ResizeBuffers.
    if (!handle.valid() || m_textures.get(handle) == nullptr) {
        return;
    }
    DxTexture t = m_textures.take(handle);
    m_rtv_heap.free(t.rtv);
    m_rtv_heap.free(t.ui_rtv);
}

// --- Pipelines -----------------------------------------------------------------------

namespace {

// One subobject of a pipeline state stream, laid out as d3dx12's
// CD3DX12_PIPELINE_STATE_STREAM_SUBOBJECT: the type, then the value, aligned
// to a pointer. The padding that alignment adds is the point (C4324).
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, typename T>
struct alignas(void*) StreamSubobject {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = Type;
    T value{};
};

// Mesh shader pipelines are only made through streams.
struct MeshPipelineStream {
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> root;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> ms;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> ps;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> blend;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> sample_mask;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> raster;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> depth;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> targets;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> depth_format;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> sample;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE> topology;
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace

PipelineHandle D3D12Device::create_pipeline(const GraphicsPipelineDesc& desc) {
    GIANT_ASSERT(desc.color_count <= k_max_color_targets, "too many colour targets");
    GIANT_ASSERT(desc.depth == DepthMode::none || is_depth(desc.depth_format),
                 "depth testing needs a depth format");
    GIANT_ASSERT(desc.samples == 1 || desc.samples == 4 || desc.samples == 8,
                 "a pipeline draws 1, 4 or 8 samples a pixel");
    const bool mesh = desc.geometry == GeometryStage::mesh;
    const ShaderCode geometry = mesh ? desc.mesh : desc.vertex;
    if (geometry.empty() || desc.pixel.empty()) {
        log_error("rhi", std::string("d3d12: pipeline '") + desc.name +
                             "' has no shader code (built without GIANT_COMPILE_SHADERS?)");
        return {};
    }
    if (mesh && !m_info.mesh_shaders) {
        log_error("rhi", std::string("d3d12: pipeline '") + desc.name +
                             "' needs mesh shaders, which this GPU lacks");
        return {};
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = m_root.Get();
    pso.VS = {desc.vertex.data(), desc.vertex.size()};
    pso.PS = {desc.pixel.data(), desc.pixel.size()};
    pso.BlendState.IndependentBlendEnable = desc.blend == BlendMode::weighted_transparency ? TRUE : FALSE;
    for (u32 i = 0; i < desc.color_count; ++i) {
        auto& blend = pso.BlendState.RenderTarget[i];
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        blend.LogicOp = D3D12_LOGIC_OP_NOOP;
        if (desc.blend == BlendMode::alpha) {
            blend.BlendEnable = TRUE;
            blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
            blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
            blend.BlendOp = D3D12_BLEND_OP_ADD;
            blend.SrcBlendAlpha = D3D12_BLEND_ONE;
            blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
            blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        } else if (desc.blend == BlendMode::weighted_transparency) {
            blend.BlendEnable = TRUE;
            blend.SrcBlend = i == 0 ? D3D12_BLEND_ONE : D3D12_BLEND_ZERO;
            blend.DestBlend = i == 0 ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_COLOR;
            blend.BlendOp = D3D12_BLEND_OP_ADD;
            blend.SrcBlendAlpha = i == 0 ? D3D12_BLEND_ONE : D3D12_BLEND_ZERO;
            blend.DestBlendAlpha = i == 0 ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
            blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
        pso.RTVFormats[i] = target_format(desc.color_formats[i]);
    }
    pso.SampleMask = UINT_MAX;
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = desc.cull == CullMode::none   ? D3D12_CULL_MODE_NONE
                                   : desc.cull == CullMode::back ? D3D12_CULL_MODE_BACK
                                                                 : D3D12_CULL_MODE_FRONT;
    pso.RasterizerState.FrontCounterClockwise = TRUE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.DepthStencilState.DepthEnable = desc.depth != DepthMode::none;
    pso.DepthStencilState.DepthWriteMask = desc.depth == DepthMode::test_write || desc.depth == DepthMode::write
                                               ? D3D12_DEPTH_WRITE_MASK_ALL
                                               : D3D12_DEPTH_WRITE_MASK_ZERO;
    pso.DepthStencilState.DepthFunc = desc.depth == DepthMode::write ? D3D12_COMPARISON_FUNC_ALWAYS
                                                                     : D3D12_COMPARISON_FUNC_GREATER; // reverse-Z
    pso.DSVFormat = desc.depth_format != Format::unknown ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = desc.color_count;
    pso.SampleDesc.Count = desc.samples;
    pso.RasterizerState.MultisampleEnable = desc.samples > 1 ? TRUE : FALSE;
    DxPipeline p;
    if (mesh) {
        ComPtr<ID3D12Device2> device2;
        if (!check(m_device.As(&device2), "ID3D12Device2")) {
            return {};
        }
        MeshPipelineStream stream;
        stream.root.value = m_root.Get();
        stream.ms.value = {desc.mesh.data(), desc.mesh.size()};
        stream.ps.value = pso.PS;
        stream.blend.value = pso.BlendState;
        stream.sample_mask.value = pso.SampleMask;
        stream.raster.value = pso.RasterizerState;
        stream.depth.value = pso.DepthStencilState;
        stream.targets.value.NumRenderTargets = pso.NumRenderTargets;
        for (u32 i = 0; i < 8; ++i) {
            stream.targets.value.RTFormats[i] = pso.RTVFormats[i];
        }
        stream.depth_format.value = pso.DSVFormat;
        stream.sample.value = pso.SampleDesc;
        stream.topology.value = pso.PrimitiveTopologyType;
        D3D12_PIPELINE_STATE_STREAM_DESC stream_desc{sizeof(stream), &stream};
        if (!check_gpu(device2->CreatePipelineState(&stream_desc, IID_PPV_ARGS(&p.state)), desc.name)) {
            return {};
        }
    } else if (!check_gpu(m_device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&p.state)),
                          desc.name)) {
        return {};
    }
    p.state->SetName(widen(desc.name).c_str());
    p.mesh = mesh;
    p.color_formats = desc.color_formats;
    p.color_count = desc.color_count;
    p.depth_format = desc.depth_format;
    p.samples = desc.samples;
    return m_pipelines.add(std::move(p));
}

PipelineHandle D3D12Device::create_pipeline(const ComputePipelineDesc& desc) {
    if (desc.compute.empty()) {
        log_error("rhi", std::string("d3d12: pipeline '") + desc.name + "' has no shader code");
        return {};
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = m_root.Get();
    pso.CS = {desc.compute.data(), desc.compute.size()};
    DxPipeline p;
    p.compute = true;
    if (!check_gpu(m_device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&p.state)), desc.name)) {
        return {};
    }
    p.state->SetName(widen(desc.name).c_str());
    return m_pipelines.add(std::move(p));
}

void D3D12Device::destroy(PipelineHandle handle) {
    if (!handle.valid()) {
        return;
    }
    DxPipeline p = m_pipelines.take(handle);
    Retired r;
    r.pipeline = std::move(p.state);
    retire(std::move(r));
}

// --- Swap chains ---------------------------------------------------------------------

std::unique_ptr<SwapChain> D3D12Device::create_swap_chain(const SwapChainDesc& desc) {
    GIANT_ASSERT(desc.buffer_count >= 2 && desc.buffer_count <= k_max_back_buffers,
                 "2 or 3 back buffers");
    if (desc.native_window == nullptr) {
        log_error("rhi", "d3d12: a swap chain needs a window handle");
        return nullptr;
    }
    auto sc = std::make_unique<D3D12SwapChain>();
    sc->device = this;
    sc->buffer_count = desc.buffer_count;
    sc->vsync = desc.vsync;
    sc->allow_tearing = m_tearing_supported && !desc.vsync;

    DXGI_SWAP_CHAIN_DESC1 sc_desc{};
    sc_desc.Width = desc.width;
    sc_desc.Height = desc.height;
    sc_desc.Format = k_swap_chain_format;
    sc_desc.SampleDesc.Count = 1;
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.BufferCount = desc.buffer_count;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc_desc.Flags = sc->allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    const HWND hwnd = static_cast<HWND>(desc.native_window);
    ComPtr<IDXGISwapChain1> sc1;
    if (!check(m_factory->CreateSwapChainForHwnd(m_queue.Get(), hwnd, &sc_desc, nullptr, nullptr,
                                                 &sc1),
               "CreateSwapChainForHwnd")) {
        return nullptr;
    }
    m_factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    if (!check(sc1.As(&sc->swap_chain), "IDXGISwapChain3") || !sc->acquire_buffers()) {
        return nullptr;
    }
    sc->valid = true;
    sc->window = hwnd;
    sc->hdr_wanted = desc.hdr;
    sc->look_at_screen();
    sc->match_buffers();
    return sc;
}

void D3D12SwapChain::look_at_screen() {
    if (window == nullptr) {
        return;
    }
    // Cheap most times: the window's screen, by the monitor it is most on.
    // The outputs are walked only when that changed or the factory went
    // stale (HDR switched on in Windows, a screen plugged in: a factory
    // made before keeps telling of the screens as they were).
    const HMONITOR now_on = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    const bool fresh = device->m_factory->IsCurrent() != FALSE;
    if (fresh && now_on == monitor && monitor != nullptr) {
        return;
    }
    if (!fresh) {
        ComPtr<IDXGIFactory6> remade;
        if (SUCCEEDED(CreateDXGIFactory2(device->m_factory_flags, IID_PPV_ARGS(&remade)))) {
            device->m_factory = std::move(remade);
        }
        refused_on = nullptr; // (the screen's mode may have changed: worth trying again)
    }
    monitor = now_on;
    // That screen's output, on any adapter (a laptop's may hang off the other GPU).
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; device->m_factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
            ComPtr<IDXGIOutput6> output6;
            DXGI_OUTPUT_DESC1 desc{};
            if (FAILED(output.As(&output6)) || FAILED(output6->GetDesc1(&desc)) || desc.Monitor != now_on) {
                continue;
            }
            screen.hdr_capable = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            screen.peak_nits = desc.MaxLuminance;
            screen.full_frame_nits = desc.MaxFullFrameLuminance;
            return;
        }
    }
    // (Not found: what was known is kept.)
}

bool D3D12SwapChain::match_buffers() {
    const bool want = hdr_wanted && screen.hdr_capable && refused_on != monitor;
    if (want == hdr_on && valid) {
        return false;
    }
    device->wait_idle();
    if (device->device_lost()) {
        return false;
    }
    const UINT flags = allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    const auto make = [&](bool hdr) {
        release_buffers();
        hdr_on = hdr;
        // (The size kept: the window's own may have changed, and is the next resize's.)
        if (!device->check_gpu(swap_chain->ResizeBuffers(buffer_count, m_width, m_height,
                                                         hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : k_swap_chain_format, flags),
                               "ResizeBuffers (HDR)")) {
            return false;
        }
        return acquire_buffers();
    };
    valid = make(want);
    if (valid && want) {
        // Asked only once the buffers are 10-bit: DXGI answers for the format they are.
        UINT support = 0;
        if (FAILED(swap_chain->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, &support)) ||
            (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0) {
            log_warning("rhi", "d3d12: the screen is in HDR mode but the swap chain cannot show HDR10 there; SDR");
            refused_on = monitor; // not tried again on this screen until the screens change
            valid = make(false);
        }
    }
    if (valid) {
        device->check_gpu(swap_chain->SetColorSpace1(hdr_on ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                                            : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709),
                          "SetColorSpace1");
        log_info("rhi", hdr_on ? "d3d12: HDR10 output on" : "d3d12: SDR output");
    } else {
        log_error("rhi", "d3d12: switching the back buffers for HDR failed; frames are skipped until the next "
                         "successful resize");
    }
    return true;
}

void D3D12SwapChain::set_hdr(bool on) {
    GIANT_ASSERT(!device->recording(), "set_hdr inside a frame");
    if (on == hdr_wanted) {
        return;
    }
    hdr_wanted = on;
    if (on) {
        look_at_screen();
    }
    match_buffers();
}

bool D3D12SwapChain::refresh_display() {
    GIANT_ASSERT(!device->recording(), "refresh_display inside a frame");
    look_at_screen();
    return match_buffers();
}

D3D12SwapChain::~D3D12SwapChain() {
    // The GPU may still be presenting from these buffers.
    if (device != nullptr) {
        device->wait_idle();
        release_buffers();
    }
}

bool D3D12SwapChain::acquire_buffers() {
    DXGI_SWAP_CHAIN_DESC1 desc{};
    swap_chain->GetDesc1(&desc);
    m_width = desc.Width;
    m_height = desc.Height;
    for (u32 i = 0; i < buffer_count; ++i) {
        ComPtr<ID3D12Resource> buffer;
        if (!check(swap_chain->GetBuffer(i, IID_PPV_ARGS(&buffer)), "GetBuffer")) {
            return false;
        }
        textures[i] = device->add_swap_chain_texture(std::move(buffer), m_width, m_height, hdr_on);
        if (!textures[i].valid()) {
            return false;
        }
    }
    return true;
}

void D3D12SwapChain::release_buffers() {
    for (TextureHandle& texture : textures) {
        device->remove_swap_chain_texture(texture);
        texture = {};
    }
}

void D3D12SwapChain::resize(u32 width, u32 height) {
    GIANT_ASSERT(!device->recording(), "resize inside a frame");
    // Same size is a no-op, unless the last resize failed: then retry.
    if (width == 0 || height == 0 || (valid && width == m_width && height == m_height)) {
        return;
    }
    device->wait_idle();
    if (device->device_lost()) {
        valid = false; // the GPU may still hold the buffers: leave them alone
        return;
    }
    release_buffers();
    const UINT flags = allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    valid = device->check_gpu(
                swap_chain->ResizeBuffers(buffer_count, width, height, DXGI_FORMAT_UNKNOWN, flags),
                "ResizeBuffers") &&
            acquire_buffers();
    if (!valid) {
        log_error("rhi", "d3d12: swap chain resize failed; frames are skipped until the next "
                         "successful resize");
    }
}

// --- Frames --------------------------------------------------------------------------

CommandList* D3D12Device::begin_frame(SwapChain* swap_chain) {
    GIANT_ASSERT(!m_recording, "begin_frame while another frame is recording");
    auto* sc = static_cast<D3D12SwapChain*>(swap_chain);
    if (m_lost || (sc != nullptr && !sc->valid)) {
        return nullptr;
    }
    Frame& frame = m_frame_slots[m_frame_index % k_frames];
    // This slot's allocator and transient memory may still be in use (not since end_frame
    // waits for the frame before; kept as the slots' own guard).
    const auto wait_start = std::chrono::steady_clock::now();
    wait_for(frame.fence);
    const auto waited = std::chrono::steady_clock::now();
    m_wait_ms = std::chrono::duration<float, std::milli>(waited - wait_start).count();
    if (m_lost) {
        return nullptr;
    }
    free_retired();
    collect_timings(); // this slot's, if no newer frame finished
    for (TransientChunk& chunk : frame.chunks) {
        chunk.used = 0;
    }
    for (StagingChunk& chunk : frame.staging) {
        chunk.used = 0;
    }
    // Chunks grown past the ones made at init stay for reuse; only those
    // unused for a long while go (rarely: after a burst, not per frame).
    const u64 now = m_frame_index;
    m_counts.released += std::erase_if(frame.staging, [now](const StagingChunk& chunk) {
        return !chunk.kept && now - chunk.last_used > k_staging_trim_frames;
    });
    m_release_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - waited).count();
    frame.timed_frame = 0;
    frame.upload_timed = false;
    frame.timings.clear();
    frame.upload_allocator->Reset();
    frame.allocator->Reset();
    m_list->Reset(frame.allocator.Get(), nullptr);
    bind_globals(m_list.Get());
    if (timing()) {
        m_list->EndQuery(frame.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, k_query_frame_begin);
    }
    if (sc != nullptr) {
        sc->current = sc->swap_chain->GetCurrentBackBufferIndex();
    }
    m_swap_chain = sc;
    m_recording = true;
    m_stats = {};
    m_commands.begin(m_list.Get(), &frame);
    // What was created with data since the last frame, copied before this frame's own list
    // (kept for the next frame if the upload list cannot be had).
    if (!m_deferred.empty()) {
        if (ID3D12GraphicsCommandList* list = upload_list()) {
            record_deferred(list, true);
        }
    }
    return &m_commands;
}

void D3D12Device::end_frame() {
    GIANT_ASSERT(m_recording, "end_frame without begin_frame");
    if (m_swap_chain != nullptr) {
        m_commands.barrier(m_swap_chain->current_texture(), ResourceState::present);
    }
    m_commands.end(); // ends any timing scope left open
    Frame& frame = recording_frame();
    if (timing()) {
        m_list->EndQuery(frame.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, k_query_frame_end);
        m_list->ResolveQueryData(frame.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                                 k_query_frame_begin, 2, frame.timing_readback.Get(),
                                 u64{k_query_frame_begin} * sizeof(u64));
        const UINT scopes = static_cast<UINT>(frame.timings.size()) * 2;
        if (scopes > 0) {
            m_list->ResolveQueryData(frame.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                                     k_query_first_scope, scopes, frame.timing_readback.Get(),
                                     u64{k_query_first_scope} * sizeof(u64));
        }
    }
    m_recording = false;
    // A frame goes to the GPU only once the frame before it is done there:
    // at most one frame's work queued at a time; the CPU still records the
    // next frame while the GPU draws this one. Sent while the frame before
    // still ran, about half the launches lost sun shadow pages for a frame
    // (blinking shadows, ~10 a minute on an RTX 5090); nothing on the GPU
    // side (a queue wait, full barriers at the start of the lists) stopped
    // it, a CPU wait here or anywhere earlier in the frame did. What the
    // two frames clashed over is not known: the engine now relies on the
    // frame before being done when a frame is sent. GPU-bound, it costs the
    // gap between frames (~1% at 51 fps, 4K); CPU-bound, the frame before is
    // long done and it costs nothing.
    const u64 previous = m_frame_slots[(m_frame_index + k_frames - 1) % k_frames].fence;
    if (previous != 0 && !m_lost) {
        const auto wait_start = std::chrono::steady_clock::now();
        wait_for(previous);
        m_wait_ms += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - wait_start).count();
        if (!m_lost) {
            ++m_counts.frame_waits;
        }
    }
    ++m_frame_index;
    // The frame's uploads first, in a submission of their own: the buffers
    // they copied into decay back to COMMON when it ends, before the frame's
    // list runs, as the tracked states say. Same queue, so in order; no wait.
    if (m_upload_open) {
        m_upload_open = false;
        if (frame.upload_timed) {
            m_upload_list->ResolveQueryData(frame.queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                                            k_query_upload_begin, 1, frame.timing_readback.Get(),
                                            u64{k_query_upload_begin} * sizeof(u64));
        }
        // (Not sent once the device is lost, a hang found by the wait above too.)
        if (check_gpu(m_upload_list->Close(), "Close(upload)") && !m_lost) {
            ID3D12CommandList* uploads[] = {m_upload_list.Get()};
            m_queue->ExecuteCommandLists(1, uploads);
        } else {
            // The frame's list would read resources never filled, and the
            // upload's start time was never written: stop using the device.
            frame.upload_timed = false;
            if (!m_lost) {
                log_error("rhi", "d3d12: the frame's upload list failed; treating the device as lost");
                m_lost = true;
            }
        }
    }
    if (check_gpu(m_list->Close(), "Close") && !m_lost) {
        ID3D12CommandList* lists[] = {m_list.Get()};
        m_queue->ExecuteCommandLists(1, lists);
    } else if (!m_lost) {
        // The frame's work never ran: nothing it copied or drew may be taken as done.
        log_error("rhi", "d3d12: the frame's command list failed; treating the device as lost");
        m_lost = true;
    }
    decay_buffer_states();
    if (m_swap_chain != nullptr) {
        const UINT interval = m_swap_chain->vsync ? 1 : 0;
        const UINT flags = m_swap_chain->allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;
        check_gpu(m_swap_chain->swap_chain->Present(interval, flags), "Present");
    }
    // (Signalled also once lost, so destruction waits for what was sent; but a lost frame keeps no
    // fence: frames_finished and wait_for_frame never report it done.)
    const u64 fence = signal();
    frame.fence = m_lost ? 0 : fence;
    frame.number = m_frames + 1; // (++m_frames below)
    if (frame.fence != 0 && timing()) {
        frame.timed_frame = m_frame_index; // read once the fence is reached
    }
    for (Retired& r : m_retired_this_frame) {
        // A failed signal (0, device lost) keeps them until destruction.
        r.fence = frame.fence != 0 ? frame.fence : ~u64{0};
        m_retired.push_back(std::move(r));
    }
    m_retired_this_frame.clear();
    m_swap_chain = nullptr;
    m_stats.wait_ms = m_wait_ms;
    m_stats.release_ms = m_release_ms;
    m_last_stats = m_stats;
    ++m_frames;
}

u64 D3D12Device::frames_finished() {
    if (m_lost) {
        return 0;
    }
    const u64 done = m_fence->GetCompletedValue();
    if (done == ~u64{0}) {
        // The device was removed (its fence reads all ones): nothing it wrote is to be read.
        m_lost = true;
        char reason[16];
        std::snprintf(reason, sizeof(reason), "0x%08lX", static_cast<unsigned long>(m_device->GetDeviceRemovedReason()));
        log_error("rhi", std::string("d3d12: GPU device lost (fence; reason ") + reason + ")");
        return 0;
    }
    // Frames older than the slots' are done (a slot is reused only once its frame finished, and a
    // frame is sent only once the frame before it finished); a slot's frame is done once its fence
    // passed. The same queue runs frames in order.
    u64 finished = m_frames;
    for (const Frame& frame : m_frame_slots) {
        if (frame.number != 0 && (frame.fence == 0 || frame.fence > done)) {
            finished = std::min(finished, frame.number - 1);
        }
    }
    return finished;
}

bool D3D12Device::wait_for_frame(u64 number) {
    GIANT_ASSERT(!m_recording, "wait_for_frame inside a frame");
    if (m_lost || number == 0 || number > m_frames) {
        return false;
    }
    for (const Frame& frame : m_frame_slots) {
        if (frame.number == number) {
            wait_for(frame.fence); // (an older frame than the slots' is done already)
        }
    }
    return !m_lost && frames_finished() >= number;
}

bool D3D12Device::invalidate_readback(BufferHandle handle, u64 bytes) {
    DxBuffer* b = m_buffers.get(handle);
    GIANT_ASSERT(b != nullptr && b->desc.memory == Memory::readback && bytes <= b->desc.size,
                 "invalidate_readback: a live readback buffer, at most its size");
    if (b == nullptr || m_lost || b->desc.memory != Memory::readback || bytes > b->desc.size) {
        return false;
    }
    // The buffer is mapped for its life; a second Map (counted) with the range read makes the GPU's
    // writes visible to the CPU, and Unmap with nothing written takes the count back. The pointer
    // stays the one kept.
    void* again = nullptr;
    const D3D12_RANGE range{0, static_cast<SIZE_T>(bytes)};
    if (!check_gpu(b->resource->Map(0, &range, &again), "Map(readback ring)")) {
        return false;
    }
    GIANT_ASSERT(again == b->mapped, "invalidate_readback: a readback heap maps at one address");
    const D3D12_RANGE none{0, 0};
    b->resource->Unmap(0, &none);
    return true;
}

bool D3D12Device::read_texture_into(TextureHandle handle, std::vector<u8>& pixels) {
    GIANT_ASSERT(!m_recording, "read_texture inside a frame");
    pixels.clear();
    DxTexture* t = m_textures.get(handle);
    GIANT_ASSERT(t != nullptr, "read_texture: dead texture");
    if (t == nullptr || m_lost) {
        return false;
    }
    if (is_block_compressed(t->desc.format) || t->desc.samples != 1) {
        log_error("rhi", "read_texture cannot read block-compressed or multisampled textures");
        return false;
    }
    wait_idle(); // the texture's last writes must be done
    const D3D12_RESOURCE_DESC rd = t->resource->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 total = 0;
    m_device->GetCopyableFootprints(&rd, 0, 1, 0, &footprint, nullptr, nullptr, &total);
    // (The GPU idle: the one kept from the read before is free to reuse.)
    if (m_texture_readback == nullptr || m_texture_readback_bytes < total) {
        m_texture_readback.Reset();
        m_texture_readback_bytes = 0;
        m_texture_readback = create_committed_buffer(D3D12_HEAP_TYPE_READBACK, total,
                                                     D3D12_RESOURCE_STATE_COPY_DEST,
                                                     D3D12_RESOURCE_FLAG_NONE, "texture readback");
        if (m_texture_readback == nullptr) {
            return false;
        }
        m_texture_readback_bytes = total;
    }
    ID3D12Resource* readback = m_texture_readback.Get();
    ID3D12GraphicsCommandList* list = begin_immediate();
    const D3D12_RESOURCE_STATES before = to_d3d(t->state);
    if (before != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        const auto b = transition(t->resource.Get(), before, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &b);
    }
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = footprint;
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = t->resource.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    if (before != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        const auto b = transition(t->resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, before);
        list->ResourceBarrier(1, &b);
    }
    if (!submit_immediate()) {
        return false;
    }
    void* mapped = nullptr;
    const D3D12_RANGE read_range{0, static_cast<SIZE_T>(total)};
    if (!check(readback->Map(0, &read_range, &mapped), "Map(readback)")) {
        return false;
    }
    const usize row = static_cast<usize>(t->desc.width) * bytes_per_pixel(t->desc.format);
    pixels.resize(row * t->desc.height); // (its storage kept: no allocation when it holds enough)
    for (u32 y = 0; y < t->desc.height; ++y) {
        std::memcpy(pixels.data() + static_cast<usize>(y) * row,
                    static_cast<const u8*>(mapped) + footprint.Offset +
                        static_cast<usize>(y) * footprint.Footprint.RowPitch,
                    row);
    }
    const D3D12_RANGE no_write{0, 0};
    readback->Unmap(0, &no_write);
    return true;
}

std::vector<u8> D3D12Device::read_buffer(BufferHandle handle) {
    GIANT_ASSERT(!m_recording, "read_buffer inside a frame");
    DxBuffer* b = m_buffers.get(handle);
    GIANT_ASSERT(b != nullptr, "read_buffer: dead buffer");
    if (b == nullptr || m_lost) {
        return {};
    }
    wait_idle();
    if (b->mapped != nullptr) {
        return {b->mapped, b->mapped + b->desc.size};
    }
    ComPtr<ID3D12Resource> readback = create_committed_buffer(
        D3D12_HEAP_TYPE_READBACK, b->desc.size, D3D12_RESOURCE_STATE_COPY_DEST,
        D3D12_RESOURCE_FLAG_NONE, "buffer readback");
    if (readback == nullptr) {
        return {};
    }
    ID3D12GraphicsCommandList* list = begin_immediate();
    const D3D12_RESOURCE_STATES before = to_d3d(b->state);
    if (before != D3D12_RESOURCE_STATE_COPY_SOURCE && before != D3D12_RESOURCE_STATE_COMMON) {
        const auto t = transition(b->resource.Get(), before, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &t);
    }
    list->CopyBufferRegion(readback.Get(), 0, b->resource.Get(), 0, b->desc.size);
    if (before != D3D12_RESOURCE_STATE_COPY_SOURCE && before != D3D12_RESOURCE_STATE_COMMON) {
        const auto t = transition(b->resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, before);
        list->ResourceBarrier(1, &t);
    }
    if (!submit_immediate()) {
        return {};
    }
    void* mapped = nullptr;
    const D3D12_RANGE read_range{0, static_cast<SIZE_T>(b->desc.size)};
    if (!check(readback->Map(0, &read_range, &mapped), "Map(readback)")) {
        return {};
    }
    std::vector<u8> bytes(static_cast<const u8*>(mapped),
                          static_cast<const u8*>(mapped) + b->desc.size);
    const D3D12_RANGE no_write{0, 0};
    readback->Unmap(0, &no_write);
    return bytes;
}

// --- Command list --------------------------------------------------------------------

void D3D12CommandList::begin(ID3D12GraphicsCommandList* list, Frame* frame) {
    m_list = list;
    m_list6.Reset();
    if (m_device.mesh_signature() != nullptr) {
        list->QueryInterface(IID_PPV_ARGS(&m_list6));
    }
    m_frame = frame;
    m_in_pass = false;
    m_pipeline = {};
    m_push_dwords = 0;
    m_open_timings.clear();
}

void D3D12CommandList::end() {
    GIANT_ASSERT(!m_in_pass, "end_frame inside a render pass");
    GIANT_ASSERT(m_open_timings.empty(), "end_frame with a timing scope still open");
    while (!m_open_timings.empty()) {
        end_timing(); // so every resolved query was written
    }
    m_list = nullptr;
    m_frame = nullptr;
}

void D3D12CommandList::begin_timing(const char* name) {
    GIANT_ASSERT(name != nullptr, "a timing scope needs a name");
    if (!m_device.timing()) {
        m_open_timings.push_back(k_untimed);
        return;
    }
    if (m_frame->timings.size() >= k_max_gpu_timings) {
        if (!m_timings_logged) {
            m_timings_logged = true;
            log_warning("rhi", "more than " + std::to_string(k_max_gpu_timings) +
                                   " GPU timing scopes in a frame; the rest are not timed");
        }
        m_open_timings.push_back(k_untimed);
        return;
    }
    const u32 index = static_cast<u32>(m_frame->timings.size());
    m_frame->timings.push_back({name != nullptr ? name : "?", 0.0f});
    m_list->EndQuery(m_frame->queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                     k_query_first_scope + 2 * index);
    m_open_timings.push_back(index);
}

void D3D12CommandList::end_timing() {
    GIANT_ASSERT(!m_open_timings.empty(), "end_timing without begin_timing");
    if (m_open_timings.empty()) {
        return;
    }
    const u32 index = m_open_timings.back();
    m_open_timings.pop_back();
    if (index != k_untimed) {
        m_list->EndQuery(m_frame->queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                         k_query_first_scope + 2 * index + 1);
    }
}

void D3D12CommandList::barrier(BufferHandle handle, ResourceState state) {
    GIANT_ASSERT(!m_in_pass, "barriers belong outside render passes");
    DxBuffer* b = m_device.buffer(handle);
    GIANT_ASSERT(b != nullptr, "barrier on a dead buffer");
    if (b == nullptr || b->desc.memory != Memory::gpu) {
        GIANT_ASSERT(b == nullptr, "upload and readback buffers keep their state");
        return;
    }
    if (b->state == state) {
        if (state == ResourceState::shader_write) {
            const auto uav = uav_barrier(b->resource.Get());
            m_list->ResourceBarrier(1, &uav);
            ++m_device.stats().barriers;
        }
        return;
    }
    const auto t = transition(b->resource.Get(), to_d3d(b->state), to_d3d(state));
    m_list->ResourceBarrier(1, &t);
    if (b->state == ResourceState::common) {
        m_device.track_decay(handle);
    }
    b->state = state;
    ++m_device.stats().barriers;
}

void D3D12CommandList::barrier(TextureHandle handle, ResourceState state) {
    GIANT_ASSERT(!m_in_pass, "barriers belong outside render passes");
    DxTexture* t = m_device.texture(handle);
    GIANT_ASSERT(t != nullptr, "barrier on a dead texture");
    if (t == nullptr) {
        return;
    }
    if (t->state == state) {
        if (state == ResourceState::shader_write) {
            const auto uav = uav_barrier(t->resource.Get());
            m_list->ResourceBarrier(1, &uav);
            ++m_device.stats().barriers;
        }
        return;
    }
    const auto b = transition(t->resource.Get(), to_d3d(t->state), to_d3d(state));
    m_list->ResourceBarrier(1, &b);
    t->state = state;
    t->barrier_frame = m_device.frames_completed();
    ++m_device.stats().barriers;
}

void D3D12CommandList::begin_render_pass(const RenderPassDesc& desc) {
    GIANT_ASSERT(!m_in_pass, "render passes do not nest");
    GIANT_ASSERT(desc.color_count <= k_max_color_targets, "too many colour targets");
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, k_max_color_targets> rtvs{};
    m_pass_width = 0;
    m_pass_height = 0;
    for (u32 i = 0; i < desc.color_count; ++i) {
        DxTexture* t = m_device.texture(desc.colors[i].texture);
        GIANT_ASSERT(t != nullptr && t->rtv != k_no_descriptor,
                     "render pass needs live render targets");
        if (t == nullptr) {
            return;
        }
        barrier(desc.colors[i].texture, ResourceState::render_target);
        rtvs[i] = m_device.rtv(t->rtv);
        if (m_pass_width == 0) {
            m_pass_width = t->desc.width;
            m_pass_height = t->desc.height;
        }
    }
    D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
    const bool has_depth = desc.depth.texture.valid();
    if (has_depth) {
        DxTexture* t = m_device.texture(desc.depth.texture);
        GIANT_ASSERT(t != nullptr && t->dsv != k_no_descriptor, "render pass needs a live depth target");
        if (t == nullptr) {
            return;
        }
        barrier(desc.depth.texture, ResourceState::depth_write);
        dsv = m_device.dsv(t->dsv);
        if (m_pass_width == 0) {
            m_pass_width = t->desc.width;
            m_pass_height = t->desc.height;
        }
    }
    if (desc.color_count == 0 && !has_depth) {
        // No targets: the shaders write buffers; the pass gives the size.
        GIANT_ASSERT(desc.width > 0 && desc.height > 0 && desc.width <= 16384 && desc.height <= 16384,
                     "a render pass without targets needs a size (at most 16384)");
        m_pass_width = desc.width;
        m_pass_height = desc.height;
    }
    m_list->OMSetRenderTargets(desc.color_count, desc.color_count > 0 ? rtvs.data() : nullptr, FALSE,
                               has_depth ? &dsv : nullptr);
    for (u32 i = 0; i < desc.color_count; ++i) {
        if (desc.colors[i].load == LoadOp::clear) {
            const Color& c = desc.colors[i].clear;
            const float rgba[4] = {c.r, c.g, c.b, c.a};
            m_list->ClearRenderTargetView(rtvs[i], rgba, 0, nullptr);
        }
    }
    if (has_depth && desc.depth.load == LoadOp::clear) {
        m_list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, desc.depth.clear_depth, 0, 0,
                                      nullptr);
    }
    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(m_pass_width),
                                  static_cast<float>(m_pass_height), 0.0f, 1.0f};
    m_list->RSSetViewports(1, &viewport);
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(m_pass_width), static_cast<LONG>(m_pass_height)};
    m_list->RSSetScissorRects(1, &scissor);
    m_in_pass = true;
}

void D3D12CommandList::end_render_pass() {
    GIANT_ASSERT(m_in_pass, "end_render_pass without begin_render_pass");
    m_in_pass = false;
}

void D3D12CommandList::set_pipeline(PipelineHandle handle) {
    DxPipeline* p = m_device.pipeline(handle);
    GIANT_ASSERT(p != nullptr, "set_pipeline: dead pipeline");
    if (p == nullptr) {
        return;
    }
    m_list->SetPipelineState(p->state.Get());
    {
        wchar_t probe_name[128] = L"?";
        UINT probe_size = sizeof(probe_name) - sizeof(wchar_t);
        p->state->GetPrivateData(WKPDID_D3DDebugObjectNameW, &probe_size, probe_name);
        const std::string probe = narrow(probe_name);
        static const std::string skips = [] {
            char text[2048] = "";
            GetEnvironmentVariableA("GIANT_PROBE_SKIP", text, sizeof(text));
            return std::string(text);
        }();
        // "|a|b|": those left out; "!|a|b|": only those drawn.
        const bool named = skips.find("|" + probe + "|") != std::string::npos;
        g_probe_skip = !skips.empty() && (skips[0] == '!' ? !named : named);
        static std::set<std::string> seen;
        if (seen.insert(probe).second) {
            log_info("rhi", "probe: pipeline |" + probe + "|" + (g_probe_skip ? " left out" : ""));
        }
    }
    m_pipeline = handle;
    m_pipeline_compute = p->compute;
    m_pipeline_mesh = p->mesh;
}

void D3D12CommandList::set_push_constants(const void* data, u32 bytes) {
    GIANT_ASSERT(bytes <= k_max_push_constant_bytes && bytes % 4 == 0,
                 "push constants: at most 128 bytes, a multiple of 4");
    std::memcpy(m_push.data(), data, bytes);
    m_push_dwords = bytes / 4;
}

void D3D12CommandList::flush_push(bool compute) {
    if (m_push_dwords == 0) {
        return;
    }
    if (compute) {
        m_list->SetComputeRoot32BitConstants(0, m_push_dwords, m_push.data(), 0);
    } else {
        m_list->SetGraphicsRoot32BitConstants(0, m_push_dwords, m_push.data(), 0);
    }
}

void D3D12CommandList::set_scissor(u32 x, u32 y, u32 width, u32 height) {
    GIANT_ASSERT(m_in_pass, "set_scissor outside a render pass");
    const D3D12_RECT rect{static_cast<LONG>(x), static_cast<LONG>(y),
                          static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
    m_list->RSSetScissorRects(1, &rect);
}

void D3D12CommandList::check_graphics(bool mesh) const {
    GIANT_ASSERT(m_in_pass && m_pipeline.valid() && !m_pipeline_compute,
                 "draw needs a render pass and a graphics pipeline");
    GIANT_ASSERT(m_pipeline_mesh == mesh, mesh ? "dispatch_mesh needs a mesh shader pipeline"
                                               : "draws need a vertex shader pipeline");
}

ID3D12Resource* D3D12CommandList::args_resource(BufferHandle args, u64 offset, u64 bytes) {
    DxBuffer* b = m_device.buffer(args);
    GIANT_ASSERT(b != nullptr && has(b->desc.usage, BufferUsage::indirect) &&
                     b->desc.memory == Memory::gpu,
                 "indirect arguments need a live gpu buffer with BufferUsage::indirect");
    if (b == nullptr) {
        return nullptr;
    }
    GIANT_ASSERT(b->state == ResourceState::indirect_argument,
                 "barrier the arguments to indirect_argument first");
    GIANT_ASSERT(offset % 4 == 0 && offset + bytes <= b->desc.size,
                 "indirect arguments: offset unaligned or past the buffer");
    return offset % 4 == 0 && offset + bytes <= b->desc.size ? b->resource.Get() : nullptr;
}

void D3D12CommandList::dispatch_mesh(u32 x, u32 y, u32 z) {
    GIANT_ASSERT(x <= 65535 && y <= 65535 && z <= 65535 && u64{x} * y * z <= (u64{1} << 22),
                 "dispatch_mesh: at most 65535 groups per dimension and 2^22 in all");
    check_graphics(true);
    if (m_list6 == nullptr) {
        return;
    }
    flush_push(false);
    if (!g_probe_skip) m_list6->DispatchMesh(x, y, z);
    ++m_device.stats().draws;
}

void D3D12CommandList::draw_indirect(BufferHandle args, u64 offset) {
    check_graphics(false);
    if (ID3D12Resource* r = args_resource(args, offset, sizeof(D3D12_DRAW_ARGUMENTS))) {
        flush_push(false);
        if (!g_probe_skip) m_list->ExecuteIndirect(m_device.draw_signature(), 1, r, offset, nullptr, 0);
        ++m_device.stats().draws;
    }
}

void D3D12CommandList::dispatch_indirect(BufferHandle args, u64 offset) {
    GIANT_ASSERT(!m_in_pass && m_pipeline.valid() && m_pipeline_compute,
                 "dispatch needs a compute pipeline, outside render passes");
    if (ID3D12Resource* r = args_resource(args, offset, sizeof(D3D12_DISPATCH_ARGUMENTS))) {
        flush_push(true);
        if (!g_probe_skip) m_list->ExecuteIndirect(m_device.dispatch_signature(), 1, r, offset, nullptr, 0);
        ++m_device.stats().dispatches;
    }
}

void D3D12CommandList::dispatch_mesh_indirect(BufferHandle args, u64 offset) {
    check_graphics(true);
    if (ID3D12Resource* r = args_resource(args, offset, sizeof(D3D12_DISPATCH_MESH_ARGUMENTS))) {
        flush_push(false);
        if (!g_probe_skip) m_list->ExecuteIndirect(m_device.mesh_signature(), 1, r, offset, nullptr, 0);
        ++m_device.stats().draws;
    }
}

void D3D12CommandList::draw(u32 vertex_count, u32 instance_count, u32 first_vertex) {
    check_graphics(false);
    flush_push(false);
    if (!g_probe_skip) m_list->DrawInstanced(vertex_count, instance_count, first_vertex, 0);
    ++m_device.stats().draws;
}

void D3D12CommandList::set_index_buffer(BufferHandle handle, u64 offset) {
    DxBuffer* b = m_device.buffer(handle);
    GIANT_ASSERT(b != nullptr && has(b->desc.usage, BufferUsage::index),
                 "set_index_buffer needs a live buffer with BufferUsage::index");
    if (b == nullptr) {
        return;
    }
    D3D12_INDEX_BUFFER_VIEW view{};
    view.BufferLocation = b->resource->GetGPUVirtualAddress() + offset;
    view.SizeInBytes = static_cast<UINT>(b->desc.size - offset);
    view.Format = DXGI_FORMAT_R32_UINT;
    m_list->IASetIndexBuffer(&view);
}

void D3D12CommandList::draw_indexed(u32 index_count, u32 instance_count, u32 first_index,
                                    i32 vertex_offset) {
    check_graphics(false);
    flush_push(false);
    if (!g_probe_skip) m_list->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, 0);
    ++m_device.stats().draws;
}

void D3D12CommandList::dispatch(u32 x, u32 y, u32 z) {
    GIANT_ASSERT(!m_in_pass && m_pipeline.valid() && m_pipeline_compute,
                 "dispatch needs a compute pipeline, outside render passes");
    flush_push(true);
    if (!g_probe_skip) m_list->Dispatch(x, y, z);
    ++m_device.stats().dispatches;
}

void D3D12CommandList::copy_buffer(BufferHandle dst, u64 dst_offset, BufferHandle src,
                                   u64 src_offset, u64 bytes) {
    GIANT_ASSERT(!m_in_pass, "copy inside a render pass");
    DxBuffer* d = m_device.buffer(dst);
    DxBuffer* s = m_device.buffer(src);
    GIANT_ASSERT(d != nullptr && s != nullptr, "copy_buffer: dead buffer");
    if (d == nullptr || s == nullptr) {
        return;
    }
    GIANT_ASSERT(dst_offset + bytes <= d->desc.size && src_offset + bytes <= s->desc.size,
                 "copy_buffer out of bounds");
    m_list->CopyBufferRegion(d->resource.Get(), dst_offset, s->resource.Get(), src_offset, bytes);
}

bool D3D12CommandList::copy_to_readback(BufferHandle dst, TextureHandle src) {
    GIANT_ASSERT(!m_in_pass, "copy inside a render pass");
    DxBuffer* d = m_device.buffer(dst);
    DxTexture* t = m_device.texture(src);
    GIANT_ASSERT(d != nullptr && t != nullptr, "copy_to_readback: a dead buffer or texture");
    if (d == nullptr || t == nullptr) {
        return false;
    }
    GIANT_ASSERT(d->desc.memory == Memory::readback, "copy_to_readback: into a readback buffer");
    const u64 pitch = readback_row_pitch(t->desc.format, t->desc.width);
    if (d->desc.memory != Memory::readback || is_block_compressed(t->desc.format) || t->desc.samples != 1 ||
        d->desc.size < readback_bytes(t->desc.format, t->desc.width, t->desc.height)) {
        log_error("rhi", "copy_to_readback: a readback buffer of readback_bytes, a texture neither "
                         "block-compressed nor multisampled");
        return false;
    }
    // The texture to COPY_SOURCE and, after the copy, back to the state it was in (as
    // read_texture_into does: a texture used without a barrier, sampled ones in COMMON, stays
    // usable); a readback heap buffer stays in COPY_DEST, its only state.
    const ResourceState before = t->state;
    barrier(src, ResourceState::copy_source);
    const D3D12_RESOURCE_DESC rd = t->resource->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    m_device.device()->GetCopyableFootprints(&rd, 0, 1, 0, &footprint, nullptr, nullptr, nullptr);
    // (The texture's own format and size; rows at the pitch the buffer was sized by: a multiple of
    // D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, at least the footprint's own, from offset 0.)
    static_assert(k_readback_row_alignment == u64{D3D12_TEXTURE_DATA_PITCH_ALIGNMENT});
    GIANT_ASSERT(footprint.Footprint.RowPitch <= pitch, "copy_to_readback: the readback pitch is under D3D12's");
    footprint.Offset = 0;
    footprint.Footprint.RowPitch = static_cast<UINT>(pitch);
    D3D12_TEXTURE_COPY_LOCATION to{};
    to.pResource = d->resource.Get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint = footprint;
    D3D12_TEXTURE_COPY_LOCATION from{};
    from.pResource = t->resource.Get();
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = 0;
    m_list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    if (before != ResourceState::copy_source) {
        const auto back = transition(t->resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, to_d3d(before));
        m_list->ResourceBarrier(1, &back);
        t->state = before;
        ++m_device.stats().barriers;
    }
    return true;
}

TransientMemory D3D12CommandList::allocate(u32 bytes) {
    GIANT_ASSERT(bytes > 0 && bytes <= k_max_transient_allocation,
                 "transient allocations are 1 byte to 256 MiB");
    if (bytes == 0 || bytes > k_max_transient_allocation) {
        return {};
    }
    const u32 aligned = (bytes + (k_transient_alignment - 1)) & ~(k_transient_alignment - 1);
    TransientChunk* chunk = nullptr;
    for (TransientChunk& c : m_frame->chunks) {
        if (u64{c.used} + aligned <= c.size) {
            chunk = &c;
            break;
        }
    }
    if (chunk == nullptr) {
        const u32 size = std::max(k_transient_chunk_bytes, aligned);
        const BufferHandle buffer = m_device.create_transient_chunk(size);
        if (!buffer.valid()) {
            return {};
        }
        m_frame->chunks.push_back({buffer, size, 0});
        chunk = &m_frame->chunks.back();
    }
    DxBuffer* b = m_device.buffer(chunk->buffer);
    TransientMemory memory;
    memory.buffer = chunk->buffer;
    memory.descriptor = b->read;
    memory.offset = chunk->used;
    memory.data = b->mapped + chunk->used;
    memory.size = bytes;
    chunk->used += aligned;
    m_device.stats().transient_bytes += aligned;
    return memory;
}

void D3D12CommandList::draw_ui(TextureHandle target, const UiFrame& ui) {
    GIANT_ASSERT(!m_in_pass, "draw_ui opens its own pass");
    DxTexture* t = m_device.texture(target);
    GIANT_ASSERT(t != nullptr && t->ui_rtv != k_no_descriptor &&
                     (t->desc.format == Format::rgba8_unorm || t->desc.format == Format::rgba8_srgb ||
                      t->desc.format == Format::rgb10a2_unorm),
                 "draw_ui needs a live rgba8 or rgb10a2 render target");
    if (t == nullptr) {
        return;
    }
    const bool hdr = t->desc.format == Format::rgb10a2_unorm;
    const float paper_white =
        std::isfinite(ui.paper_white_nits) ? std::clamp(ui.paper_white_nits, 80.0f, 1000.0f) : 200.0f;
    u64 vertex_count = 0;
    u64 index_count = 0;
    for (const UiDrawList& list : ui.lists) {
        vertex_count += list.vertices.size();
        index_count += list.indices.size();
    }
    if (vertex_count == 0 || index_count == 0) {
        return;
    }
    const TransientMemory vertices = allocate(static_cast<u32>(vertex_count * sizeof(UiVertex)));
    const TransientMemory indices = allocate(static_cast<u32>(index_count * sizeof(u32)));
    if (vertices.data == nullptr || indices.data == nullptr) {
        return;
    }
    u64 v_at = 0;
    u64 i_at = 0;
    for (const UiDrawList& list : ui.lists) {
        if (!list.vertices.empty()) {
            std::memcpy(vertices.data + v_at * sizeof(UiVertex), list.vertices.data(),
                        list.vertices.size_bytes());
        }
        if (!list.indices.empty()) {
            std::memcpy(indices.data + i_at * sizeof(u32), list.indices.data(),
                        list.indices.size_bytes());
        }
        v_at += list.vertices.size();
        i_at += list.indices.size();
    }

    // Sampled textures must be readable before the pass (barriers belong
    // outside it); a texture drawn into earlier this frame is not yet.
    for (const UiDrawList& list : ui.lists) {
        for (const UiDrawCommand& cmd : list.commands) {
            const TextureHandle texture = texture_from_ui_id(cmd.texture);
            const DxTexture* tex = m_device.texture(texture);
            GIANT_ASSERT(tex != nullptr && tex->read != k_no_descriptor &&
                             tex->desc.format == Format::rgba8_unorm && !(texture == target),
                         "UI command needs a live, sampled rgba8_unorm texture (not the target)");
            if (tex != nullptr && tex->read != k_no_descriptor && !(texture == target) &&
                tex->state != ResourceState::shader_read) {
                barrier(texture, ResourceState::shader_read);
            }
        }
    }
    barrier(target, ResourceState::render_target);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_device.rtv(t->ui_rtv);
    m_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const float w = static_cast<float>(t->desc.width);
    const float h = static_cast<float>(t->desc.height);
    const D3D12_VIEWPORT viewport{0.0f, 0.0f, w, h, 0.0f, 1.0f};
    m_list->RSSetViewports(1, &viewport);
    set_pipeline(hdr ? m_device.ui_hdr_pipeline() : m_device.ui_pipeline());

    struct UiPush {
        float scale[2];
        float offset[2];
        u32 vertices;
        u32 vertex_base;
        u32 indices;
        u32 index_base;
        u32 texture;
        u32 shade;
        float outline;
        u32 outline_color;
        float paper_white; // ui.slang: 0 for an rgba8 target
        u32 filter;        // the list's colour_filter
    };
    static_assert(sizeof(UiVertex) == 20, "ui.slang reads 20-byte vertices");

    u32 draws = 0;
    u64 list_vertex_base = 0;
    u64 list_index_base = 0;
    for (const UiDrawList& list : ui.lists) {
        for (const UiDrawCommand& cmd : list.commands) {
            if (static_cast<u64>(cmd.first_index) + cmd.index_count > list.indices.size()) {
                GIANT_ASSERT(false, "UI command reads past its indices");
                continue;
            }
            const u32 texture = m_device.read_descriptor(texture_from_ui_id(cmd.texture));
            if (texture == k_no_descriptor) {
                GIANT_ASSERT(false, "UI command uses a dead texture");
                continue;
            }
            const float x0 = std::max(cmd.clip_min_x, 0.0f);
            const float y0 = std::max(cmd.clip_min_y, 0.0f);
            const float x1 = std::min(cmd.clip_max_x, w);
            const float y1 = std::min(cmd.clip_max_y, h);
            if (cmd.index_count == 0 || x1 <= x0 || y1 <= y0) {
                continue;
            }
            const D3D12_RECT scissor{static_cast<LONG>(x0), static_cast<LONG>(y0),
                                     static_cast<LONG>(std::ceil(x1)),
                                     static_cast<LONG>(std::ceil(y1))};
            m_list->RSSetScissorRects(1, &scissor);
            UiPush push{};
            push.scale[0] = 2.0f / w;
            push.scale[1] = -2.0f / h;
            push.offset[0] = -1.0f;
            push.offset[1] = 1.0f;
            push.vertices = vertices.descriptor;
            push.vertex_base = static_cast<u32>(
                vertices.offset + (list_vertex_base + cmd.vertex_offset) * sizeof(UiVertex));
            push.indices = indices.descriptor;
            push.index_base =
                static_cast<u32>(indices.offset + (list_index_base + cmd.first_index) * sizeof(u32));
            push.texture = texture;
            push.shade = static_cast<u32>(cmd.shade);
            push.outline = std::isfinite(cmd.outline) ? std::clamp(cmd.outline, 0.0f, 0.5f) : 0.0f;
            push.outline_color = cmd.outline_color;
            push.paper_white = hdr ? paper_white : 0.0f;
            // (A kind with no amount, or an amount with no kind: no filter, and the colour is not touched at all.)
            const u32 filter = list.colour_filter & 0xff03u;
            push.filter = (filter & 3u) != 0 && (filter >> 8) != 0 ? filter : 0u;
            set_push_constants(&push, sizeof(push));
            flush_push(false);
            if (!g_probe_skip) m_list->DrawInstanced(cmd.index_count, 1, 0, 0);
            ++draws;
        }
        list_vertex_base += list.vertices.size();
        list_index_base += list.indices.size();
    }
    m_device.stats().ui_draws += draws;
    m_device.stats().draws += draws;
}

} // namespace

std::unique_ptr<Device> create_d3d12_device(const DeviceDesc& desc) {
    auto device = std::make_unique<D3D12Device>();
    if (!device->init(desc)) {
        return nullptr;
    }
    return device;
}

} // namespace giant::rhi
