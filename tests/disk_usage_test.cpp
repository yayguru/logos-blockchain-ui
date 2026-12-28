// Background disk usage sampling: latency regression, exact accounting,
// in-flight deduplication, generation invalidation, and teardown safety.
//
// Build and run:
//   /usr/lib/qt6/libexec/moc tests/disk_usage_test.cpp -o /tmp/disk_usage_test.moc
//   g++ -std=c++17 -O2 -I /tmp $(pkg-config --cflags Qt6Core) tests/disk_usage_test.cpp $(pkg-config --libs Qt6Core) -o /tmp/disk_usage_test
//   /tmp/disk_usage_test
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QObject>
#include <QStorageInfo>
#include <QString>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>

namespace {

constexpr int kDiskSampleIntervalMs = 20 * 1000;

struct DiskUsageSample {
    double usedMb = -1.0;
    double freeMb = -1.0;
    bool cancelled = false;
};

// Mirrors measureDiskUsage() in src/BlockchainBackend.cpp.
static DiskUsageSample measureDiskUsage(const QString& base,
                                        const std::atomic<bool>* cancel)
{
    DiskUsageSample sample;
    qint64 total = 0;
    QDirIterator it(base, QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            sample.cancelled = true;
            return sample;
        }
        it.next();
        total += it.fileInfo().size();
    }
    if (cancel && cancel->load(std::memory_order_relaxed)) {
        sample.cancelled = true;
        return sample;
    }
    sample.usedMb = static_cast<double>(total) / (1024.0 * 1024.0);

    const QStorageInfo storage(base);
    sample.freeMb = storage.isValid()
                        ? static_cast<double>(storage.bytesAvailable()) / (1024.0 * 1024.0)
                        : -1.0;
    return sample;
}

class DiskUsageWorker : public QObject
{
    Q_OBJECT
public:
    explicit DiskUsageWorker(QObject* parent = nullptr) : QObject(parent) {}

signals:
    void finished(quint64 generation, double usedMb, double freeMb);
};

// Mirrors BlockchainBackend's disk-sampling state machine.
class DiskUsageSampler : public QObject
{
    Q_OBJECT
public:
    explicit DiskUsageSampler(QObject* parent = nullptr) : QObject(parent) {}
    ~DiskUsageSampler() override { invalidateDiskSample(); }

    void setNodeFolder(const QString& path) { m_nodeFolder = path; }
    void setBeforeMeasureHook(std::function<void()> hook) { m_beforeMeasureHook = std::move(hook); }
    void setBlockingModeForRegressionTest(bool blocking) { m_blockingMode = blocking; }

    double nodeDiskUsedMb() const { return m_nodeDiskUsedMb; }
    double nodeDiskFreeMb() const { return m_nodeDiskFreeMb; }
    bool sampleInFlight() const { return m_diskSampleInFlight; }
    quint64 generation() const { return m_diskSampleGeneration; }
    int dispatchCount() const { return m_dispatchCount; }
    int applyCount() const { return m_applyCount; }
    Qt::HANDLE lastWorkerThreadId() const { return m_lastWorkerThreadId.load(std::memory_order_relaxed); }

    void invalidateDiskSample()
    {
        ++m_diskSampleGeneration;
        if (m_diskSampleCancel)
            m_diskSampleCancel->store(true, std::memory_order_relaxed);
        m_diskSampleCancel.reset();
        m_diskSampleInFlight = false;
        m_diskSampled.invalidate();
    }

    void applyDiskSample(quint64 generation, double usedMb, double freeMb)
    {
        if (generation != m_diskSampleGeneration)
            return;
        m_diskSampleInFlight = false;
        m_diskSampleCancel.reset();
        m_diskSampled.restart();
        m_nodeDiskUsedMb = usedMb;
        m_nodeDiskFreeMb = freeMb;
        ++m_applyCount;
    }

