// Regression and before-and-after latency test for decoupling poll refreshes
// out of BlockchainBackend::getCryptarchiaInfo() into async background tasks.
//
// Build & run:
//   cmake -S tests -B /tmp/build_tests -G Ninja
//   cmake --build /tmp/build_tests
//   /tmp/build_tests/poll_refresh_async_test
//   /tmp/build_tests/poll_refresh_async_test --benchmark

#include "BlockchainBackend.h"
#include "logos_api.h"
#include "logos_api_client.h"
#include "logos_object.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <cstdio>
#include <cstring>
#include <vector>

LogosObject* LogosAPIClient::requestObject(const QString&, Timeout)
{
    return new LogosObject();
}

namespace {

int g_fails = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++g_fails;
}

QVariant okResult(const QVariant& val)
{
    return QVariant::fromValue(LogosResult{true, val, QVariant()});
}

void pumpEvents(int ms = 50)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

struct PendingAsync {
    QString module;
    QString method;
    QVariantList args;
    std::function<void(QVariant)> callback;
};

struct MockNode {
    LogosAPI api;
    LogosAPIClient blockchainClient;
    LogosAPIClient modulesStateClient;

    int ipcDelayMs = 0;
    bool holdAsync = false;

    int syncCallsTotal = 0;
    int asyncCallsTotal = 0;
    QHash<QString, int> syncCallsByMethod;
    QHash<QString, int> asyncCallsByMethod;
    std::vector<PendingAsync> heldAsync;

    const QString addr1 = QStringLiteral("0101010101010101010101010101010101010101010101010101010101010101");
    const QString addr2 = QStringLiteral("0202020202020202020202020202020202020202020202020202020202020202");
    const QString genesisParent = QStringLiteral("0000000000000000000000000000000000000000000000000000000000000000");
    const QString genesisId = QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    const QString claimBlockId = QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    const QString libId = QStringLiteral("cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc");

    MockNode()
    {
        api.clients.insert(QStringLiteral("blockchain_module"), &blockchainClient);
        api.clients.insert(QStringLiteral("modules_state"), &modulesStateClient);

        blockchainClient.syncHandler = [this](const QString& mod, const QString& method,
                                              const QVariantList& args, Timeout,
                                              logos::CallError*) -> QVariant {
            ++syncCallsTotal;
            ++syncCallsByMethod[method];
            if (ipcDelayMs > 0)
                QThread::msleep(static_cast<unsigned long>(ipcDelayMs));
            return computeReply(mod, method, args);
        };

        blockchainClient.asyncHandler = [this](const QString& mod, const QString& method,
                                               const QVariantList& args,
                                               std::function<void(QVariant)> cb, Timeout) {
            ++asyncCallsTotal;
            ++asyncCallsByMethod[method];
            if (holdAsync) {
                heldAsync.push_back(PendingAsync{mod, method, args, std::move(cb)});
                return;
            }
            const QVariant reply = computeReply(mod, method, args);
            QTimer::singleShot(ipcDelayMs, QCoreApplication::instance(),
                               [cb = std::move(cb), reply]() {
                                   if (cb)
                                       cb(reply);
                               });
        };

        modulesStateClient.syncHandler = [this](const QString& mod, const QString& method,
                                                const QVariantList& args, Timeout,
                                                logos::CallError*) -> QVariant {
            ++syncCallsTotal;
            ++syncCallsByMethod[method];
            if (ipcDelayMs > 0)
                QThread::msleep(static_cast<unsigned long>(ipcDelayMs));
            return computeReply(mod, method, args);
        };

        modulesStateClient.asyncHandler = [this](const QString& mod, const QString& method,
                                                 const QVariantList& args,
                                                 std::function<void(QVariant)> cb, Timeout) {
            ++asyncCallsTotal;
            ++asyncCallsByMethod[method];
            if (holdAsync) {
                heldAsync.push_back(PendingAsync{mod, method, args, std::move(cb)});
                return;
            }
            const QVariant reply = computeReply(mod, method, args);
            QTimer::singleShot(ipcDelayMs, QCoreApplication::instance(),
                               [cb = std::move(cb), reply]() {
                                   if (cb)
                                       cb(reply);
                               });
        };
    }

