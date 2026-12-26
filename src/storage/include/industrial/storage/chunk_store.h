#pragma once

#include "industrial/storage/sample_store.h"

namespace industrial::storage {

// Each successful nonempty append commits one batch, including short blocks.
// A read-only instance sees the complete batches present at open time.
std::unique_ptr<SampleStore> makeChunkStore(std::size_t blockSize = 256);

} // namespace industrial::storage
