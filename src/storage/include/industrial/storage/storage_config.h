#pragma once

#include "industrial/storage/chunk_store.h"

namespace industrial::storage {

enum class Backend { Sqlite, Chunk };

struct StorageConfig {
    std::string database;
    Backend backend = Backend::Sqlite;
    std::shared_ptr<ChunkSnapshots> snapshots{};

    std::string samplePath() const {
        return backend == Backend::Chunk ? database + ".imc" : database;
    }
};

inline std::unique_ptr<SampleStore> makeStore(const StorageConfig& config) {
    return config.backend == Backend::Chunk ? makeChunkStore(256, config.snapshots) : makeSqliteStore();
}

Result<std::size_t> exportHistoryCsv(const StorageConfig& config, RangeQuery range,
                                     const std::string& csvPath, std::stop_token stop = {});

} // namespace industrial::storage