    void resetCounters()
    {
        syncCallsTotal = 0;
        asyncCallsTotal = 0;
        syncCallsByMethod.clear();
        asyncCallsByMethod.clear();
    }

    void deliverAllHeldAsync()
    {
        auto items = std::move(heldAsync);
        heldAsync.clear();
        for (auto& item : items) {
            const QVariant reply = computeReply(item.module, item.method, item.args);
            if (item.callback)
                item.callback(reply);
        }
    }

    QVariant computeReply(const QString& module, const QString& method, const QVariantList& args) const
    {
        if (module == QLatin1String("modules_state") && method == QLatin1String("module_record")) {
            QVariantMap rec;
            rec[QStringLiteral("pid")] = QCoreApplication::applicationPid();
            return rec;
        }
        if (method == QLatin1String("autostart_get")) {
            return okResult(QStringLiteral("{\"enabled\":false}"));
        }
        if (method == QLatin1String("node_status")) {
            return okResult(QStringLiteral("{\"running\":false}"));
        }
        if (method == QLatin1String("start")) {
            return okResult(QStringLiteral("{}"));
        }
        if (method == QLatin1String("stop")) {
            return okResult(QStringLiteral("{}"));
        }
        if (method == QLatin1String("get_cryptarchia_info")) {
            const QString json = QStringLiteral(
                "{\"mode\":\"Online\",\"tip\":\"%1\",\"lib\":\"%1\",\"lib_slot\":2000,\"slot\":2005,\"height\":100}")
                                     .arg(libId);
            return okResult(json);
        }
        if (method == QLatin1String("pow_status")) {
            return okResult(QStringLiteral(
                "{\"is_mining\":true,\"are_rewards_enabled\":true,"
                "\"auto_claim\":{\"is_armed\":true,\"tick\":{\"value\":10,\"unit\":\"seconds\"},"
                "\"targets\":[{\"public_key\":\"%1\",\"threshold\":\"1000000000\",\"balance\":\"500000000\"}]}}")
                                .arg(addr1));
        }
        if (method == QLatin1String("get_network_info")) {
            return okResult(QStringLiteral("{\"n_peers\":12,\"n_connections\":18}"));
        }
        if (method == QLatin1String("get_chain_id")) {
            return okResult(QStringLiteral("testnet-0.4.1"));
        }
        if (method == QLatin1String("blend_info")) {
            return okResult(QStringLiteral("{\"node_id\":\"peer-1\",\"core_info\":{\"stake\":1}}"));
        }
        if (method == QLatin1String("wallet_get_leader_aged_notes")) {
            return okResult(QStringLiteral(
                "{\"total_value\":\"5000000000\",\"notes\":[{\"public_key\":\"%1\"}]}")
                                .arg(addr1));
        }
        if (method == QLatin1String("wallet_get_known_addresses")) {
            return okResult(QVariantList{addr1, addr2});
        }
        if (method == QLatin1String("wallet_get_balance")) {
            const QString a = args.isEmpty() ? QString() : args.first().toString();
            return okResult(a == addr1 ? QStringLiteral("1000000000") : QStringLiteral("2500000000"));
        }
        if (method == QLatin1String("get_blocks")) {
            const quint64 from = args.size() > 0 ? args[0].toULongLong() : 0;
            if (from == 0) {
                // Genesis block (slot 0) + child block (slot 10) for refreshGenesisId
                const QString json = QStringLiteral(
                    "[{\"header\":{\"slot\":0,\"id\":\"%1\",\"parent_block\":\"%2\"},\"transactions\":[]},"
                    "{\"header\":{\"slot\":10,\"parent_block\":\"%1\"},\"transactions\":[]}]")
                                         .arg(genesisId, genesisParent);
                return okResult(json);
            }
            // Catch-up window: one block with a leader claim for addr1 (missing id) + successor
            const QString json = QStringLiteral(
                "[{\"header\":{\"slot\":500,\"parent_block\":\"%1\"},"
                "\"transactions\":[{\"mantle_tx\":{\"ops\":[{\"opcode\":48,\"payload\":{\"pk\":\"%2\"}}]}}]},"
                "{\"header\":{\"slot\":520,\"parent_block\":\"%3\"},\"transactions\":[]}]")
                                     .arg(genesisId, addr1, claimBlockId);
            return okResult(json);
        }
        if (method == QLatin1String("get_block")) {
            const QString id = args.isEmpty() ? QString() : args.first().toString();
            if (id == claimBlockId) {
                return okResult(QStringLiteral(
                    "{\"header\":{\"slot\":500,\"parent_block\":\"%1\"}}")
                                    .arg(genesisId));
            }
            return okResult(QStringLiteral("{\"header\":{\"slot\":0,\"parent_block\":\"%1\"}}")
                                .arg(genesisParent));
        }
        if (method == QLatin1String("get_block_events")) {
            const QString id = args.isEmpty() ? QString() : args.first().toString();
            const QString json = QStringLiteral(
                "[{\"Tx\":{\"tx_hash\":\"tx-%1\",\"op_id\":0,"
                "\"payload\":{\"LeaderRewardClaimed\":{\"voucher_nullifier\":\"nf-%1\","
                "\"utxo\":{\"note\":{\"value\":123456789,\"pk\":\"%2\"}}}}}}]")
                                     .arg(id.right(8), addr1);
            return okResult(json);
        }
        return okResult(QStringLiteral("{}"));
    }

