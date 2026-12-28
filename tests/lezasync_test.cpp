// Automated tests for non-blocking QtRO LEZ RPCs, parallel fan-out,
// in-flight coalescing, workflow-scoped cancellation, and send safety checks.
//
// Build and run (requires Qt6 Core, Gui, Network, RemoteObjects + repc + moc):
//   mkdir -p /tmp/lezasync_build
//   /usr/lib/qt6/libexec/repc -o source src/BlockchainBackend.rep /tmp/lezasync_build/rep_BlockchainBackend_source.h
//   INC="-I/tmp/lezasync_build -Isrc -Itests/stubs $(pkg-config --cflags Qt6Core Qt6Gui Qt6Network Qt6RemoteObjects)"
//   LIBS="$(pkg-config --libs Qt6Core Qt6Gui Qt6Network Qt6RemoteObjects)"
//   for h in /tmp/lezasync_build/rep_BlockchainBackend_source.h src/BlockchainBackend.h \
//            src/AccountsModel.h src/BlockModel.h src/ClaimsModel.h tests/stubs/logos_object.h; do
//     /usr/lib/qt6/libexec/moc $INC "$h" -o "/tmp/lezasync_build/moc_$(basename "$h" .h).cpp"
//   done
//   /usr/lib/qt6/libexec/moc $INC tests/lezasync_test.cpp -o /tmp/lezasync_build/lezasync_test.moc
//   g++ -std=c++17 -O1 $INC tests/lezasync_test.cpp src/BlockchainBackend.cpp \
//       /tmp/lezasync_build/moc_*.cpp src/AccountsModel.cpp src/BlockModel.cpp \
//       src/ClaimLedger.cpp src/ClaimsModel.cpp src/LezKeys.cpp \
//       src/LezDepositIndex.cpp src/LezTransfer.cpp src/qrcodegen.cpp \
//       $LIBS -o /tmp/lezasync_build/lezasync_test && /tmp/lezasync_build/lezasync_test

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <memory>

#define private public
#include "BlockchainBackend.h"
#undef private

#include "LezKeys.h"
#include "LezTransfer.h"
#include "logos_api.h"
#include "logos_api_client.h"

namespace {

int g_fails = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++g_fails;
}

class DummyClient : public LogosAPIClient {};

class DummyApi : public LogosAPI {
public:
    DummyClient client;
    LogosAPIClient* getClient(const QString&) override { return &client; }
};

class MockLezServer : public QObject {
    Q_OBJECT
public:
    QTcpServer server;
    int delayMs = 400;
    int totalRequests = 0;
    int abortedConnections = 0;
    QHash<QString, int> methodCounts;
    QString channelId = QString(64, QLatin1Char('4'));
    QString zoneId = QStringLiteral("52a0e23142834d7fd34215a14622015982d3c0b2e5c0252a74addf9bb6671bcb");
    QString positiveBalanceAccount;
    QString customBalanceAccount;
    QString customBalanceRaw;
    int slowZeroBalanceDelayMs = -1;
    QString receiptState = QStringLiteral("pending");
    QString unknownAccount;

    bool start()
    {
        connect(&server, &QTcpServer::newConnection, this, &MockLezServer::onConn);
        return server.listen(QHostAddress::LocalHost, 0);
    }

    QString url() const
    {
        return QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort());
    }

    void resetStats()
    {
        totalRequests = 0;
        abortedConnections = 0;
        methodCounts.clear();
    }

