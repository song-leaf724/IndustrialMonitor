// Linux integration test. SIGKILL is sent only to the child created by this test.
#include "industrial/storage/chunk_store.h"
#include "workload.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>

#include <csignal>
#include <iostream>
#include <stdexcept>
#include <sys/resource.h>
#include <unistd.h>

namespace {
using namespace industrial;
constexpr std::size_t confirmed = 4096;
constexpr std::size_t count = 8192;
constexpr qint64 partial = 4096;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template <class T>
T checked(core::Result<T> result) {
    if (!result.ok) throw std::runtime_error(result.error);
    return std::move(result.value);
}

int writer(const QString& path) {
    QFile fresh(path);
    require(fresh.open(QIODevice::WriteOnly | QIODevice::NewOnly), "Cannot create test file");
    fresh.close();
    auto store = storage::makeChunkStore();
    checked(store->open(path.toStdString()));
    const auto rows = bench::generate(count);
    for (std::size_t i = 0; i < confirmed; i += 512)
        require(checked(store->appendBatch(std::span(rows).subspan(i, 512))) == 512, "Commit failed");
    const auto end = QFileInfo(path).size();

    // Limit only this process. Make the next real append stop inside the data
    // rather than depending on a race between a sleep and a short write.
    rlimit limit{};
    require(getrlimit(RLIMIT_FSIZE, &limit) == 0, "getrlimit failed");
    limit.rlim_cur = static_cast<rlim_t>(end + partial);
    require(std::signal(SIGXFSZ, SIG_IGN) != SIG_ERR && setrlimit(RLIMIT_FSIZE, &limit) == 0,
            "Cannot inject a short write");
    const auto result = store->appendBatch(std::span(rows).subspan(confirmed));
    require(!result.ok && QFileInfo(path).size() == end + partial, "Expected incomplete append");
    std::cout << end << std::endl;
    for (;;) pause(); // keep writer, Qt lock and file live until the parent kills us
}

void checkRecovery() {
    QTemporaryDir dir;
    require(dir.isValid(), "Cannot create temporary directory");
    const auto path = dir.filePath("crash.imc");
    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    child.start(QCoreApplication::applicationFilePath(), {"--child", path});
    require(child.waitForStarted() && child.waitForReadyRead(15000), "Writer did not signal a partial append");
    const auto end = child.readLine().trimmed().toLongLong();
    const auto pid = child.processId();
    require(end > 16 && pid > 0 && ::kill(static_cast<pid_t>(pid), SIGKILL) == 0, "SIGKILL failed");
    require(child.waitForFinished(5000) && child.exitStatus() == QProcess::CrashExit, "Writer still alive");
    QFile original(path);
    require(original.open(QIODevice::ReadOnly) && original.seek(end), "Cannot read failed batch");
    const auto suffix = original.readAll();
    original.close();
    require(suffix.size() == partial, "Wrong tail length");

    const auto rows = bench::generate(count);
    auto snapshots = std::make_shared<storage::ChunkSnapshots>();
    auto store = storage::makeChunkStore(256, snapshots);
    checked(store->open(path.toStdString()));
    QFile tail(QString::fromStdString(snapshots->recoveryPath()));
    require(tail.open(QIODevice::ReadOnly) && tail.readAll() == suffix && QFileInfo(path).size() == end,
            "Incomplete tail not isolated intact");
    require(bench::sameRows(checked(store->queryRange({})), std::span(rows).first(confirmed)),
            "Acknowledged prefix differs after SIGKILL");
    require(checked(store->appendBatch(rows)) == count - confirmed, "Incorrect replay count");
    store->close();
    checked(store->open(path.toStdString(), true));
    require(bench::sameRows(checked(store->queryRange({})), rows), "Replayed rows do not match");
    std::cout << "SIGKILL: " << confirmed << " confirmed rows recovered, " << partial
              << " tail bytes isolated, " << count << " unique rows after replay\n";
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
        const auto args = app.arguments();
        if (args.size() == 3 && args[1] == "--child") return writer(args[2]);
        require(args.size() == 1, "Run chunk_crash_check without arguments");
        checkRecovery();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
