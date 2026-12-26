#include "industrial/storage/chunk_store.h"
#include "workload.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
template<class T>
T checked(industrial::core::Result<T> result) {
    if (!result.ok) throw std::runtime_error(result.error);
    return std::move(result.value);
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Verify chunk files against the deterministic W7 dataset.");
    parser.addHelpOption();
    parser.addOptions({
        {"samples", "Number of samples (1..1000000).", "count", "1000000"},
        {"block", "Maximum samples per point block (1..1000000).", "count", "256"},
        {"output", "Keep a new file at this path after verification.", "path"},
        {"verify", "Read an existing chunk_check file instead of writing.", "path"}
    });
    parser.process(app);
    try {
        const auto number = [&](const QString& name) -> std::size_t {
            bool ok = false;
            const int value = parser.value(name).toInt(&ok);
            if (!ok || value < 1 || value > 1'000'000)
                throw std::runtime_error("Invalid --" + name.toStdString());
            return static_cast<std::size_t>(value);
        };
        const bool verify = parser.isSet("verify");
        if ((verify && (parser.isSet("output") || parser.isSet("block"))) ||
            !parser.positionalArguments().isEmpty())
            throw std::runtime_error("Use --verify alone or with --samples (see --help)");
        const auto count = number("samples");
        const auto blockSize = number("block");
        QTemporaryDir temp;
        QString path = parser.value(verify ? "verify" : "output");
        if (!verify && !parser.isSet("output")) {
            if (!temp.isValid()) throw std::runtime_error("Cannot create temporary directory");
            path = temp.filePath("roundtrip.imc");
        }
        if (path.isEmpty()) throw std::runtime_error("Empty file path");
        const auto expected = industrial::bench::generate(count);
        if (!verify) {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
                throw std::runtime_error("Cannot create new output: " + file.errorString().toStdString());
            file.close();

            auto writer = industrial::storage::makeChunkStore(blockSize);
            checked(writer->open(path.toStdString()));
            // Two full 1024-row blocks per point in a full batch, plus a possible short tail.
            constexpr std::size_t batchSize = 32768;
            for (std::size_t offset = 0; offset < count; offset += batchSize) {
                const auto batch = std::span(expected).subspan(offset, std::min(batchSize, count - offset));
                if (checked(writer->appendBatch(batch)) != batch.size())
                    throw std::runtime_error("Unexpected committed row count");
            }
            checked(writer->flush());
            writer->close();
        }

        auto reader = industrial::storage::makeChunkStore();
        checked(reader->open(path.toStdString(), true));
        const auto actual = checked(reader->queryRange({}));
        if (!industrial::bench::sameRows(actual, expected))
            throw std::runtime_error("Decoded rows differ from reference (read " +
                                     std::to_string(actual.size()) + " rows)");
        std::cout << "Verified " << actual.size() << " rows, seed=" << industrial::bench::seed
                  << ", file_bytes=" << QFileInfo(path).size() << '\n';
    } catch (const std::exception& e) {
        std::cerr << "chunk_check: " << e.what() << '\n';
        return 1;
    }
}