private:
    void onConn()
    {
        while (QTcpSocket* s = server.nextPendingConnection()) {
            auto buf = std::make_shared<QByteArray>();
            auto replied = std::make_shared<bool>(false);
            connect(s, &QTcpSocket::readyRead, this, [this, s, buf, replied]() {
                buf->append(s->readAll());
                const int hdrEnd = buf->indexOf("\r\n\r\n");
                if (hdrEnd < 0)
                    return;
                int contentLen = 0;
                for (const QByteArray& line : buf->left(hdrEnd).split('\n')) {
                    if (line.toLower().startsWith("content-length:"))
                        contentLen = line.mid(15).trimmed().toInt();
                }
                if (buf->size() < hdrEnd + 4 + contentLen)
                    return;
                const QByteArray body = buf->mid(hdrEnd + 4, contentLen);
                buf->clear();
                handleRpc(s, body, replied);
            });
            connect(s, &QTcpSocket::disconnected, this, [this, s, replied]() {
                if (!*replied)
                    ++abortedConnections;
                s->deleteLater();
            });
        }
    }

    void handleRpc(QTcpSocket* s, const QByteArray& body, const std::shared_ptr<bool>& replied)
    {
        ++totalRequests;
        const QJsonObject req = QJsonDocument::fromJson(body).object();
        const QString method = req.value(QStringLiteral("method")).toString();
        const QJsonArray params = req.value(QStringLiteral("params")).toArray();
        methodCounts[method] = methodCounts.value(method, 0) + 1;

        int thisDelay = delayMs;
        QByteArray respJson;
        if (method == QLatin1String("getRecoveryBinding")) {
            respJson = R"({"jsonrpc":"2.0","id":1,"result":{"ok":true}})";
        } else if (method == QLatin1String("getChannelId")) {
            respJson = QStringLiteral(R"({"jsonrpc":"2.0","id":1,"result":"%1"})").arg(channelId).toUtf8();
        } else if (method == QLatin1String("getZoneId")) {
            respJson = QStringLiteral(R"({"jsonrpc":"2.0","id":1,"result":"%1"})").arg(zoneId).toUtf8();
        } else if (method == QLatin1String("getFeeState")) {
            respJson = R"({"jsonrpc":"2.0","id":1,"result":{"base_fee_stor":10}})";
        } else if (method == QLatin1String("getAccount")) {
            const QString acc = params.isEmpty() ? QString() : params.first().toString();
            if (!unknownAccount.isEmpty() && acc == unknownAccount) {
                respJson = R"({"jsonrpc":"2.0","id":1,"result":null})";
            } else {
                // Balance = 1,000,000,000 (little-endian 8 bytes: 00 ca 9a 3b 00 00 00 00)
                respJson = R"({"jsonrpc":"2.0","id":1,"result":{"nonce":0,"data":{"actor_states":{"11111111111111111111111111111111":[0,202,154,59,0,0,0,0]}}}})";
            }
        } else if (method == QLatin1String("getAccountBalance")) {
            const QString acc = params.isEmpty() ? QString() : params.first().toString();
            if (!customBalanceAccount.isEmpty() && acc == customBalanceAccount) {
                respJson = QStringLiteral(R"({"jsonrpc":"2.0","id":1,"result":%1})").arg(customBalanceRaw).toUtf8();
            } else if (!positiveBalanceAccount.isEmpty() && acc == positiveBalanceAccount) {
                respJson = R"({"jsonrpc":"2.0","id":1,"result":987654})";
            } else {
                if (slowZeroBalanceDelayMs > 0)
                    thisDelay = slowZeroBalanceDelayMs;
                respJson = R"({"jsonrpc":"2.0","id":1,"result":0})";
            }
        } else if (method == QLatin1String("sendTransaction")) {
            const QString txHash = QString(64, QLatin1Char('a'));
            respJson = QStringLiteral(R"({"jsonrpc":"2.0","id":1,"result":"%1"})").arg(txHash).toUtf8();
        } else if (method == QLatin1String("getTransactionReceipt")) {
            if (receiptState == QLatin1String("ok")) {
                respJson = R"({"jsonrpc":"2.0","id":1,"result":{"success":true,"fee":{"fee_base":100,"tip":5}}})";
            } else {
                respJson = R"({"jsonrpc":"2.0","id":1,"result":null})";
            }
        } else {
            respJson = R"({"jsonrpc":"2.0","id":1,"result":null})";
        }

        QPointer<QTcpSocket> sock(s);
        QTimer::singleShot(thisDelay, this, [sock, respJson, replied]() {
            if (!sock || sock->state() != QAbstractSocket::ConnectedState)
                return;
            *replied = true;
            const QByteArray http =
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                + QByteArray::number(respJson.size()) + "\r\n\r\n" + respJson;
            sock->write(http);
            sock->flush();
            sock->disconnectFromHost();
        });
    }
};

