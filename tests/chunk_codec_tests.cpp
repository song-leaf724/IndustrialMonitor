#include "chunk_codec.h"

#include <QtTest/QtTest>

#include <array>
#include <bit>

using namespace industrial::storage;
using namespace industrial::storage::chunk;
using industrial::core::SampleQuality;

namespace {
Bytes fromHex(const char* hex) {
    const auto data = QByteArray::fromHex(hex);
    return {data.begin(), data.end()};
}

// Independent fixture generated with Python struct.pack('<IQqdB', ...) and zlib.crc32.
const auto fixture = fromHex(
    "424154314c0000000100000001000000010000007bb4342d"
    "010072424c4b310100000021000000fefffffffffffffffeffffffffffffff"
    "010001000100010070646c5500000000efcdab8967452301feffffffffffffff"
    "000000000000f83f02bd7e4793454e443177550399");

void put32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes.at(offset + i) = static_cast<std::uint8_t>(value >> (8 * i));
}

void fixBatchCrc(Bytes& b) {
    put32(b, b.size() - 4, crc32(View(b).first(b.size() - 8)));
}
} // namespace

class ChunkCodecTests final : public QObject {
    Q_OBJECT
private slots:
    void portableFixture() {
        QCOMPARE(crc32(fromHex("313233343536373839")), 0xcbf43926u);
        QVERIFY(fileHeader() == fromHex("494d43310100020100000000f1ff063b"));
        const auto size = batchBytes(View(fixture).first(batchHeaderSize));
        QVERIFY2(size.ok, size.error.c_str());
        QCOMPARE(size.value, fixture.size());
        const std::array rows{StoredSample{
            "r", "d", {"p", -2, 0x0123456789abcdefULL, 1.5, SampleQuality::Stale}, "l", "U"}};
        const auto encoded = encode(rows, 256);
        QVERIFY2(encoded.ok, encoded.error.c_str());
        QVERIFY(encoded.value == fixture);
        const auto decoded = decode(fixture);
        QVERIFY2(decoded.ok, decoded.error.c_str());
        QCOMPARE(decoded.value.size(), std::size_t{1});
        const auto& sample = decoded.value.front().sample;
        QCOMPARE(sample.ts_ms, rows.front().sample.ts_ms);
        QCOMPARE(sample.seq, rows.front().sample.seq);
        QCOMPARE(sample.value, 1.5);
        QVERIFY(sample.quality == SampleQuality::Stale);
    }

    void rejectsIncompleteAndInconsistentData() {
        for (std::size_t n = 0; n < fixture.size(); ++n)
            QVERIFY(!decode(View(fixture).first(n)).ok);
        for (std::size_t pos = 0; pos < fixture.size(); ++pos) {
            auto damaged = fixture;
            damaged[pos] ^= 1;
            QVERIFY(!decode(damaged).ok);
        }

        auto bad = fixture;
        put32(bad, 4, 0xffffffffu);
        put32(bad, 20, crc32(View(bad).first(20)));
        QVERIFY(!batchBytes(View(bad).first(batchHeaderSize)).ok);

        // Valid outer CRC must not conceal a broken block or bad semantic fields.
        bad = fixture;
        bad[95] ^= 1;
        fixBatchCrc(bad);
        QVERIFY(!decode(bad).ok);
        for (const auto offset : {31, 35, 39, 55, 67, 95}) {
            bad = fixture;
            bad[offset] ^= 0x40; // count, length, min time, point length, run index, quality
            put32(bad, 96, crc32(View(bad).subspan(27, 69)));
            fixBatchCrc(bad);
            QVERIFY(!decode(bad).ok);
        }
    }

    void shortBlocksAndMultipleRuns() {
        std::vector<StoredSample> rows;
        for (std::uint64_t i = 0; i < 5; ++i)
            rows.push_back({i % 2 ? "a" : "b", "node", {"温度", 20, i, -0.0}, "温度", "℃"});
        const auto bytes = encode(rows, 2);
        QVERIFY2(bytes.ok, bytes.error.c_str());
        QCOMPARE(bytes.value.at(12), 3); // blocks of 2, 2, 1
        QCOMPARE(bytes.value.at(16), 2); // run dictionary entries
        const auto back = decode(bytes.value);
        QVERIFY2(back.ok, back.error.c_str());
        QCOMPARE(back.value.size(), rows.size());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            QCOMPARE(back.value[i].run_id, rows[i].run_id);
            QCOMPARE(back.value[i].sample.seq, rows[i].sample.seq);
            QCOMPARE(back.value[i].sample.point_id, rows[i].sample.point_id);
            QCOMPARE(std::bit_cast<std::uint64_t>(back.value[i].sample.value), std::uint64_t{1} << 63);
        }
        rows.front().label.assign(maxStringBytes + 1, 'x');
        QVERIFY(!encode(rows, 2).ok);
    }
};

QTEST_GUILESS_MAIN(ChunkCodecTests)
#include "chunk_codec_tests.moc"
