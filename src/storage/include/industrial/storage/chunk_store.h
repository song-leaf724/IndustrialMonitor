#pragma once

#include "industrial/storage/sample_store.h"

#include <functional>

namespace industrial::storage {

// Share between a writer and readers that open their own SampleStore instances.
class ChunkSnapshots final {
public:
    ChunkSnapshots();
    ~ChunkSnapshots();

    // Path of the most recently preserved and removed incomplete tail, if any.
    std::string recoveryPath() const;

private:
    friend class ChunkStore;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Each successful nonempty append commits one batch, including short blocks.
// A read-only instance sees the complete batches present at open time.
std::unique_ptr<SampleStore> makeChunkStore(std::size_t blockSize = 256);
std::unique_ptr<SampleStore> makeChunkStore(std::size_t blockSize, std::shared_ptr<ChunkSnapshots> snapshots);

// Visit all matching rows in ascending order using one read-only snapshot. Return
// false if the visitor stops or cancellation is requested.
Result<bool> visitChunkRange(const std::string& path, std::shared_ptr<ChunkSnapshots> snapshots, RangeQuery range,
                            const std::function<bool(const StoredSample&)>& visit, std::stop_token stop);

} // namespace industrial::storage
