#pragma once

#include "chunk_codec.h"

#include <QtGlobal>

#include <unordered_map>

QT_BEGIN_NAMESPACE
class QFile;
QT_END_NAMESPACE

namespace industrial::storage::chunk {

class Directory {
public:
    // The caller has validated or encoded the batch. fileOffset points to its BAT1 header.
    Result<bool> addBatch(View batch, std::int64_t fileOffset);
    Result<std::vector<StoredSample>> query(QFile& file, const RangeQuery& range) const;
    std::vector<std::int64_t> boundaries(const RangeQuery& range) const;

private:
    struct Block {
        BlockInfo info;
        std::int64_t offset;
        std::shared_ptr<const RunDictionary> runs;
    };

    struct Point {
        std::string deviceId;
        std::vector<Block> blocks;
        bool ordered = true;
    };

    template <class Visitor>
    Result<bool> visit(const RangeQuery& range, Visitor&& visitor) const;

    std::unordered_map<std::string, Point> points_;
};

} // namespace industrial::storage::chunk