    void pushPendingClaimBlocks(int count)
    {
        if (!blockchainClient.processedBlockHandler)
            return;
        for (int i = 0; i < count; ++i) {
            const QString blockId = QStringLiteral("dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd%1")
                                        .arg(i, 4, 16, QLatin1Char('0'));
            const QString raw = QStringLiteral(
                "{\"header\":{\"id\":\"%1\",\"slot\":%2,\"parent_block\":\"%3\"},"
                "\"transactions\":[{\"hash\":\"txp-%4\",\"mantle_tx\":{\"ops\":[{\"opcode\":48,"
                "\"payload\":{\"pk\":\"%5\"}}]}}]}")
                                    .arg(blockId)
                                    .arg(1000 + i)
                                    .arg(genesisId)
                                    .arg(i)
                                    .arg(addr1);
            blockchainClient.processedBlockHandler(QStringLiteral("processedBlock"), QVariantList{raw});
        }
    }
};

void populateTempNodeDir(const QString& rootDir, int fileCount = 50)
{
    QDir dir(rootDir);
    dir.mkpath(QStringLiteral("db/sst"));
    QFile cfg(dir.filePath(QStringLiteral("user_config.yaml")));
    cfg.open(QIODevice::WriteOnly);
    cfg.write("storage:\n  db_path: db\n");
    cfg.close();

    QByteArray payload(4096, 'x');
    for (int i = 0; i < fileCount; ++i) {
        QFile f(dir.filePath(QStringLiteral("db/sst/file_%1.sst").arg(i)));
        if (f.open(QIODevice::WriteOnly)) {
            f.write(payload);
            f.close();
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    bool baselineMode = false;
    bool benchmarkMode = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--baseline") == 0)
            baselineMode = true;
        else if (std::strcmp(argv[i], "--benchmark") == 0)
            benchmarkMode = true;
    }

    QTemporaryDir tempUserDir;
    QTemporaryDir tempNodeDir;
    qputenv("LOGOS_USER_DIR", tempUserDir.path().toUtf8());
    populateTempNodeDir(tempNodeDir.path(), 60);

    // ---- Test 1: Single-IPC poll + latency benchmark ----
    {
        MockNode node;
        BlockchainBackend backend(&node.api);
        backend.setUserConfig(QDir(tempNodeDir.path()).filePath(QStringLiteral("user_config.yaml")));
        pumpEvents(20);

        // Start the node so status() == Running and accounts are loaded.
        backend.startBlockchain();
        pumpEvents(600);
        check(backend.status() == BlockchainBackendSimpleSource::Running,
              "node reaches Running after startBlockchain");

        // Queue 5 pending claim blocks from the stream.
        node.pushPendingClaimBlocks(5);

        // First poll populates chainId; do a warmup poll in fast mode so ledger loads
        // if we want to benchmark the steady-state online poll with pending claims,
        // OR measure the very first online poll (which triggers ALL subsystems!).
        // Measuring the first online poll hits EVERY subsystem:
        // get_cryptarchia_info, pow_status, get_network_info, get_chain_id,
        // module_record, disk walk, refreshGenesisId (get_blocks), balances (2x),
        // blend_info, refreshStake, catchUpClaims (get_blocks + get_block),
        // drainClaimEvents (5x get_block_events)!
        node.ipcDelayMs = (baselineMode || benchmarkMode) ? 200 : 10;
        node.resetCounters();

        QElapsedTimer timer;
        timer.start();
        const QVariantMap res = backend.getCryptarchiaInfo();
        const qint64 pollElapsedMs = timer.elapsed();
        const int syncCallsDuringPoll = node.syncCallsTotal;
        const int cryptarchiaSyncCalls = node.syncCallsByMethod.value(QStringLiteral("get_cryptarchia_info"));

        std::printf("[METRIC] ipcDelayMs=%d syncCallsDuringPoll=%d (get_cryptarchia_info=%d) "
                    "asyncCallsDuringPoll=%d pollElapsedMs=%lld\n",
                    node.ipcDelayMs, syncCallsDuringPoll, cryptarchiaSyncCalls,
                    node.asyncCallsTotal, static_cast<long long>(pollElapsedMs));
        for (auto it = node.syncCallsByMethod.cbegin(); it != node.syncCallsByMethod.cend(); ++it) {
            std::printf("  sync  %-32s: %d\n", qPrintable(it.key()), it.value());
        }

        if (baselineMode) {
            // Also run a second poll when chainId is already known (so claim ledger
            // + catchUpClaims + drainClaimEvents all run inside getCryptarchiaInfo!)
            node.resetCounters();
            timer.restart();
            backend.getCryptarchiaInfo();
            const qint64 poll2Ms = timer.elapsed();
            std::printf("[BASELINE POLL 2] ipcDelayMs=%d syncCallsDuringPoll=%d pollElapsedMs=%lld\n",
                        node.ipcDelayMs, node.syncCallsTotal, static_cast<long long>(poll2Ms));
            for (auto it = node.syncCallsByMethod.cbegin(); it != node.syncCallsByMethod.cend(); ++it) {
                std::printf("  sync  %-32s: %d\n", qPrintable(it.key()), it.value());
            }
            return 0;
        }

        check(res.value(QStringLiteral("success")).toBool(), "getCryptarchiaInfo returns success");
        check(syncCallsDuringPoll == 1 && cryptarchiaSyncCalls == 1,
              "getCryptarchiaInfo issues exactly 1 sync IPC (get_cryptarchia_info) and 0 secondary sync IPCs");
        check(pollElapsedMs < node.ipcDelayMs * 3 + 200,
              "getCryptarchiaInfo wall-clock latency matches a single IPC round trip");

        // Pump the event loop so all initial background async refreshes complete
        // (including refreshChainId -> chainIdChanged -> refreshGenesisIdAsync -> loadClaimLedger).
        pumpEvents(node.ipcDelayMs * 4 + 300);

        // Push 5 pending claim blocks from the processed-block stream once chainId is known,
        // then run a second poll which also triggers catchUpClaims (1 block) + drainClaimEvents (5+1 blocks).
        node.pushPendingClaimBlocks(5);
        node.resetCounters();
        timer.restart();
        const QVariantMap res2 = backend.getCryptarchiaInfo();
        const qint64 poll2ElapsedMs = timer.elapsed();
        const int syncCallsPoll2 = node.syncCallsTotal;
        std::printf("[POLL 2] ipcDelayMs=%d syncCallsDuringPoll=%d pollElapsedMs=%lld\n",
                    node.ipcDelayMs, syncCallsPoll2, static_cast<long long>(poll2ElapsedMs));
        check(res2.value(QStringLiteral("success")).toBool(), "second getCryptarchiaInfo returns success");
        check(syncCallsPoll2 == 1,
              "second getCryptarchiaInfo with populated claim queue still issues only 1 sync IPC");
        check(poll2ElapsedMs < node.ipcDelayMs * 3 + 200,
              "second getCryptarchiaInfo wall-clock latency stays within one IPC round trip");

        pumpEvents(node.ipcDelayMs * 14 + 500);

        check(backend.peerCount() == 12 && backend.connectionCount() == 18,
              "async refreshNetwork populates peerCount and connectionCount");
        check(backend.chainId() == QLatin1String("testnet-0.4.1"),
              "async refreshChainId populates chainId");
        check(backend.blendRole() == BlockchainBackendSimpleSource::Core,
              "async refreshBlendRole populates blendRole");
        check(backend.stakeTotal() == QLatin1String("5000000000") && backend.stakeNoteCount() == 1,
              "async refreshStake populates stakeTotal and stakeNoteCount");
        check(backend.powStatusKnown() && backend.miningActive() && backend.autoClaimArmed(),
              "async pollPowStatus populates PoW status properties");
        check(backend.walletFunded() && backend.walletTotal() == QLatin1String("3500000000"),
              "async balance refresh populates walletFunded and walletTotal");
        check(backend.nodeDiskUsedMb() > 0.0 && backend.nodeDiskFreeMb() > 0.0,
              "off-thread refreshDiskUsage populates nodeDiskUsedMb and nodeDiskFreeMb");
        check(backend.earnedClaimCount() == 6,
              "async catchUpClaims (1) and drainClaimEvents (5) record and publish all 6 claims");
        check(node.asyncCallsByMethod.value(QStringLiteral("get_blocks")) >= 1
                  && node.asyncCallsByMethod.value(QStringLiteral("get_block")) >= 1
                  && node.asyncCallsByMethod.value(QStringLiteral("get_block_events")) >= 6,
              "catchUpClaims and drainClaimEvents execute via invokeRemoteMethodAsync");

        // Stop cleanly before destructor
        node.ipcDelayMs = 0;
        backend.stopBlockchain();
        pumpEvents(50);
    }

    // ---- Test 2: In-flight guards prevent overlapping duplicate IPCs ----
    {
        MockNode node;
        BlockchainBackend backend(&node.api);
        backend.setUserConfig(QDir(tempNodeDir.path()).filePath(QStringLiteral("user_config.yaml")));
        pumpEvents(20);
        backend.startBlockchain();
        pumpEvents(600);
        node.pushPendingClaimBlocks(3);

        // Hold all async replies in flight.
        node.holdAsync = true;
        node.resetCounters();

        // Call getCryptarchiaInfo 3 times while async replies are pending.
        for (int i = 0; i < 3; ++i) {
            backend.getCryptarchiaInfo();
            pumpEvents(15);
        }

        check(node.syncCallsTotal == 3 &&
                  node.syncCallsByMethod.value(QStringLiteral("get_cryptarchia_info")) == 3,
              "3 polls with slow async refreshes still run only 1 sync IPC per poll");
        check(node.asyncCallsByMethod.value(QStringLiteral("pow_status")) == 1,
              "pollPowStatus in-flight guard prevents overlapping pow_status IPCs");
        check(node.asyncCallsByMethod.value(QStringLiteral("get_network_info")) == 1,
              "refreshNetwork in-flight guard prevents overlapping get_network_info IPCs");
        check(node.asyncCallsByMethod.value(QStringLiteral("get_chain_id")) == 1,
              "refreshChainId in-flight guard prevents overlapping get_chain_id IPCs");
        check(node.asyncCallsByMethod.value(QStringLiteral("blend_info")) == 1,
              "refreshBlendRole in-flight guard prevents overlapping blend_info IPCs");
        check(node.asyncCallsByMethod.value(QStringLiteral("wallet_get_leader_aged_notes")) == 1,
              "refreshStake in-flight guard prevents overlapping wallet_get_leader_aged_notes IPCs");

        // ---- Test 3: Stopping the node ignores late async replies ----
        node.holdAsync = false; // allow stop() itself to complete
        backend.stopBlockchain();
        pumpEvents(30);
        check(backend.status() == BlockchainBackendSimpleSource::Stopped,
              "node transitions to Stopped while secondary refreshes are in flight");

        // Now deliver all the late replies that were in flight before stop!
        node.deliverAllHeldAsync();
        pumpEvents(30);

        check(backend.blendRole() == BlockchainBackendSimpleSource::Unknown,
              "late blend_info reply after stop does not restore blendRole");
        check(backend.stakeTotal().isEmpty() && backend.stakeNoteCount() == 0,
              "late refreshStake reply after stop does not restore stake");
        check(backend.peerCount() == -1 && backend.connectionCount() == -1,
              "late refreshNetwork reply after stop does not restore network counts");
        check(!backend.powStatusKnown() && !backend.miningActive(),
              "late pollPowStatus reply after stop does not restore PoW state");
    }

    std::printf("%s\n", g_fails ? "FAILED" : "ALL PASS");
    return g_fails ? 1 : 0;
}
