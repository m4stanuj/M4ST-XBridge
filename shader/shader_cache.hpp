#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace xbridge::shader {

struct ShaderBlob {
    std::vector<uint8_t> bytecode;
    uint64_t fnv1a_hash = 0;
};

bool load_cso_file(const std::string& path, ShaderBlob& out_blob);
uint64_t fnv1a_64(const void* data, size_t size);

bool load_binary_file(const std::string& path, std::vector<uint8_t>& out_bytes);
bool save_binary_file(const std::string& path, const void* data, size_t size);

} // namespace xbridge::shader