    void refreshDiskUsage()
    {
        if (m_diskSampleInFlight)
            return;
        if (m_diskSampled.isValid() && m_diskSampled.elapsed() < kDiskSampleIntervalMs)
            return;

        const QString base = m_nodeFolder;
        if (base.isEmpty()) {
            invalidateDiskSample();
            m_nodeDiskUsedMb = -1.0;
            m_nodeDiskFreeMb = -1.0;
            return;
        }

        if (m_blockingMode) {
            // Legacy synchronous path used only to verify the latency regression check fails.
            ++m_dispatchCount;
            const DiskUsageSample sample = measureDiskUsage(base, nullptr);
            m_diskSampled.restart();
            m_nodeDiskUsedMb = sample.usedMb;
            m_nodeDiskFreeMb = sample.freeMb;
            ++m_applyCount;
            return;
        }

        const quint64 generation = ++m_diskSampleGeneration;
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        m_diskSampleCancel = cancel;
        m_diskSampleInFlight = true;
        ++m_dispatchCount;

        auto* worker = new DiskUsageWorker();
        connect(worker, &DiskUsageWorker::finished, this,
                &DiskUsageSampler::applyDiskSample, Qt::QueuedConnection);

        auto hook = m_beforeMeasureHook;
        auto* threadIdSink = &m_lastWorkerThreadId;
        QThreadPool::globalInstance()->start([worker, base, generation, cancel, hook, threadIdSink]() {
            if (hook)
                hook();
            if (!cancel->load(std::memory_order_relaxed))
                threadIdSink->store(QThread::currentThreadId(), std::memory_order_relaxed);
            const DiskUsageSample sample = measureDiskUsage(base, cancel.get());
            if (!sample.cancelled && !cancel->load(std::memory_order_relaxed))
                emit worker->finished(generation, sample.usedMb, sample.freeMb);
            worker->deleteLater();
        });
    }

    // Helper for unit testing stale queued delivery directly.
    void emitStaleResult(quint64 staleGen, double usedMb, double freeMb)
    {
        auto* worker = new DiskUsageWorker();
        connect(worker, &DiskUsageWorker::finished, this,
                &DiskUsageSampler::applyDiskSample, Qt::QueuedConnection);
        emit worker->finished(staleGen, usedMb, freeMb);
        worker->deleteLater();
    }

    std::shared_ptr<std::atomic<bool>> currentCancelFlag() const { return m_diskSampleCancel; }

private:
    QString m_nodeFolder;
    double m_nodeDiskUsedMb = -1.0;
    double m_nodeDiskFreeMb = -1.0;
    QElapsedTimer m_diskSampled;
    bool m_diskSampleInFlight = false;
    quint64 m_diskSampleGeneration = 0;
    std::shared_ptr<std::atomic<bool>> m_diskSampleCancel;
    std::function<void()> m_beforeMeasureHook;
    bool m_blockingMode = false;
    int m_dispatchCount = 0;
    int m_applyCount = 0;
    std::atomic<Qt::HANDLE> m_lastWorkerThreadId{nullptr};
};

struct Barrier {
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    bool released = false;

    void waitForRelease()
    {
        std::unique_lock<std::mutex> lock(mu);
        entered = true;
        cv.notify_all();
        cv.wait(lock, [this]() { return released; });
    }

    void waitUntilEntered()
    {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [this]() { return entered; });
    }

    void release()
    {
        std::unique_lock<std::mutex> lock(mu);
        released = true;
        cv.notify_all();
    }
};

static int fails = 0;
static void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++fails;
}

