#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace xbridge::shader {

struct ShaderBlob {
    std::vector<uint8_t> bytecode;
    uint64_t fnv1a_hash = 0;
};

struct PermutationKey {
    uint64_t vs_hash = 0;
    uint64_t ps_hash = 0;
    uint64_t cs_hash = 0;
    uint32_t rtv_format = 0;
    uint32_t flags = 0;

    [[nodiscard]] uint64_t combined_hash() const;
};

struct PermutationStats {
    uint32_t total_requests = 0;
    uint32_t unique_permutations = 0;
    uint32_t deduplicated_hits = 0;
};

// Content-addressed shader/PSO permutation deduplicator.
class ShaderPermutationRegistry {
public:
    uint64_t register_or_reuse(const PermutationKey& key, const std::string& label, bool& out_was_deduplicated);
    [[nodiscard]] PermutationStats stats() const noexcept { return stats_; }

private:
    std::unordered_map<uint64_t, std::string> entries_;
    PermutationStats stats_{};
};

bool load_cso_file(const std::string& path, ShaderBlob& out_blob);
uint64_t fnv1a_64(const void* data, size_t size);

bool load_binary_file(const std::string& path, std::vector<uint8_t>& out_bytes);
bool save_binary_file(const std::string& path, const void* data, size_t size);

} // namespace xbridge::shader
