#include "shader/shader_cache.hpp"

#include <filesystem>
#include <fstream>

namespace xbridge::shader {

uint64_t fnv1a_64(const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

uint64_t PermutationKey::combined_hash() const {
    const uint64_t fields[5] = {
        vs_hash,
        ps_hash,
        cs_hash,
        static_cast<uint64_t>(rtv_format),
        static_cast<uint64_t>(flags)
    };
    return fnv1a_64(fields, sizeof(fields));
}

uint64_t ShaderPermutationRegistry::register_or_reuse(
    const PermutationKey& key,
    const std::string& label,
    bool& out_was_deduplicated) {
    const uint64_t h = key.combined_hash();
    ++stats_.total_requests;
    if (entries_.find(h) != entries_.end()) {
        out_was_deduplicated = true;
        ++stats_.deduplicated_hits;
        return h;
    }
    out_was_deduplicated = false;
    entries_.emplace(h, label);
    ++stats_.unique_permutations;
    return h;
}

bool load_binary_file(const std::string& path, std::vector<uint8_t>& out_bytes) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto sz = in.tellg();
    if (sz <= 0) return false;
    out_bytes.resize(static_cast<size_t>(sz));
    in.seekg(0, std::ios::beg);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(out_bytes.data()), sz));
}

bool save_binary_file(const std::string& path, const void* data, size_t size) {
    if (!data || size == 0) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    return static_cast<bool>(out);
}

bool load_cso_file(const std::string& path, ShaderBlob& out_blob) {
    if (!load_binary_file(path, out_blob.bytecode)) {
        return false;
    }
    out_blob.fnv1a_hash = fnv1a_64(out_blob.bytecode.data(), out_blob.bytecode.size());
    return true;
}

} // namespace xbridge::shader