static bool waitFor(const std::function<bool()>& pred, int timeoutMs = 10000)
{
    QElapsedTimer t;
    t.start();
    while (!pred() && t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    return pred();
}

static qint64 populateMockNodeFolder(const QString& root, int fileCount)
{
    QDir rootDir(root);
    rootDir.mkpath(QStringLiteral("db/sst"));
    rootDir.mkpath(QStringLiteral("state"));
    rootDir.mkpath(QStringLiteral("logs"));

    qint64 totalBytes = 0;
    const QByteArray payload(256, 'A');
    for (int i = 0; i < fileCount; ++i) {
        const QString sub = (i % 10 == 0) ? QStringLiteral("logs")
                            : (i % 7 == 0) ? QStringLiteral("state")
                                           : QStringLiteral("db/sst");
        const QString name = QStringLiteral("%1/file_%2.sst").arg(sub).arg(i, 5, 10, QLatin1Char('0'));
        QFile f(rootDir.filePath(name));
        if (f.open(QIODevice::WriteOnly)) {
            const int len = 64 + (i % 192);
            f.write(payload.constData(), len);
            totalBytes += len;
        }
    }

    // Hidden file to verify QDir::Hidden is preserved.
    {
        QFile hf(rootDir.filePath(QStringLiteral("db/.hidden_manifest")));
        if (hf.open(QIODevice::WriteOnly)) {
            const QByteArray hdata(512, 'H');
            hf.write(hdata);
            totalBytes += hdata.size();
        }
    }
    return totalBytes;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    bool simulateBlockingRegression = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--simulate-blocking-regression") == 0)
            simulateBlockingRegression = true;
    }

    QTemporaryDir tempDir;
    check(tempDir.isValid(), "temporary node directory created");
    constexpr int kFileCount = 5000;
    const qint64 expectedBytes = populateMockNodeFolder(tempDir.path(), kFileCount);
    const double expectedUsedMb = static_cast<double>(expectedBytes) / (1024.0 * 1024.0);
    const QStorageInfo refStorage(tempDir.path());
    const double expectedFreeMb = refStorage.isValid()
                                      ? static_cast<double>(refStorage.bytesAvailable()) / (1024.0 * 1024.0)
                                      : -1.0;

    // 1. Baseline synchronous main-thread duration vs async dispatch latency.
    QElapsedTimer syncTimer;
    syncTimer.start();
    const DiskUsageSample syncSample = measureDiskUsage(tempDir.path(), nullptr);
    const double syncMs = static_cast<double>(syncTimer.nsecsElapsed()) / 1e6;
    check(std::fabs(syncSample.usedMb - expectedUsedMb) < 1e-9, "baseline synchronous measurement matches exact byte sum");

    DiskUsageSampler sampler;
    sampler.setNodeFolder(tempDir.path());
    sampler.setBlockingModeForRegressionTest(simulateBlockingRegression);

    QElapsedTimer dispatchTimer;
    dispatchTimer.start();
    sampler.refreshDiskUsage();
    const double dispatchMs = static_cast<double>(dispatchTimer.nsecsElapsed()) / 1e6;

    std::printf("INFO files=%d sync_main_thread_ms=%.3f async_dispatch_ms=%.3f\n",
                kFileCount + 1, syncMs, dispatchMs);
    check(dispatchMs < syncMs * 0.5 && dispatchMs < 5.0,
          "refreshDiskUsage() returns non-blocking on main thread (fails if synchronous)");

    if (simulateBlockingRegression) {
        std::printf("%s\n", fails ? "REGRESSION_CAUGHT" : "REGRESSION_MISSED");
        return fails ? 1 : 0;
    }

    // 2. Wait for background worker delivery and verify exact values & off-thread execution.
    check(waitFor([&]() { return sampler.applyCount() == 1; }), "background disk sample delivered via Qt::QueuedConnection");
    check(!sampler.sampleInFlight(), "in-flight flag cleared on delivery");
    check(sampler.lastWorkerThreadId() != nullptr && sampler.lastWorkerThreadId() != QThread::currentThreadId(),
          "disk walk executed off the main thread");
    check(std::fabs(sampler.nodeDiskUsedMb() - expectedUsedMb) < 1e-9,
          "nodeDiskUsedMb matches exact recursive byte sum including hidden files");
    check(expectedFreeMb >= 0.0 && std::fabs(sampler.nodeDiskFreeMb() - expectedFreeMb) < 50.0,
          "nodeDiskFreeMb matches QStorageInfo available MiB");

    // 3. Rate limiting: immediate follow-up poll within kDiskSampleIntervalMs is skipped.
    const int dispatchesBeforeRateLimit = sampler.dispatchCount();
    sampler.refreshDiskUsage();
    check(sampler.dispatchCount() == dispatchesBeforeRateLimit,
          "follow-up poll within kDiskSampleIntervalMs is skipped");

    // 4. Overlapping polls while in flight are skipped.
    sampler.invalidateDiskSample();
    auto overlapBarrier = std::make_shared<Barrier>();
    sampler.setBeforeMeasureHook([overlapBarrier]() { overlapBarrier->waitForRelease(); });

    const int dispatchesBeforeOverlap = sampler.dispatchCount();
    sampler.refreshDiskUsage();
    overlapBarrier->waitUntilEntered();
    check(sampler.sampleInFlight(), "sampleInFlight is true while worker is running");
    for (int i = 0; i < 5; ++i)
        sampler.refreshDiskUsage();
    check(sampler.dispatchCount() == dispatchesBeforeOverlap + 1,
          "overlapping polls while in flight are skipped");
    overlapBarrier->release();
    check(waitFor([&]() { return !sampler.sampleInFlight(); }),
          "in-flight sample completes after barrier release");
    sampler.setBeforeMeasureHook(nullptr);

    // 5. Invalidation cancels in-flight worker and discards stale queued results.
    sampler.invalidateDiskSample();
    auto cancelBarrier = std::make_shared<Barrier>();
    sampler.setBeforeMeasureHook([cancelBarrier]() { cancelBarrier->waitForRelease(); });
    sampler.refreshDiskUsage();
    cancelBarrier->waitUntilEntered();

    const quint64 staleGen = sampler.generation();
    const auto cancelFlag = sampler.currentCancelFlag();
    const double prevUsed = sampler.nodeDiskUsedMb();
    const double prevFree = sampler.nodeDiskFreeMb();
    const int prevApplies = sampler.applyCount();

    sampler.invalidateDiskSample();
    check(cancelFlag && cancelFlag->load(std::memory_order_relaxed),
          "invalidateDiskSample() sets atomic cancel flag for in-flight worker");
    check(sampler.generation() > staleGen, "invalidateDiskSample() increments generation");
    cancelBarrier->release();
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();

    // Explicitly queue a stale result for staleGen and verify it is discarded.
    sampler.emitStaleResult(staleGen, 99999.0, 88888.0);
    QCoreApplication::processEvents();
    check(sampler.applyCount() == prevApplies
              && std::fabs(sampler.nodeDiskUsedMb() - prevUsed) < 1e-9
              && std::fabs(sampler.nodeDiskFreeMb() - prevFree) < 1e-9,
          "stale result with mismatched generation is discarded");

    // Fresh scan after invalidation succeeds.
    sampler.setBeforeMeasureHook(nullptr);
    sampler.refreshDiskUsage();
    check(waitFor([&]() { return sampler.applyCount() == prevApplies + 1; }),
          "fresh sample applies after invalidation");

    // 6. Empty nodeFolder() increments generation and resets disk properties to -1.0.
    sampler.invalidateDiskSample();
    const quint64 genBeforeEmpty = sampler.generation();
    sampler.setNodeFolder(QString());
    sampler.refreshDiskUsage();
    check(sampler.generation() > genBeforeEmpty
              && sampler.nodeDiskUsedMb() == -1.0
              && sampler.nodeDiskFreeMb() == -1.0,
          "empty nodeFolder() increments generation and resets properties to -1.0");

    // 7. Teardown safety: destroying sampler while a worker is in flight does not crash.
    {
        auto teardownBarrier = std::make_shared<Barrier>();
        auto victim = std::make_unique<DiskUsageSampler>();
        victim->setNodeFolder(tempDir.path());
        victim->setBeforeMeasureHook([teardownBarrier]() { teardownBarrier->waitForRelease(); });
        victim->refreshDiskUsage();
        teardownBarrier->waitUntilEntered();
        const auto victimCancel = victim->currentCancelFlag();
        victim.reset(); // Destroy while worker is still running
        check(victimCancel && victimCancel->load(std::memory_order_relaxed),
              "destructor sets cancel flag on in-flight worker");
        teardownBarrier->release();
        QThreadPool::globalInstance()->waitForDone();
        QCoreApplication::processEvents();
        check(true, "destroying receiver while worker is in flight completes safely");
    }

    std::printf("%s\n", fails ? "FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}

#include "disk_usage_test.moc"
