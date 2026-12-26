#pragma once

#include "industrial/storage/sample_store.h"

#include <string_view>

namespace industrial::storage::chunk {

using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;

inline constexpr std::size_t batchHeaderSize = 24;
inline constexpr std::size_t maxRows = 1'000'000;
inline constexpr std::size_t maxBodyBytes = 64 * 1024 * 1024;
inline constexpr std::size_t maxStringBytes = 4096;

std::uint32_t crc32(View bytes);
Bytes fileHeader();
// Validate the fixed header before allocating or reading the declared batch.
Result<std::size_t> batchBytes(View header);
Result<Bytes> encode(std::span<const StoredSample> rows, std::size_t blockSize);
Result<std::vector<StoredSample>> decode(View batch);

struct BlockInfo {
    std::int64_t minTs;
    std::int64_t maxTs;
    std::size_t length;
    std::uint32_t checksum;

    bool operator==(const BlockInfo&) const = default;
};

struct BlockDescriptor {
    BlockInfo info;
    std::size_t offset;
    std::string_view pointId;
    std::string_view deviceId;
};

using RunDictionary = std::vector<std::string>;

struct BatchDirectory {
    RunDictionary runs;
    std::vector<BlockDescriptor> blocks;
};

// Read only the dictionary and block descriptors of a validated batch.
// Descriptor string views refer to batch.
Result<BatchDirectory> describeBatch(View batch);
Result<std::vector<StoredSample>> decodeBlock(View bytes, const RunDictionary& runs,
                                              const BlockInfo& expected);

} // namespace industrial::storage::chunk
