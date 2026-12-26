#pragma once

#include "industrial/storage/sample_store.h"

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

} // namespace industrial::storage::chunk