// Waits for predicate to become true using the main Qt event loop, while
// measuring backend timer tick jitter on a 20 ms QTimer.
struct WaitMetrics {
    bool finished = false;
    qint64 elapsedMs = 0;
    qint64 maxTickJitterMs = 0;
    int ticks = 0;
};

WaitMetrics spinUntil(std::function<bool()> done, int timeoutMs = 10000)
{
    WaitMetrics m;
    QElapsedTimer total;
    total.start();
    QElapsedTimer tickTimer;
    tickTimer.start();

    QEventLoop loop;
    QTimer ticker;
    ticker.setInterval(20);
    QObject::connect(&ticker, &QTimer::timeout, &loop, [&]() {
        const qint64 dt = tickTimer.restart();
        if (m.ticks > 0) {
            const qint64 jitter = qAbs(dt - 20);
            if (jitter > m.maxTickJitterMs)
                m.maxTickJitterMs = jitter;
        }
        ++m.ticks;
        if (done())
            loop.quit();
    });
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);

    ticker.start();
    guard.start(timeoutMs);
    if (!done())
        loop.exec();
    ticker.stop();
    m.finished = done();
    m.elapsedMs = total.elapsed();
    return m;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir cfgHome;
    qputenv("XDG_CONFIG_HOME", cfgHome.path().toUtf8());

    const int delayMs = qEnvironmentVariableIntValue("LEZ_TEST_DELAY_MS") > 0
                            ? qEnvironmentVariableIntValue("LEZ_TEST_DELAY_MS")
                            : 400;

    QTemporaryDir tmpDir;
    QFile cfgFile(tmpDir.filePath(QStringLiteral("user_config.yaml")));
    cfgFile.open(QIODevice::WriteOnly);
    cfgFile.write("wallet: {}\n");
    cfgFile.close();

    // Create deterministic test LEZ account (lez_account.json)
    lezkeys::Bytes32 sk{};
    sk.fill(7);
    const lezkeys::Bytes32 pk = lezkeys::xOnlyPublicKey(sk);
    const QString senderId = QString::fromStdString(lezkeys::base58(lezkeys::accountIdV04(pk).data(), 32));
    QJsonObject accObj;
    accObj.insert(QStringLiteral("account_id"), senderId);
    accObj.insert(QStringLiteral("public_key"), QString::fromStdString(lezkeys::hex(pk.data(), 32)));
    accObj.insert(QStringLiteral("private_key"), QString::fromStdString(lezkeys::hex(sk.data(), 32)));
    QFile accFile(tmpDir.filePath(QStringLiteral("lez_account.json")));
    accFile.open(QIODevice::WriteOnly);
    accFile.write(QJsonDocument(accObj).toJson());
    accFile.close();

    // Deterministic recipient account id
    lezkeys::Bytes32 rsk{};
    rsk.fill(9);
    const QString recipientId = QString::fromStdString(
        lezkeys::base58(lezkeys::accountIdV04(lezkeys::xOnlyPublicKey(rsk)).data(), 32));

    MockLezServer srv;
    srv.delayMs = delayMs;
    if (!srv.start()) {
        std::printf("FAIL could not start mock HTTP server\n");
        return 1;
    }

    DummyApi api;
    BlockchainBackend backend(&api);
    backend.setUserConfig(cfgFile.fileName());
    backend.m_lezRpcUrl = srv.url();
    backend.m_lezVersion.clear();
    backend.m_lezVersionUrl.clear();

    QHash<QString, QVariantMap> results;
    QObject::connect(&backend, &BlockchainBackend::lezRequestFinished,
                     &app, [&](const QString& reqId, const QVariantMap& res) {
                         results.insert(reqId, res);
                     });

    // ---- 1. Cold-cache lezNetworkAsync: 1 RTT + coalescing + <50 ms tick jitter ----
    {
        srv.resetStats();
        results.clear();
        backend.lezNetworkAsync(QStringLiteral("net-1"));
        backend.lezNetworkAsync(QStringLiteral("net-2"));
        const WaitMetrics m = spinUntil([&]() {
            return results.contains(QStringLiteral("net-1")) && results.contains(QStringLiteral("net-2"));
        });
        std::printf("INFO lezNetworkAsync (delay=%dms): %lld ms, maxJitter=%lld ms, reqs=%d\n",
                    delayMs, (long long)m.elapsedMs, (long long)m.maxTickJitterMs, srv.totalRequests);
        check(m.finished, "lezNetworkAsync completes");
        check(results.value(QStringLiteral("net-1")).value(QStringLiteral("success")).toBool()
                  && results.value(QStringLiteral("net-2")).value(QStringLiteral("success")).toBool(),
              "lezNetworkAsync both coalesced callers succeed");
        check(results.value(QStringLiteral("net-1")).value(QStringLiteral("value")).toMap()
                      .value(QStringLiteral("lez_version")).toString() == QLatin1String("0.4"),
              "lezNetworkAsync detects 0.4");
        check(srv.totalRequests == 2,
              "lezNetworkAsync coalesces duplicate in-flight probes (2 RPCs total, not 4)");
        check(m.elapsedMs < qint64(delayMs * 1.75),
              "cold-cache lezNetworkAsync completes in ~1 delay interval (parallel fan-out)");
        check(m.maxTickJitterMs < 50,
              "backend timer tick jitter stays under 50 ms during lezNetworkAsync");
    }

    // ---- 2. Cold-cache lezSendPrepareAsync: <= 2 RTTs + zoneId cached ----
    {
        backend.m_lezVersion.clear();
        backend.m_lezVersionUrl.clear();
        backend.m_lezZoneId.clear();
        backend.m_lezZoneIdUrl.clear();
        srv.resetStats();
        results.clear();
        backend.lezSendPrepareAsync(QStringLiteral("prep-cold"), recipientId, QStringLiteral("1000"), QString());
        const WaitMetrics m = spinUntil([&]() { return results.contains(QStringLiteral("prep-cold")); });
        const QVariantMap val = results.value(QStringLiteral("prep-cold")).value(QStringLiteral("value")).toMap();
        std::printf("INFO lezSendPrepareAsync cold (delay=%dms): %lld ms, maxJitter=%lld ms, reqs=%d\n",
                    delayMs, (long long)m.elapsedMs, (long long)m.maxTickJitterMs, srv.totalRequests);
        check(m.finished && val.value(QStringLiteral("ready")).toBool(),
              "cold-cache lezSendPrepareAsync succeeds with ready=true");
        check(m.elapsedMs < qint64(delayMs * 2.75),
              "cold-cache lezSendPrepareAsync completes in at most 2 delay intervals");
        check(m.maxTickJitterMs < 50,
              "backend timer tick jitter stays under 50 ms during cold lezSendPrepareAsync");
        check(srv.methodCounts.value(QStringLiteral("getZoneId")) == 1,
              "cold-cache lezSendPrepareAsync fetches getZoneId once");
    }

    // ---- 3. Warm-cache lezSendPrepareAsync: 1 RTT + getZoneId served from cache ----
    {
        srv.resetStats();
        results.clear();
        backend.lezSendPrepareAsync(QStringLiteral("prep-warm"), recipientId, QStringLiteral("1000"), QString());
        const WaitMetrics m = spinUntil([&]() { return results.contains(QStringLiteral("prep-warm")); });
        const QVariantMap val = results.value(QStringLiteral("prep-warm")).value(QStringLiteral("value")).toMap();
        std::printf("INFO lezSendPrepareAsync warm (delay=%dms): %lld ms, maxJitter=%lld ms, reqs=%d\n",
                    delayMs, (long long)m.elapsedMs, (long long)m.maxTickJitterMs, srv.totalRequests);
        check(m.finished && val.value(QStringLiteral("ready")).toBool(),
              "warm-cache lezSendPrepareAsync succeeds with ready=true");
        check(m.elapsedMs < qint64(delayMs * 1.75),
              "warm-cache lezSendPrepareAsync completes in ~1 delay interval");
        check(srv.methodCounts.value(QStringLiteral("getZoneId")) == 0,
              "warm-cache lezSendPrepareAsync reuses cached getZoneId");
        check(srv.totalRequests == 3,
              "warm-cache lezSendPrepareAsync runs 3 parallel RPCs (recipient, sender, feeState)");
    }

    // ---- 4. lezDepositFormatStateAsync: 6 parallel getAccountBalance, early abort, coalescing ----
    {
        backend.m_lezIndexLoaded = true;
        backend.m_lezIndexChannel = srv.channelId;
        backend.m_lezIndex.clear();
        QString firstPositiveAcc;
        for (int i = 0; i < 6; ++i) {
            lezkeys::Bytes32 c{};
            c.fill(uint8_t(20 + i));
            const auto meta = lezkeys::depositMetadataFromCommitment(c);
            backend.m_lezIndex.addDeposit(1000 + i, meta.data(), meta.size());
            if (i == 0)
                firstPositiveAcc = QString::fromStdString(
                    lezkeys::base58(lezkeys::accountIdFromCommitment(c).data(), 32));
        }
        srv.positiveBalanceAccount = firstPositiveAcc;
        srv.slowZeroBalanceDelayMs = delayMs * 4;
        backend.m_lezFormatOkUntilMs = 0;
        backend.m_lezFormatBadUntilMs = 0;
        srv.resetStats();

        int state1 = -99, state2 = -99;
        backend.lezDepositFormatStateAsync([&](int st, const QString&) { state1 = st; });
        backend.lezDepositFormatStateAsync([&](int st, const QString&) { state2 = st; });
        const WaitMetrics m = spinUntil([&]() { return state1 != -99 && state2 != -99; });
        // Give the server a brief moment to process the TCP disconnects of aborted replies.
        spinUntil([&]() { return srv.abortedConnections >= 5; }, 500);
        std::printf("INFO lezDepositFormatStateAsync 6 recipients (delay=%dms): %lld ms, maxJitter=%lld ms, reqs=%d, aborted=%d\n",
                    delayMs, (long long)m.elapsedMs, (long long)m.maxTickJitterMs, srv.totalRequests, srv.abortedConnections);
        check(state1 == 1 && state2 == 1,
              "lezDepositFormatStateAsync confirms format for both coalesced callers");
        check(srv.totalRequests == 6,
              "lezDepositFormatStateAsync coalesces duplicate probes (6 RPCs total, not 12)");
        check(m.elapsedMs < qint64(delayMs * 1.75),
              "lezDepositFormatStateAsync completes in ~1 delay interval");
        check(srv.abortedConnections >= 5,
              "lezDepositFormatStateAsync aborts remaining 5 replies on first non-zero balance");
        check(m.maxTickJitterMs < 50,
              "backend timer tick jitter stays under 50 ms during lezDepositFormatStateAsync");
        srv.slowZeroBalanceDelayMs = -1;
    }

    // ---- 5. Workflow-scoped cancellation: second lezSendPrepareAsync cancels first ----
    {
        srv.resetStats();
        results.clear();
        backend.lezSendPrepareAsync(QStringLiteral("prep-cancel-1"), recipientId, QStringLiteral("1000"), QString());
        QTimer::singleShot(60, &app, [&]() {
            backend.lezSendPrepareAsync(QStringLiteral("prep-cancel-2"), recipientId, QStringLiteral("2000"), QString());
        });
        const WaitMetrics m = spinUntil([&]() {
            return results.contains(QStringLiteral("prep-cancel-1"))
                   && results.contains(QStringLiteral("prep-cancel-2"));
        });
        const QVariantMap r1 = results.value(QStringLiteral("prep-cancel-1"));
        const QVariantMap r2 = results.value(QStringLiteral("prep-cancel-2"));
        check(m.finished && !r1.value(QStringLiteral("success")).toBool(),
              "superseded lezSendPrepareAsync receives cancelled error");
        check(r2.value(QStringLiteral("success")).toBool()
                  && r2.value(QStringLiteral("value")).toMap().value(QStringLiteral("amount")).toString() == QLatin1String("2000"),
              "newer lezSendPrepareAsync completes with updated amount");
        check(srv.abortedConnections >= 1,
              "superseded lezSendPrepareAsync aborts in-flight HTTP replies");
    }

    // ---- 6. Workflow-scoped cancellation: second lezDepositRecipientAsync cancels first ----
    {
        lezkeys::Bytes32 usk{};
        usk.fill(42);
        const QString unkId = QString::fromStdString(
            lezkeys::base58(lezkeys::accountIdV04(lezkeys::xOnlyPublicKey(usk)).data(), 32));
        srv.unknownAccount = unkId;
        srv.resetStats();
        results.clear();
        backend.lezDepositRecipientAsync(QStringLiteral("dep-cancel-1"), unkId);
        QTimer::singleShot(60, &app, [&]() {
            backend.lezDepositRecipientAsync(QStringLiteral("dep-cancel-2"),
                                             QString::fromStdString(lezkeys::hex(pk.data(), 32)));
        });
        const WaitMetrics m = spinUntil([&]() {
            return results.contains(QStringLiteral("dep-cancel-1"))
                   && results.contains(QStringLiteral("dep-cancel-2"));
        });
        check(m.finished && !results.value(QStringLiteral("dep-cancel-1")).value(QStringLiteral("success")).toBool(),
              "superseded lezDepositRecipientAsync receives cancelled error");
        check(results.value(QStringLiteral("dep-cancel-2")).value(QStringLiteral("success")).toBool(),
              "newer lezDepositRecipientAsync succeeds");
        srv.unknownAccount.clear();
    }

    // ---- 7. lezSendSubmitAsync: maxFee ceiling, LOGOS_LEZ_SEND_DRYRUN=1, and m_lezSendBusy guard ----
    {
        // 7a. Fee increase above maxFee rejected
        srv.resetStats();
        results.clear();
        backend.lezSendSubmitAsync(QStringLiteral("sub-lowfee"), recipientId, QStringLiteral("1000"),
                                   QString(), QStringLiteral("1"));
        const WaitMetrics mLow = spinUntil([&]() { return results.contains(QStringLiteral("sub-lowfee")); });
        const QVariantMap rLow = results.value(QStringLiteral("sub-lowfee"));
        check(mLow.finished && !rLow.value(QStringLiteral("success")).toBool()
                  && rLow.value(QStringLiteral("error")).toString().contains(QLatin1String("fee went up")),
              "lezSendSubmitAsync rejects fee increases above maxFee");
        check(srv.methodCounts.value(QStringLiteral("sendTransaction")) == 0,
              "lezSendSubmitAsync does not call sendTransaction when maxFee is exceeded");
        check(!backend.m_lezSendBusy, "m_lezSendBusy released after maxFee rejection");

        // 7b. LOGOS_LEZ_SEND_DRYRUN=1
        qputenv("LOGOS_LEZ_SEND_DRYRUN", "1");
        srv.resetStats();
        results.clear();
        backend.lezSendSubmitAsync(QStringLiteral("sub-dry"), recipientId, QStringLiteral("1000"),
                                   QString(), QStringLiteral("999999999"));
        const WaitMetrics mDry = spinUntil([&]() { return results.contains(QStringLiteral("sub-dry")); });
        const QVariantMap rDry = results.value(QStringLiteral("sub-dry"));
        check(mDry.finished && rDry.value(QStringLiteral("success")).toBool()
                  && rDry.value(QStringLiteral("value")).toMap().value(QStringLiteral("dry_run")).toBool(),
              "lezSendSubmitAsync honors LOGOS_LEZ_SEND_DRYRUN=1");
        check(srv.methodCounts.value(QStringLiteral("sendTransaction")) == 0,
              "LOGOS_LEZ_SEND_DRYRUN=1 does not submit transaction");
        qunsetenv("LOGOS_LEZ_SEND_DRYRUN");

        // 7c. Concurrent submit guard (m_lezSendBusy) + successful submit
        srv.resetStats();
        results.clear();
        backend.lezSendSubmitAsync(QStringLiteral("sub-ok"), recipientId, QStringLiteral("1000"),
                                   QString(), QStringLiteral("999999999"));
        backend.lezSendSubmitAsync(QStringLiteral("sub-dup"), recipientId, QStringLiteral("1000"),
                                   QString(), QStringLiteral("999999999"));
        const WaitMetrics mSub = spinUntil([&]() {
            return results.contains(QStringLiteral("sub-ok")) && results.contains(QStringLiteral("sub-dup"));
        });
        const QVariantMap rDup = results.value(QStringLiteral("sub-dup"));
        const QVariantMap rOk = results.value(QStringLiteral("sub-ok"));
        check(mSub.finished && !rDup.value(QStringLiteral("success")).toBool()
                  && rDup.value(QStringLiteral("error")).toString().contains(QLatin1String("already in progress")),
              "lezSendSubmitAsync rejects concurrent submit via m_lezSendBusy");
        check(rOk.value(QStringLiteral("success")).toBool()
                  && rOk.value(QStringLiteral("value")).toMap().value(QStringLiteral("submitted")).toBool(),
              "lezSendSubmitAsync submits valid transfer");
        check(!backend.m_lezSendBusy, "m_lezSendBusy released after submit completes");
        check(backend.m_lezSentHash == QString(64, QLatin1Char('a')),
              "lezSendSubmitAsync records m_lezSentHash");
    }

    // ---- 8. lezSendStatusAsync: pending -> ok clears m_lezSentHash ----
    {
        const QString txHash = QString(64, QLatin1Char('a'));
        srv.receiptState = QStringLiteral("pending");
        results.clear();
        backend.lezSendStatusAsync(QStringLiteral("st-pend"), txHash);
        spinUntil([&]() { return results.contains(QStringLiteral("st-pend")); });
        check(results.value(QStringLiteral("st-pend")).value(QStringLiteral("value")).toMap()
                      .value(QStringLiteral("state")).toString() == QLatin1String("pending"),
              "lezSendStatusAsync reports pending receipt");

        srv.receiptState = QStringLiteral("ok");
        results.clear();
        backend.lezSendStatusAsync(QStringLiteral("st-ok"), txHash);
        spinUntil([&]() { return results.contains(QStringLiteral("st-ok")); });
        const QVariantMap stVal = results.value(QStringLiteral("st-ok")).value(QStringLiteral("value")).toMap();
        check(stVal.value(QStringLiteral("state")).toString() == QLatin1String("ok")
                  && stVal.value(QStringLiteral("fee_paid")).toString() == QLatin1String("105"),
              "lezSendStatusAsync reports ok receipt and fee_paid");
        check(backend.m_lezSentHash.isEmpty() && backend.m_lezSentNonce.isEmpty(),
              "lezSendStatusAsync clears m_lezSentHash and m_lezSentNonce on finality");
    }

    // ---- 9. lezGetAccountBalanceAsync: >2^53 u128 raw-text parsing ----
    {
        srv.customBalanceAccount = recipientId;
        srv.customBalanceRaw = QStringLiteral("123456789012345678901234567890");
        results.clear();
        backend.lezGetAccountBalanceAsync(QStringLiteral("bal-u128"), recipientId);
        const WaitMetrics m = spinUntil([&]() { return results.contains(QStringLiteral("bal-u128")); });
        check(m.finished && results.value(QStringLiteral("bal-u128")).value(QStringLiteral("value")).toString()
                                == QLatin1String("123456789012345678901234567890"),
              "lezGetAccountBalanceAsync preserves u128 raw-text digits past 2^53");
        srv.customBalanceAccount.clear();
    }

    // ---- 10. Destruction safety: deleting BlockchainBackend with in-flight replies ----
    {
        srv.resetStats();
        auto* ephemeral = new BlockchainBackend(&api);
        ephemeral->m_lezRpcUrl = srv.url();
        ephemeral->m_lezVersion.clear();
        ephemeral->m_lezVersionUrl.clear();
        ephemeral->lezNetworkAsync(QStringLiteral("ephemeral-1"));
        spinUntil([&]() { return srv.totalRequests >= 2; }, 500);
        delete ephemeral;
        // Spin past server delay to ensure no dangling callback crashes.
        QElapsedTimer t;
        t.start();
        spinUntil([&]() { return t.elapsed() >= delayMs + 100; }, delayMs + 500);
        check(srv.abortedConnections >= 2,
              "deleting BlockchainBackend mid-flight safely aborts active HTTP replies");
    }

    std::printf("\n%s\n", g_fails == 0 ? "ALL PASS" : "SOME FAILED");
    return g_fails == 0 ? 0 : 1;
}

#include "lezasync_test.moc"
