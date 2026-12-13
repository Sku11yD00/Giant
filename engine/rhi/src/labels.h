// Private: keeps resource names for as long as the device lives.
#pragma once

#include "giant/core/log.h"
#include "giant/core/types.h"
#include "giant/rhi/rhi.h"

#include <algorithm>
#include <unordered_map>
#include <vector>

#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>

namespace giant::rhi {

// A BufferDesc's or TextureDesc's name is the caller's pointer, which may
// not outlive the call (a std::string's c_str()). The device keeps its own
// copy of each name, made once per different name, so describe() and
// live_resources() hand out names that stay good. Past k_max_names
// different names, the rest are kept as one "(more names)".
class Labels {
public:
    static constexpr usize k_max_names = 4096;

    const char* keep(const char* name) {
        const std::string_view text = name != nullptr ? std::string_view(name) : std::string_view("?");
        const std::lock_guard lock(m_mutex);
        auto it = m_names.find(text);
        if (it == m_names.end()) {
            if (m_names.size() >= k_max_names) {
                if (!m_full_logged) {
                    m_full_logged = true;
                    log_warning("rhi", "over 4096 different GPU resource names: the rest are kept as \"(more names)\" "
                                       "(give resources names from a fixed set)");
                }
                it = m_names.emplace("(more names)").first;
            } else {
                it = m_names.emplace(text).first;
            }
        }
        return it->c_str(); // nodes stay put: the pointer outlives rehashing
    }

private:
    struct Hash {
        using is_transparent = void;
        usize operator()(std::string_view s) const { return std::hash<std::string_view>{}(s); }
    };
    std::mutex m_mutex; // protects m_names and m_full_logged (the device is one thread's, but names are cheap to guard)
    std::unordered_set<std::string, Hash, std::equal_to<>> m_names;
    bool m_full_logged = false;
};

// Device::live_resources for a backend's pools of records with a `desc`
// (names kept by Labels, so equal names are the same pointer). Largest first.
template <typename Buffers, typename Textures>
std::vector<LiveResourceGroup> group_live(const Buffers& buffers, const Textures& textures) {
    std::vector<LiveResourceGroup> out;
    std::unordered_map<const char*, usize> at[2];
    const auto add = [&](const char* name, bool texture, u64 bytes) {
        const auto [it, made] = at[texture ? 1 : 0].try_emplace(name, out.size());
        if (made) {
            out.push_back({name, texture, 0, 0});
        }
        LiveResourceGroup& group = out[it->second];
        ++group.count;
        group.bytes += bytes;
    };
    buffers.for_each([&](auto, const auto& b) { add(b.desc.name, false, b.desc.size); });
    textures.for_each([&](auto, const auto& t) {
        add(t.desc.name, true, texture_bytes(t.desc) * std::max(t.desc.samples, 1u));
    });
    std::sort(out.begin(), out.end(), [](const LiveResourceGroup& a, const LiveResourceGroup& b) {
        return a.bytes != b.bytes ? a.bytes > b.bytes : std::string_view(a.name) < std::string_view(b.name);
    });
    return out;
}

} // namespace giant::rhi
