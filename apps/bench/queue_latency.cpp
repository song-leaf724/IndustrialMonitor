#include "industrial/storage/storage_writer.h"
#include "runner.h"
#include "workload.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace industrial;
using namespace industrial::storage;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::size_t pointsPerFrame = 16;
constexpr auto cadence = 50ms;
constexpr std::size_t warmupFrames = 40;
constexpr std::size_t measuredFrames = 200;
constexpr int rounds = 3;

class TimedStore final : public SampleStore {
public:
    TimedStore(std::unique_ptr<SampleStore> store, std::size_t points)
        : store_(std::move(store)), committed_(points) {}

    Result<bool> open(const std::string& path, bool readOnly) override {
        return store_->open(path, readOnly);
    }

    Result<std::size_t> appendBatch(std::span<const StoredSample> samples) override {
        auto result = store_->appendBatch(samples);
        const auto finished = Clock::now();
        if (result.ok && result.value == samples.size()) {
            for (const auto& sample : samples) {
                committed_.at(static_cast<std::size_t>(sample.sample.seq)) = finished;
            }
        }
        return result;
    }

    Result<bool> flush() override { return store_->flush(); }
    Result<std::vector<StoredSample>> queryRange(const RangeQuery& query) override {
        return store_->queryRange(query);
    }
    void close() override { store_->close(); }

    // Read after StorageWriter::stop() has joined the worker.
    Clock::time_point frameCommitted(std::size_t first) const {
        const auto times = std::span(committed_).subspan(first, pointsPerFrame);
        if (std::ranges::find(times, Clock::time_point{}) != times.end()) {
            throw std::runtime_error("Missing sample commit timestamp");
        }
        return *std::ranges::max_element(times);
    }

private:
    std::unique_ptr<SampleStore> store_;
    std::vector<Clock::time_point> committed_;
};

struct FrameTiming {
    Clock::time_point collected;
    Clock::time_point committed;
};

struct Trial {
    Clock::time_point start;
    std::vector<FrameTiming> timings;
};

double milliseconds(Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

Trial measure(const QDir& output, Backend backend, std::size_t frames) {
    QTemporaryDir trial(output.filePath("trial-XXXXXX"));
    if (!trial.isValid()) throw std::runtime_error("Cannot create temporary database directory");
    const StorageConfig config{trial.filePath("samples.db").toStdString(), backend};
    const auto pointCount = frames * pointsPerFrame;
    const auto samples = bench::generate(pointCount);
    auto store = std::make_unique<TimedStore>(makeStore(config), pointCount);
    const auto* timed = store.get();
    StorageWriter writer(std::move(store));
    const auto started = writer.start(config.samplePath());
    if (!started.ok) throw std::runtime_error(started.error);

    Trial result{Clock::now(), std::vector<FrameTiming>(frames)};
    auto next = result.start;
    for (std::size_t frame = 0; frame < frames; ++frame) {
        next += cadence;
        std::this_thread::sleep_until(next);
        const auto points = std::span(samples).subspan(frame * pointsPerFrame, pointsPerFrame);
        std::vector<StoredSample> submission(points.begin(), points.end());
        result.timings[frame].collected = Clock::now();
        if (!writer.enqueue(std::move(submission))) throw std::runtime_error("Submission rejected");
    }

    // Check completion before stop(), which otherwise bypasses the batching deadline.
    const auto deadline = Clock::now() + 10s;
    for (;;) {
        const auto stats = writer.stats();
        if (!stats.error.empty()) throw std::runtime_error(stats.error);
        if (stats.committed == pointCount) break;
        if (stats.duplicates || stats.failed || stats.rejected || Clock::now() >= deadline) {
            throw std::runtime_error("Writer did not commit every sample before shutdown");
        }
        std::this_thread::sleep_for(5ms);
    }
    writer.stop();
    const auto stats = writer.stats();
    if (!stats.error.empty()) throw std::runtime_error(stats.error);
    if (stats.committed != pointCount || stats.duplicates || stats.rejected ||
        stats.failed || stats.queued || stats.inflight) {
        throw std::runtime_error("Unexpected final writer counts");
    }
    for (std::size_t frame = 0; frame < frames; ++frame) {
        auto& timing = result.timings[frame];
        timing.committed = timed->frameCommitted(frame * pointsPerFrame);
        if (timing.committed < timing.collected) throw std::runtime_error("Invalid frame timing");
    }
    return result;
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Measure simulated acquisition-to-commit latency");
    parser.addHelpOption();
    parser.addOptions({
        {"output", "New results directory on the volume under test (required).", "dir"},
        {"storage", "Sample storage backend: sqlite|chunk.", "backend", "sqlite"},
    });
    parser.process(app);
    try {
        const auto mode = parser.value("storage");
        if (mode != "sqlite" && mode != "chunk") throw std::runtime_error("Use --storage sqlite or chunk");
        const auto backend = mode == "chunk" ? Backend::Chunk : Backend::Sqlite;
        const auto path = parser.value("output");
        if (path.isEmpty() || !parser.positionalArguments().isEmpty())
            throw std::runtime_error("Specify --output DIR (see --help)");
        const QDir output(path);
        if (!QDir().mkdir(output.absolutePath()))
            throw std::runtime_error("Cannot create output directory. Use a new name under an existing parent.");

        measure(output, backend, warmupFrames);
        QFile raw(output.filePath("timings.csv"));
        QFile summary(output.filePath("summary.csv"));
        if (!raw.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
            !summary.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            throw std::runtime_error("Cannot create CSV files");
        }
        QTextStream timings(&raw), totals(&summary);
        timings.setRealNumberNotation(QTextStream::FixedNotation);
        timings.setRealNumberPrecision(6);
        totals.setRealNumberPrecision(12);
        timings << "round,frame,points,collected_ms,committed_ms,latency_ms\n";
        totals << "storage,round,frames,committed_points,period_ms,latency_p95_ms\n";
        for (int round = 1; round <= rounds; ++round) {
            const auto trial = measure(output, backend, measuredFrames);
            const auto& frames = trial.timings;
            std::vector<double> latencies;
            latencies.reserve(frames.size());
            std::size_t frame = 0;
            for (const auto& timing : frames) {
                const auto latency = milliseconds(timing.committed - timing.collected);
                latencies.push_back(latency);
                timings << round << ',' << ++frame << ',' << quint64(pointsPerFrame) << ','
                        << milliseconds(timing.collected - trial.start) << ','
                        << milliseconds(timing.committed - trial.start) << ',' << latency << '\n';
            }
            totals << mode << ',' << round << ',' << quint64(frames.size()) << ','
                   << quint64(frames.size() * pointsPerFrame) << ',' << cadence.count() << ','
                   << bench::percentile(std::move(latencies), .95) << '\n';
            timings.flush();
            totals.flush();
            if (timings.status() != QTextStream::Ok || totals.status() != QTextStream::Ok ||
                !raw.flush() || !summary.flush()) {
                throw std::runtime_error("Cannot write CSV files");
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "queue_latency: " << error.what() << '\n';
        return 1;
    }
}
