#include "BlockchainBackend.h"
#include "LezTransfer.h"
#include "qrcodegen.hpp"
#include "logos_api.h"
#include "logos_api_client.h"
// logos_api_client.h only forward-declares LogosObject, and the probe below has
// to destroy one. Deleting through the forward declaration compiles (with a
// warning) and silently skips the destructor, leaking the replica it wraps.
#include "logos_object.h"
// TODO(logos-co/logos-liblogos#219): the library liblogos uses for the same
// numbers. Linked here only because liblogos does not expose them to modules.
#include <process_stats/process_stats.h>

#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDirIterator>
#include <QDesktopServices>
#include <QProcess>
#include <QSettings>
#include <QBuffer>
#include <QImageReader>
#include <memory>
#include <QPointer>
#include <QSignalBlocker>
#include <QStorageInfo>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVariant>

#include <algorithm>
#include <limits>

const QString BlockchainBackend::BLOCKCHAIN_MODULE_NAME =
    QStringLiteral("blockchain_module");
const QString BlockchainBackend::MODULES_STATE_MODULE_NAME =
    QStringLiteral("modules_state");

// What the node said about a config it refused. `message` empty means the error
// was not about the config at all, which leaves the rest of setError's handling
// untouched. classifyConfigError is defined beside kRules, where the node's
// other error signatures live; the type lives here because setError needs it
// complete.
struct ConfigVerdict {
    QString message;
    BlockchainBackend::ConfigState state = BlockchainBackend::ConfigUnreadable;
    // The keystore path for ConfigKeystoreMissing; this node's version for
    // ConfigNewer.
    QString path;
};

static ConfigVerdict classifyConfigError(const QString& message);
static QString toLocalPath(const QString& pathInput);

static constexpr const char* kDatabaseCorrupted = QT_TR_NOOP(
    "Chain database corrupted. To recover, use Settings → Reset the database.");
static constexpr const char* kStoredStateUnreadable = QT_TR_NOOP(
    "Stored chain state couldn't be read. To recover, use Settings → Reset the database.");

static bool isDatabaseCause(const BlockchainBackend::Rule* rule)
{
    return rule && (rule->message == kDatabaseCorrupted || rule->message == kStoredStateUnreadable);
}

void BlockchainBackend::setError(const QString& message)
{
    qWarning().noquote() << "BlockchainBackend: node error:" << message;

    // A config the node refused comes back on the *reply*, so the log scan
    // below cannot diagnose it. Read the message itself first, or serde's raw
    // wording reaches the user under a bare "Error".
    const ConfigVerdict verdict = classifyConfigError(message);
    if (!verdict.message.isEmpty()) {
        qWarning().noquote() << "BlockchainBackend: -> config rejected:" << verdict.message;
        setConfigState(verdict.state);
        setExpectedKeystorePath(verdict.state == ConfigKeystoreMissing ? verdict.path : QString());
        // A newer node upgrading this file kept the original as
        // <config>.<version it upgraded from>.bak: a config this one can run.
        QString backup;
        if (verdict.state == ConfigNewer && !verdict.path.isEmpty()) {
            const QString local = toLocalPath(userConfig().trimmed());
            backup = QStringLiteral("%1.%2.bak").arg(local, verdict.path);
            if (!QFileInfo::exists(backup))
                backup.clear();
        }
        setPreUpgradeBackupPath(backup);
        setDatabaseDamaged(false);
        setLastErrorMessage(verdict.message);
        setNodeRecovering(false);
        setStatus(Error);
        return;
    }

    const bool causeIsInTheLog =
        message.contains(QStringLiteral("Call failed"), Qt::CaseInsensitive)
        || message.contains(QStringLiteral("Could not start services"), Qt::CaseInsensitive);
    if (causeIsInTheLog) {
        if (const Rule* cause = diagnoseNode()) {
            qWarning().noquote() << "BlockchainBackend: -> diagnosed from the node log:"
                                 << tr(cause->message);
            setLastErrorMessage(tr(cause->message));
            setDatabaseDamaged(isDatabaseCause(cause));
            setNodeRecovering(cause->recovering);
            // A recovering node is coming up, not broken.
            setStatus(cause->recovering ? Starting : Error);
            return;
        }
    }
    // A damaged database fails the start before the node logs anything; the
    // reply carries RocksDB's "Corruption: …".
    const bool corrupted = message.contains(QStringLiteral("Corruption:"));
    setLastErrorMessage(corrupted ? tr(kDatabaseCorrupted) : message);
    setDatabaseDamaged(corrupted);
    setNodeRecovering(false);
    setStatus(Error);
}

static QString toLocalPath(const QString& pathInput)
{
    const QString trimmed = pathInput.trimmed();
    if (trimmed.isEmpty())
        return pathInput;
    // A QML dialog answers with a URL (file:///C:/Users/... on Windows,
    // file:///home/... elsewhere). QUrl knows how to turn that into a local
    // path, drive letter and percent-escapes included.
    if (trimmed.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
        return QUrl(trimmed).toLocalFile();
    // A plain path stays a path. QUrl::fromUserInput would read a relative or
    // not-yet-existing name ("keystore.yaml") as a web address and lose it.
    return QDir::fromNativeSeparators(trimmed);
}

// Under --user-dir (LOGOS_USER_DIR) everything this app saves stays in that
// directory, so a test instance neither reads nor rewrites the real install's
// config choice. Empty when unset: the per-OS-user locations apply.
static QString userDirStateDir()
{
    const QString userDir = qEnvironmentVariable("LOGOS_USER_DIR");
    return userDir.isEmpty() ? QString()
                             : QDir(userDir).filePath(QStringLiteral("BlockchainUI"));
}

static std::unique_ptr<QSettings> appSettings()
{
    const QString dir = userDirStateDir();
    if (dir.isEmpty())
        return std::make_unique<QSettings>(QStringLiteral("Logos"), QStringLiteral("BlockchainUI"));
    return std::make_unique<QSettings>(QDir(dir).filePath(QStringLiteral("settings.ini")),
                                       QSettings::IniFormat);
}

namespace {

// How much of the log tail to scan, and how long a verdict stays good for.
constexpr qint64 kLogTailBytes = 128 * 1024;
constexpr qint64 kDiagnosisCacheMs = 2000;
// One token is 10^9 lepta. The node publishes no denomination, so this scale is
// the app's assertion — kept in step with DECIMALS in qml/Units.js, which
// converts the other way.
constexpr int kTokenDecimals = 9;
constexpr auto kMaxLepta = "18446744073709551615"; // u64, as the wire carries it

// Canonical tokens ("1.5", as qml/Units.js normalizeInput leaves it) to lepta.
// All string work: the result can exceed what a double holds exactly, and
// scaling through one would move the user's money. Returns false with a reason
// rather than truncating an over-precise figure.
bool leptaFromToken(const QString& canonical, QString* lepta, QString* error)
{
    const QString text = canonical.trimmed();
    static const QRegularExpression shape(QStringLiteral("^[0-9]*\\.?[0-9]*$"));
    if (text.isEmpty() || text == QStringLiteral(".") || !shape.match(text).hasMatch()) {
        *error = QObject::tr("Enter an amount, for example 1.5.");
        return false;
    }

    const int dot = text.indexOf(QLatin1Char('.'));
    const QString whole = (dot < 0) ? text : text.left(dot);
    const QString frac = (dot < 0) ? QString() : text.mid(dot + 1);
    if (frac.size() > kTokenDecimals) {
        *error = QObject::tr("Amounts have at most %1 decimals.").arg(kTokenDecimals);
        return false;
    }

    QString digits = whole + frac + QString(kTokenDecimals - frac.size(), QLatin1Char('0'));
    qsizetype first = 0;
    while (first + 1 < digits.size() && digits.at(first) == QLatin1Char('0'))
        ++first;
    digits = digits.mid(first);

    // Wider than a double, so compare as text: length first, then lexically.
    const QLatin1String maxLepta(kMaxLepta);
    if (digits.size() > maxLepta.size()
        || (digits.size() == maxLepta.size() && digits > maxLepta)) {
        *error = QObject::tr("That is more than can exist.");
        return false;
    }

    *lepta = digits;
    return true;
}

// Mantle ops share one `{ opcode, payload }` wire shape, so the opcode is what
// identifies the operation. TRANSFER matters here only because it is how a
// mining reward reaches a wallet: the claim mints to a per-ticket key, and a
// transfer in the same transaction moves it on.
constexpr int kTransferOpcode = 0x00;
constexpr int kLeaderClaimOpcode = 0x30;
constexpr int kClaimPowRewardOpcode = 0x40;

// Slots and note values cross as JSON numbers, which Qt 6 keeps as exact
// integers — unlike toDouble(), which starts losing lepta above 2^53. Strings
// are tolerated because the node's own serializers are not consistent about it.
quint64 jsonUint(const QJsonValue& value)
{
    if (value.isString())
        return value.toString().toULongLong();
    return static_cast<quint64>(value.toInteger());
}

// Base name of the claims ledger, in the UI's own data location. The node it
// belongs to is appended — see claimLedgerPath().
constexpr auto kEarnedLedgerFile = "blockchain-ui-earned";
// A backstop against unbounded memory, not a working limit. The queue only
// holds blocks that actually carry a leader claim, so a node replaying years of
// its own history still sits far below this; reaching it means rewards are
// being dropped, which is why it warns rather than trimming quietly.
constexpr int kMaxPendingEventBlocks = 50000;
// Event fetches one poll pays for. Each is a module round trip, so this is a
// rate limit, not a batch size.
constexpr int kEventFetchesPerPoll = 8;
// How many times a block's events are worth asking for. A pruned block answers
// NotFound every time and is genuinely gone; a busy node answers the same way
// once and then succeeds, which is the case this exists for.
constexpr int kMaxEventFetchAttempts = 3;
// How far finality may advance past a submitted claim before this app stops
// saying it is in flight. A claim is included within a slot or two or not at
// all, so this is generous by a wide margin — it exists so a claim that was
// priced out, or lost with the mempool, cannot sit in the count for ever and
// quietly turn "in flight" into "at some point we pressed the button".
//
// Counted in LIB slots rather than wall time on purpose: a node that has
// stopped advancing has not failed to include the claim, and expiring one on a
// stalled chain would be blaming the claim for the node's problem.
constexpr quint64 kSubmissionWindowSlots = 150;
// The ledger is rewritten whole on every save, and a catch-up replay can find
// claims faster than a disk write is worth doing. Anything newer than this is
// still in memory, and is flushed by the next status poll or when the node stops.
// windows.17: the ledger of a long-running miner is megabytes; rewriting it
// every 5 s while auto-claim lands claims kept the backend busy.
constexpr qint64 kEarnedSaveThrottleMs = 30000;
// Slots the claim catch-up reads per status poll. Blocks land every ~40 slots
// on the devnet, so this is ~50 blocks per get_blocks call — small enough not
// to stall the poll, large enough that a full backfill takes minutes, not hours.
constexpr quint64 kCatchUpSlotsPerPoll = 2000;
constexpr quint64 kCatchUpMaxSlotsPerPoll = 64000;
constexpr int kFailuresBeforeProbe = 3;
// Start and stop share one deadline because the reasoning is the same: it is a
// bound on our own patience, not a prediction of the node's workload. The module
// services one call at a time, so a stop pressed during a replay waits for the
// start ahead of it, and a first start on a large backlog runs for as long as it
// runs.
//
// It cannot simply be "never". The SDK hands this one value to BOTH the reply
// wait and the replica acquisition, and acquisition is synchronous — against a
// module whose process is gone, an unbounded value parks this source in a nested
// event loop that cannot end. Both call sites pre-flight with moduleIsAlive(),
// which leaves the shared replica implementation valid, so in practice this
// bounds the reply only.
//
// Overrunning it is recoverable, not terminal: the module only pushes blocks
// once start() has returned and subscribed, so the block stream lands the node
// in Running by itself (see the processedBlock handler).
constexpr int kNodeCallTimeoutMs = 15 * 60 * 1000;
// Teardown gets a much shorter one: there is nobody left to tell, and holding
// the process open is worse than exiting with the node still winding down.
constexpr int kShutdownStopTimeoutMs = 30 * 1000;
// How often the node's data directory is walked. Slower than the status poll by
// an order of magnitude: the walk touches every file the chain db holds, and
// disk moves slowly enough that a 20-second figure is never misleading.
constexpr int kDiskSampleIntervalMs = 20 * 1000;
// The PID lookup runs on the status-poll path, so it gets a short deadline and
// a small number of attempts: modules_state is either there or it is not, and
// two tiles must never cost the dashboard its responsiveness.
constexpr int kPidLookupTimeoutMs = 1500;
constexpr int kPidLookupAttempts = 3;
// A stop pressed while the node is already Running has nothing queued ahead of
// it — the start it would have waited for has already returned. Only a stop
// pressed during Starting can be stuck behind a replay, and only that one needs
// the long deadline. Giving both the 15-minute one left the button dead and
// silent for a quarter of an hour on a node that was merely refusing.
constexpr int kStopWhenRunningTimeoutMs = 60 * 1000;
// Floor between balance re-reads. One auto-claim drain settles many claims back
// to back; re-reading every key for each would be dozens of blocking calls.
constexpr qint64 kBalanceRefreshMinMs = 30 * 1000;
// How long the claimable count may sit perfectly still before PoW is called
// idle. Two background poll intervals: at any real mining rate the count moves
// by hundreds between readings, so a genuinely unchanged figure means the search
// is not running rather than that we looked at an unlucky moment.
constexpr qint64 kPowIdleMs = 60 * 1000;
constexpr int kLivenessProbeMs = 1500;
// One missed probe means nothing. The probe is free while the shared replica
// implementation is Valid, but when it is not it degrades into a real
// acquisition against a module that may simply be busy — a node replaying tens
// of thousands of blocks will not answer inside the probe timeout. Three misses
// in a row is the same shape as kOfflineReadingsBeforeDrop below: believe good
// news at once, make bad news prove itself.
constexpr int kLivenessMissesBeforeGone = 3;
// How often to ask, while the node is meant to be up.
constexpr int kLivenessIntervalMs = 15 * 1000;
// A fall out of Online has to be confirmed; a rise does not. Mirrors the
// debounce NodeStatusMonitor applies to the same reading for the headline.
constexpr int kOfflineReadingsBeforeDrop = 3;

// How often to push uptimeSeconds, given how long the node has been up. The
// tiers mirror the smallest unit uptimeText() renders in NodeDashboardView.qml
// — seconds below an hour, minutes below a day, hours above it. Ticking faster
// than the view can show costs a QtRO property change per second, for ever,
// against a poll that deliberately backs off to one call every 12 seconds.
int uptimeTickMs(qint64 secondsUp)
{
    if (secondsUp < 60 * 60)
        return 1000;
    if (secondsUp < 24 * 60 * 60)
        return 60 * 1000;
    return 60 * 60 * 1000;
}

// Hex as the node writes it: lower case, no 0x. Claim beneficiaries arrive from
// block JSON and known addresses from the wallet, so both are normalised before
// being compared.
QString normalizeHex(const QString& hex)
{
    QString out = hex.trimmed();
    if (out.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive))
        out = out.mid(2);
    return out.toLower();
}

// Pending-claim key for a transaction read without its hash. Cannot collide
// with a hash, which is bare hex.
QString beneficiaryKey(const QString& pk)
{
    return QStringLiteral("pk:") + pk;
}

// The block inside a processed-block event, whichever shape the stream sends.
// The same three BlockModel::appendRaw accepts: wrapped under "block" as an
// object or as a stringified one, or the bare block sent directly.
//
// The stream wraps it today, so this is a guard rather than a fix: the two
// readers of the same payload disagreeing about its shape is how a schema change
// would take the rewards down while leaving the Blocks view working, and that
// asymmetry is worth closing whether or not anything has moved yet.
QJsonObject blockFromEvent(const QJsonObject& event)
{
    const QJsonValue wrapped = event.value(QStringLiteral("block"));
    if (wrapped.isObject())
        return wrapped.toObject();
    if (wrapped.isString())
        return QJsonDocument::fromJson(wrapped.toString().toUtf8()).object();
    if (event.contains(QStringLiteral("header")))
        return event;
    return {};
}

// The node reports Online / Bootstrapping / NotStarted in get_cryptarchia_info.
QString cryptarchiaMode(const QVariant& payload)
{
    return QJsonDocument::fromJson(payload.toString().toUtf8())
        .object()
        .value(QStringLiteral("mode"))
        .toString();
}

// Recovery rules come first so they win within a line: they mean progress, and
// the node logs them at INFO, below the severity gate the failure rules need.
using P = BlockchainBackend::RulePriority;

const BlockchainBackend::Rule kRules[] = {
    {"blocks to replay",       QT_TR_NOOP("Catching up — replaying stored blocks."),      true,  P::RootCause},
    {"Chain recovery",         QT_TR_NOOP("Catching up — replaying stored blocks."),      true,  P::RootCause},
    {"recovering chain state", QT_TR_NOOP("Catching up — replaying stored blocks."),      true,  P::RootCause},

    // Peers were reachable and dialled fine; they refused the protocol version.
    // "Can't reach the configured peers" would be flatly wrong here, and a dev
    // build whose version is still the literal placeholder hits this every time.
    {"does not support /logos-blockchain/chainsync",
                               QT_TR_NOOP("Peers rejected this node's chain-sync protocol version — the node build doesn't match the network."),
                                                                                          false, P::RootCause},
    {"Storage backend error",  kDatabaseCorrupted,                                        false, P::RootCause},
    {"Storage request failed", kDatabaseCorrupted,                                        false, P::RootCause},
    {"Corruption:",            kDatabaseCorrupted,                                        false, P::RootCause},
    {"Failed to create the initial state",
                               kStoredStateUnreadable,
                                                                                          false, P::RootCause},
    {"Recovery backend error", kStoredStateUnreadable,
                                                                                          false, P::RootCause},
    {"AddrInUse",              QT_TR_NOOP("Port already in use."),                        false, P::RootCause},
    {"address already in use", QT_TR_NOOP("Port already in use."),                        false, P::RootCause},
    {"failed to bind",         QT_TR_NOOP("Port already in use."),                        false, P::RootCause},
    {"No space left",          QT_TR_NOOP("Disk full."),                                  false, P::RootCause},
    {"ENOSPC",                 QT_TR_NOOP("Disk full."),                                  false, P::RootCause},
    {"missing field",          QT_TR_NOOP("Config couldn't be parsed. Regenerate it."),   false, P::RootCause},
    {"failed to parse",        QT_TR_NOOP("Config couldn't be parsed. Regenerate it."),   false, P::RootCause},
    {"deserialize",            QT_TR_NOOP("Config couldn't be parsed. Regenerate it."),   false, P::RootCause},
    {"Unrecognized fields",    QT_TR_NOOP("Config couldn't be parsed. Regenerate it."),   false, P::RootCause},

    // A roll-up: it says every peer failed, not why. Beaten by any root cause.
    {"AllPeersFailed",         QT_TR_NOOP("Can't reach the configured peers. Check your internet connection; if it keeps happening, the peers in the config may be out of date."),
                                                                                          false, P::Summary},

    {"crashed (signal",        QT_TR_NOOP("Node crashed. If it keeps crashing, use Settings → Reset the database."),
                                                                                          false, P::Consequence},
    {"panicked",               QT_TR_NOOP("Node crashed. If it keeps crashing, use Settings → Reset the database."),
                                                                                          false, P::Consequence},
    {"SIGABRT",                QT_TR_NOOP("Node crashed. If it keeps crashing, use Settings → Reset the database."),
                                                                                          false, P::Consequence},
    {"SIGSEGV",                QT_TR_NOOP("Node crashed. If it keeps crashing, use Settings → Reset the database."),
                                                                                          false, P::Consequence},
};

// `tracing` writes the level as a bare uppercase token ("...Z ERROR target: ...").
// Failure needles are short substrings, so they are only matched against such
// lines — a routine "loaded block from storage" at INFO must not read as
// database corruption.
bool isFailureLine(const QString& line)
{
    static const QRegularExpression levelRe(
        QStringLiteral("(?:^|\\s)(?:ERROR|WARN|FATAL)(?:\\s|:)"));
    return levelRe.match(line).hasMatch();
}

} // namespace

// The field list out of serde's Debug-formatted vector:
//   Unrecognized fields in value: ["cryptarchia.old_key", "sdp.legacy_mode"]
// Unquoted and in file order, or empty when the shape is not what we expect —
// the caller then falls back to a message without a list rather than printing a
// mangled one.
static QStringList unknownConfigFields(const QString& detail)
{
    const int open = detail.indexOf(QLatin1Char('['));
    const int close = detail.lastIndexOf(QLatin1Char(']'));
    if (open < 0 || close <= open)
        return {};

    QStringList fields;
    const QStringList raw = detail.mid(open + 1, close - open - 1)
                                .split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& field : raw) {
        QString name = field;
        name.remove(QLatin1Char('"'));
        name = name.trimmed();
        if (!name.isEmpty())
            fields << name;
    }
    return fields;
}

// An error a module call RETURNED, as opposed to a line the node wrote to its
// log. start() refuses an unusable config on the reply and logs nothing, so
// scanNodeLog() never sees these and they reached the user verbatim.
static ConfigVerdict classifyConfigError(const QString& message)
{
    static const QLatin1String kParseFailed("Could not parse config file:");
    const int at = message.indexOf(kParseFailed);
    if (at < 0)
        return {};

    const QString detail = message.mid(at + kParseFailed.size()).trimmed();

    // Without its keystore every key-derived field is missing, so the node's
    // first complaint is some field; its note says why.
    static const QRegularExpression noKeystore(QStringLiteral("\\(no keystore at (.+)\\)\\s*$"));
    if (const QRegularExpressionMatch m = noKeystore.match(detail); m.hasMatch()) {
        return {QObject::tr("The keystore for this config is missing: %1").arg(m.captured(1)),
                BlockchainBackend::ConfigKeystoreMissing, m.captured(1)};
    }

    static const QRegularExpression newer(
        QStringLiteral("written by a newer node, ([^;]+); this one is (\\S+)"));
    if (const QRegularExpressionMatch m = newer.match(detail); m.hasMatch()) {
        return {QObject::tr("This config was written by node %1; this app runs node %2.")
                    .arg(m.captured(1), m.captured(2)),
                BlockchainBackend::ConfigNewer, m.captured(2)};
    }

    if (detail.startsWith(QLatin1String("Unrecognized fields"))) {
        const QStringList fields = unknownConfigFields(detail);
        if (fields.isEmpty()) {
            return {QObject::tr("This config was written for an older version and has settings "
                                "this one no longer recognises."),
                    BlockchainBackend::ConfigStale};
        }
        return {QObject::tr("This config was written for an older version. These settings no "
                            "longer exist: %1").arg(fields.join(QStringLiteral(", "))),
                BlockchainBackend::ConfigStale};
    }

    if (detail.startsWith(QLatin1String("missing field"))) {
        return {QObject::tr("This config is missing a setting this version requires: %1")
                    .arg(detail),
                BlockchainBackend::ConfigStale};
    }
    if (detail.startsWith(QLatin1String("invalid type"))) {
        return {QObject::tr("A setting in this config has the wrong type for this version: %1")
                    .arg(detail),
                BlockchainBackend::ConfigStale};
    }

    // Not a version mismatch: hand-edited, truncated, or a stale !include.
    return {QObject::tr("This config file could not be read: %1").arg(detail),
            BlockchainBackend::ConfigUnreadable};
}

// The module routes logs to "<persistence>/logs" while the config goes to
// "<persistence>/<output>", so the log dir is a sibling of the config only when
// the config sits at the persistence root (the default, empty-output case). A
// relative output pushes the config a level down — probe both.
QString BlockchainBackend::newestNodeLogPath() const
{
    const QString cfg = userConfig();
    if (cfg.trimmed().isEmpty())
        return {};
    const QString local = toLocalPath(cfg);
    QDir dir = QFileInfo(local.isEmpty() ? cfg : local).absoluteDir();

    // The config's own directory, then its parent. No further: an unrelated
    // "logs" higher up the tree must not be mistaken for the node's.
    QFileInfo newest;
    for (int level = 0; level < 2; ++level) {
        const QFileInfoList files = QDir(dir.filePath(QStringLiteral("logs")))
                                        .entryInfoList(QDir::Files, QDir::Time);
        if (!files.isEmpty()
            && (!newest.exists() || files.first().lastModified() > newest.lastModified()))
            newest = files.first();
        if (!dir.cdUp())
            break;
    }

    return newest.exists() ? newest.absoluteFilePath() : QString();
}

// A dead module and a busy one both surface as the same opaque "Call failed.",
// which is why a crashed node used to sit on "retrying in Ns" forever. Asking
// the transport settles it, and the two cases genuinely differ there.
//
// The mechanism is worth stating, because it is what makes this cheap AND
// correct. requestObject does not stand up an independent replica: QtRO shares
// one implementation per source name, and the event subscription taken in the
// constructor holds one for the node module's whole lifetime. So while the
// module is merely blocked inside a long start(), that implementation is still
// Valid and this returns immediately without touching the module. It only waits
// — and only up to the short timeout — once the connection has actually dropped,
// which is the answer we came for. The corollary: if that constructor-time
// subscription ever fails, this degrades into a real acquisition against a
// possibly-blocked module and can report a busy node as gone.
//
// Synchronous, hence the short timeout: it runs on the poll path.
bool BlockchainBackend::moduleIsAlive()
{
    if (!m_blockchainClient)
        return false;

    LogosObject* probe =
        m_blockchainClient->requestObject(BLOCKCHAIN_MODULE_NAME, Timeout(kLivenessProbeMs));
    if (!probe)
        return false;

    // release(), not delete: the handle owns a QtRO replica and an event helper
    // that are torn down in a deferred order this call knows and we do not.
    probe->release();
    return true;
}

// Fallback witness for the case moduleIsAlive() cannot settle, used only when
// there is no PID to ask the OS about (see nodeProcessEvidence). A module buried
// under a block replay answers nothing — not the poll, not the probe — while its
// process is plainly alive and writing hundreds of log lines a second.
//
// Only a *fresh* write counts. A dead node leaves its last log file behind, so
// the mtime has to have moved since we last looked; the reading is seeded when
// the node starts so the first verdict has a baseline to compare against.
//
// Weak on purpose, and often blind: a node tracing to stdout writes no file at
// all, and newestNodeLogPath only looks beside the config and one level up. It
// is the last resort, never the first.
bool BlockchainBackend::nodeLogAdvanced()
{
    const QString path = newestNodeLogPath();
    if (path.isEmpty())
        return false;

    const QDateTime written = QFileInfo(path).lastModified();
    if (!written.isValid())
        return false;

    const bool advanced = m_lastNodeLogWrite.isValid() && written > m_lastNodeLogWrite;
    m_lastNodeLogWrite = written;
    return advanced;
}

// Whether the module's process exists, which is the question
// nodeModuleReachable claims to answer and the only one that settles it.
//
// Neither of the other two witnesses can. The transport probe reports the
// *connection*: a module whose event loop is buried under an initial block
// download answers nothing for minutes, and "no reply" looks exactly like a
// crash from here. The log check reports a *file*, and there is often no file
// to report on — a node tracing to stdout writes none, and a user config kept
// outside the persistence dir puts the log dir where newestNodeLogPath cannot
// see it. Both then fall silent at once and a healthy node gets condemned.
//
// The PID is already resolved for the CPU and memory tiles, so this costs a
// local syscall in the common case. Answers Unknown — never Gone — when the PID
// cannot be established: an absence of evidence must not read as evidence of
// absence when the verdict tells the user their node died.
BlockchainBackend::ProcessEvidence BlockchainBackend::nodeProcessEvidence()
{
    const auto sampleIsAlive = [](qint64 pid) {
        const ProcessStats::ProcessStatsData s = ProcessStats::getProcessStats(pid);
        return s.memoryMB > 0.0 || s.cpuTimeSeconds > 0.0;
    };

    if (m_nodePid <= 0 && m_pidLookupFailures < kPidLookupAttempts)
        resolveNodePid();
    if (m_nodePid <= 0)
        return ProcessEvidence::Unknown;

    if (sampleIsAlive(m_nodePid))
        return ProcessEvidence::Alive;

    // Both figures read zero for a PID that is gone — and equally for a module
    // that was reloaded under us and now runs under a different one. Re-resolve
    // before condemning it, since the second reading is what tells those apart.
    m_nodePid = 0;
    m_pidLookupFailures = 0;
    resolveNodePid();
    if (m_nodePid <= 0)
        return ProcessEvidence::Gone;
    if (sampleIsAlive(m_nodePid))
        return ProcessEvidence::Alive;

    m_nodePid = 0;
    return ProcessEvidence::Gone;
}

// The one place the "its process is gone" verdict is decided, so the poll path,
// the liveness timer and the two buttons cannot drift into disagreeing about it.
//
// Ordered by cost and by strength. The transport probe is free while the shared
// replica implementation is Valid, so it is asked first and settles the healthy
// case outright. Everything after it exists because "no reply" is not a verdict:
// the OS knows whether the process is there, and only when it cannot be asked
// does the node's log get a say.
bool BlockchainBackend::moduleConfirmedGone()
{
    if (moduleIsAlive())
        return false;

    switch (nodeProcessEvidence()) {
    case ProcessEvidence::Alive:
        return false;
    case ProcessEvidence::Gone:
        return true;
    case ProcessEvidence::Unknown:
        break;
    }
    return !nodeLogAdvanced();
}

void BlockchainBackend::declareModuleGone()
{
    m_consecutivePollFailures = 0;
    m_livenessMisses = 0;
    m_livenessTimer->stop();
    setNodeModuleReachable(false);
    setNodeRecovering(false);

    // Prefer the log's account of why, but only when it is not a recovery: the
    // tail says "replaying stored blocks" right up to the moment the process
    // dies, and reporting that for a dead node relabels a failure as progress.
    const Rule* cause = diagnoseNode();
    setLastErrorMessage(
        (cause && !cause->recovering)
            ? tr(cause->message)
            : tr("The node process stopped unexpectedly. Start it again."));
    setDatabaseDamaged(isDatabaseCause(cause));
    setStatus(Error);
}

void BlockchainBackend::startUptime()
{
    if (m_uptime.isValid())
        return;
    m_uptime.start();
    m_offlineReadings = 0;
    setUptimeSeconds(0);
    m_uptimeTimer->start(uptimeTickMs(0));
}

void BlockchainBackend::stopUptime()
{
    m_uptimeTimer->stop();
    m_uptime.invalidate();
    m_offlineReadings = 0;
    setUptimeSeconds(0);
}

void BlockchainBackend::applyOnlineReading(bool modeOnline)
{
    if (modeOnline) {
        m_offlineReadings = 0;
        startUptime();
        return;
    }

    m_offlineReadings += 1;
    if (!m_uptime.isValid() || m_offlineReadings >= kOfflineReadingsBeforeDrop)
        stopUptime();
}

// Tail the node's newest log and map a known signature to a cause. Null when
// nothing recognisable is found (the caller then keeps the original message).
QStringList BlockchainBackend::nodeLogTailLines() const
{
    QFile f(newestNodeLogPath());
    if (f.fileName().isEmpty() || !f.open(QIODevice::ReadOnly))
        return {};

    const qint64 size = f.size();
    const qint64 tail = qMin<qint64>(size, kLogTailBytes);
    if (!f.seek(size - tail))
        return {};
    QByteArray buf = f.readAll();

    // A mid-file seek can land inside a multi-byte sequence; drop the partial
    // first line rather than decoding it into replacement characters.
    if (tail < size)
        buf = buf.mid(buf.indexOf('\n') + 1);

    // The node colours its log file, and a level token such as ERROR then has
    // escape codes where isFailureLine looks for a space.
    static const QRegularExpression colour(QStringLiteral("\x1b\\[[0-9;]*m"));
    return QString::fromUtf8(buf).remove(colour).split(QLatin1Char('\n'));
}

// The node gives up by itself when it can't catch up ("Initial Block Download
// failed: ... Initiating graceful shutdown") while the module keeps answering,
// with errors, so nothing else notices. Only a line from this run counts: the
// log file is appended across runs.
bool BlockchainBackend::nodeShutDownItself() const
{
    static const QRegularExpression stamp(QStringLiteral(
        "(\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\d)(?:\\.(\\d{1,3})\\d*)?Z"));
    const QStringList lines = nodeLogTailLines();
    for (int i = lines.size() - 1; i >= 0; --i) {
        if (!lines.at(i).contains(QLatin1String("Initiating graceful shutdown")))
            continue;
        const QRegularExpressionMatch m = stamp.match(lines.at(i));
        const QDateTime at = m.hasMatch()
            ? QDateTime::fromString(
                  QStringLiteral("%1.%2Z").arg(m.captured(1), m.captured(2).leftJustified(3, '0')),
                  Qt::ISODateWithMs)
            : QDateTime();
        return at.isValid() && m_runStartedAt.isValid() && at >= m_runStartedAt;
    }
    return false;
}

const BlockchainBackend::Rule* BlockchainBackend::scanNodeLog() const
{
    const QStringList lines = nodeLogTailLines();
    if (lines.isEmpty())
        return nullptr;

    // Once something matches, keep looking back this far for a more specific
    // verdict — the reason a node died is logged just before the crash. Bounded
    // so a stale cause from an earlier run in the same tail can't win.
    constexpr int kLookbackLines = 300;

    const Rule* best = nullptr;
    int bestLine = -1;

    for (int i = lines.size() - 1; i >= 0; --i) {
        if (best && bestLine - i > kLookbackLines)
            break;
        const QString& line = lines.at(i);
        const bool failureLine = isFailureLine(line);
        for (const Rule& rule : kRules) {
            if (!rule.recovering && !failureLine)
                continue;
            if (!line.contains(QLatin1String(rule.needle)))
                continue;
            // Recovery means the node is coming up — but only if it is still
            // the newest word. A failure logged *after* a replay line means the
            // replay is over, and returning "catching up" for a node that has
            // since crashed turns a hard failure into a reassuring progress
            // message. A replay line is also a boundary: anything older than it
            // belongs to a previous phase, so stop rather than keep looking.
            if (rule.recovering)
                return best ? best : &rule;
            // Lower priority wins outright; newest wins within a priority,
            // which the newest-first walk already gives us.
            if (!best || rule.priority < best->priority) {
                best = &rule;
                bestLine = i;
            }
            break;
        }
        if (best && best->priority == RootCause)
            break;
    }
    return best;
}

// The node view polls getCryptarchiaInfo on a timer; without this cache every
// failed tick would re-read and re-scan the log tail.
const BlockchainBackend::Rule* BlockchainBackend::diagnoseNode() const
{
    if (m_diagnosisAge.isValid() && m_diagnosisAge.elapsed() < kDiagnosisCacheMs)
        return m_lastDiagnosis;
    m_lastDiagnosis = scanNodeLog();
    m_diagnosisAge.restart();
    return m_lastDiagnosis;
}

namespace result {

static LogosResult err(const QString& message)
{
    return LogosResult{false, QVariant(), message};
}

// Normalises a `QVariant` (e.g. from a `invokeRemoteMethod()`) call to a `LogosResult`.
//
// `invokeRemoteMethod()` might return an invalid `QVariant` when the call itself fails to get a reply (e.g.: timeout).
// This function normalises the reply for the `LogosResult` case.
static LogosResult toLogosResult(const QVariant& reply)
{
    if (!reply.isValid())
        return err(QStringLiteral("Call failed."));
    return reply.value<LogosResult>();
}

static QString toErrorMessage(const LogosResult& result)
{
    return QStringLiteral("Error: %1").arg(result.error.toString());
}

} // namespace result

// A failed call the transport could actually diagnose. The codes are the
// canonical ones from logos_call_error.h; the message underneath them names the
// module and the method, which is worth keeping because none of this reaches the
// node — there is nothing in its log to cross-reference.
static QString describeCallError(const logos::CallError& error)
{
    const QString detail = QString::fromStdString(error.message);
    const QString code = QString::fromStdString(error.code);

    if (code == QLatin1String("timeout"))
        return QObject::tr("The node module did not answer in time. It is most likely busy "
                           "replaying blocks — the reading will come back on its own.");
    if (code == QLatin1String("object_unavailable"))
        return QObject::tr("The node module is not reachable. Its process may have stopped.");
    if (code == QLatin1String("transport_error"))
        return QObject::tr("The connection to the node module failed: %1").arg(detail);
    if (code == QLatin1String("unauthorized"))
        return QObject::tr("The node module refused the call: %1").arg(detail);
    if (code == QLatin1String("dispatch_failed"))
        return QObject::tr("The node module could not dispatch the call: %1").arg(detail);
    // call_failed, and anything added to the vocabulary later. The detail still
    // names the module and method, which beats the bare code.
    return detail.isEmpty() ? QObject::tr("The call failed for an unreported reason.")
                            : QObject::tr("The call failed: %1").arg(detail);
}

namespace result {

// Returns a stringified version of a `LogosResult`.
//
// Used in some places that consume the success and error properties in the same manner.
static QString toDisplayMessage(const LogosResult& result)
{
    return result.success ? result.value.toString() : toErrorMessage(result);
}

static QVariantMap toVariantMap(const LogosResult& result)
{
    return QVariantMap{
        {"success", result.success},
        {"value", result.value},
        {"error", result.error},
    };
}

} // namespace result

// Decode a base58 (Bitcoin alphabet) string to raw bytes. On an invalid
// character *ok is set to false and an empty array is returned.
static QByteArray decodeBase58(const QString& input, bool* ok)
{
    static const QByteArray kAlphabet =
        "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

    const QByteArray s = input.trimmed().toLatin1();
    QByteArray bytes; // little-endian while building, reversed at the end
    bytes.append('\0');

    for (const char c : s) {
        const int value = kAlphabet.indexOf(c);
        if (value < 0) {
            if (ok) *ok = false;
            return {};
        }
        int carry = value;
        for (int j = 0; j < bytes.size(); ++j) {
            carry += static_cast<unsigned char>(bytes[j]) * 58;
            bytes[j] = static_cast<char>(carry & 0xff);
            carry >>= 8;
        }
        while (carry > 0) {
            bytes.append(static_cast<char>(carry & 0xff));
            carry >>= 8;
        }
    }

    // Each leading '1' maps to a leading zero byte.
    for (int i = 0; i < s.size() && s[i] == '1'; ++i)
        bytes.append('\0');

    std::reverse(bytes.begin(), bytes.end());
    if (ok) *ok = true;
    return bytes;
}

BlockchainBackend::BlockchainBackend(LogosAPI* logosAPI, QObject* parent)
    : BlockchainBackendSimpleSource(parent)
    , m_logosAPI(logosAPI)
    , m_accountsModel(new AccountsModel(this))
    , m_blockModel(new BlockModel(this))
    , m_claimsModel(new ClaimsModel(ClaimLedger::Kind::Staking, this))
    , m_miningClaimsModel(new ClaimsModel(ClaimLedger::Kind::Mining, this))
{
    setStatus(NotStarted);
    // Nothing has contradicted it yet; only a failed probe may say otherwise.
    setNodeModuleReachable(true);
    setBlendRole(Unknown);
    clearNetwork();
    // TODO(logos-co/logos-liblogos#219). -1, not 0: the first CPU sample of a
    // PID has nothing to diff against and reads 0.0, and an idle-looking node is
    // a worse lie than an empty tile. Core count is fixed for the process.
    setNodeCpuPercent(-1.0);
    setNodeMemoryMb(-1.0);
    setNodeDiskUsedMb(-1.0);
    setNodeDiskFreeMb(-1.0);
    setCpuCount(QThread::idealThreadCount());
    setUseGeneratedConfig(false);
    setConfigState(ConfigUnknown);
    const QString stateDir = userDirStateDir();
    if (!stateDir.isEmpty()) {
        QDir().mkpath(stateDir);
        setResumeSettingsPath(
            QUrl::fromLocalFile(QDir(stateDir).filePath(QStringLiteral("resume.ini"))).toString());
    }
    if (!stateDir.isEmpty())
        QDir().mkpath(stateDir);
    setGeneratedUserConfigPath(
        (stateDir.isEmpty() ? QDir::currentPath() : stateDir)
        + QStringLiteral("/user_config.yaml"));

    // Restore saved config paths
    const auto s = appSettings();
    const QString envConfigPath =
        QString::fromUtf8(qgetenv("LB_CONFIG_PATH"));
    const QString savedUserConfig =
        s->value("userConfigPath").toString();
    const QString savedDeploymentConfig =
        s->value("deploymentConfigPath").toString();

    const auto restorableOr = [](const QString& saved, const char* what) -> QString {
        if (saved.isEmpty())
            return QString();
        const QString local = toLocalPath(saved);
        if (QFile::exists(local))
            return local;
        qWarning() << "BlockchainBackend: ignoring saved" << what
                   << "- file no longer exists:" << local;
        return QString();
    };

    const QString restoredUserConfig = restorableOr(savedUserConfig, "user config");
    const QString restoredDeploymentConfig =
        restorableOr(savedDeploymentConfig, "deployment config");

    if (!envConfigPath.isEmpty())
        setUserConfig(toLocalPath(envConfigPath));
    else if (!restoredUserConfig.isEmpty())
        setUserConfig(restoredUserConfig);
    setNodeDataDir(nodeDatabaseDir());
    setNodeKeystorePath(nodeKeystorePath());
    refreshKeysBackedUp();

    if (!restoredDeploymentConfig.isEmpty())
        setDeploymentConfig(restoredDeploymentConfig);

    // Uptime. The clock itself is driven by applyOnlineReading off the status
    // poll; this only widens the tick as the number grows, so the property is
    // never pushed faster than the view can render it.
    m_uptimeTimer = new QTimer(this);
    connect(m_uptimeTimer, &QTimer::timeout, this, [this]() {
        const qint64 secondsUp = m_uptime.elapsed() / 1000;
        setUptimeSeconds(static_cast<int>(secondsUp));
        const int next = uptimeTickMs(secondsUp);
        if (m_uptimeTimer->interval() != next)
            m_uptimeTimer->setInterval(next);
    });
    // Driven off the status transition rather than each setStatus call site, so
    // every path that leaves Running — a stop, an error, a module that vanished
    // — stops the clock without having to remember to.
    connect(this, &BlockchainBackendSimpleSource::statusChanged, this, [this]() {
        if (status() != Running)
            stopUptime();
    });

    // nodeRecovering describes a node on its way up. Any state that is not on
    // its way up has to clear it, or a node you stopped mid-replay stays at
    // Stopped while the hero keeps reporting "Bootstrapping" from the leftover
    // flag — the recovery branch outranks the stopped one.
    connect(this, &BlockchainBackendSimpleSource::statusChanged, this, [this]() {
        if (status() != Running && status() != Starting)
            setNodeRecovering(false);
    });

    // Cheap while the module is healthy — the shared replica implementation is
    // already valid, so this returns without a round trip — and only costs its
    // timeout when there is nothing there, which is exactly when we are about to
    // report it.
    m_livenessTimer = new QTimer(this);
    m_livenessTimer->setInterval(kLivenessIntervalMs);
    connect(m_livenessTimer, &QTimer::timeout, this, [this]() {
        if (moduleIsAlive()) {
            m_livenessMisses = 0;
            return;
        }
        // A missed probe is not a verdict. Only a run of them is, and even then
        // only if no block has arrived to contradict it in the meantime — see
        // the processed-block handler, which resets this on every arrival.
        if (++m_livenessMisses < kLivenessMissesBeforeGone) {
            qWarning() << "liveness: probe missed" << m_livenessMisses << "of"
                       << kLivenessMissesBeforeGone << "- the module may just be busy";
            return;
        }
        // Last word before the verdict, and it belongs to the OS rather than to
        // the transport: a process that exists is a module that is busy. Start
        // the run again so a node that really does die still has to be caught,
        // just one more round later.
        if (!moduleConfirmedGone()) {
            qWarning() << "liveness: probes missed but the module process is still there"
                       << "- treating the module as busy, not gone";
            m_livenessMisses = 0;
            return;
        }
        declareModuleGone();
    });
    connect(this, &BlockchainBackendSimpleSource::statusChanged, this, [this]() {
        // Starting counts: start does not return until the node is fully up, so
        // a module that dies mid-replay would otherwise sit unchallenged behind
        // a headline that is only true because nothing can correct it.
        if (status() == Running || status() == Starting) {
            // A fresh run of probes for a fresh run of the node: misses carried
            // over from the last one would count towards this one's verdict.
            m_livenessMisses = 0;
            m_livenessTimer->start();
        } else {
            m_livenessTimer->stop();
        }
    });

    // Re-apply pre-.rep behavior: normalize file URLs, then persist (as master did in setters).
    connect(this, &BlockchainBackendSimpleSource::userConfigChanged, this, [this]() {
        const QString p = userConfig();
        const QString n = toLocalPath(p);
        if (n != p) {
            QSignalBlocker b(this);
            setUserConfig(n);
        }
        appSettings()->setValue("userConfigPath", userConfig());
        // Derived from the config's location, so they move with it.
        setNodeDataDir(nodeDatabaseDir());
        setDatabaseResetError(QString());
        setNodeKeystorePath(nodeKeystorePath());
        // A different config means different keys and different jobs for them,
        // and nobody has a copy of the new keystore yet.
        refreshKeysBackedUp();
        refreshAccountRoles();
        setConfigState(ConfigUnknown);
    });
    connect(this, &BlockchainBackendSimpleSource::deploymentConfigChanged, this, [this]() {
        const QString p = deploymentConfig();
        const QString n = toLocalPath(p);
        if (n != p) {
            QSignalBlocker b(this);
            setDeploymentConfig(n);
        }
        appSettings()->setValue("deploymentConfigPath", deploymentConfig());
    });

    // A chain id arrives once per run, and a different one means a different
    // ledger
    connect(this, &BlockchainBackendSimpleSource::chainIdChanged, this, [this]() {
        if (chainId().isEmpty())
            return;
        m_claimsLoaded = false;
        m_genesisId.clear();
        m_libSlot = 0;
        m_libId.clear();
        m_libIdSlot = 0;
        m_catchUpSpan = kCatchUpSlotsPerPoll;
        m_catchUpStuckSlot = 0;
        m_catchUpStuckAttempts = 0;
        m_catchUpUnavailableSlot = 0;
        m_pendingEventBlocks.clear();
        setEarnedTotal(QString());
        setEarnedClaimCount(0);
    });

    // Mining that was on when restartBlockchain began comes back with the node.
    // Sent before the node is online, the PoW service queues it until it is.
    connect(this, &BlockchainBackendSimpleSource::statusChanged, this, [this]() {
        if (status() == Running && m_resumeMining) {
            m_resumeMining = false;
            QTimer::singleShot(0, this, [this]() {
                if (status() == Running)
                    powStartMining();
            });
        } else if (status() == Stopped || status() == Error) {
            m_resumeMining = false;
        }
    });

    // The database appears on a node's first run, and a start or stop is when
    // it can have changed.
    connect(this, &BlockchainBackendSimpleSource::statusChanged, this, [this]() {
        setNodeDataDir(nodeDatabaseDir());
    });

    // A node that isn't running has no blend role. Acquiring one is driven from
    // getCryptarchiaInfo, which is where the readiness edge is visible.
    connect(this, &BlockchainBackendSimpleSource::statusChanged, this, [this]() {
        if (status() != Running) {
            setBlendRole(Unknown);
            clearStake();
            clearNetwork();
            setChainId(QString());
            // A queued block is a fact about the chain, not about the run that
            // happened to notice it — it names a claim that was paid and is
            // still owed a lookup. Discarding it here lost those rewards for
            // good, so it is written out instead, and the next run picks the
            // queue back up where this one left it.
            saveClaims(/*force=*/true);
            // The sampler only runs from the status poll, so leaving these up
            // would freeze the last reading on screen and present it as live —
            // the same trap the network counters fell into. Disk is deliberately
            // left alone: it describes a directory, which outlives the node.
            setNodeCpuPercent(-1.0);
            setNodeMemoryMb(-1.0);
            m_cpuSampledOnce = false;
            m_chainOnline = false;
            m_powServiceUp = false;
            m_powIsMining = false;
            m_powAutoClaimArmed = false;
            m_powEveryTargetReached = false;
            setPowStatusKnown(false);
            // The node does not persist mining: stopping it, or losing it,
            // leaves mining off
            setMiningRequested(false);
            // Auto-claim is not persisted either. The config reading goes with
            // it: the next start takes its own, and the override the user may
            // have applied to this run does not outlive the run it was for.
            setAutoClaimRunning(false);
            m_autoClaimConfigured = false;
            m_autoClaimUserToggled = false;
            setPowRewardsEnabled(false);
            setAutoClaimTick(0);
            setAutoClaimTickUnit(QString());
            setPowClaimTargets(QVariantList());
            publishPowState();
        }
    });

    // The block model parses every incoming block already, so it reports the
    // claims it sees rather than making us walk the same payload twice.

    if (!m_logosAPI) {
        qWarning() << "BlockchainBackend: constructed without LogosAPI";
        return;
    }

    m_blockchainClient = m_logosAPI->getClient(BLOCKCHAIN_MODULE_NAME);

    // Fires as soon as it is switched on, not one interval later: opening the
    // Mining tab used to show the previous visit's number for five seconds with
    // nothing marking it as stale.
    m_claimablePollTimer = new QTimer(this);
    m_claimablePollTimer->setInterval(5000);
    connect(m_claimablePollTimer, &QTimer::timeout, this,
            &BlockchainBackend::pollClaimableRewards);
    // Two reasons to poll, and they are not the same reason. Someone watching the
    // Mining tab wants a live number; a mining node needs watching whether anyone
    // is looking or not, because the stall this feeds is a thing you want to be
    // told about, not a thing you have to go and check. The background cadence is
    // slower because a stall is measured in minutes.
    auto syncClaimablePolling = [this]() {
        const bool watching = claimablePollActive();
        const bool wanted = watching || miningActive();
        if (!wanted) {
            m_claimablePollTimer->stop();
            // Nothing is producing tickets, so a count that stopped moving says
            // nothing. Leaving the flag up would strand it on screen.
            setPowActive(false);
            return;
        }

        m_claimablePollTimer->setInterval(watching ? 5000 : 30000);
        if (!m_claimablePollTimer->isActive())
            pollClaimableRewards();
        m_claimablePollTimer->start();
    };
    connect(this, &BlockchainBackendSimpleSource::claimablePollActiveChanged, this,
            syncClaimablePolling);
    connect(this, &BlockchainBackendSimpleSource::miningActiveChanged, this, syncClaimablePolling);
    connect(this, &BlockchainBackendSimpleSource::miningRequestedChanged, this,
            &BlockchainBackend::publishPowState);
    connect(this, &BlockchainBackendSimpleSource::autoClaimRunningChanged, this,
            &BlockchainBackend::publishPowState);

    // The restored config was set before this client existed and before the
    // handler above was connected, so neither fired for it. Everything needed
    // is in place now.
    refreshAccountRoles();
    if (!m_blockchainClient) {
        setError(QStringLiteral("Module not initialized"));
        qWarning() << "BlockchainBackend: failed to get blockchain module client";
        return;
    }

    // TODO(logos-co/logos-liblogos#219): for the node module's PID, nothing else.
    // A missing modules_state costs the CPU and memory tiles and nothing more,
    // so it warns rather than setError()ing the whole backend.
    m_modulesStateClient = m_logosAPI->getClient(MODULES_STATE_MODULE_NAME);
    if (!m_modulesStateClient)
        qWarning() << "BlockchainBackend: no modules_state client; "
                      "CPU and memory will read as unavailable";

    LogosObject* replica =
        m_blockchainClient->requestObject(BLOCKCHAIN_MODULE_NAME);
    if (replica) {

        // Fires per block the node *processes*, which includes the blocks it
        // applies while catching up — the phase where get_cryptarchia_info is
        // most likely to be too busy to answer.
        m_blockchainClient->onEvent(
            replica, "processedBlock",
            [this](const QString&, const QVariantList& data) {
                const QString raw = data.isEmpty() ? QString() : data.first().toString();
                // The stream reports its own end exactly once, as the JSON
                // literal `null`. It cannot be resubscribed without restarting
                // the node, so the silence that follows is terminal — say so
                // rather than letting it read as a slow node.
                if (raw.trimmed() == QLatin1String("null")) {
                    setBlockStreamEnded(true);
                    return;
                }
                // The module subscribes to this stream only after start() has
                // returned, so anything arriving on it while we still believe we
                // are Starting is proof the call finished — whatever became of
                // its reply. If we are still NotStarted (e.g. module autostart
                // brought the node up after the initial check), adopt it now so
                // the UI never stays stuck on "Not started" while blocks arrive.
                if (status() == Starting)
                    setStatus(Running);
                else if (status() == NotStarted)
                    completeNodeAdoption(QString());
                // A module pushing blocks is alive, whatever the liveness probe
                // makes of it. The probe can only ask the transport; this is the
                // module itself doing work, so it outranks a missed probe and
                // clears the run before it can reach a verdict.
                //
                // Both runs, not just the timer's: the poll path reaches the
                // same declareModuleGone() from its own counter, so leaving that
                // one standing lets a busy node be condemned by the poll while
                // the blocks that disprove it are still arriving.
                m_livenessMisses = 0;
                m_consecutivePollFailures = 0;
                setProcessedBlockCount(processedBlockCount() + 1);

                // The blocks themselves, from this stream rather than newBlock.
                // Same underlying subscription and the same storage read, so
                // nothing arrives later — but this one drops a lagged item and
                // carries on where newBlock's reader exits its loop for good,
                // which is why the Blocks view used to freeze partway through
                // every initial sync and only a node restart brought it back.
                // It also announces its own end, which newBlock never did.
                m_blockModel->appendRaw(
                    QDateTime::currentDateTime().toString("HH:mm:ss"), raw);
                // Parses and queues; the module calls the queue needs are the
                // status poll's job. Issuing one from here would block the
                // module inside its own delivery path.
                noteProcessedBlock(raw);
            });
    } else {
        setError(QStringLiteral("Failed to subscribe to events"));
    }


    m_adoptTimer = new QTimer(this);
    m_adoptTimer->setInterval(2500);
    connect(m_adoptTimer, &QTimer::timeout, this, &BlockchainBackend::adoptRunningNode);
    connect(this, &BlockchainBackendSimpleSource::statusChanged, this, [this]() {
        if (status() == NotStarted) {
            if (!m_adoptTimer->isActive())
                m_adoptTimer->start();
        } else {
            m_adoptTimer->stop();
        }
    });

    QTimer::singleShot(0, this, &BlockchainBackend::adoptRunningNode);
    if (status() == NotStarted)
        m_adoptTimer->start();

    qDebug() << "BlockchainBackend: initialized";
}

void BlockchainBackend::completeNodeAdoption(const QString& cfg)
{
    if (status() != NotStarted)
        return;
    qDebug() << "BlockchainBackend: adopting running node" << cfg;
    if (userConfig().isEmpty() && !cfg.isEmpty())
        setUserConfig(cfg);
    setNodeModuleReachable(true);
    setLastErrorMessage(QString());
    setConfigState(ConfigOk);
    setStatus(Running);
    QPointer<BlockchainBackend> self(this);
    QTimer::singleShot(500, this, [self]() {
        if (!self)
            return;
        self->refreshAccounts();
        self->seedAutoClaimFromConfig();
    });
}

void BlockchainBackend::adoptRunningNode()
{
    if (!m_blockchainClient || !moduleIsAlive())
        return;
    QPointer<BlockchainBackend> self(this);
    if (!m_autostartQueried) {
        m_blockchainClient->invokeRemoteMethodAsync(
            BLOCKCHAIN_MODULE_NAME, QStringLiteral("autostart_get"), QVariantList{},
            [self](QVariant reply) {
                const LogosResult r = result::toLogosResult(reply);
                if (self && r.success) {
                    self->m_autostartQueried = true;
                    self->m_moduleAutostart = QJsonDocument::fromJson(r.value.toString().toUtf8())
                                                  .object().value(QStringLiteral("enabled")).toBool();
                }
            },
            Timeout(5000));
    }
    if (status() != NotStarted || m_adoptPollInFlight)
        return;
    m_adoptPollInFlight = true;
    m_blockchainClient->invokeRemoteMethodAsync(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("node_status"), QVariantList{},
        [self](QVariant reply) {
            if (!self)
                return;
            self->m_adoptPollInFlight = false;
            if (self->status() != NotStarted)
                return;
            const LogosResult r = result::toLogosResult(reply);
            if (!r.success)
                return; // a module without node_status: nothing to adopt
            const QJsonObject o = QJsonDocument::fromJson(r.value.toString().toUtf8()).object();
            if (!o.value(QStringLiteral("running")).toBool())
                return;
            self->completeNodeAdoption(o.value(QStringLiteral("config_path")).toString());
        },
        Timeout(5000));
}

QVariantMap BlockchainBackend::setNodeAutostart(bool enabled)
{
    const QVariantMap reply = invokeJsonMethod(QStringLiteral("autostart_set"),
                            QVariantList{ enabled ? QStringLiteral("{\"enabled\":true}")
                                                  : QStringLiteral("{\"enabled\":false}") });
    if (reply.value(QStringLiteral("success")).toBool())
        m_moduleAutostart = enabled;
    return reply;
}

QVariantMap BlockchainBackend::getNodeAutostart()
{
    const QVariantMap reply = invokeJsonMethod(QStringLiteral("autostart_get"), QVariantList{});
    if (reply.value(QStringLiteral("success")).toBool())
        m_moduleAutostart = QJsonDocument::fromJson(reply.value(QStringLiteral("value")).toString().toUtf8())
                                .object().value(QStringLiteral("enabled")).toBool();
    return reply;
}

// The LEZ RPC in use: the user's override (Settings, windows.15) or the
// build's metadata lez_rpc_url. https anywhere; plain http only to this
// machine, for a local LEZ sequencer (e.g. a 0.4 release candidate).
QString BlockchainBackend::lezRpcUrl() const
{
    const QString o = appSettings()->value(QStringLiteral("lezRpcUrl")).toString().trimmed();
    return lezRpcUrlAllowed(o) ? o : m_lezRpcUrl;
}

bool BlockchainBackend::lezRpcUrlAllowed(const QString& text)
{
    const QUrl url(text);
    if (text.isEmpty() || !url.isValid() || url.host().isEmpty())
        return false;
    if (url.scheme() == QLatin1String("https"))
        return true;
    const QString h = url.host().toLower();
    return url.scheme() == QLatin1String("http")
           && (h == QLatin1String("localhost") || h == QLatin1String("127.0.0.1") || h == QLatin1String("::1"));
}

struct BlockchainBackend::LezCancelToken {
    bool cancelled = false;
    QVector<QPointer<QNetworkReply>> replies;

    void cancel() {
        if (cancelled)
            return;
        cancelled = true;
        const auto list = replies;
        replies.clear();
        for (const QPointer<QNetworkReply>& r : list) {
            if (r && !r->isFinished())
                r->abort();
        }
    }
};

struct BlockchainBackend::LezNetworkBatch {
    QString url;
    std::shared_ptr<LezCancelToken> cancel = std::make_shared<LezCancelToken>();
    QVector<std::function<void(const QVariantMap&)>> waiters;
    bool bindingDone = false;
    bool channelDone = false;
    bool finished = false;
    QString version;
    QString channelId;
};

struct BlockchainBackend::LezFormatBatch {
    QString url;
    QString channel;
    std::shared_ptr<LezCancelToken> cancel = std::make_shared<LezCancelToken>();
    QVector<std::function<void(int, const QString&)>> waiters;
    int total = 0;
    int remaining = 0;
    bool done = false;
    QString firstError;
};

namespace {
QVariantMap parseLezAccountBalanceReply(const QJsonObject& o, const QByteArray& data)
{
    if (o.contains(QStringLiteral("error")))
        return result::toVariantMap(result::err(QStringLiteral("LEZ RPC: ")
            + QString::fromUtf8(QJsonDocument(o.value(QStringLiteral("error")).toObject()).toJson(QJsonDocument::Compact))));
    const QJsonValue v = o.value(QStringLiteral("result"));
    QString out;
    if (v.isString())
        out = v.toString();
    else if (v.isDouble()) {
        // getAccountBalance answers a u128 as a bare JSON number; a double
        // loses digits past 2^53, so take the digits from the raw text.
        static const QRegularExpression rawResult(QStringLiteral("\"result\"\\s*:\\s*([0-9]+)\\s*[,}]"));
        const QRegularExpressionMatch m = rawResult.match(QString::fromUtf8(data));
        out = m.hasMatch() ? m.captured(1) : QString::number(static_cast<qint64>(v.toDouble()));
    }
    else if (v.isObject() && v.toObject().contains(QStringLiteral("balance")))
        out = v.toObject().value(QStringLiteral("balance")).toVariant().toString();
    if (out.isEmpty())
        return result::toVariantMap(result::err(QStringLiteral("LEZ RPC: unexpected answer")));
    return result::toVariantMap(LogosResult{true, QVariant(out), QVariant()});
}
} // namespace

void BlockchainBackend::abortAllLezReplies()
{
    if (m_lezPrepareCancel) {
        m_lezPrepareCancel->cancel();
        m_lezPrepareCancel.reset();
        m_lezPrepareReqId.clear();
    }
    if (m_lezDepositCancel) {
        m_lezDepositCancel->cancel();
        m_lezDepositCancel.reset();
        m_lezDepositReqId.clear();
    }
    if (m_lezNetworkBatch) {
        m_lezNetworkBatch->finished = true;
        m_lezNetworkBatch->cancel->cancel();
        m_lezNetworkBatch.reset();
    }
    if (m_lezFormatBatch) {
        m_lezFormatBatch->done = true;
        m_lezFormatBatch->cancel->cancel();
        m_lezFormatBatch.reset();
    }
    const auto active = m_lezActiveReplies;
    m_lezActiveReplies.clear();
    for (const QPointer<QNetworkReply>& r : active) {
        if (r && !r->isFinished())
            r->abort();
    }
}

// One asynchronous JSON-RPC call to the LEZ sequencer. Never blocks the
// backend thread; attaches QNetworkReply::finished and transfer/fallback
// timeout handlers, guarded by QPointer<BlockchainBackend>.
void BlockchainBackend::lezRpcAsync(const QString& method, const QJsonArray& params,
                                    const std::shared_ptr<LezCancelToken>& cancel,
                                    LezRpcCallback callback,
                                    const QString& urlOverride)
{
    if (cancel && cancel->cancelled) {
        if (callback)
            callback(false, QJsonObject(), QByteArray(), QStringLiteral("Cancelled."));
        return;
    }
    const QString rpcUrl = urlOverride.isEmpty() ? lezRpcUrl() : urlOverride;
    if (!lezRpcUrlAllowed(rpcUrl)) {
        if (callback)
            callback(false, QJsonObject(), QByteArray(),
                     QStringLiteral("The LEZ RPC URL must be https (or http://localhost)."));
        return;
    }
    if (!m_net)
        m_net = new QNetworkAccessManager(this);
    QNetworkRequest req{QUrl(rpcUrl)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("logos-blockchain-ui"));
    const int timeoutMs = m_lezRpcTimeoutMs > 0 ? m_lezRpcTimeoutMs : 15000;
    req.setTransferTimeout(timeoutMs);
    const QJsonObject body{ { QStringLiteral("jsonrpc"), QStringLiteral("2.0") },
                            { QStringLiteral("id"), 1 },
                            { QStringLiteral("method"), method },
                            { QStringLiteral("params"), params } };
    QNetworkReply* r = m_net->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QPointer<QNetworkReply> replyPtr(r);
    m_lezActiveReplies.append(replyPtr);
    if (cancel)
        cancel->replies.append(replyPtr);

    auto timedOut = std::make_shared<bool>(false);
    auto* fallbackTimer = new QTimer(r);
    fallbackTimer->setSingleShot(true);
    connect(fallbackTimer, &QTimer::timeout, r, [replyPtr, timedOut]() {
        if (replyPtr && !replyPtr->isFinished()) {
            *timedOut = true;
            replyPtr->abort();
        }
    });
    fallbackTimer->start(timeoutMs + 1000);

    QPointer<BlockchainBackend> self(this);
    connect(r, &QNetworkReply::finished, this,
            [self, replyPtr, cancel, timedOut, cb = std::move(callback)]() mutable {
                if (!replyPtr)
                    return;
                QNetworkReply* reply = replyPtr.data();
                const QByteArray data = reply->isOpen() ? reply->readAll() : QByteArray();
                const QNetworkReply::NetworkError errCode = reply->error();
                const QString netError = errCode == QNetworkReply::NoError ? QString() : reply->errorString();
                reply->deleteLater();
                if (!self)
                    return;
                self->m_lezActiveReplies.removeAll(replyPtr);
                if (cancel && cancel->cancelled) {
                    if (cb)
                        cb(false, QJsonObject(), QByteArray(), QStringLiteral("Cancelled."));
                    return;
                }
                if (*timedOut || errCode == QNetworkReply::TimeoutError
                    || (errCode == QNetworkReply::OperationCanceledError && data.isEmpty())) {
                    if (cb)
                        cb(false, QJsonObject(), QByteArray(),
                           QStringLiteral("The LEZ RPC did not answer in time."));
                    return;
                }
                if (!netError.isEmpty() && data.isEmpty()) {
                    if (cb)
                        cb(false, QJsonObject(), QByteArray(), QStringLiteral("LEZ RPC: ") + netError);
                    return;
                }
                const QJsonDocument doc = QJsonDocument::fromJson(data);
                if (!doc.isObject()) {
                    if (cb)
                        cb(false, QJsonObject(), QByteArray(), QStringLiteral("LEZ RPC: unexpected answer"));
                    return;
                }
                if (cb)
                    cb(true, doc.object(), data, QString());
            });
}

// Which LEZ the RPC runs. The bridge deposit metadata differs:
//   0.3.x: borsh AccountId = the 32-byte id;
//   0.4.x (final): DepositMetadata { Identified(Key(SigningKeyState)) } = 01 00 00 || key
//   commitment (35 bytes); the rc1-rc3 form 01 00 || pk (34 bytes) is skipped by the final sequencer.
// Each sequencer skips the other's form and the notes stay locked in the
// channel, so a deposit is only built when this answered. 0.4 added the
// getPublications / getRecoveryBinding methods; 0.3 says "Method not found".
// Runs getRecoveryBinding and getChannelId in parallel and coalesces duplicate
// in-flight probes for the same RPC URL.
void BlockchainBackend::lezNetworkFetch(std::function<void(const QVariantMap&)> callback)
{
    const QString url = lezRpcUrl();
    const auto buildOut = [this](const QString& targetUrl, const QString& ver, const QString& ch) {
        QVariantMap out;
        out.insert(QStringLiteral("rpc_url"), targetUrl);
        out.insert(QStringLiteral("default_rpc_url"), m_lezRpcUrl);
        out.insert(QStringLiteral("lez_version"), ver);
        out.insert(QStringLiteral("rpc_channel_id"), ch);
        return result::toVariantMap(LogosResult{true, out, QVariant()});
    };
    if (m_lezVersionUrl == url && !m_lezVersion.isEmpty()) {
        if (callback)
            callback(buildOut(url, m_lezVersion, m_lezRpcChannelId));
        return;
    }
    if (m_lezNetworkBatch && !m_lezNetworkBatch->finished && m_lezNetworkBatch->url == url) {
        if (callback)
            m_lezNetworkBatch->waiters.append(std::move(callback));
        return;
    }
    auto batch = std::make_shared<LezNetworkBatch>();
    batch->url = url;
    if (callback)
        batch->waiters.append(std::move(callback));
    m_lezNetworkBatch = batch;

    QPointer<BlockchainBackend> self(this);
    const auto failBatch = [self, batch](const QString& err) {
        if (!self || batch->finished)
            return;
        batch->finished = true;
        if (self->m_lezNetworkBatch == batch)
            self->m_lezNetworkBatch.reset();
        batch->cancel->cancel();
        const QVariantMap res = result::toVariantMap(result::err(err));
        const auto waiters = std::move(batch->waiters);
        for (const auto& w : waiters)
            if (w) w(res);
    };
    const auto maybeComplete = [self, batch, buildOut]() {
        if (!self || batch->finished || !batch->bindingDone || !batch->channelDone)
            return;
        batch->finished = true;
        if (self->m_lezNetworkBatch == batch)
            self->m_lezNetworkBatch.reset();
        if (self->lezRpcUrl() == batch->url) {
            self->m_lezRpcChannelId = batch->channelId;
            self->m_lezVersion = batch->version;
            self->m_lezVersionUrl = batch->url;
        }
        const QVariantMap res = buildOut(batch->url, batch->version, batch->channelId);
        const auto waiters = std::move(batch->waiters);
        for (const auto& w : waiters)
            if (w) w(res);
    };

    lezRpcAsync(QStringLiteral("getRecoveryBinding"), QJsonArray{}, batch->cancel,
                [self, batch, failBatch, maybeComplete](bool ok, const QJsonObject& o,
                                                        const QByteArray&, const QString& err) {
                    if (!self || batch->finished)
                        return;
                    if (!ok) {
                        failBatch(err);
                        return;
                    }
                    const int code = o.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt();
                    batch->version = (o.contains(QStringLiteral("error")) && code == -32601)
                                     ? QStringLiteral("0.3") : QStringLiteral("0.4");
                    batch->bindingDone = true;
                    maybeComplete();
                },
                url);

    lezRpcAsync(QStringLiteral("getChannelId"), QJsonArray{}, batch->cancel,
                [self, batch, failBatch, maybeComplete](bool ok, const QJsonObject& c,
                                                        const QByteArray&, const QString& err) {
                    if (!self || batch->finished)
                        return;
                    if (!ok) {
                        failBatch(err);
                        return;
                    }
                    batch->channelId = c.value(QStringLiteral("result")).toString().toLower();
                    batch->channelDone = true;
                    maybeComplete();
                },
                url);
}

void BlockchainBackend::lezNetworkAsync(QString requestId)
{
    QPointer<BlockchainBackend> self(this);
    lezNetworkFetch([self, requestId](const QVariantMap& res) {
        if (self)
            emit self->lezRequestFinished(requestId, res);
    });
}

QVariantMap BlockchainBackend::lezNetwork()
{
    const QString url = lezRpcUrl();
    if (m_lezVersionUrl == url && !m_lezVersion.isEmpty()) {
        QVariantMap out;
        out.insert(QStringLiteral("rpc_url"), url);
        out.insert(QStringLiteral("default_rpc_url"), m_lezRpcUrl);
        out.insert(QStringLiteral("lez_version"), m_lezVersion);
        out.insert(QStringLiteral("rpc_channel_id"), m_lezRpcChannelId);
        return result::toVariantMap(LogosResult{true, out, QVariant()});
    }
    lezNetworkFetch({});
    return result::toVariantMap(result::err(QStringLiteral("LEZ network info is loading; use the async API.")));
}

void BlockchainBackend::lezSetRpcUrlAsync(QString requestId, QString url)
{
    const QString u = url.trimmed();
    if (!u.isEmpty() && !lezRpcUrlAllowed(u)) {
        emit lezRequestFinished(requestId, result::toVariantMap(result::err(QStringLiteral(
            "Use an https URL, or http://localhost / http://127.0.0.1 for a sequencer on this machine."))));
        return;
    }
    if (u.isEmpty())
        appSettings()->remove(QStringLiteral("lezRpcUrl"));
    else
        appSettings()->setValue(QStringLiteral("lezRpcUrl"), u);
    m_lezVersion.clear();
    m_lezVersionUrl.clear();
    m_lezRpcChannelId.clear();
    m_lezZoneId.clear();
    m_lezZoneIdUrl.clear();
    m_lezFormatOkUntilMs = 0;
    m_lezFormatBadUntilMs = 0;
    if (m_lezNetworkBatch) {
        auto old = m_lezNetworkBatch;
        m_lezNetworkBatch.reset();
        old->finished = true;
        old->cancel->cancel();
        const QVariantMap errRes = result::toVariantMap(result::err(QStringLiteral("LEZ RPC URL changed.")));
        for (const auto& w : old->waiters)
            if (w) w(errRes);
    }
    if (m_lezFormatBatch) {
        auto old = m_lezFormatBatch;
        m_lezFormatBatch.reset();
        old->done = true;
        old->cancel->cancel();
        for (const auto& w : old->waiters)
            if (w) w(0, QStringLiteral("LEZ RPC URL changed."));
    }
    lezNetworkAsync(requestId);
}

QVariantMap BlockchainBackend::lezSetRpcUrl(QString url)
{
    const QString u = url.trimmed();
    if (!u.isEmpty() && !lezRpcUrlAllowed(u))
        return result::toVariantMap(result::err(QStringLiteral(
            "Use an https URL, or http://localhost / http://127.0.0.1 for a sequencer on this machine.")));
    if (u.isEmpty())
        appSettings()->remove(QStringLiteral("lezRpcUrl"));
    else
        appSettings()->setValue(QStringLiteral("lezRpcUrl"), u);
    m_lezVersion.clear();
    m_lezVersionUrl.clear();
    m_lezRpcChannelId.clear();
    m_lezZoneId.clear();
    m_lezZoneIdUrl.clear();
    m_lezFormatOkUntilMs = 0;
    m_lezFormatBadUntilMs = 0;
    lezNetworkFetch({});
    return result::toVariantMap(result::err(QStringLiteral("LEZ RPC URL updated; use the async API.")));
}

void BlockchainBackend::lezGetAccountBalanceAsync(QString requestId, QString accountBase58)
{
    static const QRegularExpression base58(QStringLiteral("^[1-9A-HJ-NP-Za-km-z]{32,64}$"));
    const QString account = accountBase58.trimmed();
    if (!base58.match(account).hasMatch()) {
        emit lezRequestFinished(requestId, result::toVariantMap(result::err(QStringLiteral("That is not a LEZ account (base58)."))));
        return;
    }
    QPointer<BlockchainBackend> self(this);
    lezRpcAsync(QStringLiteral("getAccountBalance"), QJsonArray{ account }, nullptr,
                [self, requestId](bool ok, const QJsonObject& o, const QByteArray& data, const QString& err) {
                    if (!self)
                        return;
                    if (!ok) {
                        emit self->lezRequestFinished(requestId, result::toVariantMap(result::err(err)));
                        return;
                    }
                    emit self->lezRequestFinished(requestId, parseLezAccountBalanceReply(o, data));
                });
}

QVariantMap BlockchainBackend::lezGetAccountBalance(QString accountBase58)
{
    static const QRegularExpression base58(QStringLiteral("^[1-9A-HJ-NP-Za-km-z]{32,64}$"));
    const QString account = accountBase58.trimmed();
    if (!base58.match(account).hasMatch())
        return result::toVariantMap(result::err(QStringLiteral("That is not a LEZ account (base58).")));
    return result::toVariantMap(result::err(QStringLiteral("This LEZ operation requires the async API.")));
}

BlockchainBackend::~BlockchainBackend()
{
    abortAllLezReplies();
    // Claims noticed since the last throttled save would otherwise wait for
    // the catch-up scan of the next run.
    if (m_claimsDirty)
        saveClaims(/*force=*/true);
    if (status() != Running && status() != Starting)
        return;
    if (!m_blockchainClient || !moduleIsAlive())
        return;

    // Basecamp tears the UI down (and its ui-host process with it) on a
    // reinstall and even when another section opens, so this destructor cannot
    // tell an app exit from a UI reload. With module autostart on (windows.11+,
    // set by "Resume after restart") the module owns the node: it is left
    // running here, the next UI adopts it, and the module's own destructor stops
    // it when Basecamp unloads the module. No remote call: the flag is cached.
    if (m_moduleAutostart) {
        qDebug() << "BlockchainBackend: UI torn down; the node keeps running (module autostart on)";
        return;
    }

    // Synchronous, unlike stopBlockchain(). This is teardown: there is nobody
    // left to deliver a callback to, and the object is already dying, so the
    // asynchronous version's QPointer guard drops the reply and the process can
    // exit with the request still in flight — leaving the node running after the
    // app is gone. Bounded, because a wedged module must not hold up shutdown.
    // shutdown() keeps the autostart intent, so the next app start resumes
    // this node. A module without it gets the old stop().
    const LogosResult shut = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("shutdown"), QVariantList{}, Timeout(kShutdownStopTimeoutMs)));
    if (!shut.success)
        m_blockchainClient->invokeRemoteMethod(BLOCKCHAIN_MODULE_NAME,
                                               QStringLiteral("stop"),
                                               QVariantList{},
                                               Timeout(kShutdownStopTimeoutMs));
}

QVariantMap BlockchainBackend::claimLeaderRewards()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const QVariantMap reply = result::toVariantMap(result::toLogosResult(
        m_blockchainClient->invokeRemoteMethod(BLOCKCHAIN_MODULE_NAME, "leader_claim")));
    noteSubmittedClaim(ClaimLedger::Kind::Staking, reply);
    return reply;
}

// Consensus time info as JSON: { genesis_time, current_slot, current_epoch,
// era_timings: { "<first epoch>": { slot_duration_ms, slots_per_epoch } } };
// modules before 0.4.0 gave { slot_duration_ms, genesis_time_unix_ms,
// current_slot, current_epoch }. The node view pairs current_slot with the
// chain tip's slot to show how far behind the head the chain is.
QVariantMap BlockchainBackend::getTimeInfo()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_time_info"))));
}

// Whether a reading taken a moment ago still describes a running node.
bool BlockchainBackend::stillRunning() const
{
    return status() == Running;
}

// blend_info answers with JSON:
//   { "node_id": "<blend PeerId>", "core_info": null | { ... } }
void BlockchainBackend::refreshBlendRole()
{
    if (!m_blockchainClient || status() != Running)
        return;

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("blend_info")));
    if (!r.success || !stillRunning())
        return;

    const QJsonDocument doc = QJsonDocument::fromJson(r.value.toString().toUtf8());
    if (!doc.isObject())
        return;

    setBlendRole(doc.object().value(QStringLiteral("core_info")).isObject() ? Core : Edge);
}

void BlockchainBackend::clearNetwork()
{
    setPeerCount(-1);
    setConnectionCount(-1);
}

// get_network_info answers with JSON:
//   { n_peers, n_connections, n_pending_connections, n_discovered_peers }
// Peers and connections are not the same count — one peer can hold several
// connections — so both are reported rather than collapsed into one number
void BlockchainBackend::refreshNetwork()
{
    if (!m_blockchainClient || status() != Running)
        return;

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_network_info")));
    if (!r.success || !stillRunning())
        return;

    const QJsonObject payload =
        QJsonDocument::fromJson(r.value.toString().toUtf8()).object();
    setPeerCount(payload.value(QStringLiteral("n_peers")).toInt(-1));
    setConnectionCount(payload.value(QStringLiteral("n_connections")).toInt(-1));
}

// TODO(logos-co/logos-liblogos#219): delete this pair once liblogos publishes
// per-module stats to modules. It already computes them — logos_core_get_module_stats
// feeds Basecamp's Core Inspector — but only a host can call that, and this
// backend is a module. So the PID comes from modules_state, and process-stats
// (the library behind that host API) turns it into the same numbers, which is
// what keeps this tile and the inspector from disagreeing.
//
// The PID belongs to the module's PROCESS: it survives a node stop/start and
// only changes if the module itself is reloaded. Resolved on demand, not polled.
//
// modules_state is deliberately NOT in metadata.json's dependencies, even
// though this calls it. liblogos bundles it as a built-in (flake.nix:118-122,
// beside capability_module), so it is always loaded — and declaring it makes
// mkStandaloneApp try to install it a second time over the read-only copy it
// already made of the host's modules, which fails the standalone build outright.
// The cost of leaving it undeclared: under `--access-policy enforce` this call
// is denied and the two tiles read as unavailable. Enforcement is off by
// default, and the whole path is temporary.
void BlockchainBackend::resolveNodePid()
{
    if (!m_modulesStateClient)
        return;

    // Deliberately NOT result::toLogosResult: that casts the reply to
    // LogosResult, which is only correct for modules whose methods return one.
    // blockchain_module does; modules_state answers with the ModuleRecord
    // itself. The cast on a record yields a default-constructed — and therefore
    // failed — result, so the PID never arrives and both tiles read as
    // unavailable for ever, with the node perfectly healthy behind them.
    // Short timeout, and it gives up after a few tries. Both matter: this runs
    // on the status-poll path, so an unreachable modules_state would otherwise
    // stall every poll for the default 20 seconds — costing the whole dashboard
    // to light two tiles.
    const QVariant reply = m_modulesStateClient->invokeRemoteMethod(
        MODULES_STATE_MODULE_NAME, QStringLiteral("module_record"),
        QVariantList{BLOCKCHAIN_MODULE_NAME}, Timeout(kPidLookupTimeoutMs));
    if (!reply.isValid()) {
        if (++m_pidLookupFailures >= kPidLookupAttempts)
            qWarning() << "BlockchainBackend: modules_state.module_record got no reply after"
                       << kPidLookupAttempts << "tries; CPU and memory stay unavailable";
        return;
    }

    // The record arrives either already decoded into a map, or as the JSON the
    // wire format carries (recToWire_ModulesState_ModuleRecord builds an object
    // with a "pid" key). Accept both rather than betting on one.
    QVariantMap record = reply.toMap();
    if (record.isEmpty())
        record = QJsonDocument::fromJson(reply.toString().toUtf8()).object().toVariantMap();

    const qint64 pid = record.value(QStringLiteral("pid")).toLongLong();
    if (pid <= 0) {
        // Says what came back, so the next shape surprise is diagnosed from the
        // log rather than guessed at.
        if (++m_pidLookupFailures >= kPidLookupAttempts)
            qWarning() << "BlockchainBackend: no PID in the modules_state record for"
                       << BLOCKCHAIN_MODULE_NAME << "— reply type" << reply.typeName()
                       << "payload" << reply.toString().left(200);
        return;
    }
    m_nodePid = pid;
    m_pidLookupFailures = 0;
}

// The node's data directory: where its chain db, state and logs live. Derived
// from the config path the same way newestNodeLogPath derives the log dir — the
// config's own directory, then its parent, and no further, so an unrelated tree
// higher up cannot be mistaken for the node's.
//
// Unlike CPU and memory this is NOT covered by liblogos-co#219: nothing in the
// stack measures disk, so this stays after that lands.
QString BlockchainBackend::nodeFolder() const
{
    const QString cfg = userConfig();
    if (cfg.trimmed().isEmpty())
        return {};
    const QString local = toLocalPath(cfg);
    QDir dir = QFileInfo(local.isEmpty() ? cfg : local).absoluteDir();

    for (int level = 0; level < 2; ++level) {
        // "db" is the node's own name for its storage dir; the other two are
        // its siblings. Any one of them identifies the base.
        for (const QString& marker : {QStringLiteral("db"), QStringLiteral("state"),
                                      QStringLiteral("logs")}) {
            if (dir.exists(marker))
                return dir.absolutePath();
        }
        if (!dir.cdUp())
            break;
    }
    return {};
}

// Apparent size, summed recursively. Not `du`: that reports blocks allocated,
// which differs on a compressing filesystem, and the figure here is meant to
// answer "how much is this node keeping" rather than to reconcile with df.
// Where the chain database really is, resolved rather than assumed.
//
// An absolute storage_path (Basecamp's generated configs, and every node the
// app creates) discards the node's own state.base_folder / storage.folder_name
// composition, so the db sits beside state/; the defaults put it inside. The
// folder's name carries the node's state version (db, db-v2, ...), and other
// releases' folders are left behind, older or newer, so this takes the db* in
// either place that was written to last: the one this node uses.
//
// The config's own folder first. Its parent only when that folder is not one
// of the app's node-N folders: those are self-contained, and a new one that
// has not run yet would otherwise get the first node's database to delete.
//
// Empty when none is there: the node has not run yet, and there is nothing to
// delete.
QString BlockchainBackend::nodeDatabaseDir() const
{
    const QString cfg = userConfig().trimmed();
    if (cfg.isEmpty())
        return {};
    const QString local = toLocalPath(cfg);
    const QDir configDir = QFileInfo(local.isEmpty() ? cfg : local).absoluteDir();

    static const QRegularExpression dbName(QStringLiteral("^db(?:-v\\d+)?$"));
    // RocksDB writes one of these into every database it opens. The name alone
    // let any folder called db one level up pass, the config's own included.
    static const QStringList rocksDbFiles{QStringLiteral("CURRENT"), QStringLiteral("IDENTITY"),
                                          QStringLiteral("LOCK"), QStringLiteral("MANIFEST-*")};
    const QString configPath = configDir.absolutePath() + QLatin1Char('/');
    const auto newestIn = [&configPath](const QDir& base) {
        QString best;
        QDateTime bestWritten;
        for (const QDir& dir : {base, QDir(base.filePath(QStringLiteral("state")))}) {
            for (const QFileInfo& db : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                if (!dbName.match(db.fileName()).hasMatch()
                    || configPath.startsWith(db.absoluteFilePath() + QLatin1Char('/'))
                    || QDir(db.absoluteFilePath()).entryList(rocksDbFiles, QDir::Files).isEmpty())
                    continue;
                if (best.isEmpty() || db.lastModified() > bestWritten) {
                    bestWritten = db.lastModified();
                    best = db.absoluteFilePath();
                }
            }
        }
        return best;
    };

    QString found = newestIn(configDir);
    static const QRegularExpression numbered(QStringLiteral("^node-\\d+$"));
    QDir parent = configDir;
    if (found.isEmpty() && !numbered.match(configDir.dirName()).hasMatch() && parent.cdUp())
        found = newestIn(parent);
    return found.isEmpty() ? QString() : QDir::toNativeSeparators(found);
}

// The keystore, under the default name the CLI uses (keys.rs: default_value =
// "keystore.yaml"). Reported only when it is actually there — offering to back
// up a file that does not exist is worse than saying nothing.
QString BlockchainBackend::nodeKeystorePath() const
{
    const auto keystoreIn = [](const QString& base) -> QString {
        if (base.isEmpty())
            return {};
        const QDir dir(base);
        if (!dir.exists(QStringLiteral("keystore.yaml")))
            return {};
        return QDir::toNativeSeparators(dir.filePath(QStringLiteral("keystore.yaml")));
    };

    const QString cfg = userConfig().trimmed();
    if (!cfg.isEmpty()) {
        const QString local = toLocalPath(cfg);
        const QString besideConfig =
            keystoreIn(QFileInfo(local.isEmpty() ? cfg : local).absolutePath());
        if (!besideConfig.isEmpty())
            return besideConfig;
    }

    return keystoreIn(nodeFolder());
}

// Bootstrap peers, from this module's own metadata.json.
void BlockchainBackend::loadBootstrapPeers(const QVariantMap& metadata)
{
    QStringList peers;
    const QVariantList raw = metadata.value(QStringLiteral("bootstrap_peers")).toList();
    for (const QVariant& v : raw) {
        const QString peer = v.toString().trimmed();
        if (!peer.isEmpty())
            peers << peer;
    }
    setBootstrapPeers(peers);
}

// The LEZ channel id, from the same metadata.json. Warns rather than staying
// quiet on a malformed value: an empty list of peers is a shape the UI is
// designed around, but a channel id that was configured and then dropped is a
// typo someone wants to hear about.
void BlockchainBackend::loadLezChannelId(const QVariantMap& metadata)
{
    const QString rpc = metadata.value(QStringLiteral("lez_rpc_url")).toString().trimmed();
    if (rpc.startsWith(QLatin1String("https://")))
        m_lezRpcUrl = rpc;

    const QString raw =
        metadata.value(QStringLiteral("lez_channel_id")).toString().trimmed();
    if (raw.isEmpty())
        return;

    // The shape the deposit field itself validates against.
    static const QRegularExpression channelId(
        QStringLiteral("^(0x)?[0-9a-fA-F]{64}$"));
    if (!channelId.match(raw).hasMatch()) {
        qWarning() << "BlockchainBackend: lez_channel_id is not 64 hex characters,"
                   << "so the deposit view offers no preset:" << raw;
        return;
    }
    setLezChannelId(raw);
}

void BlockchainBackend::setModuleContext(const QString& modulePath)
{
    m_modulePath = modulePath;
    const QString userDir = basecampUserDir();
    if (!userDir.isEmpty()) {
        const QString stateDir = QDir(userDir).filePath(QStringLiteral("BlockchainUI"));
        QDir().mkpath(stateDir);
        setResumeSettingsPath(
            QUrl::fromLocalFile(QDir(stateDir).filePath(QStringLiteral("resume.ini"))).toString());
    }
    if (modulePath.isEmpty()) {
        qWarning() << "BlockchainBackend: no module path from the host, so"
                   << "metadata.json cannot be read: first-run Quick start and"
                   << "the LEZ channel preset will both be hidden. Needs a"
                   << "ui-host that calls initModuleContext"
                   << "(logos-view-module-runtime).";
        return;
    }

    const QString path = QDir(modulePath).filePath(QStringLiteral("metadata.json"));
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        qWarning() << "BlockchainBackend: could not open" << path
                   << "- bootstrap peers and the LEZ channel id unavailable.";
        return;
    }

    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        qWarning() << "BlockchainBackend:" << path << "is not a JSON object.";
        return;
    }
    const QVariantMap metadata = doc.object().toVariantMap();
    loadBootstrapPeers(metadata);
    loadLezChannelId(metadata);
}

// Which config the keystore was last saved for, rather than a bare "done"
// flag.
QString BlockchainBackend::keysBackedUpSettingsKey()
{
    return QStringLiteral("keystoreBackedUpFor");
}

// Two paths naming the same file.
static bool sameFilePath(const QString& a, const QString& b)
{
    const auto resolve = [](const QString& raw) -> QString {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty())
            return {};
        const QString local = toLocalPath(trimmed);
        const QFileInfo fi(local.isEmpty() ? trimmed : local);
        const QString canonical = fi.canonicalFilePath();
        return canonical.isEmpty() ? QDir::cleanPath(fi.absoluteFilePath()) : canonical;
    };
    const QString ra = resolve(a);
    return !ra.isEmpty() && ra == resolve(b);
}

void BlockchainBackend::refreshKeysBackedUp()
{
    const QString cfg = userConfig().trimmed();
    if (cfg.isEmpty()) {
        setKeysBackedUp(false);
        return;
    }
    const QString saved =
        appSettings()->value(keysBackedUpSettingsKey()).toString();
    setKeysBackedUp(!saved.isEmpty() && sameFilePath(saved, cfg));
}

void BlockchainBackend::markKeysBackedUp()
{
    const QString cfg = userConfig().trimmed();
    if (cfg.isEmpty())
        return;
    const QString local = toLocalPath(cfg);
    appSettings()->setValue(keysBackedUpSettingsKey(), local.isEmpty() ? cfg : local);
    setKeysBackedUp(true);
}

// Every key in the keystore, titles and all, as rows the wizard's table can
// render. Unlike readAccountRoles this does not cross-reference the config:
// the keystore holds keys the config never names (blend signing, network
// swarm), and those are exactly the ones a user would not think to save.
QVariantMap BlockchainBackend::getKeystoreKeys(QString configPath)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("read_accounts"),
        toLocalPath(configPath.trimmed())));
    if (!r.success)
        return result::toVariantMap(r);

    const QJsonArray keys = QJsonDocument::fromJson(r.value.toString().toUtf8())
                                .object()
                                .value(QStringLiteral("keystore_keys"))
                                .toArray();
    if (keys.isEmpty()) {
        return result::toVariantMap(
            result::err(QStringLiteral("Could not read the keystore.")));
    }

    QVariantList rows;
    rows.reserve(keys.size());
    for (const QJsonValue& entry : keys) {
        const QJsonObject key = entry.toObject();
        QVariantMap row;
        row.insert(QStringLiteral("address"), key.value(QStringLiteral("key_id")).toString());
        row.insert(QStringLiteral("label"), key.value(QStringLiteral("title")).toString());
        rows.append(row);
    }

    // Stable order: the same config must produce the same table every time it
    // is opened, and a QHash gives no order at all.
    std::sort(rows.begin(), rows.end(), [](const QVariant& a, const QVariant& b) {
        return a.toMap().value(QStringLiteral("label")).toString()
             < b.toMap().value(QStringLiteral("label")).toString();
    });

    return result::toVariantMap(LogosResult{true, rows, QVariant()});
}

// ---- Verified backups --------------------------------------------------------
// The user picks a FOLDER (or none: Documents\LogosBackups). The file name is
// ours: <base>-YYYYMMDD.<ext>, with -HHmmss added if a different file already
// has that name. After the copy both files are read back and compared (size
// and SHA-256); only a byte-identical copy counts as a backup.
static QByteArray fileSha256(const QString& path, qint64* size)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f))
        return {};
    if (size)
        *size = f.size();
    return h.result();
}

static QString defaultBackupFolder()
{
    QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (docs.isEmpty())
        docs = QDir::homePath();
    return QDir(docs).filePath(QStringLiteral("LogosBackups"));
}

static LogosResult copyVerified(const QString& source, const QString& destinationInput,
                                const QString& baseName, const QString& suffix)
{
    const auto fail = [](const QString& m) { return LogosResult{false, QVariant(), m}; };
    qint64 srcSize = -1;
    const QByteArray srcHash = fileSha256(source, &srcSize);
    if (srcHash.isEmpty())
        return fail(QStringLiteral("Could not read %1.").arg(QDir::toNativeSeparators(source)));

    QString dest = toLocalPath(destinationInput);
    if (dest.trimmed().isEmpty())
        dest = defaultBackupFolder();
    QFileInfo di(dest);
    // A folder, or a path that does not exist yet and does not end in a
    // backup file suffix ("D:\\my.backups" is still a folder).
    const QString sfx = di.suffix().toLower();
    const bool looksLikeFile = sfx == QLatin1String("yaml") || sfx == QLatin1String("yml")
                            || sfx == QLatin1String("json");
    const bool isFolder = di.isDir() || (!di.exists() && !looksLikeFile);

    QString target;
    if (isFolder) {
        if (!QDir().mkpath(dest))
            return fail(QStringLiteral("Could not create the folder %1.").arg(QDir::toNativeSeparators(dest)));
        const QString folderCanon = QFileInfo(dest).canonicalFilePath();
        const QString srcDirCanon = QFileInfo(QFileInfo(source).absolutePath()).canonicalFilePath();
        if (!folderCanon.isEmpty() && folderCanon.compare(srcDirCanon, Qt::CaseInsensitive) == 0)
            return fail(QStringLiteral("That is the node's own data folder. Pick a different folder, "
                                       "ideally on a USB stick or cloud drive."));
        const QDir dir(dest);
        const QString stamp = QDate::currentDate().toString(QStringLiteral("yyyyMMdd"));
        target = dir.filePath(QStringLiteral("%1-%2.%3").arg(baseName, stamp, suffix));
        if (QFile::exists(target)) {
            qint64 sz = -1;
            if (fileSha256(target, &sz) == srcHash && sz == srcSize)
                return LogosResult{true, QDir::toNativeSeparators(target), QVariant()};
            const QString time = QTime::currentTime().toString(QStringLiteral("HHmmss"));
            target = dir.filePath(QStringLiteral("%1-%2-%3.%4").arg(baseName, stamp, time, suffix));
            // Two backups in the same second (before and after a change) must
            // not collide: never overwrite an existing backup.
            for (int n = 2; QFile::exists(target) && n < 100; ++n)
                target = dir.filePath(QStringLiteral("%1-%2-%3-%4.%5").arg(baseName, stamp, time)
                                          .arg(n).arg(suffix));
            if (QFile::exists(target))
                return fail(QStringLiteral("Too many backups with the same name in %1.")
                                .arg(QDir::toNativeSeparators(dest)));
        }
    } else {
        target = dest;
        if (QFileInfo(target).absoluteFilePath().compare(QFileInfo(source).absoluteFilePath(),
                                                         Qt::CaseInsensitive) == 0)
            return fail(QStringLiteral("Pick a different place than the original."));
        if (QFile::exists(target) && !QFile::remove(target))
            return fail(QStringLiteral("Could not replace %1.").arg(QDir::toNativeSeparators(target)));
    }

    if (!QFile::copy(source, target))
        return fail(QStringLiteral("Could not write %1.").arg(QDir::toNativeSeparators(target)));
    // QFile::copy keeps a read-only bit from the source; the user owns the copy.
    QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    qint64 dstSize = -1;
    const QByteArray dstHash = fileSha256(target, &dstSize);
    if (dstHash != srcHash || dstSize != srcSize) {
        QFile::remove(target);
        return fail(QStringLiteral("The copy at %1 did not match the original, so it was removed. "
                                   "Try another folder.").arg(QDir::toNativeSeparators(target)));
    }
    return LogosResult{true, QDir::toNativeSeparators(target), QVariant()};
}

// Copy, not move. The node reads this file on every start, so a "backup" that
// relocated it would take the node's keys away at the moment the user was
// trying to protect them.
QVariantMap BlockchainBackend::backupKeystore(QString destinationPath)
{
    const QString source = nodeKeystorePath();
    if (source.isEmpty())
        return result::toVariantMap(result::err(QStringLiteral("No keystore found to back up.")));

    // destinationPath: a folder (URL or path), empty for Documents\LogosBackups,
    // or (older callers) a full file path.
    const LogosResult r = copyVerified(source, destinationPath,
                                       QStringLiteral("keystore-backup"), QStringLiteral("yaml"));
    if (!r.success)
        return result::toVariantMap(r);
    // A verified copy exists, so the reminder is answered.
    markKeysBackedUp();
    return result::toVariantMap(r);
}

QVariantMap BlockchainBackend::showInFolder(QString path)
{
    const QString local = toLocalPath(path);
    const QFileInfo fi(local);
    if (local.trimmed().isEmpty() || !fi.exists())
        return result::toVariantMap(result::err(QStringLiteral("Nothing to show at %1.").arg(local)));
#ifdef Q_OS_WIN
    // explorer /select,<file> opens the folder with the file highlighted.
    const QString arg = fi.isDir() ? QDir::toNativeSeparators(fi.absoluteFilePath())
                                   : QStringLiteral("/select,") + QDir::toNativeSeparators(fi.absoluteFilePath());
    const bool ok = QProcess::startDetached(QStringLiteral("explorer.exe"), {arg});
#else
    const bool ok = QDesktopServices::openUrl(
        QUrl::fromLocalFile(fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath()));
#endif
    if (!ok)
        return result::toVariantMap(result::err(QStringLiteral("Could not open the folder.")));
    return result::toVariantMap(LogosResult{true, QDir::toNativeSeparators(fi.absoluteFilePath()), QVariant()});
}

void BlockchainBackend::refreshDiskUsage()
{
    // The walk is the expensive part — thousands of SST files on a long chain —
    // so it runs on its own slow cadence rather than every status poll.
    if (m_diskSampled.isValid() && m_diskSampled.elapsed() < kDiskSampleIntervalMs)
        return;

    const QString base = nodeFolder();
    if (base.isEmpty()) {
        setNodeDiskUsedMb(-1.0);
        setNodeDiskFreeMb(-1.0);
        return;
    }
    m_diskSampled.restart();

    qint64 total = 0;
    QDirIterator it(base, QDir::Files | QDir::NoDotAndDotDot | QDir::Hidden,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    setNodeDiskUsedMb(static_cast<double>(total) / (1024.0 * 1024.0));

    // Free space is the number that matters: running out does not slow the node
    // down, it corrupts the chain db (see the "Storage backend error" rule).
    const QStorageInfo storage(base);
    setNodeDiskFreeMb(storage.isValid()
                          ? static_cast<double>(storage.bytesAvailable()) / (1024.0 * 1024.0)
                          : -1.0);
}

void BlockchainBackend::refreshResourceUsage()
{
    if (m_nodePid <= 0) {
        // Stop asking once it is clearly not coming. Without this the poll pays
        // a failed IPC round trip every two seconds, for ever.
        if (m_pidLookupFailures >= kPidLookupAttempts)
            return;
        resolveNodePid();
        if (m_nodePid <= 0)
            return; // Tiles stay at "no sample"; the log says why.
    }

    const ProcessStats::ProcessStatsData s = ProcessStats::getProcessStats(m_nodePid);

    // Everything reads zero when the PID is gone — a module that was reloaded
    // under us. Re-resolve once rather than reporting an idle node for ever.
    if (s.memoryMB <= 0.0 && s.cpuTimeSeconds <= 0.0) {
        m_nodePid = 0;
        return;
    }

    setNodeMemoryMb(s.memoryMB);

    // cpuPercent is a delta against the previous sample of this PID, so the
    // very first one is structurally 0.0 and means "not measured yet" rather
    // than "idle". Track that we have taken one instead of inferring it from
    // the value: keying off `> 0.0` would hold an idle node at "—" for ever,
    // since a node doing nothing reports a genuine 0.0 on every sample.
    if (m_cpuSampledOnce)
        setNodeCpuPercent(s.cpuPercent);
    m_cpuSampledOnce = true;
}

// get_chain_id answers with a bare string — the only module call here that is
// not JSON, so do not reach for QJsonDocument on the way out.
void BlockchainBackend::refreshChainId()
{
    if (!m_blockchainClient || status() != Running || !chainId().isEmpty())
        return;

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_chain_id")));
    if (!r.success || !stillRunning())
        return;

    setChainId(r.value.toString().trimmed());
}

// ---- Earned ----------------------------------------------------------------
//
// wallet_get_claimable_vouchers answers what is *unclaimed*, and drops to zero
// the moment a claim settles, so there is nothing to ask the node for here. The
// chain does say it, though: a leader claim emits LeaderRewardClaimed carrying
// the reward note, which holds both the settled value and the key it paid to.
// The app follows those, keeps one record per claim, and persists them.

QString BlockchainBackend::claimLedgerPath() const
{
    QString dirPath = userDirStateDir();
    if (dirPath.isEmpty()) {
        QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        if (base.isEmpty())
            base = QDir::tempPath();
        dirPath = base + QStringLiteral("/Logos/BlockchainUI");
    }

    QDir dir(dirPath);
    if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
        return {};

    const QString config = userConfig().trimmed();
    if (config.isEmpty())
        return {};
    const QString id = QString::fromLatin1(
        QCryptographicHash::hash(config.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));

    return dir.filePath(QStringLiteral("%1-%2.json")
                            .arg(QLatin1String(kEarnedLedgerFile), id));
}

void BlockchainBackend::loadClaimLedger()
{
    // The chain id is what decides whether last run's records belong to this
    // chain at all, so there is nothing to trust until the node reports it. The
    // path itself no longer waits on the node — it is derived from the config
    // the user chose — but the guard still does.
    if (m_claimsLoaded || chainId().isEmpty())
        return;
    const QString path = claimLedgerPath();
    if (path.isEmpty())
        return;

    // Best-effort: a failure here leaves the identity as chain_id alone rather
    // than blocking the ledger from opening at all.
    refreshGenesisId();
    m_claims.load(path, chainIdentity());
    // Stamped once, on the run that starts the tally, and never moved after —
    // it is what lets the tiles say what they actually cover. Not once the
    // catch-up has scanned from genesis: the tally then covers the whole chain.
    if (m_claims.countingSince().isEmpty() && m_claims.scannedSlot() == 0)
        m_claims.setCountingSince(QDateTime::currentDateTime().toString(Qt::ISODate));
    // What the file remembers is older than anything noticed since this run
    // started, so it goes in front: the queue stays oldest-first, which is the
    // order the drain takes it in.
    QVector<PendingBlock> restored = m_claims.pending();
    restored += m_pendingEventBlocks;
    m_pendingEventBlocks = std::move(restored);
    m_claimsLoaded = true;
    m_claimsSaved.restart();
    publishClaims();
}

void BlockchainBackend::saveClaims(bool force)
{
    if (!m_claimsLoaded || claimLedgerPath().isEmpty())
        return;
    if (!force && m_claimsSaved.isValid() && m_claimsSaved.elapsed() < kEarnedSaveThrottleMs) {
        m_claimsDirty = true;
        return;
    }

    m_claims.setPending(m_pendingEventBlocks);
    if (m_claims.save(claimLedgerPath())) {
        m_claimsSaved.restart();
        m_claimsDirty = false;
    }
}

// 0 all, 1 pending only — see the .rep. Anything else falls back to showing
// everything rather than an empty list the user cannot explain.
void BlockchainBackend::setClaimHistoryFilter(int mode)
{
    m_claimsModel->setFilter(mode == 1 ? ClaimsModel::PendingOnly : ClaimsModel::All);
}

void BlockchainBackend::setMiningHistoryFilter(int mode)
{
    m_miningClaimsModel->setFilter(mode == 1 ? ClaimsModel::PendingOnly : ClaimsModel::All);
}

void BlockchainBackend::publishClaims()
{
    if (!m_claimsLoaded)
        return;

    // Deliberately above the LIB guard. "We sent this" is true the moment we
    // send it and owes the chain nothing, so it must not wait on the finality
    // gate the totals below are subject to — a claim made seconds after the
    // node started would otherwise show nothing at all until the first block
    // event arrived, which is the silence this tile exists to end.
    if (m_claims.expireSubmissions(m_libSlot, kSubmissionWindowSlots) > 0)
        saveClaims();
    setEarnedClaimsSubmitted(m_claims.submittedCount(ClaimLedger::Kind::Staking));
    setPowClaimsSubmitted(m_claims.submittedCount(ClaimLedger::Kind::Mining));

    if (m_libSlot == 0)
        return;
    // Staking is gross: its fee is funded from notes the claim never touches,
    // so there is no net figure to have.
    setEarnedTotal(m_claims.confirmedTotal(ClaimLedger::Kind::Staking, m_libSlot));
    setEarnedClaimCount(m_claims.confirmedCount(ClaimLedger::Kind::Staking, m_libSlot));
    setPowRewardsLepta(m_claims.confirmedTotal(ClaimLedger::Kind::Mining, m_libSlot));
    setPowRewardsClaimed(m_claims.confirmedCount(ClaimLedger::Kind::Mining, m_libSlot));
    setClaimsCountingSince(m_claims.countingSince());
    setEarnedClaimsPending(m_claims.pendingCount(ClaimLedger::Kind::Staking, m_libSlot));
    setPowClaimsPending(m_claims.pendingCount(ClaimLedger::Kind::Mining, m_libSlot));

    // Same source, same moment, same finality gate as the four figures above —
    // so a row can never say something the totals contradict. The model no-ops
    // when nothing moved, which is every poll but the rare one.
    m_claimsModel->setClaims(m_claims.records(), m_libSlot);
    m_miningClaimsModel->setClaims(m_claims.records(), m_libSlot);
}

QString BlockchainBackend::chainIdentity()
{
    // chain_id on its own is the release string inscribed in genesis —
    // "0.3.0-rc.3", "standalone/X.Y.Z" — so a devnet rebuilt at the same
    // release reuses it and the guard would hand the new chain the old chain's
    // totals. The genesis block id is what actually differs between two chains
    // built from the same release.
    //
    // When it cannot be fetched the identity degrades to chain_id alone, which
    // is exactly what the guard used to be: weaker, never wrong in a new way,
    // and it upgrades itself on the next run that can reach the node.
    if (m_genesisId.isEmpty())
        return chainId();
    return chainId() + QLatin1Char('@') + m_genesisId;
}

void BlockchainBackend::refreshGenesisId()
{
    if (!m_genesisId.isEmpty() || !m_blockchainClient || status() != Running)
        return;

    // get_blocks returns raw blocks, whose header has no id (see catchUpClaims),
    // so genesis is named by its child's parent_block. Only trusted when genesis
    // itself came back: a node without early history would otherwise offer
    // some later block's parent.
    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_blocks"), QVariant::fromValue<qulonglong>(0),
        QVariant::fromValue<qulonglong>(kCatchUpSlotsPerPoll)));
    if (!r.success || !stillRunning())
        return;

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(r.value.toString().toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isArray())
        return;

    bool haveGenesis = false;
    QString genesisId;
    QString genesisParent;
    quint64 childSlot = 0;
    QString childParent;
    for (const QJsonValue& value : doc.array()) {
        const QJsonObject header = value.toObject().value(QStringLiteral("header")).toObject();
        if (!header.contains(QStringLiteral("slot")))
            continue;
        const quint64 slot = jsonUint(header.value(QStringLiteral("slot")));
        if (slot == 0) {
            haveGenesis = true;
            genesisId = normalizeHex(header.value(QStringLiteral("id")).toString());
            genesisParent = normalizeHex(header.value(QStringLiteral("parent_block")).toString());
        } else if (childSlot == 0 || slot < childSlot) {
            childSlot = slot;
            childParent = normalizeHex(header.value(QStringLiteral("parent_block")).toString());
        }
    }
    if (!haveGenesis)
        return;
    if (!genesisId.isEmpty()) {
        m_genesisId = genesisId;
        return;
    }
    // Checked like the catch-up's ids: get_blocks may have left out genesis's
    // real child. Left empty on failure, and a later run retries.
    if (checkBlockId(childParent, 0, genesisParent) == BlockCheck::Verified)
        m_genesisId = childParent;
}

// Who the leader claims in a block pay, if any.
//
// The claim op names its beneficiary, which is the same thing that makes a PoW
// claim ours (see collectPowClaims in BlockModel.cpp) — but unlike PoW, the op
// does not carry the amount. The ledger works that out when it applies the
// claim, and only the resulting event reports it, so a match here buys an event
// fetch rather than a finished answer.
//
// Answering with the keys rather than a yes/no keeps this independent of the
// wallet: whether a claim is *ours* is a question the caller can postpone, but
// whether the block holds a claim at all is settled here and for good.
QHash<QString, BlockchainBackend::PendingBlock::TxClaim>
BlockchainBackend::claimPayeesByTx(const QJsonObject& block)
{
    QHash<QString, PendingBlock::TxClaim> out;
    const QJsonArray txs = block.value(QStringLiteral("transactions")).toArray();

    for (const QJsonValue txValue : txs) {
        const QJsonObject tx = txValue.toObject();
        // The transaction's own hash, which its events are keyed by — the join
        // between a block and the events fetched for it.
        QString txHash = tx.value(QStringLiteral("id")).toString();
        const QJsonObject mantleTx = tx.value(QStringLiteral("mantle_tx")).toObject();
        if (txHash.isEmpty())
            txHash = mantleTx.value(QStringLiteral("hash")).toString();
        // get_blocks serializes the raw block, which has no hash. Its claims are
        // keyed by beneficiary instead, which the event's note names too.
        const QJsonArray ops = mantleTx.value(QStringLiteral("ops")).toArray();

        bool holdsClaim = false;
        PendingBlock::TxClaim claim;
        QStringList transferPayees;
        QStringList beneficiaries;

        for (const QJsonValue opValue : ops) {
            const QJsonObject fields = opValue.toObject();
            const QJsonObject payload = fields.value(QStringLiteral("payload")).toObject();

            switch (fields.value(QStringLiteral("opcode")).toInt(-1)) {
            case kLeaderClaimOpcode: {
                // A staking reward is minted straight to the key the op names,
                // so the op alone settles whose it is.
                //
                // `pk` is LeaderClaimOp's field in the node (leader_claim.rs), and
                // the reward note is minted to it. Still reports itself if it ever
                // comes back empty: a renamed field would otherwise read as
                // Earned zero with nothing anywhere to say why.
                holdsClaim = true;
                const QString pk = normalizeHex(payload.value(QStringLiteral("pk")).toString());
                if (pk.isEmpty()) {
                    static bool warnedNoLeaderPayee = false;
                    if (!warnedNoLeaderPayee) {
                        warnedNoLeaderPayee = true;
                        qWarning() << "Earned: leader claim op has no \"pk\" - payload keys:"
                                   << payload.keys()
                                   << "- staking rewards stay uncounted until this reads"
                                      " the field the op actually uses";
                    }
                    break;
                }
                if (!claim.payees.contains(pk))
                    claim.payees << pk;
                beneficiaries << pk;
                break;
            }
            case kClaimPowRewardOpcode: {
                // A mining reward is minted to the per-ticket puzzle key, which is
                // generated per solution and never matches a wallet — so
                // attribution comes from the transfer riding with the claim, read
                // below, rather than from the claim itself.
                //
                // That key is the reward note's pk (Note::new(epoch_reward,
                // public_key) in the node), which is what matches a hashless
                // transaction to its event.
                holdsClaim = true;
                const QString pk =
                    normalizeHex(payload.value(QStringLiteral("public_key")).toString());
                if (!pk.isEmpty())
                    beneficiaries << pk;
                break;
            }
            case kTransferOpcode:
                // Payee keys ONLY. What these outputs are worth is not income:
                // a claim transaction returns change to the same key it pays,
                // so summing them counts the change as earnings. The old mining
                // counter did exactly that, which is why its figure ran well
                // above the wallet balance. The amount comes from the event.
                for (const QJsonValue outValue :
                     payload.value(QStringLiteral("outputs")).toArray()) {
                    const QString pk = normalizeHex(
                        outValue.toObject().value(QStringLiteral("pk")).toString());
                    if (!pk.isEmpty() && !transferPayees.contains(pk))
                        transferPayees << pk;
                }
                break;
            default:
                break;
            }
        }

        if (!holdsClaim)
            continue;
        // A transfer riding with a claim is how a mining reward reaches us, so
        // whoever it pays is a candidate. Change comes back to the claim address
        // too, so every output is a candidate payee rather than just the first.
        for (const QString& pk : transferPayees) {
            if (!claim.payees.contains(pk))
                claim.payees << pk;
        }
        if (claim.payees.isEmpty())
            continue;
        if (!txHash.isEmpty()) {
            out.insert(normalizeHex(txHash), claim);
            continue;
        }
        for (const QString& pk : beneficiaries)
            out.insert(beneficiaryKey(pk), claim);
    }
    return out;
}

void BlockchainBackend::noteProcessedBlock(const QString& eventJson)
{
    const QJsonObject event = QJsonDocument::fromJson(eventJson.toUtf8()).object();
    if (event.isEmpty())
        return;

    // LIB advances, but the stream can deliver an older event after a newer one
    // when the node switches forks. Taking the maximum keeps the gate from
    // walking backwards and un-counting a claim that was already confirmed.
    m_libSlot = std::max(m_libSlot, jsonUint(event.value(QStringLiteral("lib_slot"))));

    const QJsonObject block = blockFromEvent(event);
    if (!m_pendingAccounts.isEmpty())
        notePendingIncoming(block);
    // Blocks carrying no reward claim of either kind are the overwhelming
    // majority, and ruling them out needs no wallet keys — only the opcode.
    // That is what keeps a catch-up replay affordable: a node rebuilding its
    // chain streams its whole history past here, and all of it but the claims
    // is dropped on sight.
    QHash<QString, PendingBlock::TxClaim> claims = claimPayeesByTx(block);
    if (claims.isEmpty())
        return;

    // Once the keys are known, somebody else's claim is discarded here rather
    // than queued. Before they are, the claim is kept: it is a small set, and
    // the payees ride along so the drain can judge it later without re-reading
    // the block.
    if (!m_knownAddresses.isEmpty()) {
        for (auto it = claims.begin(); it != claims.end();) {
            const QStringList& payees = it.value().payees;
            const bool ours =
                std::any_of(payees.cbegin(), payees.cend(),
                            [this](const QString& pk) { return m_knownAddresses.contains(pk); });
            if (ours)
                ++it;
            else
                it = claims.erase(it);
        }
        if (claims.isEmpty())
            return;
    }

    const QJsonObject header = block.value(QStringLiteral("header")).toObject();
    QString id = header.value(QStringLiteral("id")).toString();
    if (id.isEmpty())
        id = event.value(QStringLiteral("block_id")).toString();
    if (id.isEmpty()) {
        if (!m_warnedBlockIdMissing) {
            m_warnedBlockIdMissing = true;
            qWarning() << "Earned: processed block carries claims but no header id -"
                       << claims.size() << "claim tx dropped. Event keys:" << event.keys()
                       << "header keys:" << header.keys();
        }
        return;
    }

    PendingBlock queued;
    queued.blockId = id;
    queued.slot = jsonUint(header.value(QStringLiteral("slot")));
    queued.claims = std::move(claims);
    m_pendingEventBlocks.append(queued);

    // Reaching this is a real loss of rewards, not housekeeping, so it does not
    // happen quietly. With the opcode filter above, the queue only holds actual
    // claims, so the cap is far out of reach of any honest backlog.
    if (m_pendingEventBlocks.size() > kMaxPendingEventBlocks) {
        const int dropped = m_pendingEventBlocks.size() - kMaxPendingEventBlocks;
        qWarning() << "Earned: claim backlog exceeded" << kMaxPendingEventBlocks
                   << "- dropping" << dropped << "unread block(s); the total will be short";
        m_pendingEventBlocks.remove(0, dropped);
    }

    // The queue is only worth anything if it outlives the run that built it —
    // the whole point of following a re-sync is that the drain happens later.
    saveClaims();
}

void BlockchainBackend::catchUpClaims()
{
    // Without the keys every claim in the window would look like somebody
    // else's, and the window is marked scanned either way. The drain asks for
    // them, so a later poll picks this up.
    if (!m_blockchainClient || !m_claimsLoaded || m_knownAddresses.isEmpty() || m_libSlot == 0)
        return;

    const quint64 from = m_claims.scannedSlot() + 1;
    if (from > m_libSlot)
        return;
    const quint64 to = std::min(m_libSlot, from + m_catchUpSpan - 1);

    // get_blocks answers immutable blocks only, clamped to the node's LIB, so a
    // window that reaches past it is not a gap: LIB here comes from the same
    // node, and the unread tail is asked for again once it has settled.
    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_blocks"),
        QVariant::fromValue<qulonglong>(from), QVariant::fromValue<qulonglong>(to)));
    // Blocks in a nested event loop like the drain's call. A failure leaves the
    // window unscanned, so the next poll asks for it again.
    if (!stillRunning())
        return;
    if (!r.success) {
        static bool warnedCatchUpFailed = false;
        if (!warnedCatchUpFailed) {
            warnedCatchUpFailed = true;
            qWarning() << "Earned: catch-up could not read slots" << from << "to" << to << "-"
                       << r.error.toString();
        }
        return;
    }

    // get_blocks returns the raw block, not the stream's API shape: the header
    // has no id and transactions have no hash. The id is recovered from the
    // chain itself — each block's parent_block is the id of the one before —
    // and the claims are keyed by beneficiary (see claimPayeesByTx).
    struct RawBlock {
        QJsonObject block;
        quint64 slot = 0;
        QString id;
        QString parent;
    };
    // A reply that is not a JSON array would read as an empty window and skip
    // the range for good. Only an actual empty array means "no blocks here".
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(r.value.toString().toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isArray()) {
        static bool warnedCatchUpParse = false;
        if (!warnedCatchUpParse) {
            warnedCatchUpParse = true;
            qWarning() << "Earned: catch-up got no block array for slots" << from << "to" << to
                       << "-" << parseError.errorString();
        }
        return;
    }
    QVector<RawBlock> window;
    const QJsonArray blocks = doc.array();
    for (const QJsonValue& value : blocks) {
        RawBlock raw;
        raw.block = value.toObject();
        const QJsonObject header = raw.block.value(QStringLiteral("header")).toObject();
        raw.slot = jsonUint(header.value(QStringLiteral("slot")));
        raw.id = normalizeHex(header.value(QStringLiteral("id")).toString());
        raw.parent = normalizeHex(header.value(QStringLiteral("parent_block")).toString());
        // Marking a window scanned without reading it is how the first catch-up
        // walked the whole chain and found nothing. Stop instead, and say so.
        if (raw.slot == 0 || (raw.id.isEmpty() && raw.parent.isEmpty())) {
            static bool warnedCatchUpShape = false;
            if (!warnedCatchUpShape) {
                warnedCatchUpShape = true;
                qWarning() << "Earned: catch-up cannot read get_blocks - header keys:"
                           << header.keys() << "- missed claims stay uncounted";
            }
            return;
        }
        window.append(raw);
    }
    std::sort(window.begin(), window.end(),
              [](const RawBlock& a, const RawBlock& b) { return a.slot < b.slot; });

    // The stream may have delivered some of these already. A block already
    // recorded or queued would only cost a second event fetch.
    QSet<QString> knownBlocks;
    for (const ClaimLedger::Record& record : m_claims.records())
        knownBlocks.insert(normalizeHex(record.blockId));
    for (const PendingBlock& queued : m_pendingEventBlocks)
        knownBlocks.insert(normalizeHex(queued.blockId));

    quint64 scannedTo = to;
    bool needWiderWindow = false;
    for (qsizetype i = 0; i < window.size(); ++i) {
        const RawBlock& raw = window[i];
        QHash<QString, PendingBlock::TxClaim> claims = claimPayeesByTx(raw.block);
        for (auto it = claims.begin(); it != claims.end();) {
            const QStringList& payees = it.value().payees;
            const bool ours =
                std::any_of(payees.cbegin(), payees.cend(),
                            [this](const QString& pk) { return m_knownAddresses.contains(pk); });
            if (ours)
                ++it;
            else
                it = claims.erase(it);
        }
        // Only a block with our claims needs its id, so only those pay for one.
        if (claims.isEmpty())
            continue;

        QString id = raw.id;
        BlockCheck check = BlockCheck::Verified;
        if (id.isEmpty()) {
            if (i + 1 < window.size()) {
                check = checkBlockId(window[i + 1].parent, raw.slot, raw.parent);
                if (!stillRunning())
                    return;
                if (check == BlockCheck::Verified)
                    id = window[i + 1].parent;
            } else if (raw.slot == m_libIdSlot && !m_libId.isEmpty()) {
                id = m_libId;
            } else {
                // Its successor is outside the window; the next one starts here.
                scannedTo = raw.slot - 1;
                needWiderWindow = true;
                break;
            }
        }
        if (check == BlockCheck::Unavailable) {
            // Not an answer about the block: hold the cursor, count nothing.
            if (m_catchUpUnavailableSlot != raw.slot) {
                m_catchUpUnavailableSlot = raw.slot;
                qWarning() << "Earned: could not check the block at slot" << raw.slot
                           << "- retrying on the next poll";
            }
            scannedTo = raw.slot - 1;
            break;
        }
        if (id.isEmpty()) {
            // get_blocks skips a block whose body is missing, so the next
            // returned block may not be this one's child. Hold the cursor here
            // and retry; a body that stays missing must not stall the scan.
            if (raw.slot != m_catchUpStuckSlot) {
                m_catchUpStuckSlot = raw.slot;
                m_catchUpStuckAttempts = 0;
            }
            if (++m_catchUpStuckAttempts < kMaxEventFetchAttempts) {
                scannedTo = raw.slot - 1;
                break;
            }
            qWarning() << "Earned: cannot identify the block at slot" << raw.slot
                       << "- the node is missing a block body next to it;" << claims.size()
                       << "claim(s) in it stay uncounted";
            continue;
        }
        if (knownBlocks.contains(id))
            continue;

        PendingBlock queued;
        queued.blockId = id;
        queued.slot = raw.slot;
        queued.claims = std::move(claims);
        m_pendingEventBlocks.append(queued);
        knownBlocks.insert(id);
    }

    if (scannedTo < from) {
        // One lone block with our claims and nothing after it in range: widen
        // until the window reaches its successor. A failed check just retries.
        if (needWiderWindow)
            m_catchUpSpan = std::min(m_catchUpSpan * 2, kCatchUpMaxSlotsPerPoll);
        return;
    }
    m_catchUpSpan = kCatchUpSlotsPerPoll;

    m_claims.setScannedSlot(scannedTo);
    // Scanned from genesis to LIB: the tally now covers the whole chain, and a
    // "since" date would undersell it.
    if (scannedTo == m_libSlot && !m_claims.countingSince().isEmpty())
        m_claims.setCountingSince(QString());
    saveClaims();
}

BlockchainBackend::BlockCheck BlockchainBackend::checkBlockId(const QString& candidate,
                                                              quint64 slot, const QString& parent)
{
    if (candidate.isEmpty() || parent.isEmpty())
        return BlockCheck::NotThisBlock;
    if (!m_blockchainClient)
        return BlockCheck::Unavailable;
    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_block"), candidate));
    if (!r.success) {
        // The module forwards the node's message but drops its NotFound code,
        // so the text is the only way to tell a missing block from a busy node
        // (c-bindings/src/api/storage.rs). Anything unrecognised is retried.
        return r.error.toString().contains(QStringLiteral("No block found for header id"))
                   ? BlockCheck::NotThisBlock
                   : BlockCheck::Unavailable;
    }
    // One block per slot on the immutable chain, and the same parent: this is
    // the block, not a neighbour get_blocks left out.
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(r.value.toString().toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return BlockCheck::Unavailable;
    const QJsonObject header = doc.object().value(QStringLiteral("header")).toObject();
    if (jsonUint(header.value(QStringLiteral("slot"))) != slot
        || normalizeHex(header.value(QStringLiteral("parent_block")).toString()) != parent)
        return BlockCheck::NotThisBlock;
    return BlockCheck::Verified;
}

void BlockchainBackend::drainClaimEvents()
{
    if (!m_blockchainClient || !m_claimsLoaded)
        return;

    // Without the wallet's keys there is no telling our claims from every other
    // leader's. They arrive with the refreshAccounts fired after a successful
    // start; if that one call lost a race with a busy node, nothing would ever
    // match again for the rest of the run, so ask again rather than quietly
    // counting nothing.
    if (m_knownAddresses.isEmpty()) {
        refreshAccounts();
        if (m_knownAddresses.isEmpty())
            return;
    }

    bool changed = false;
    for (int fetched = 0; fetched < kEventFetchesPerPoll && !m_pendingEventBlocks.isEmpty();) {
        PendingBlock pending = m_pendingEventBlocks.takeFirst();
        changed = true;

        // Queued before the keys were known, and now knowable: if none of the
        // claims in it pays us, it never needed an event fetch. Costs nothing
        // and does not count against the poll's budget.
        bool ours = false;
        for (const PendingBlock::TxClaim& claim : pending.claims) {
            ours = std::any_of(claim.payees.cbegin(), claim.payees.cend(),
                               [this](const QString& pk) { return m_knownAddresses.contains(pk); });
            if (ours)
                break;
        }
        if (!ours)
            continue;

        ++fetched;
        ++pending.attempts;
        const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
            BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_block_events"), pending.blockId));
        // This call blocks in a nested event loop, so the node can have been
        // stopped inside it — the same trap refreshStake documents. Put the
        // block back and leave the rest of the queue for the next poll rather
        // than reading events out of a node that is going away.
        if (!stillRunning()) {
            m_pendingEventBlocks.prepend(pending);
            saveClaims();
            return;
        }
        if (!r.success) {
            // A pruned block answers NotFound and will answer it every time, so
            // retrying is bounded. But a busy node, a timeout or a transport
            // hiccup answers the same way, and dropping on the first failure
            // turned every one of those into a lost reward.
            if (pending.attempts < kMaxEventFetchAttempts) {
                m_pendingEventBlocks.append(pending);
            } else {
                qWarning() << "Earned: giving up on block" << pending.blockId << "after"
                           << pending.attempts << "attempts -" << r.error.toString();
            }
            continue;
        }
        recordClaimsFrom(r.value.toString(), pending);
    }

    // recordClaimsFrom saves when it records something; this covers the rest —
    // blocks resolved to nothing, discarded, or retried. Without it a restart
    // would re-fetch everything the poll just settled.
    if (changed)
        saveClaims();
}

void BlockchainBackend::recordClaimsFrom(const QString& eventsJson, const PendingBlock& block)
{
    const QJsonArray events = QJsonDocument::fromJson(eventsJson.toUtf8()).array();
    bool changed = false;
    // A catch-up block's id is inferred from its successor's parent_block, so a
    // body the node skipped would hand it a neighbour's id — and its events
    // would then match none of the keys read off it.
    bool matchedBeneficiary = false;

    for (const QJsonValue& entry : events) {
        // Externally-tagged serde enums all the way down:
        //   { "Tx": { tx_hash, op_id, payload: { "LeaderRewardClaimed": {...} } } }
        // Header events sit under "Header" and are somebody else's business.
        const QJsonObject tx = entry.toObject().value(QStringLiteral("Tx")).toObject();
        const QJsonObject payload = tx.value(QStringLiteral("payload")).toObject();

        ClaimLedger::Record record;
        QJsonObject claimed = payload.value(QStringLiteral("LeaderRewardClaimed")).toObject();
        if (!claimed.isEmpty()) {
            record.kind = ClaimLedger::Kind::Staking;
            record.nullifier = claimed.value(QStringLiteral("voucher_nullifier")).toString();
        } else {
            claimed = payload.value(QStringLiteral("PoWRewardClaimed")).toObject();
            if (claimed.isEmpty())
                continue;
            record.kind = ClaimLedger::Kind::Mining;
            record.nullifier = claimed.value(QStringLiteral("pow_nullifier")).toString();
        }

        const QJsonObject note = claimed.value(QStringLiteral("utxo"))
                                     .toObject()
                                     .value(QStringLiteral("note"))
                                     .toObject();
        // The note's value IS the reward the chain minted, in full, for both
        // kinds. What it cost to collect is not on the claim.
        record.value = QString::number(jsonUint(note.value(QStringLiteral("value"))));
        record.blockId = block.blockId;
        record.slot = block.slot;
        record.txHash = tx.value(QStringLiteral("tx_hash")).toString();

        if (record.kind == ClaimLedger::Kind::Staking) {
            // Minted straight to the beneficiary, so the note settles whose it
            // is. Every leader on the network claims into the same blocks we do.
            const QString pk = normalizeHex(note.value(QStringLiteral("pk")).toString());
            if (!m_knownAddresses.contains(pk))
                continue;
            if (block.claims.contains(beneficiaryKey(pk)))
                matchedBeneficiary = true;
            record.payee = pk;
            // Gas for a staking claim is funded from the wallet's other notes
            // and never comes off the reward, so nothing here can say what
            // arrived net. Left empty; the tile says "before fees".
        } else {
            // The note's pk is the per-ticket puzzle key and will never be one
            // of ours. What makes a mining claim ours is the transfer that
            // carried it, which was read off the block when it was queued.
            const PendingBlock::TxClaim* claim = block.claimFor(normalizeHex(record.txHash));
            if (!claim) {
                claim = block.claimFor(
                    beneficiaryKey(normalizeHex(note.value(QStringLiteral("pk")).toString())));
                matchedBeneficiary = matchedBeneficiary || claim;
            }
            if (!claim)
                continue;
            for (const QString& pk : claim->payees) {
                if (m_knownAddresses.contains(pk)) {
                    record.payee = pk;
                    break;
                }
            }
            if (record.payee.isEmpty())
                continue;
        }

        // add() answers false for a claim already held, but it still moves the
        // record to the block it now sits in — and that move has to reach the
        // file. Saving only on a new claim left a re-landed one carrying its old
        // slot on the next start, where the LIB gate could judge it against a
        // block it is no longer in.
        m_claims.add(record);
        // The claim we sent has been seen on chain, so it is no longer in
        // flight. A mining claim bundles many tickets into one transaction and
        // so answers here once per ticket; the first clears the submission and
        // the rest find nothing, which is what we want.
        m_claims.clearSubmission(record.kind, normalizeHex(record.txHash));
        changed = true;
    }

    const bool fromCatchUp =
        std::any_of(block.claims.keyBegin(), block.claims.keyEnd(),
                    [](const QString& key) { return key.startsWith(beneficiaryKey({})); });
    if (fromCatchUp && !matchedBeneficiary) {
        static bool warnedCatchUpMismatch = false;
        if (!warnedCatchUpMismatch) {
            warnedCatchUpMismatch = true;
            qWarning() << "Earned: events for block" << block.blockId << "at slot" << block.slot
                       << "match none of its claims - the node is likely missing a block body"
                          " near it, and those claims stay uncounted";
        }
    }

    if (changed)
        saveClaims();
}

// The reply is the module's, verbatim: { success, value, error }. `value` is a
// transaction hash on success and nothing useful otherwise, and a claim that
// the node refused was never submitted — so a failure records nothing rather
// than putting a claim in flight that does not exist.
void BlockchainBackend::noteSubmittedClaim(ClaimLedger::Kind kind, const QVariantMap& reply)
{
    if (!m_claimsLoaded || !reply.value(QStringLiteral("success")).toBool())
        return;

    ClaimLedger::Submission submission;
    submission.kind = kind;
    submission.txHash = normalizeHex(reply.value(QStringLiteral("value")).toString());
    submission.libSlotAtSubmit = m_libSlot;
    if (!m_claims.addSubmission(submission))
        return;

    saveClaims();
    // Straight to the views rather than waiting for the next status poll: this
    // is the one figure whose whole value is that it answers the button press.
    publishClaims();
}

void BlockchainBackend::clearStake()
{
    setStakeTotal(QString());
    setStakeNoteCount(0);
    setStakeAddresses({});
}

// Shaped here rather than in the view, where a renamed field would arrive as
// `undefined` instead of as a compile error. Driven from the status poll like
// refreshBlendRole — never from the processed-block callback, which would issue
// a blocking module call from inside the module's own delivery path.
void BlockchainBackend::refreshStake()
{
    if (!m_blockchainClient || status() != Running)
        return;

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("wallet_get_leader_aged_notes"), QString()));
    // Keep the last known stake on a transient failure; it is still true. A stop
    // that landed mid-call is the opposite case — the stake was cleared on the
    // way out of Running and must stay cleared.
    if (!r.success || !stillRunning())
        return;

    const QJsonObject payload =
        QJsonDocument::fromJson(r.value.toString().toUtf8()).object();
    const QJsonArray notes = payload.value(QStringLiteral("notes")).toArray();

    QStringList addresses;
    for (const QJsonValue& note : notes) {
        const QString pk =
            note.toObject().value(QStringLiteral("public_key")).toString();
        if (!pk.isEmpty() && !addresses.contains(pk))
            addresses.append(pk);
    }

    setStakeTotal(payload.value(QStringLiteral("total_value")).toString());
    setStakeNoteCount(notes.size());
    setStakeAddresses(addresses);
}

QVariantMap BlockchainBackend::getCryptarchiaInfo()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    // A starting node creates its database before it reports anything, and a
    // stale folder here is one Reset and restart could be pressed on.
    setNodeDataDir(nodeDatabaseDir());

    LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_cryptarchia_info")));
    // The node view polls this; swap the opaque no-reply string for the node's
    // real reason from its log.
    if (r.success) {
        m_consecutivePollFailures = 0;
        setNodeModuleReachable(true);
        setNodeRecovering(false);
        setDatabaseDamaged(false);
        const bool modeOnline = cryptarchiaMode(r.value) == QLatin1String("Online");
        // LIB from the poll, not only from the block stream. Its id too: the
        // catch-up needs it to name the LIB block, which get_blocks does not.
        const QJsonObject info = QJsonDocument::fromJson(r.value.toString().toUtf8()).object();
        const quint64 polledLib = jsonUint(info.value(QStringLiteral("lib_slot")));
        if (polledLib >= m_libSlot) {
            m_libId = normalizeHex(info.value(QStringLiteral("lib")).toString());
            m_libIdSlot = polledLib;
        }
        m_libSlot = std::max(m_libSlot, polledLib);
        // Everything below describes a running node, and this call blocked in a
        // nested event loop long enough for the node to have been stopped inside
        // it (see stillRunning). applyOnlineReading is the one that bites: fed a
        // stale "Online" it restarts the uptime clock that statusChanged just
        // stopped, and a stopped node sits there counting up.
        //
        // Skipping the else branch is safe — statusChanged clears the blend role
        // and the stake on the way out of Running, which is the same work.
        if (stillRunning()) {
            // One reading, two consumers: the uptime clock and the blend role. The
            // view debounces the same reading again for the headline — it has to,
            // the poll is its own — but the clock has no reason to make a round trip
            // for a verdict already in hand here.
            applyOnlineReading(modeOnline);
            m_chainOnline = modeOnline;
            m_powServiceUp = m_powServiceUp || modeOnline;
            // Before the seed, which is the guess this answer replaces.
            pollPowStatus();
            applyAutoClaimSeed(modeOnline);
            refreshNetwork();
            refreshChainId();
            // TODO(logos-co/logos-liblogos#219). Rides the status poll rather
            // than owning a timer: the poll's cadence is already what the tiles
            // render at, and the sample is a local syscall, not a module call —
            // it cannot block on a busy node the way the calls above can.
            refreshResourceUsage();
            refreshDiskUsage();
            // Not gated on being online: this is a file read, and opening it
            // early is what lets a claim found during a catch-up replay be
            // written down rather than held in memory until the node settles.
            loadClaimLedger();
            if (m_claimsDirty)
                saveClaims();
            if (modeOnline) {
                refreshBalancesIfStale();
                if (blendRole() == Unknown)
                    refreshBlendRole();
                // Unlike the blend role, stake is not acquired once: it moves with
                // every epoch.
                refreshStake();
                // Draining is online-only: a catch-up replay finds claims far
                // faster than they can be looked up, and competing with the
                // work that gets the node online would only slow both. The
                // queue is what absorbs the difference — it is persisted, so a
                // replay's claims wait there and are resolved afterwards
                // instead of being watched go past.
                catchUpClaims();
                drainClaimEvents();
                publishClaims();
            } else {
                if (blendRole() != Unknown)
                    setBlendRole(Unknown);
                // Not online means no stake: leaving the last figure up would
                // credit the node with weight it no longer has.
                clearStake();
            }
        }
    } else if (status() == Running && !m_selfStopTried && nodeShutDownItself()) {
        // The module still holds the stopped node; stopping it reconciles both.
        // Once per run: a stop that fails would otherwise be retried, toast and
        // all, on every poll. A fresh scan: the cached diagnosis can predate the
        // shutdown.
        m_selfStopTried = true;
        const Rule* cause = scanNodeLog();
        m_selfStopReason = cause && !cause->recovering
            ? tr("The node stopped by itself. %1").arg(tr(cause->message))
            : tr("The node stopped by itself. Its log says why.");
        setDatabaseDamaged(isDatabaseCause(cause));
        // The view shows this reply's error over lastErrorMessage.
        r.error = m_selfStopReason;
        stopNode();
    } else if (r.error.toString().contains(QStringLiteral("Call failed"), Qt::CaseInsensitive)) {
        const Rule* cause = diagnoseNode();
        if (cause) {
            r.error = tr(cause->message);
            setNodeRecovering(cause->recovering);
        }
        setDatabaseDamaged(isDatabaseCause(cause));

        if (++m_consecutivePollFailures >= kFailuresBeforeProbe) {
            if (!cause)
                setNodeRecovering(false);
            if (moduleConfirmedGone()) {
                declareModuleGone();
                r.error = lastErrorMessage();
            } else {
                // The module answered, or its process is still there, so the run
                // of failures was a busy node rather than a missing one. Start
                // the count again: without this the gate only delays the first
                // probe and then runs one on every subsequent failed poll,
                // which is what it exists to avoid.
                m_consecutivePollFailures = 0;
            }
        }
    }
    return result::toVariantMap(r);
}

QVariantMap BlockchainBackend::powStartMining()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("pow_start_mining")));
    if (r.success) {
        m_powIsMining = true;
        setMiningRequested(true);
        publishPowState();
        // The tickets this run mines are the ones the stall watch is about, and
        // the previous run's backlog must not count against it.
        restartClaimStallWatch();
    }
    return result::toVariantMap(r);
}

QVariantMap BlockchainBackend::powStopMining()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("pow_stop_mining")));
    if (r.success) {
        m_powIsMining = false;
        setMiningRequested(false);
        publishPowState();
    }
    return result::toVariantMap(r);
}

// Polled by the mining view. Left as a plain call rather than a pushed property
// because the count moves thousands of times a second while mining, and the view
// is the only thing that knows how often it can usefully redraw.
QVariantMap BlockchainBackend::powClaimableRewards()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("pow_claimable_rewards"))));
}

// An empty address pays whichever auto-claim target is furthest below its
// threshold — the same choice auto-claim itself makes. The Mining tab always
// names the account.
QVariantMap BlockchainBackend::powClaim(QString claimAddressHex)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const QVariantMap reply = result::toVariantMap(result::toLogosResult(
        m_blockchainClient->invokeRemoteMethod(
            BLOCKCHAIN_MODULE_NAME, QStringLiteral("pow_claim"), claimAddressHex.trimmed())));

    noteSubmittedClaim(ClaimLedger::Kind::Mining, reply);

    // The count has moved either way — a claim can fail after consuming tickets
    // — and waiting a full interval makes a successful claim look inert.
    if (claimablePollActive())
        pollClaimableRewards();

    return reply;
}

// Like mining, these only move the flag when the node accepts the call, so a
// refused toggle leaves the switch showing what the node is actually doing.
QVariantMap BlockchainBackend::powStartAutoClaim()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("pow_start_auto_claim")));
    if (r.success) {
        m_autoClaimUserToggled = true;
        m_powAutoClaimArmed = true;
        setAutoClaimRunning(true);
        publishPowState();
    }
    return result::toVariantMap(r);
}

QVariantMap BlockchainBackend::powStopAutoClaim()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("pow_stop_auto_claim")));
    if (r.success) {
        m_autoClaimUserToggled = true;
        m_powAutoClaimArmed = false;
        setAutoClaimRunning(false);
        publishPowState();
    }
    return result::toVariantMap(r);
}

// Claims are counted from blocks, because a claim transaction is the only place
// a settled PoW reward is visible: pow_claimable_rewards reports tickets waiting
// to be claimed, not ones already paid. Blocks carry every node's claims, so
// only transactions paying a key this wallet tracks are ours — and auto-claim
// picks whichever of our keys is furthest below its threshold, so the payee is
// not fixed and the whole known set has to be matched.
//
// A claim transaction pays one address, so matching any of its payout keys
// makes the whole batch ours.

// Wallet keys from the config file, with the jobs that config gives each one.
// From the file rather than the wallet because this also answers before a node
// exists — wallet_get_known_addresses needs a live one. The module reports each
// job as its own field and one key often holds several, so the cross-reference
// is resolved here rather than by every view that wants it.
//
// Key titles, from the module's one keystore-reading call. Public half only.
//

// Returns rows: { address, roles, roleLabel, label }.
// The node's own keystore titles, in words a person recognises.
static QString friendlyKeyTitle(const QString& title)
{
    static const QHash<QString, QString> names{
        {QStringLiteral("PoWClaim"), QStringLiteral("Mining rewards")},
        {QStringLiteral("LeaderFunding"), QStringLiteral("Stake")},
        {QStringLiteral("SdpFunding"), QStringLiteral("Services")},
        {QStringLiteral("BlendZk"), QStringLiteral("Blend")},
        {QStringLiteral("VaucherMaster"), QStringLiteral("Vouchers")},
        {QStringLiteral("Stake"), QStringLiteral("Spare stake")},
    };
    return names.value(title, title);
}

QVariantMap BlockchainBackend::readAccountRoles(const QString& configPath)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("read_accounts"),
        toLocalPath(configPath.trimmed())));
    if (!r.success)
        return result::toVariantMap(r);

    const QJsonDocument doc = QJsonDocument::fromJson(r.value.toString().toUtf8());
    if (!doc.isObject())
        return result::toVariantMap(
            result::err(QStringLiteral("Could not read accounts from the config.")));
    const QJsonObject obj = doc.object();

    QHash<QString, QStringList> rolesByAddress;
    QHash<QString, QString> namesByAddress;
    for (const QJsonValue& entry : obj.value(QStringLiteral("accounts")).toArray()) {
        const QJsonObject account = entry.toObject();
        const QString key = account.value(QStringLiteral("public_key")).toString();
        if (key.isEmpty())
            continue;

        QStringList roles;
        for (const QJsonValue& role : account.value(QStringLiteral("roles")).toArray())
            roles << role.toString();
        roles.sort();
        rolesByAddress.insert(key, roles);

        const QString title = account.value(QStringLiteral("title")).toString();
        const QString label = appSettings()
            ->value(QStringLiteral("accountLabels/") + normalizeHex(key)).toString().trimmed();
        if (!label.isEmpty())
            namesByAddress.insert(normalizeHex(key), label);
        else if (!title.isEmpty())
            namesByAddress.insert(normalizeHex(key), friendlyKeyTitle(title));
    }

    // Both, from one composition. The model is what AccountsView renders and
    // what a later node refresh keeps roles on; the returned rows are what a
    // picker needs, because the model reaches QML as a QtRO replica that
    // fetches row data in batches after reporting its count — a combo box asks
    // once as it opens and draws whatever arrived, so it comes up empty the
    // first time and corrects itself on the second.
    m_accountsModel->setRoles(rolesByAddress);
    m_accountsModel->setNames(namesByAddress);
    publishAccountRows();

    // The rows publishAccountRows just built, not a second pass over knownKeys:
    // setRoles above adds any config key the model was missing, so the model is
    // now the superset — and it is the only side that carries balances. Building
    // them twice is how the picker ended up showing a name with no figure.
    return result::toVariantMap(LogosResult{true, accountRows(), QVariant()});
}

// Targets in the config mean the node arms auto-claim by itself when its PoW
// service starts — no call from here, which is why the switch used to read Off
// through runs that were claiming the whole time. Reuses getPowConfig so the
// wizard and this read the file exactly one way.
void BlockchainBackend::seedAutoClaimFromConfig()
{
    m_autoClaimConfigured = false;
    m_autoClaimUserToggled = false;

    const QString path = userConfig().trimmed();
    if (path.isEmpty())
        return;

    const QVariantMap reply = getPowConfig(path);
    if (!reply.value(QStringLiteral("success")).toBool())
        return;

    m_autoClaimConfigured = !reply.value(QStringLiteral("value"))
                                 .toMap()
                                 .value(QStringLiteral("auto_claim_targets"))
                                 .toList()
                                 .isEmpty();
}

void BlockchainBackend::applyAutoClaimSeed(bool modeOnline)
{
    if (powStatusKnown())
        return;
    if (!modeOnline || m_autoClaimUserToggled || autoClaimRunning() == m_autoClaimConfigured)
        return;
    setAutoClaimRunning(m_autoClaimConfigured);
}

// The pow section the config already holds.
QVariantMap BlockchainBackend::getPowConfig(QString configPath)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("read_pow_config"),
        toLocalPath(configPath.trimmed())));
    if (!r.success)
        return result::toVariantMap(r);

    const QVariantMap section =
        QJsonDocument::fromJson(r.value.toString().toUtf8()).object().toVariantMap();
    setConfigPowSection(section);
    return result::toVariantMap(LogosResult{true, section, QVariant()});
}

// The wizard's entry point: the same read, with the rows handed back.
QVariantMap BlockchainBackend::getConfigWalletKeys(QString configPath)
{
    return readAccountRoles(configPath);
}

// Five seconds, and only while a view says someone is looking. The cadence is
// the view's; the derivation is ours, because we hold the payload.
void BlockchainBackend::pollClaimableRewards()
{
    if (!m_blockchainClient || status() != Running || !m_powServiceUp) {
        setClaimableLoaded(false);
        // A node that is not running is not failing to answer — it was not
        // asked. Leaving the last failure up outlives whatever caused it and
        // strands the notice on screen for the rest of the session.
        setClaimableError(QString());
        return;
    }

    logos::CallError callError;
    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("pow_claimable_rewards"),
        QVariantList(), Timeout(), &callError));
    if (!r.success) {
        // The last good count stays on screen behind the error: a failed poll
        // says nothing about how many tickets exist, and blanking the figure
        // would claim it had gone to zero.
        setClaimableError(callError.ok() ? result::toErrorMessage(r)
                                         : describeCallError(callError));
        return;
    }

    const QJsonDocument doc = QJsonDocument::fromJson(r.value.toString().toUtf8());
    if (!doc.isObject()) {
        setClaimableError(tr("Could not read the claimable count."));
        return;
    }
    const QJsonObject obj = doc.object();

    // One pass for both: the soonest deadline, and how many tickets sit on it. A
    // new minimum restarts the tally rather than adding to it — the count
    // belongs to the deadline, not to the scan.
    int soonest = -1;
    int atSoonest = 0;
    // Not `slots`: that is a Qt macro (qobjectdefs.h) and expands to nothing,
    // which turns the declaration into a syntax error several lines later.
    const QJsonArray expirySlots = obj.value(QStringLiteral("slots_until_expiry")).toArray();
    for (const QJsonValue& slot : expirySlots) {
        if (!slot.isDouble())
            continue;
        const int v = slot.toInt();
        if (soonest < 0 || v < soonest) {
            soonest = v;
            atSoonest = 1;
        } else if (v == soonest) {
            ++atSoonest;
        }
    }

    setClaimableError(QString());
    const int tickets = obj.value(QStringLiteral("claimable_tickets")).toInt();
    noteClaimableReading(tickets);
    setClaimableTickets(tickets);
    setSoonestExpirySlots(soonest);
    setSoonestExpiryCount(atSoonest);
    setClaimableLoaded(true);
}

void BlockchainBackend::pollPowStatus()
{
    const auto noReading = [this] {
        setPowStatusKnown(false);
        publishPowState();
    };

    if (!m_blockchainClient || status() != Running || !m_powServiceUp)
        return noReading();

    logos::CallError callError;
    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("pow_status"),
        QVariantList(), Timeout(), &callError));
    if (!r.success)
        return noReading();

    const QJsonDocument doc = QJsonDocument::fromJson(r.value.toString().toUtf8());
    if (!doc.isObject())
        return noReading();

    const QJsonObject obj = doc.object();
    const QJsonObject autoClaim = obj.value(QStringLiteral("auto_claim")).toObject();

    const bool wasMining = m_powIsMining;
    m_powIsMining = obj.value(QStringLiteral("is_mining")).toBool();
    m_powAutoClaimArmed = autoClaim.value(QStringLiteral("is_armed")).toBool();
    if (!wasMining && m_powIsMining)
        restartClaimStallWatch();
    setPowRewardsEnabled(obj.value(QStringLiteral("are_rewards_enabled")).toBool());

    const QJsonObject tick = autoClaim.value(QStringLiteral("tick")).toObject();
    const quint64 tickValue = jsonUint(tick.value(QStringLiteral("value")));
    setAutoClaimTick(static_cast<int>(
        std::min<quint64>(tickValue, std::numeric_limits<int>::max())));
    setAutoClaimTickUnit(tick.value(QStringLiteral("unit")).toString());

    QVariantList targets;
    bool everyTargetReached = true;
    const QJsonArray rows = autoClaim.value(QStringLiteral("targets")).toArray();
    for (const QJsonValue& entry : rows) {
        const QJsonObject target = entry.toObject();
        const QString threshold = target.value(QStringLiteral("threshold")).toString();
        const QJsonValue balanceValue = target.value(QStringLiteral("balance"));
        const bool balanceKnown = balanceValue.isString();
        const QString balance = balanceKnown ? balanceValue.toString() : QString();

        bool thresholdOk = false;
        bool balanceOk = false;
        const quint64 thresholdNum = threshold.toULongLong(&thresholdOk);
        const quint64 balanceNum = balance.toULongLong(&balanceOk);

        const bool reached =
            balanceKnown && thresholdOk && balanceOk && balanceNum >= thresholdNum;
        everyTargetReached = everyTargetReached && reached;

        QVariantMap row;
        row[QStringLiteral("address")] =
            normalizeHex(target.value(QStringLiteral("public_key")).toString());
        row[QStringLiteral("thresholdLepta")] = threshold;
        row[QStringLiteral("balanceLepta")] = balance;
        row[QStringLiteral("balanceKnown")] = balanceKnown;
        row[QStringLiteral("reached")] = reached;
        row[QStringLiteral("noCap")] = threshold == QLatin1String(kMaxLepta);
        targets.append(row);
    }
    setPowClaimTargets(targets);
    m_powEveryTargetReached = !targets.isEmpty() && everyTargetReached;

    setPowStatusKnown(true);
    publishPowState();
}

void BlockchainBackend::publishPowState()
{
    const bool known = powStatusKnown();
    setMiningActive(known ? m_powIsMining : miningRequested());
    setAutoClaimArmed(known ? m_powAutoClaimArmed : autoClaimRunning());
    setAutoClaimSelfDisarmed(known && !m_powAutoClaimArmed && m_powEveryTargetReached);
}

// Opens a fresh activity window. Called when mining starts and when the poll is
// armed, so powActive starts from "nothing seen yet" rather than inheriting the
// last run's verdict.
void BlockchainBackend::restartClaimStallWatch()
{
    m_lastClaimableTickets = -1;
    m_sinceClaimableMoved.restart();
    setPowActive(false);
}

// Whether the PoW service is doing anything, from the only thing this app can
// see it through: the claimable count moving.
void BlockchainBackend::noteClaimableReading(int tickets)
{
    const bool fell = m_lastClaimableTickets >= 0 && tickets < m_lastClaimableTickets;
    const bool moved = m_lastClaimableTickets >= 0 && tickets != m_lastClaimableTickets;
    if (moved)
        m_sinceClaimableMoved.restart();
    setPowActive(m_sinceClaimableMoved.isValid()
                 && m_sinceClaimableMoved.elapsed() <= kPowIdleMs);
    m_lastClaimableTickets = tickets;

    if (fell) {
        refreshBalancesIfStale();
    }
}

// Flattens the model into the rows a picker binds to. Balances deliberately do
// not trigger it: they change constantly, a picker only cares which accounts
// exist, and republishing per tick would be a QtRO push per account for nothing.
void BlockchainBackend::publishAccountRows()
{
    QVariantList rows;
    const int count = m_accountsModel->rowCount();
    rows.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QModelIndex idx = m_accountsModel->index(i, 0);
        // Pickers fund, claim and sign through the node, which cannot use a
        // key it does not track yet.
        if (m_accountsModel->data(idx, AccountsModel::PendingRole).toBool())
            continue;
        rows.append(AccountsModel::describe(
            m_accountsModel->data(idx, AccountsModel::AddressRole).toString(),
            m_accountsModel->data(idx, AccountsModel::RolesRole).toStringList(),
            m_accountsModel->data(idx, AccountsModel::NameRole).toString(),
            m_accountsModel->data(idx, AccountsModel::BalanceRole).toString()));
    }
    setAccountRows(rows);
    publishAccountBalances();
}

void BlockchainBackend::publishAccountBalances()
{
    QVariantMap balances;
    for (int i = 0; i < m_accountsModel->rowCount(); ++i) {
        const QModelIndex idx = m_accountsModel->index(i, 0);
        const QString balance = m_accountsModel->data(idx, AccountsModel::BalanceRole).toString();
        bool isFigure = false;
        balance.toULongLong(&isFigure);
        if (isFigure) {
            balances.insert(
                normalizeHex(m_accountsModel->data(idx, AccountsModel::AddressRole).toString()),
                balance);
        }
    }
    setAccountBalances(balances);
}

// The ambient one. The PoW wizard is the only other caller and an operator with
// a working node never walks it again, so without this every picker shows bare
// hex. Failure is logged, not surfaced: an address without a label still works.
void BlockchainBackend::refreshAccountRoles()
{
    if (!m_blockchainClient || userConfig().isEmpty())
        return;
    const QVariantMap r = readAccountRoles(userConfig());
    if (!r.value(QStringLiteral("success")).toBool()) {
        qWarning() << "refreshAccountRoles: failed:"
                   << r.value(QStringLiteral("error")).toString();
    }
}

// Writes the whole PoW section in one module call. Failure is reported rather
// than warned about and dropped: the operator chose these settings, and the
// module validates everything before writing anything, so a rejection means the
// config is untouched and saying so is the only honest answer.
//
// An empty auto_claim_targets array is meaningful rather than a no-op — the node
// arms auto-claim exactly when the list is non-empty, so clearing it is how
// auto-claim is turned off.
QVariantMap BlockchainBackend::powConfigure(QString configPath, QString configJson)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("pow_configure"),
        toLocalPath(configPath.trimmed()), configJson)));
}

// In one call, so the restart doesn't depend on the view still being there for
// powConfigure's reply.
QVariantMap BlockchainBackend::powConfigureAndRestart(QString configJson)
{
    const QVariantMap reply = powConfigure(userConfig(), configJson);
    if (reply.value(QStringLiteral("success")).toBool())
        restartBlockchain();
    return reply;
}

QVariantMap BlockchainBackend::getBlock(QString headerIdHex)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_block"), headerIdHex.trimmed())));
}

QVariantMap BlockchainBackend::getTransaction(QString txHashHex)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_transaction"), txHashHex.trimmed())));
}

QVariantMap BlockchainBackend::findTransactionInBlocks(QString txHashHex)
{
    // Local, in-memory resolution against the blocks currently held by the
    // model. The node's get_transaction only serves mempool (pending / very
    // recently mined) transactions, so a tx copied from the blocks view — which
    // is already mined — is looked up here instead. Returns the same shape as
    // the remote calls: { success, value, ... } with block context on success.
    const QVariantMap hit = m_blockModel->findTransaction(txHashHex);
    QVariantMap out;
    out.insert("success", hit.value("found").toBool());
    out.insert("value", hit.value("value"));
    out.insert("blockId", hit.value("blockId"));
    out.insert("slot", hit.value("slot"));
    out.insert("timestamp", hit.value("timestamp"));
    if (!out.value("success").toBool())
        out.insert("error", QStringLiteral("Not in loaded blocks."));
    return out;
}

QVariantMap BlockchainBackend::getPeerId()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    // Derived from the node key in the user config; available without the node
    // running.
    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_peer_id"), userConfig())));
}

QVariantMap BlockchainBackend::getClaimableVouchers()
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("wallet_get_claimable_vouchers"))));
}

void BlockchainBackend::startBlockchain()
{
    // A reset starts the node itself once the database is gone; a start before
    // that would open the database being deleted.
    if (m_resetDatabasePending)
        return;
    if (!m_blockchainClient) {
        setError(QStringLiteral("Module not initialized"));
        return;
    }

    // Before anything else, and before the long deadline below is handed to a
    // synchronous replica acquisition: settle whether there is a module there at
    // all. A gone module is reported as gone immediately rather than after a
    // quarter-hour of "Starting", and a module that came back re-arms the flag
    // that nothing else ever clears.
    if (moduleConfirmedGone()) {
        declareModuleGone();
        return;
    }
    setNodeModuleReachable(true);

    // Starting now renders lastErrorMessage, so clear the previous run's. The
    // config's verdict goes too: the file may have been fixed since.
    setLastErrorMessage(QString());
    setDatabaseResetError(QString());
    setDatabaseDamaged(false);
    m_runStartedAt = QDateTime::currentDateTimeUtc();
    m_selfStopTried = false;
    setConfigState(ConfigUnknown);
    setExpectedKeystorePath(QString());
    setPreUpgradeBackupPath(QString());
    setNodeRecovering(false);
    // The streams are resubscribed below, so last run's progress and end-of-
    // stream verdict must not carry over into this one.
    //
    // The reward tallies deliberately do NOT reset. They used to, on the
    // premise that the subscription "starts again from the current tip" — but
    // processedBlock replays everything the node applies while catching up, so
    // after a resync the counter silently refilled with history and the tile
    // meant something different every run. They live in the ledger now, which
    // dedupes and persists, so a restart continues the same tally instead of
    // starting a new one that looks like the old.
    setProcessedBlockCount(0);
    setBlockStreamEnded(false);
    m_diagnosisAge.invalidate();
    // Baseline for nodeLogAdvanced(), so the first verdict of this run has
    // something to compare against instead of having to spend a round
    // establishing one.
    m_lastNodeLogWrite = QFileInfo(newestNodeLogPath()).lastModified();
    setStatus(Starting);

    // Asynchronous for the same reason stop is: this parks the whole source for
    // the duration otherwise, and "the duration" here is however long the node
    // takes to replay its backlog.
    QPointer<BlockchainBackend> self(this);
    m_blockchainClient->invokeRemoteMethodAsync(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("start"),
        QVariantList{ userConfig(), deploymentConfig() },
        [self](QVariant reply) {
            if (!self)
                return;

            // A stop pressed while this was in flight is already queued behind
            // it on the module and lands next. Whatever this reply says, the
            // user is watching a stop — repainting Running (or Error) on top of
            // Stopping would flash a state nobody asked for, and the stop's own
            // reply would immediately overwrite it anyway.
            if (self->status() == Stopping)
                return;

            const LogosResult r = result::toLogosResult(reply);
            if (r.success) {
                self->setNodeRecovering(false);
                self->setConfigState(ConfigOk);
                self->setStatus(Running);
                QTimer::singleShot(500, self.data(), [self]() {
                    if (!self)
                        return;
                    self->refreshAccounts();
                    self->seedAutoClaimFromConfig();
                });
            } else {
                self->setError(r.error.toString());
                if (self->configState() != ConfigOk && self->configState() != ConfigUnknown) {
                    self->stopBlockchain();
                }
            }
        },
        Timeout(kNodeCallTimeoutMs));
}

void BlockchainBackend::stopBlockchain()
{
    m_restartPending = false;
    m_resetDatabasePending = false;
    m_resumeMining = false;
    m_selfStopReason.clear();
    stopNode();
}

// Held here rather than in the view, which the shell tears down when it switches
// away from the app; quitting stops through stopBlockchain, which cancels.
void BlockchainBackend::restartBlockchain()
{
    if (status() != Running && status() != Starting)
        return;
    m_resumeMining = m_resumeMining || miningActive();
    m_restartPending = true;
    stopNode();
    if (status() != Stopping) {
        m_restartPending = false;
        m_resumeMining = false;
    }
}

// Settings' Reset the database: stop the node, delete `path`, start it again.
// `path` is the folder the confirmation named, and it is deleted only while it
// is still the one Settings shows. The module is asked to stop whatever this
// side believes: after a relaunch it may still run a node this side never
// started, and a database must not be deleted under a live node.
void BlockchainBackend::resetDatabase(QString path)
{
    setDatabaseResetError(QString());
    if (status() == Stopping || m_resetDatabasePending) {
        setDatabaseResetError(tr("The node is stopping. Try again once it has stopped."));
        return;
    }
    if (path.isEmpty() || path != nodeDatabaseDir()) {
        setNodeDataDir(nodeDatabaseDir());
        setDatabaseResetError(
            tr("The database folder has changed. Check the folder above and try again."));
        return;
    }
    m_resetDatabasePath = path;
    m_resetDatabasePending = true;
    m_restartPending = true;
    m_resumeMining = false;
    stopNode(/*evenIfStopped=*/true);
    if (status() != Stopping && m_resetDatabasePending) {
        m_resetDatabasePending = false;
        m_restartPending = false;
        setDatabaseResetError(nodeModuleReachable()
            ? tr("The node didn't stop, so its database was left as it is.")
            : tr("The blockchain module isn't answering, so the database was left as it is."));
    }
}

namespace {
bool isRocksDbFileName(const QString& name)
{
    static const QRegularExpression re(QStringLiteral(
        "^(CURRENT|IDENTITY|LOCK|LOG|LOG\\.old\\.\\d+|MANIFEST-\\d+|OPTIONS-\\d+(\\.dbtmp)?"
        "|\\d+\\.(sst|log|blob|ldb|dbtmp)|CURRENT\\.dbtmp|\\d+\\.dbtmp)$"));
    return re.match(name).hasMatch();
}
} // namespace

// Only the folder the reset was confirmed for, while Settings still shows it,
// and only while it is what it claims to be: a real db* directory holding
// neither the config nor the keystore.
bool BlockchainBackend::removeNodeDatabase()
{
    const QString path = m_resetDatabasePath;
    if (path.isEmpty() || path != nodeDatabaseDir()) {
        setDatabaseResetError(
            tr("The database folder changed while the node stopped, so nothing was deleted."));
        return false;
    }
    const QFileInfo db(path);
    const QString root = db.canonicalFilePath() + QLatin1Char('/');
    const auto inside = [&root](const QString& file) {
        const QString canonical = file.isEmpty() ? QString() : QFileInfo(file).canonicalFilePath();
        return !canonical.isEmpty() && canonical.startsWith(root);
    };
    if (!db.isDir() || db.isSymLink() || !db.fileName().startsWith(QLatin1String("db"))
        || inside(toLocalPath(userConfig().trimmed())) || inside(nodeKeystorePath())) {
        setDatabaseResetError(
            tr("%1 doesn't look like the node's database, so it was left as it is.").arg(path));
        return false;
    }
    // Windows build (from windows.13's reset): every entry must be a RocksDB
    // file, and CURRENT must be there. Anything else (a key, a config, a
    // folder) means this is not purely a chain database: refuse, and say what.
    {
        const QFileInfoList entries = QDir(path).entryInfoList(
            QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        bool hasCurrent = false;
        QStringList foreign;
        for (const QFileInfo& e : entries) {
            if (e.isDir() || e.isSymLink() || !isRocksDbFileName(e.fileName()))
                foreign << e.fileName();
            if (e.fileName() == QLatin1String("CURRENT"))
                hasCurrent = true;
        }
        if (!foreign.isEmpty() || !hasCurrent) {
            setDatabaseResetError(!foreign.isEmpty()
                ? tr("%1 holds files that are not chain-database files (%2), so it was left as it is.")
                      .arg(path, foreign.mid(0, 5).join(QStringLiteral(", ")))
                : tr("%1 has no CURRENT file, so it is not a chain database; it was left as it is.")
                      .arg(path));
            return false;
        }
    }
    // Rename first: atomic, and on Windows it fails while any process still
    // holds a database file open, so a half-deleted database cannot happen.
    const QString aside = db.canonicalFilePath() + QStringLiteral(".reset-")
        + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    if (!QDir().rename(db.canonicalFilePath(), aside)) {
        setDatabaseResetError(
            tr("Couldn't move %1 aside (is a node process still holding it?), so nothing was deleted.")
                .arg(path));
        return false;
    }
    const bool removed = QDir(aside).removeRecursively();
    setNodeDataDir(nodeDatabaseDir());
    m_diskSampled.invalidate();
    if (!removed) {
        setDatabaseResetError(
            tr("The database is reset, but %1 could not be removed completely. Delete it by hand.")
                .arg(QDir::toNativeSeparators(aside)));
        return true;
    }
    return true;
}

void BlockchainBackend::stopNode(bool evenIfStopped)
{
    // Error is included deliberately: it's an ambiguous state where the node
    // may still be running (e.g. a request/reply call errored while the node
    // kept producing blocks). Allowing Stop from Error lets it double as a
    // reconcile so the UI can return to a known-stopped state.
    if (!evenIfStopped && status() != Running && status() != Starting && status() != Error)
        return;

    if (!m_blockchainClient) {
        setError(QStringLiteral("Module not initialized"));
        return;
    }

    // Same pre-flight as start, and for the same reason: the deadline below is
    // also the replica-acquisition timeout, and acquisition is synchronous.
    // Without this, stopping a node whose module has died parks this source in a
    // nested event loop for the whole deadline — from a button the crash path
    // itself puts in front of the user.
    if (moduleConfirmedGone()) {
        declareModuleGone();
        return;
    }

    const BlockchainStatus previous = status();
    // Only a stop issued while the node is still Starting can be queued behind a
    // replay; from Running there is nothing ahead of it, so it gets a deadline a
    // person can wait out rather than the fifteen-minute one.
    const int timeoutMs =
        previous == Starting ? kNodeCallTimeoutMs : kStopWhenRunningTimeoutMs;
    setStatus(Stopping);

    QPointer<BlockchainBackend> self(this);
    m_blockchainClient->invokeRemoteMethodAsync(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("stop"), QVariantList{},
        [self, previous](QVariant reply) {
            if (!self)
                return;

            const LogosResult r = result::toLogosResult(reply);
            if (r.success) {
                self->finishStop();
            } else if (r.error.toString().contains(QStringLiteral("not running"),
                                                   Qt::CaseInsensitive)) {
                self->finishStop();
            } else {
                // Announce the refusal and hand the node back its previous
                // state, so the hero tells the truth about what it is doing and
                // the button comes back for another try.
                if (self->m_resetDatabasePending) {
                    self->setDatabaseResetError(
                        tr("The node didn't stop, so its database was left as it is."));
                }
                self->m_restartPending = false;
                self->m_resetDatabasePending = false;
                self->m_resumeMining = false;
                self->m_selfStopReason.clear();
                emit self->stopFailed(r.error.toString());
                self->setStatus(previous);
            }
        },
        Timeout(timeoutMs));
}

// A restart goes from Stopping straight to Starting. A Stopped in between would
// read as "done" to anything waiting for the node to stop, quitting included.
void BlockchainBackend::finishStop()
{
    if (!m_restartPending) {
        setStatus(Stopped);
        if (!m_selfStopReason.isEmpty())
            setLastErrorMessage(m_selfStopReason);
        m_selfStopReason.clear();
        return;
    }
    m_restartPending = false;
    m_selfStopReason.clear();
    if (m_resetDatabasePending) {
        m_resetDatabasePending = false;
        if (!removeNodeDatabase()) {
            setStatus(Stopped);
            return;
        }
    }
    startBlockchain();
}

void BlockchainBackend::refreshAccounts()
{
    if (!m_blockchainClient) return;

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, "wallet_get_known_addresses"));

    if (!r.success) {
        qWarning() << "refreshAccounts: failed:" << r.error.toString();
        return;
    }

    // The SDK marshals the JSON array into a QVariantList; rely on toList()
    // rather than canConvert<QStringList>() (which is unreliable for a
    // QVariantList under Qt6), and fall back to toStringList() for the rare
    // case where the value already arrives as a QStringList.
    QStringList list;
    const QVariantList items = r.value.toList();
    if (!items.isEmpty()) {
        for (const QVariant& item : items) {
            const QString addr = item.toString();
            if (!addr.isEmpty())
                list << addr;
        }
    } else {
        list = r.value.toStringList();
    }

    qDebug() << "refreshAccounts: loaded" << list.size() << "addresses";

    // Node truth about which keys are ours, which is what a claim in a block is
    // matched against. It also covers manual claims to any tracked key, not just
    // the configured auto-claim target.
    m_knownAddresses.clear();
    for (const QString& address : list)
        m_knownAddresses.insert(normalizeHex(address));

    // windows.17: a pending account the node now reports is active; the rest
    // are listed after the node's own keys, flagged pending.
    loadPendingAccounts();
    bool pendingChanged = false;
    QSet<QString> pendingKeys;
    QStringList shown = list;
    for (auto it = m_pendingAccounts.begin(); it != m_pendingAccounts.end();) {
        if (m_knownAddresses.contains(it.key())) {
            m_pendingIncoming.remove(it.key());
            it = m_pendingAccounts.erase(it);
            pendingChanged = true;
            continue;
        }
        pendingKeys.insert(it.key());
        shown << it.key();
        ++it;
    }
    if (pendingChanged)
        savePendingAccounts();

    m_accountsModel->setAddresses(shown);
    m_accountsModel->setPending(pendingKeys);
    for (const QString& pk : pendingKeys)
        m_accountsModel->setBalanceForAddress(
            pk, QString::number(m_pendingIncoming.value(pk).lepta));
    publishAccountRows();

    m_balancesSampled.restart();
    QPointer<BlockchainBackend> self(this);
    QTimer::singleShot(0, this, [self, list]() {
        if (self)
            self->fetchBalancesForAccounts(list);
    });
}

// Balances were fetched exactly once, right after refreshAccounts, so
// walletFunded described the wallet as it stood seconds after the node came up
// and never moved again — a node that mined its first tokens an hour later still
// showed "Fund your wallet".
//
// Driven by events that mean tokens actually arrived rather than by a timer:
// wallet_get_balance is a synchronous remote call and there is one per key, so a
// steady poll would put six blocking calls on the status path of a node that may
// already be too busy to answer. Throttled because a single auto-claim drain
// settles many claims in a row, and deferred because the caller is usually the
// block stream, which should not wait on this.
void BlockchainBackend::refreshBalancesIfStale()
{
    if (!m_blockchainClient || status() != Running)
        return;
    if (m_balancesSampled.isValid() && m_balancesSampled.elapsed() < kBalanceRefreshMinMs)
        return;
    m_balancesSampled.restart();

    QStringList addresses;
    const int count = m_accountsModel->rowCount();
    addresses.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QModelIndex idx = m_accountsModel->index(i, 0);
        const QString address = m_accountsModel->data(idx, AccountsModel::AddressRole).toString();
        if (!address.isEmpty() && !m_accountsModel->data(idx, AccountsModel::PendingRole).toBool())
            addresses << address;
    }
    if (addresses.isEmpty())
        return;

    QPointer<BlockchainBackend> self(this);
    QTimer::singleShot(0, this, [self, addresses]() {
        if (self)
            self->fetchBalancesForAccounts(addresses);
    });
}

void BlockchainBackend::fetchBalancesForAccounts(const QStringList& list)
{
    if (!m_blockchainClient) return;
    for (const QString& address : list) {
        if (address.isEmpty()) continue;
        getBalance(address);
    }
}

// The node answers NotFound "Unknown wallet address." for a key of its own with
// no notes at its tip (it drops the entry when the last note is spent), and the
// module forwards only the text. Online, that is an empty account; before, the
// key's funds may be in blocks the node has not applied yet.
static bool isEmptyAccountAnswer(const LogosResult& r)
{
    return !r.success && r.error.toString().contains(QStringLiteral("Unknown wallet address"));
}

QVariantMap BlockchainBackend::getBalance(QString addressHex)
{
    LogosResult lr = m_blockchainClient
        ? result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
              BLOCKCHAIN_MODULE_NAME, "wallet_get_balance", addressHex))
        : result::err(QStringLiteral("Module not initialized."));
    if (m_chainOnline && isEmptyAccountAnswer(lr))
        lr = LogosResult{true, QStringLiteral("0"), QVariant()};

    // Only a successful read writes. A failed one says nothing about the
    // balance, and blanking the cached figure would make a busy module look like
    // an empty wallet — which is exactly what it did once this started being
    // re-read periodically: the lifecycle lane reached Aged and then fell back
    // to "Fund your wallet" on the first refresh the node was too busy to
    // answer. Same rule the claimable poll follows: keep the last good reading
    // behind the failure.
    if (lr.success) {
        m_accountsModel->setBalanceForAddress(addressHex, lr.value.toString());
        publishAccountBalances();
    }
    setWalletFunded(m_accountsModel->hasFunds());
    setWalletTotal(m_accountsModel->trackedTotal());
    return result::toVariantMap(lr);
}

QVariantMap BlockchainBackend::transferFunds(
    QString fromKeyHex, QString toKeyHex, QString amountStr)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    // amountStr is canonical tokens from the view; the module takes lepta.
    QString amountLepta;
    QString amountError;
    if (!leptaFromToken(amountStr, &amountLepta, &amountError))
        return result::toVariantMap(result::err(amountError));

    QStringList senders{fromKeyHex};
    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, "wallet_transfer_funds",
        fromKeyHex, senders, toKeyHex, amountLepta, QString())));
}

QVariantMap BlockchainBackend::generateConfig(
    QString outputPath, QStringList initialPeers, int netPort, int blendPort,
    QString httpAddr, QString externalAddress, bool noPublicIpCheck,
    int deploymentMode, QString deploymentConfigPath, bool newNode)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    QVariantMap normalized;

    // The output path drives persistence routing through the module's single
    // switch (use_persistence_paths), which routes output + state + storage +
    // logs under the host-provisioned per-instance dir:
    //   - empty    → omit "output"; module writes "<persistence>/user_config.yaml".
    //   - relative → pass it through; module resolves it under <persistence>.
    //   - absolute → write exactly there; no persistence routing.
    const QString rawOut = outputPath.trimmed();
    const QString localOut = rawOut.isEmpty() ? QString() : toLocalPath(rawOut);
    const QString chosenOut = !localOut.isEmpty() ? localOut : rawOut;
    const bool absoluteOut = !chosenOut.isEmpty() && QDir::isAbsolutePath(chosenOut);
    if (!rawOut.isEmpty())
        normalized.insert("output", absoluteOut ? chosenOut : rawOut);
    if (!absoluteOut)
        normalized.insert("use_persistence_paths", true);

    if (!initialPeers.isEmpty()) {
        QVariantList peersList;
        for (const QString& p : initialPeers) {
            if (!p.trimmed().isEmpty())
                peersList.append(p.trimmed());
        }
        if (!peersList.isEmpty())
            normalized.insert("initial_peers", peersList);
    }
    if (netPort > 0)
        normalized.insert("net_port", netPort);
    if (blendPort > 0)
        normalized.insert("blend_port", blendPort);
    if (!httpAddr.trimmed().isEmpty())
        normalized.insert("http_addr", httpAddr.trimmed());
    if (!externalAddress.trimmed().isEmpty())
        normalized.insert("external_address", externalAddress.trimmed());
    if (noPublicIpCheck)
        normalized.insert("no_public_ip_check", true);
    // A node folder makes this node self-contained: config, keystore, state,
    // database and logs all inside one directory, so a second node shares
    // nothing with the first and the first needs no clearing up.
    const QString folder = newNode ? nextNodeFolder() : QString();
    if (!folder.isEmpty()) {
        if (!QDir().mkpath(folder)) {
            return result::toVariantMap(
                result::err(tr("Could not create the folder for the new node at %1.")
                                .arg(folder)));
        }
        qWarning().noquote() << "generateConfig: new node at" << folder;
        const QDir dir(folder);
        normalized.insert("output", dir.filePath(QStringLiteral("user_config.yaml")));
        normalized.insert("state_path", dir.filePath(QStringLiteral("state")));
        normalized.insert("storage_path", dir.filePath(QStringLiteral("db")));
        normalized.insert("logs_path", dir.filePath(QStringLiteral("logs")));
        normalized.remove(QStringLiteral("use_persistence_paths"));
    }

    const QJsonDocument doc = QJsonDocument::fromVariant(normalized);
    const QString jsonToSend =
        QString::fromUtf8(doc.toJson(QJsonDocument::Compact));

    // PoW is deliberately not set up here. The wizard's PoW step owns that
    // section and writes it with one powConfigure call, so nothing arms
    // auto-claim behind a user who has not reached — or has abandoned — that
    // step. The result value is the absolute path the module wrote to, which is
    // what that step edits.
    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, "generate_user_config", jsonToSend)));
}

// Where the next node goes. generate_user_config refuses when a config already
// exists and reuses a keystore it finds beside its output, so a new folder is
// the only way to a node with a config and keys of its own. Nothing is deleted
// and the current node keeps running from where it is.
QString BlockchainBackend::nextNodeFolder() const
{
    static const QRegularExpression numbered(QStringLiteral("^node-\\d+$"));

    QString root = nodeFolder();
    if (root.isEmpty()) {
        const QString cfg = toLocalPath(userConfig().trimmed());
        if (cfg.isEmpty())
            return {};
        root = QFileInfo(cfg).absolutePath();
    }
    if (numbered.match(QFileInfo(root).fileName()).hasMatch())
        root = QFileInfo(root).absolutePath();
    if (root.isEmpty())
        return {};

    const QDir dir(root);
    for (int n = 2; n < 1000; ++n) {
        const QString candidate = dir.filePath(QStringLiteral("node-%1").arg(n));
        if (!QFileInfo::exists(candidate))
            return QDir::toNativeSeparators(candidate);
    }
    return {};
}

QVariantMap BlockchainBackend::getNotes(QString walletAddressHex, QString optionalTipHex)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    const LogosResult r = result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, "wallet_get_notes",
        walletAddressHex, optionalTipHex));
    if (m_chainOnline && isEmptyAccountAnswer(r)) {
        const QJsonObject none{{QStringLiteral("tip"), optionalTipHex},
                               {QStringLiteral("notes"), QJsonArray()}};
        return result::toVariantMap(LogosResult{
            true, QString::fromUtf8(QJsonDocument(none).toJson(QJsonDocument::Compact)),
            QVariant()});
    }
    return result::toVariantMap(r);
}

QVariantMap BlockchainBackend::channelDepositWithNotes(
    QString channelIdHex, QStringList inputNoteIdHexes, QString metadataBase58,
    QString changePublicKeyHex, QStringList fundingPublicKeyHexes,
    QString maxTxFee, QString optionalTipHex)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));

    // The metadata arrives base58-encoded; the module expects metadata_hex, so
    // decode to bytes and hex-encode. Empty stays empty (metadata is optional).
    QString metadataHex;
    if (!metadataBase58.trimmed().isEmpty()) {
        bool ok = false;
        const QByteArray bytes = decodeBase58(metadataBase58, &ok);
        if (!ok)
            return result::toVariantMap(result::err(QStringLiteral("Invalid base58 metadata.")));
        metadataHex = QString::fromLatin1(bytes.toHex());
    }

    // maxTxFee is canonical tokens from the view; the module takes lepta.
    QString feeLepta;
    QString feeError;
    if (!leptaFromToken(maxTxFee, &feeLepta, &feeError))
        return result::toVariantMap(result::err(feeError));

    // 7 positional args exceed the variadic invokeRemoteMethod overloads
    // (max 5), so pass them through the QVariantList form.
    QVariantList args;
    args << channelIdHex << inputNoteIdHexes << metadataHex << changePublicKeyHex
         << fundingPublicKeyHexes << feeLepta << optionalTipHex;

    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("channel_deposit_with_notes"),
        args)));
}

QVariantMap BlockchainBackend::invokeJsonMethod(const QString& method, const QVariantList& args)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));
    return result::toVariantMap(result::toLogosResult(m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, method, args)));
}

QVariantMap BlockchainBackend::channelInscribe(QString requestJson)
{
    return invokeJsonMethod(QStringLiteral("channel_inscribe"), QVariantList{requestJson});
}

QVariantMap BlockchainBackend::channelWithdraw(QString requestJson)
{
    return invokeJsonMethod(QStringLiteral("channel_withdraw"), QVariantList{requestJson});
}

QVariantMap BlockchainBackend::channelKeygen(QString keyPath)
{
    return invokeJsonMethod(QStringLiteral("channel_keygen"), QVariantList{keyPath});
}

QVariantMap BlockchainBackend::channelKeyIdent(QString keyPath)
{
    return invokeJsonMethod(QStringLiteral("channel_key_ident"), QVariantList{keyPath});
}

QVariantMap BlockchainBackend::getGasPrices()
{
    return invokeJsonMethod(QStringLiteral("get_gas_prices"), QVariantList{});
}

QVariantMap BlockchainBackend::sdpGetDeclarations()
{
    return invokeJsonMethod(QStringLiteral("sdp_get_declarations"), QVariantList{});
}

QVariantMap BlockchainBackend::sdpGetSnapshot()
{
    return invokeJsonMethod(QStringLiteral("sdp_get_snapshot"), QVariantList{});
}

QVariantMap BlockchainBackend::sdpGetFinalizedDeclarations(QString serviceType)
{
    return invokeJsonMethod(QStringLiteral("sdp_get_finalized_declarations"), QVariantList{serviceType});
}

QVariantMap BlockchainBackend::sdpPostDeclaration(QString requestJson)
{
    return invokeJsonMethod(QStringLiteral("sdp_post_declaration"), QVariantList{requestJson});
}

QVariantMap BlockchainBackend::sdpPostActivity(QString requestJson)
{
    return invokeJsonMethod(QStringLiteral("sdp_post_activity"), QVariantList{requestJson});
}

QVariantMap BlockchainBackend::sdpPostWithdrawal(QString requestJson)
{
    return invokeJsonMethod(QStringLiteral("sdp_post_withdrawal"), QVariantList{requestJson});
}


void BlockchainBackend::clearBlocks()
{
    m_blockModel->clear();
}

void BlockchainBackend::copyToClipboard(QString text)
{
    // The backend runs in a non-GUI ViewModuleHost subprocess, where there is
    // no QGuiApplication and accessing the clipboard segfaults. Clipboard is
    // handled QML-side (see BlockchainView.copyText); guard here so any stray
    // call is a no-op rather than a crash.
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        qWarning() << "copyToClipboard: no GUI application; ignoring";
        return;
    }
    if (QClipboard* clipboard = QGuiApplication::clipboard())
        clipboard->setText(text);
}

// ============================================================================
// windows.13: live mining threads, file inspection, safe database reset, and a
// built-in LEZ public account.
// ============================================================================

#include "LezKeys.h"
#include <QRandomGenerator>
#include <cstring>
#include <QSaveFile>

QString BlockchainBackend::configDir() const
{
    const QString cfg = userConfig().trimmed();
    if (cfg.isEmpty())
        return {};
    const QString local = toLocalPath(cfg);
    return QFileInfo(local.isEmpty() ? cfg : local).absolutePath();
}

QVariantMap BlockchainBackend::powSetMaxThreads(QString maxThreads)
{
    if (!m_blockchainClient)
        return result::toVariantMap(result::err(QStringLiteral("Module not initialized.")));
    if (status() != Running)
        return result::toVariantMap(result::err(QStringLiteral("The node is not running.")));
    return invokeJsonMethod(QStringLiteral("pow_set_max_threads"), QVariantList{maxThreads.trimmed()});
}

QVariantMap BlockchainBackend::inspectFile(QString path)
{
    const QString local = toLocalPath(path.trimmed());
    const QFileInfo fi(local.isEmpty() ? path.trimmed() : local);
    if (!fi.exists() || !fi.isFile())
        return result::toVariantMap(result::err(QStringLiteral("File not found.")));
    QFile f(fi.absoluteFilePath());
    if (!f.open(QIODevice::ReadOnly))
        return result::toVariantMap(result::err(QStringLiteral("Cannot read the file.")));
    const QByteArray head = f.read(16);
    QString kind = QStringLiteral("other");
    if (head.startsWith("\x89PNG\r\n\x1a\n"))
        kind = QStringLiteral("png");
    else if (head.startsWith("\xff\xd8\xff"))
        kind = QStringLiteral("jpeg");
    else if (head.startsWith("GIF87a") || head.startsWith("GIF89a"))
        kind = QStringLiteral("gif");
    else if (head.size() >= 12 && head.startsWith("RIFF") && head.mid(8, 4) == "WEBP")
        kind = QStringLiteral("webp");
    else if (head.startsWith("BM"))
        kind = QStringLiteral("bmp");
    QVariantMap out;
    out.insert(QStringLiteral("size"), fi.size());
    out.insert(QStringLiteral("kind"), kind);
    // A preview the QML sandbox can load: a copy inside the plugin folder
    // (file:// elsewhere and data: URLs are both blocked by Basecamp).
    if (kind != QLatin1String("other") && fi.size() > 0 && fi.size() <= 2 * 1024 * 1024) {
        f.seek(0);
        const QByteArray bytes = f.readAll();
        {
            QBuffer buf;
            buf.setData(bytes);
            buf.open(QIODevice::ReadOnly);
            const QSize dim = QImageReader(&buf).size();   // header only
            if (dim.isValid()) {
                out.insert(QStringLiteral("width"), dim.width());
                out.insert(QStringLiteral("height"), dim.height());
            }
        }
        const QString url = cacheImageBytes(bytes, kind);
        if (!url.isEmpty())
            out.insert(QStringLiteral("previewUrl"), url);
    }
    out.insert(QStringLiteral("path"), QDir::toNativeSeparators(fi.absoluteFilePath()));
    return result::toVariantMap(LogosResult{true, out, QVariant()});
}

static QString imageKindOf(const QByteArray& head)
{
    if (head.startsWith("\x89PNG\r\n\x1a\n")) return QStringLiteral("png");
    if (head.startsWith("\xff\xd8\xff")) return QStringLiteral("jpeg");
    if (head.startsWith("GIF87a") || head.startsWith("GIF89a")) return QStringLiteral("gif");
    if (head.size() >= 12 && head.startsWith("RIFF") && head.mid(8, 4) == "WEBP") return QStringLiteral("webp");
    if (head.startsWith("BM")) return QStringLiteral("bmp");
    return {};
}

// Bounded: at most kMaxCachedImages files, oldest removed first. The folder is
// inside the plugin, so a reinstall clears it too.
QString BlockchainBackend::cacheImageBytes(const QByteArray& bytes, const QString& kind)
{
    constexpr int kMaxCachedImages = 48;
    if (m_modulePath.isEmpty() || bytes.isEmpty() || kind.isEmpty())
        return {};
    QDir dir(m_modulePath);
    if (!dir.mkpath(QStringLiteral("image-cache")) || !dir.cd(QStringLiteral("image-cache")))
        return {};
    const QString ext = kind == QLatin1String("jpeg") ? QStringLiteral("jpg") : kind;
    const QString name = QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex().left(32)) + QLatin1Char('.') + ext;
    const QString path = dir.filePath(name);
    if (!QFileInfo::exists(path)) {
        QFile out(path);
        if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size())
            return {};
        out.close();
        const QFileInfoList all = dir.entryInfoList(QDir::Files, QDir::Time);  // newest first
        for (int i = kMaxCachedImages; i < all.size(); ++i)
            QFile::remove(all.at(i).absoluteFilePath());
    }
    return QUrl::fromLocalFile(path).toString();
}

QVariantMap BlockchainBackend::imagePreviewFromHex(QString hex)
{
    QString h = hex.trimmed();
    if (h.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
        h = h.mid(2);
    if (h.size() % 2 != 0 || h.size() > 2 * 2 * 1024 * 1024)
        return result::toVariantMap(result::err(QStringLiteral("Not an image payload.")));
    const QByteArray bytes = QByteArray::fromHex(h.toLatin1());
    const QString kind = imageKindOf(bytes.left(16));
    if (kind.isEmpty())
        return result::toVariantMap(result::err(QStringLiteral("Not an image payload.")));
    const QString url = cacheImageBytes(bytes, kind);
    if (url.isEmpty())
        return result::toVariantMap(result::err(QStringLiteral("Could not prepare the image preview.")));
    QVariantMap out;
    out.insert(QStringLiteral("url"), url);
    out.insert(QStringLiteral("kind"), kind);
    out.insert(QStringLiteral("size"), bytes.size());
    return result::toVariantMap(LogosResult{true, out, QVariant()});
}


namespace {
QString lezAccountFileIn(const QString& dir)
{
    return dir.isEmpty() ? QString() : QDir(dir).filePath(QStringLiteral("lez_account.json"));
}
} // namespace

// Beside the keystore when there is one, else beside the config.
static QString lezBaseDir(const QString& keystorePath, const QString& configDir)
{
    if (!keystorePath.isEmpty())
        return QFileInfo(keystorePath).absolutePath();
    return configDir;
}

QString BlockchainBackend::lezAccountIdText(const std::array<uint8_t, 32>& xonly) const
{
    const lezkeys::Bytes32 id = (m_lezVersion == QLatin1String("0.3"))
                                    ? lezkeys::accountIdFromPublicKey(xonly)
                                    : lezkeys::accountIdV04(xonly);
    return QString::fromStdString(lezkeys::base58(id.data(), id.size()));
}

QVariantMap BlockchainBackend::lezAccount()
{
    const QString dir = lezBaseDir(nodeKeystorePath(), configDir());
    QVariantMap out;
    out.insert(QStringLiteral("dir"), QDir::toNativeSeparators(dir));
    out.insert(QStringLiteral("exists"), false);
    if (dir.isEmpty())
        return result::toVariantMap(LogosResult{true, out, QVariant()});
    const QString path = lezAccountFileIn(dir);
    out.insert(QStringLiteral("path"), QDir::toNativeSeparators(path));
    QFile f(path);
    if (!f.exists())
        return result::toVariantMap(LogosResult{true, out, QVariant()});
    if (!f.open(QIODevice::ReadOnly))
        return result::toVariantMap(result::err(QStringLiteral("Cannot read %1.").arg(path)));
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    const QByteArray secret = QByteArray::fromHex(o.value(QStringLiteral("private_key")).toString().toLatin1());
    if (secret.size() != 32)
        return result::toVariantMap(result::err(QStringLiteral("%1 is damaged (no valid key).").arg(path)));
    lezkeys::Bytes32 sk{};
    std::memcpy(sk.data(), secret.constData(), 32);
    if (!lezkeys::isValidSecret(sk))
        return result::toVariantMap(result::err(QStringLiteral("%1 is damaged (invalid key).").arg(path)));
    const lezkeys::Bytes32 pk = lezkeys::xOnlyPublicKey(sk);
    sk.fill(0);
    // windows.5: the id LEZ 0.4 uses (a file made by an older build stores the
    // 0.3-style id; both are accepted, the 0.4 one is shown unless the RPC runs 0.3).
    const QString accountId = lezAccountIdText(pk);
    const lezkeys::Bytes32 legacyRaw = lezkeys::accountIdFromPublicKey(pk);
    const QString legacyId = QString::fromStdString(lezkeys::base58(legacyRaw.data(), legacyRaw.size()));
    const lezkeys::Bytes32 v04Raw = lezkeys::accountIdV04(pk);
    const QString v04Id = QString::fromStdString(lezkeys::base58(v04Raw.data(), v04Raw.size()));
    const QString stored = o.value(QStringLiteral("account_id")).toString();
    if (stored != legacyId && stored != v04Id)
        return result::toVariantMap(result::err(QStringLiteral("%1 is inconsistent (account id does not match its key).").arg(path)));
    out.insert(QStringLiteral("exists"), true);
    out.insert(QStringLiteral("account_id"), accountId);
    out.insert(QStringLiteral("account_id_v03"), legacyId);
    out.insert(QStringLiteral("account_id_v04"), v04Id);
    out.insert(QStringLiteral("public_key"), QString::fromStdString(lezkeys::hex(pk.data(), pk.size())));
    out.insert(QStringLiteral("created"), o.value(QStringLiteral("created")).toString());
    out.insert(QStringLiteral("backed_up"), appSettings()->value(QStringLiteral("lezAccountBackedUp"), false).toBool());
    return result::toVariantMap(LogosResult{true, out, QVariant()});
}

// ---- windows.6: LEZ 0.4 bridge deposit index (any credited account) ----
namespace {
// Slots per get_blocks slice: ~150 blocks, a few seconds for the node, so one
// slice never holds the module for long, and the UI never waits on it.
constexpr quint64 kLezIndexChunk = 3000;
// The public testnet's LEZ 0.4 channel (04…04) got its first 35-byte deposit
// at slot 4520353 (a laptop node read 4293265–4713264 on 2026-12-03; older
// deposits on it are 32/34-byte forms). Slices on that channel stop here, with
// a margin; on any other channel, kLezIndexMaxBackSlots below the LIB.
constexpr quint64 kLezIndexFloorSlot = 4450000;
const char kLezTestnetChannel[] = "0404040404040404040404040404040404040404040404040404040404040404";
constexpr quint64 kLezIndexMaxBackSlots = 1500000; // ~17 days at one slot a second
// How long the index keeps following the LIB after the bridge last asked.
constexpr qint64 kLezIndexFollowMs = 3 * 60 * 1000;

QString lezIndexFilePath()
{
    QString dirPath = userDirStateDir();
    if (dirPath.isEmpty()) {
        QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
        if (base.isEmpty())
            base = QDir::tempPath();
        dirPath = base + QStringLiteral("/Logos/BlockchainUI");
    }
    QDir dir(dirPath);
    if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
        return {};
    return dir.filePath(QStringLiteral("lez-deposit-index.txt"));
}

QString b58Text(const lezkeys::Bytes32& b)
{
    return QString::fromStdString(lezkeys::base58(b.data(), b.size()));
}
} // namespace

quint64 BlockchainBackend::lezIndexFloor(quint64 lib) const
{
    const quint64 byAge = lib > kLezIndexMaxBackSlots ? lib - kLezIndexMaxBackSlots : 0;
    if (m_lezIndexChannel == QLatin1String(kLezTestnetChannel) && lib > kLezIndexFloorSlot)
        return std::max(kLezIndexFloorSlot, byAge);
    return byAge;
}

void BlockchainBackend::lezIndexEnsureLoaded()
{
    const QString channel = m_lezRpcChannelId.toLower();
    if (channel.size() != 64)
        return;
    if (m_lezIndexLoaded && m_lezIndexChannel == channel)
        return;
    m_lezIndex.clear();
    m_lezIndexChannel = channel;
    m_lezIndexLoaded = true;
    m_lezIndexError.clear();
    QFile f(lezIndexFilePath());
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return;
    const QByteArray all = f.readAll();
    f.close();
    const int nl = all.indexOf('\n');
    if (nl < 0 || all.left(nl).trimmed() != QByteArray("channel ") + channel.toLatin1())
        return; // another network: start over
    if (!m_lezIndex.deserialize(all.mid(nl + 1).toStdString()))
        m_lezIndex.clear();
}

void BlockchainBackend::lezIndexSave()
{
    if (m_lezIndexChannel.size() != 64)
        return;
    const QString path = lezIndexFilePath();
    if (path.isEmpty())
        return;
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
        return;
    f.write(QByteArray("channel ") + m_lezIndexChannel.toLatin1() + '\n');
    f.write(QByteArray::fromStdString(m_lezIndex.serialize()));
    f.commit();
}

void BlockchainBackend::lezIndexKick()
{
    lezIndexEnsureLoaded();
    m_lezIndexWantedUntilMs = QDateTime::currentMSecsSinceEpoch() + kLezIndexFollowMs;
    if (m_lezIndexBusy)
        return;
    QPointer<BlockchainBackend> self(this);
    QTimer::singleShot(0, this, [self]() { if (self) self->lezIndexStep(); });
}

// One slice of final blocks, asynchronously; the reply schedules the next.
void BlockchainBackend::lezIndexStep()
{
    if (m_lezIndexBusy || !m_blockchainClient || status() != Running || m_lezIndexChannel.size() != 64)
        return;
    QPointer<BlockchainBackend> self(this);
    const quint64 lib = std::max(m_libSlot, m_lezIndexLib);
    if (lib == 0) {
        m_lezIndexBusy = true;
        m_blockchainClient->invokeRemoteMethodAsync(
            BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_cryptarchia_info"), QVariantList{},
            [self](QVariant reply) {
                if (!self)
                    return;
                self->m_lezIndexBusy = false;
                const LogosResult info = result::toLogosResult(reply);
                if (!info.success)
                    return;
                QJsonObject o = QJsonDocument::fromJson(info.value.toString().toUtf8()).object();
                if (o.contains(QStringLiteral("cryptarchia_info")))
                    o = o.value(QStringLiteral("cryptarchia_info")).toObject();
                const quint64 l = jsonUint(o.value(QStringLiteral("lib_slot")));
                if (l == 0)
                    return;
                self->m_lezIndexLib = l;
                QTimer::singleShot(0, self.data(), [self]() { if (self) self->lezIndexStep(); });
            },
            Timeout(10000));
        return;
    }
    // A restarted network: the LIB is far behind what was read.
    if (m_lezIndex.hasRange() && m_lezIndex.to() > lib + 100000) {
        m_lezIndex.clear();
        lezIndexSave();
    }
    const bool forward = QDateTime::currentMSecsSinceEpoch() < m_lezIndexWantedUntilMs;
    uint64_t from = 0, to = 0;
    if (!m_lezIndex.nextRange(lib, lezIndexFloor(lib), kLezIndexChunk, forward, &from, &to))
        return;
    m_lezIndexBusy = true;
    const QString channel = m_lezIndexChannel;
    m_blockchainClient->invokeRemoteMethodAsync(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("get_blocks"),
        QVariantList{ QVariant::fromValue<qulonglong>(from), QVariant::fromValue<qulonglong>(to) },
        [self, from, to, channel](QVariant reply) {
            if (!self)
                return;
            self->m_lezIndexBusy = false;
            if (channel != self->m_lezIndexChannel)
                return; // the network changed while this was in flight
            const auto retryLater = [self](const QString& why) {
                self->m_lezIndexError = why;
                QTimer::singleShot(20000, self.data(), [self]() { if (self) self->lezIndexStep(); });
            };
            const LogosResult r = result::toLogosResult(reply);
            if (!r.success) {
                retryLater(QStringLiteral("Could not read blocks from the node: %1").arg(r.error.toString()));
                return;
            }
            const QJsonDocument doc = QJsonDocument::fromJson(r.value.toString().toUtf8());
            if (!doc.isArray()) {
                retryLater(QStringLiteral("The node answered blocks in an unexpected shape."));
                return;
            }
            for (const QJsonValue& bv : doc.array()) {
                const QJsonObject block = bv.toObject();
                const quint64 slot = jsonUint(block.value(QStringLiteral("header")).toObject().value(QStringLiteral("slot")));
                const QJsonArray txs = block.value(QStringLiteral("transactions")).toArray();
                for (const QJsonValue& tv : txs) {
                    const QJsonArray ops = tv.toObject().value(QStringLiteral("mantle_tx")).toObject()
                                               .value(QStringLiteral("ops")).toArray();
                    for (const QJsonValue& ov : ops) {
                        const QJsonObject op = ov.toObject();
                        if (op.value(QStringLiteral("opcode")).toInt(-1) != 18)
                            continue;
                        const QJsonObject payload = op.value(QStringLiteral("payload")).toObject();
                        if (payload.value(QStringLiteral("channel_id")).toString().toLower() != channel)
                            continue;
                        const QJsonArray md = payload.value(QStringLiteral("metadata")).toArray();
                        if (md.size() > 4096)
                            continue;
                        std::vector<uint8_t> bytes;
                        bytes.reserve(md.size());
                        bool okBytes = true;
                        for (const QJsonValue& x : md) {
                            const int v = x.toInt(-1);
                            if (v < 0 || v > 255) { okBytes = false; break; }
                            bytes.push_back(static_cast<uint8_t>(v));
                        }
                        if (okBytes)
                            self->m_lezIndex.addDeposit(slot ? slot : to, bytes.data(), bytes.size());
                    }
                }
            }
            self->m_lezIndex.markScanned(from, to);
            self->m_lezIndexError.clear();
            self->lezIndexSave();
            QTimer::singleShot(150, self.data(), [self]() { if (self) self->lezIndexStep(); });
        },
        Timeout(120000));
}

QString BlockchainBackend::lezIndexProgressText() const
{
    if (!m_lezIndex.hasRange())
        return QStringLiteral("no blocks read yet");
    const quint64 lib = std::max(m_libSlot, m_lezIndexLib);
    const quint64 floor = lezIndexFloor(lib ? lib : m_lezIndex.to());
    const quint64 total = (m_lezIndex.to() > floor) ? m_lezIndex.to() - floor + 1 : 1;
    const quint64 done = m_lezIndex.to() - std::max<quint64>(m_lezIndex.from(), floor) + 1;
    const int pct = int(std::min<quint64>(100, done * 100 / total));
    return QStringLiteral("L1 slots %1–%2 read (%3%), %4 bridged accounts known")
        .arg(m_lezIndex.from()).arg(m_lezIndex.to()).arg(pct).arg(m_lezIndex.size());
}

void BlockchainBackend::lezAccountExistsAsync(const QString& accountBase58,
                                              const std::shared_ptr<LezCancelToken>& cancel,
                                              std::function<void(int exists, const QString& error)> callback)
{
    QPointer<BlockchainBackend> self(this);
    lezRpcAsync(QStringLiteral("getAccount"), QJsonArray{ accountBase58 }, cancel,
                [self, cb = std::move(callback)](bool ok, const QJsonObject& o,
                                                 const QByteArray&, const QString& err) {
                    if (!self || !cb)
                        return;
                    if (!ok) {
                        cb(-1, err);
                        return;
                    }
                    if (o.contains(QStringLiteral("error"))) {
                        cb(-1, QStringLiteral("LEZ RPC: ")
                               + QString::fromUtf8(QJsonDocument(o.value(QStringLiteral("error")).toObject())
                                                       .toJson(QJsonDocument::Compact)));
                        return;
                    }
                    const QJsonValue v = o.value(QStringLiteral("result"));
                    if (v.isNull() || v.isUndefined()) {
                        cb(0, QString());
                        return;
                    }
                    cb(v.isObject() ? 1 : -1, QString());
                });
}

// windows.5: is the 35-byte LEZ 0.4 deposit format (01 00 00 || key commitment)
// the one the live LEZ credits? Takes up to 6 newest recipients of deposits in
// that form on the LEZ channel and probes getAccountBalance concurrently,
// aborting remaining replies as soon as any recipient holds a non-zero balance.
// Coalesces duplicate in-flight probes so concurrent callers share one batch.
void BlockchainBackend::lezDepositFormatStateAsync(std::function<void(int state, const QString& why)> callback)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_lezFormatOkUntilMs > now) {
        if (callback) callback(1, QString());
        return;
    }
    if (m_lezFormatBadUntilMs > now) {
        if (callback) callback(0, m_lezFormatWhy);
        return;
    }
    const auto bad = [this](const QString& reason) {
        m_lezFormatWhy = reason;
        m_lezFormatBadUntilMs = QDateTime::currentMSecsSinceEpoch() + 60 * 1000;
        return reason;
    };
    if (!m_blockchainClient) {
        const QString reason = bad(QStringLiteral("The node module is not connected."));
        if (callback) callback(0, reason);
        return;
    }
    if (m_lezRpcChannelId.size() != 64) {
        const QString reason = bad(QStringLiteral("The LEZ channel is not known yet."));
        if (callback) callback(0, reason);
        return;
    }
    lezIndexKick();
    const std::vector<lezkeys::DepositIndex::Entry> recent = m_lezIndex.newest(6);
    if (recent.empty()) {
        const quint64 read = m_lezIndex.hasRange() ? m_lezIndex.to() - m_lezIndex.from() + 1 : 0;
        if (status() != Running) {
            if (callback)
                callback(0, QStringLiteral("Start the node: the deposit format is checked against recent deposits it reads from the chain."));
            return;
        }
        if (read < 24000 && !m_lezIndex.backComplete(lezIndexFloor(std::max(m_libSlot, m_lezIndexLib)))) {
            if (callback)
                callback(-1, QStringLiteral("Reading recent bridge deposits from the chain to confirm the deposit format (%1)…")
                                 .arg(lezIndexProgressText()));
            return;
        }
        const QString reason = bad(QStringLiteral("No 35-byte deposits found on the LEZ channel in L1 slots %1–%2 (%3 in other forms).")
                                       .arg(m_lezIndex.from()).arg(m_lezIndex.to()).arg(m_lezIndex.otherForms()));
        if (callback) callback(0, reason);
        return;
    }

    const QString url = lezRpcUrl();
    const QString channel = m_lezRpcChannelId;
    if (m_lezFormatBatch && !m_lezFormatBatch->done
        && m_lezFormatBatch->url == url && m_lezFormatBatch->channel == channel) {
        if (callback)
            m_lezFormatBatch->waiters.append(std::move(callback));
        return;
    }

    auto batch = std::make_shared<LezFormatBatch>();
    batch->url = url;
    batch->channel = channel;
    batch->total = int(recent.size());
    batch->remaining = int(recent.size());
    if (callback)
        batch->waiters.append(std::move(callback));
    m_lezFormatBatch = batch;

    QPointer<BlockchainBackend> self(this);
    const auto finishBatch = [self, batch](int state, const QString& why) {
        if (!self || batch->done)
            return;
        batch->done = true;
        if (self->m_lezFormatBatch == batch)
            self->m_lezFormatBatch.reset();
        batch->cancel->cancel();
        const auto waiters = std::move(batch->waiters);
        for (const auto& w : waiters)
            if (w) w(state, why);
    };

    for (const auto& e : recent) {
        const QString account = b58Text(e.accountId);
        lezRpcAsync(QStringLiteral("getAccountBalance"), QJsonArray{ account }, batch->cancel,
                    [self, batch, finishBatch](bool ok, const QJsonObject& o,
                                               const QByteArray& raw, const QString& err) {
                        if (!self || batch->done)
                            return;
                        if (!ok) {
                            if (batch->firstError.isEmpty())
                                batch->firstError = err;
                        } else {
                            const QVariantMap bal = parseLezAccountBalanceReply(o, raw);
                            if (!bal.value(QStringLiteral("success")).toBool()) {
                                if (batch->firstError.isEmpty())
                                    batch->firstError = bal.value(QStringLiteral("error")).toString();
                            } else {
                                const QString v = bal.value(QStringLiteral("value")).toString().trimmed();
                                static const QRegularExpression digitsOnly(QStringLiteral("^[0-9]+$"));
                                static const QRegularExpression nonZeroDigit(QStringLiteral("[1-9]"));
                                if (!v.isEmpty() && digitsOnly.match(v).hasMatch()
                                    && nonZeroDigit.match(v).hasMatch()) {
                                    self->m_lezFormatOkUntilMs = QDateTime::currentMSecsSinceEpoch() + 30 * 60 * 1000;
                                    finishBatch(1, QString());
                                    return;
                                }
                            }
                        }
                        if (--batch->remaining <= 0) {
                            const QString reason = !batch->firstError.isEmpty()
                                ? QStringLiteral("The LEZ RPC could not be read: %1").arg(batch->firstError)
                                : QStringLiteral("%1 deposits use the 35-byte form but none of their %2 newest recipients is credited on LEZ yet.")
                                      .arg(self->m_lezIndex.v04Deposits()).arg(batch->total);
                            self->m_lezFormatWhy = reason;
                            self->m_lezFormatBadUntilMs = QDateTime::currentMSecsSinceEpoch() + 60 * 1000;
                            finishBatch(0, reason);
                        }
                    },
                    url);
    }
}

// windows.15 / windows.6. The recipient may be
//   - a LEZ public key (64 hex): metadata from its commitment; the account id
//     it derives is answered so the sender can compare it with the address
//     they were given;
//   - this node's own LEZ account id: mapped to its stored key;
//   - (0.4) anyone else's account id (base58, 32 bytes): the commitment is
//     taken from an earlier 0.4 bridge deposit to that exact account found on
//     L1, verified to derive the very same id. Without one, the answer says
//     whether the account exists on LEZ and asks for its public key.
// The 0.3 bare-id form is only ever built when the RPC itself runs 0.3.
// An answer { pending: true, message } means "still reading the chain, ask again".
void BlockchainBackend::lezDepositRecipientAsync(QString requestId, QString recipient)
{
    if (m_lezDepositCancel) {
        const QString prevId = m_lezDepositReqId;
        m_lezDepositCancel->cancel();
        m_lezDepositCancel.reset();
        m_lezDepositReqId.clear();
        if (!prevId.isEmpty())
            emit lezRequestFinished(prevId, result::toVariantMap(result::err(QStringLiteral("Cancelled."))));
    }
    auto cancel = std::make_shared<LezCancelToken>();
    m_lezDepositReqId = requestId;
    m_lezDepositCancel = cancel;

    QPointer<BlockchainBackend> self(this);
    const auto finish = [self, requestId, cancel](const QVariantMap& res) {
        if (!self || cancel->cancelled || self->m_lezDepositReqId != requestId)
            return;
        self->m_lezDepositCancel.reset();
        self->m_lezDepositReqId.clear();
        emit self->lezRequestFinished(requestId, res);
    };

    lezNetworkFetch([self, requestId, recipient, cancel, finish](const QVariantMap& net) {
        if (!self || cancel->cancelled || self->m_lezDepositReqId != requestId)
            return;
        if (!net.value(QStringLiteral("success")).toBool()) {
            finish(result::toVariantMap(result::err(QStringLiteral(
                "Cannot tell which LEZ version the RPC runs, so no deposit is built (the metadata differs between 0.3 and 0.4): ")
                + net.value(QStringLiteral("error")).toString())));
            return;
        }
        const QVariantMap netv = net.value(QStringLiteral("value")).toMap();
        const bool v04 = netv.value(QStringLiteral("lez_version")).toString() == QLatin1String("0.4");
        QString text = recipient.trimmed();
        QByteArray idBytes; // 0.3 accepts a bare account id
        static const QRegularExpression hex64(QStringLiteral("^(0x)?[0-9a-fA-F]{64}$"));
        static const QRegularExpression b58(QStringLiteral("^[1-9A-HJ-NP-Za-km-z]{32,44}$"));
        QVariantMap out;
        out.insert(QStringLiteral("lez_version"), netv.value(QStringLiteral("lez_version")));
        out.insert(QStringLiteral("rpc_url"), netv.value(QStringLiteral("rpc_url")));
        out.insert(QStringLiteral("rpc_channel_id"), netv.value(QStringLiteral("rpc_channel_id")));
        const auto makePending = [out](const QString& message) {
            QVariantMap p = out;
            p.insert(QStringLiteral("pending"), true);
            p.insert(QStringLiteral("message"), message);
            return result::toVariantMap(LogosResult{true, p, QVariant()});
        };
        const auto makeFormatPaused = [](const QString& why) {
            return result::toVariantMap(result::err(QStringLiteral(
                "Deposits to LEZ 0.4 are paused: the deposit format could not be confirmed against recent deposits on the chain, "
                "so nothing is built (a wrong format would lock the tokens in the channel). %1").arg(why)));
        };

        QByteArray pkBytes;
        QString source = QStringLiteral("public_key");
        if (hex64.match(text).hasMatch()) {
            if (text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
                text = text.mid(2);
            pkBytes = QByteArray::fromHex(text.toLatin1());
        } else if (b58.match(text).hasMatch()) {
            const QVariantMap own = self->lezAccount();
            const QVariantMap v = own.value(QStringLiteral("value")).toMap();
            bool ok = false;
            const QByteArray decoded = decodeBase58(text, &ok);
            if (v.value(QStringLiteral("exists")).toBool()
                && (v.value(QStringLiteral("account_id")).toString() == text
                    || v.value(QStringLiteral("account_id_v03")).toString() == text
                    || v.value(QStringLiteral("account_id_v04")).toString() == text)) {
                pkBytes = QByteArray::fromHex(v.value(QStringLiteral("public_key")).toString().toLatin1());
                source = QStringLiteral("own_account");
            } else if (!ok || decoded.size() != 32) {
                finish(result::toVariantMap(result::err(QStringLiteral(
                    "That is not a LEZ account id: an account id is 32 bytes in base58 (about 44 characters), this one decodes to %1 bytes.")
                    .arg(ok ? decoded.size() : 0))));
                return;
            } else if (!v04) {
                idBytes = decoded;
            } else {
                // Someone else's 0.4 account: its key commitment from an earlier bridge deposit on L1.
                lezkeys::Bytes32 id{};
                std::memcpy(id.data(), decoded.constData(), 32);
                self->lezIndexKick();
                if (const lezkeys::DepositIndex::Entry* e = self->m_lezIndex.find(id)) {
                    std::array<uint8_t, 35> meta{};
                    if (!lezkeys::depositMetadataForAccount(id, e->commitment, &meta)
                        || b58Text(lezkeys::accountIdFromCommitment(e->commitment)) != text) {
                        finish(result::toVariantMap(result::err(QStringLiteral(
                            "The key commitment found for %1 does not derive that account id, so nothing is built.").arg(text))));
                        return;
                    }
                    const lezkeys::DepositIndex::Entry entry = *e;
                    self->lezDepositFormatStateAsync(
                        [self, requestId, cancel, finish, out, makePending, makeFormatPaused, text, entry, meta](int fmt, const QString& why) mutable {
                            if (!self || cancel->cancelled || self->m_lezDepositReqId != requestId)
                                return;
                            if (fmt < 0) {
                                finish(makePending(why));
                                return;
                            }
                            if (fmt == 0) {
                                finish(makeFormatPaused(why));
                                return;
                            }
                            out.insert(QStringLiteral("public_key"), QString());
                            out.insert(QStringLiteral("account_id"), text);
                            out.insert(QStringLiteral("key_commitment"), QString::fromStdString(lezkeys::hex(entry.commitment.data(), 32)));
                            out.insert(QStringLiteral("found_slot"), QString::number(entry.slot));
                            out.insert(QStringLiteral("found_deposits"), int(entry.deposits));
                            out.insert(QStringLiteral("source"), QStringLiteral("l1_deposit"));
                            out.insert(QStringLiteral("metadata_hex"), QString::fromStdString(lezkeys::hex(meta.data(), meta.size())));
                            out.insert(QStringLiteral("metadata_base58"), QString::fromStdString(lezkeys::base58(meta.data(), meta.size())));
                            finish(result::toVariantMap(LogosResult{true, out, QVariant()}));
                        });
                    return;
                }
                const QString askKey = QStringLiteral(
                    "Ask its owner for the public key (64 hex) from "
                    "wallet account get --keys -a Public/%1 and paste that instead.").arg(text);
                self->lezAccountExistsAsync(
                    text, cancel,
                    [self, requestId, cancel, finish, makePending, text, askKey](int exists, const QString& rpcErr) {
                        if (!self || cancel->cancelled || self->m_lezDepositReqId != requestId)
                            return;
                        if (exists == 0) {
                            finish(result::toVariantMap(result::err(QStringLiteral(
                                "Account %1 has never been credited on LEZ: no deposit to it is on the chain, "
                                "and the account id alone cannot address a deposit. ").arg(text) + askKey)));
                            return;
                        }
                        if (exists < 0) {
                            finish(result::toVariantMap(result::err(QStringLiteral(
                                "Could not ask the LEZ RPC about account %1: %2").arg(text, rpcErr))));
                            return;
                        }
                        const quint64 lib = std::max(self->m_libSlot, self->m_lezIndexLib);
                        const bool reading = !self->m_lezIndex.backComplete(self->lezIndexFloor(lib))
                                             || (lib > self->m_lezIndex.to() + kLezIndexChunk);
                        if (reading) {
                            if (self->status() != Running || !self->m_blockchainClient) {
                                finish(result::toVariantMap(result::err(QStringLiteral(
                                    "Account %1 exists on LEZ. Start the node to search L1 bridge deposits for its key commitment, or paste its public key (64 hex).")
                                    .arg(text))));
                                return;
                            }
                            finish(makePending(QStringLiteral(
                                "Account %1 exists on LEZ. Searching L1 bridge deposits for its key commitment (%2)%3…")
                                .arg(text, self->lezIndexProgressText(),
                                     self->m_lezIndexError.isEmpty() ? QString() : QStringLiteral("; retrying: ") + self->m_lezIndexError)));
                            return;
                        }
                        finish(result::toVariantMap(result::err(QStringLiteral(
                            "Account %1 exists on LEZ, but no LEZ 0.4 bridge deposit to it was found on L1 (slots %2–%3), "
                            "so its key commitment is not known here (it may have been funded inside LEZ, not through the bridge). ")
                            .arg(text).arg(self->m_lezIndex.from()).arg(self->m_lezIndex.to()) + askKey)));
                    });
                return;
            }
        } else {
            finish(result::toVariantMap(result::err(v04
                ? QStringLiteral("Enter the recipient's LEZ account id (base58, about 44 characters) or public key (64 hex characters).")
                : QStringLiteral("Enter the recipient's LEZ account id (base58) or public key (64 hex characters)."))));
            return;
        }
        if (idBytes.size() == 32) { // the RPC runs 0.3, someone else's account id
            out.insert(QStringLiteral("public_key"), QString());
            out.insert(QStringLiteral("account_id"), text);
            out.insert(QStringLiteral("source"), QStringLiteral("account_id_v03"));
            out.insert(QStringLiteral("metadata_hex"), QString::fromLatin1(idBytes.toHex()));
            out.insert(QStringLiteral("metadata_base58"), text);
            finish(result::toVariantMap(LogosResult{true, out, QVariant()}));
            return;
        }
        if (pkBytes.size() != 32) {
            finish(result::toVariantMap(result::err(QStringLiteral("A LEZ public key is 32 bytes."))));
            return;
        }
        lezkeys::Bytes32 pk{};
        std::memcpy(pk.data(), pkBytes.constData(), 32);
        if (!lezkeys::isValidXOnly(pk)) {
            finish(result::toVariantMap(result::err(QStringLiteral(
                "That is not a valid LEZ public key (not a secp256k1 x-only key). "
                "LEZ would skip a deposit to it and the tokens would stay locked in the channel."))));
            return;
        }
        const lezkeys::Bytes32 id = v04 ? lezkeys::accountIdV04(pk) : lezkeys::accountIdFromPublicKey(pk);
        out.insert(QStringLiteral("public_key"), QString::fromStdString(lezkeys::hex(pk.data(), pk.size())));
        out.insert(QStringLiteral("account_id"), b58Text(id));
        out.insert(QStringLiteral("source"), source);
        if (v04) {
            self->lezDepositFormatStateAsync(
                [self, requestId, cancel, finish, out, makePending, makeFormatPaused, pk](int fmt, const QString& why) mutable {
                    if (!self || cancel->cancelled || self->m_lezDepositReqId != requestId)
                        return;
                    if (fmt < 0) {
                        finish(makePending(why));
                        return;
                    }
                    if (fmt == 0) {
                        finish(makeFormatPaused(why));
                        return;
                    }
                    const auto meta = lezkeys::depositMetadataV04(pk);
                    out.insert(QStringLiteral("key_commitment"), QString::fromStdString(lezkeys::hex(meta.data() + 3, 32)));
                    out.insert(QStringLiteral("metadata_hex"), QString::fromStdString(lezkeys::hex(meta.data(), meta.size())));
                    out.insert(QStringLiteral("metadata_base58"), QString::fromStdString(lezkeys::base58(meta.data(), meta.size())));
                    finish(result::toVariantMap(LogosResult{true, out, QVariant()}));
                });
            return;
        }
        out.insert(QStringLiteral("metadata_hex"), QString::fromStdString(lezkeys::hex(id.data(), id.size())));
        out.insert(QStringLiteral("metadata_base58"), QString::fromStdString(lezkeys::base58(id.data(), id.size())));
        finish(result::toVariantMap(LogosResult{true, out, QVariant()}));
    });
}

QVariantMap BlockchainBackend::lezDepositRecipient(QString /*recipient*/)
{
    return result::toVariantMap(result::err(QStringLiteral("This LEZ operation requires the async API.")));
}

QVariantMap BlockchainBackend::lezCreateAccount()
{
    const QString dir = lezBaseDir(nodeKeystorePath(), configDir());
    if (dir.isEmpty() || !QFileInfo(dir).isDir())
        return result::toVariantMap(result::err(QStringLiteral("Set up the node config first; the LEZ account is kept beside its keystore.")));
    const QString path = lezAccountFileIn(dir);
    if (QFile::exists(path))
        return lezAccount(); // never overwrite an existing account

    lezkeys::Bytes32 sk{};
    do {
        quint32 words[8];
        QRandomGenerator::system()->fillRange(words, 8);
        std::memcpy(sk.data(), words, 32);
        std::memset(words, 0, sizeof words);
    } while (!lezkeys::isValidSecret(sk));
    const lezkeys::Bytes32 pk = lezkeys::xOnlyPublicKey(sk);
    const QString newId = lezAccountIdText(pk);

    QJsonObject o;
    o.insert(QStringLiteral("format"), QStringLiteral("lez-public-account-v1"));
    o.insert(QStringLiteral("network"), QStringLiteral("LEZ testnet"));
    o.insert(QStringLiteral("account_id"), newId);
    o.insert(QStringLiteral("public_key"), QString::fromStdString(lezkeys::hex(pk.data(), pk.size())));
    std::string skHex = lezkeys::hex(sk.data(), sk.size());
    o.insert(QStringLiteral("private_key"), QString::fromStdString(skHex));
    std::fill(skHex.begin(), skHex.end(), '0');
    sk.fill(0);
    o.insert(QStringLiteral("created"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    o.insert(QStringLiteral("note"), QStringLiteral(
        "Secret key of a LEZ public account (LEZ 0.4). Keep it private and back it up. "
        "private_key signs this account's first transaction; later ones use keys derived from it "
        "the same way the LEZ 0.4 wallet derives them. Basecamp sends from it directly (LEZ Send). "
        "Note: wallet account import public --secret derives a different account from the same "
        "hex, so do not import it there; restore this file instead."));

    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return result::toVariantMap(result::err(QStringLiteral("Cannot write %1.").arg(path)));
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    if (!f.commit())
        return result::toVariantMap(result::err(QStringLiteral("Cannot write %1.").arg(path)));
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    // A new secret nobody has a copy of yet.
    appSettings()->setValue(QStringLiteral("lezAccountBackedUp"), false);
    return lezAccount();
}

QVariantMap BlockchainBackend::backupLezAccount(QString destinationPath)
{
    const QString dir = lezBaseDir(nodeKeystorePath(), configDir());
    const QString source = lezAccountFileIn(dir);
    if (source.isEmpty() || !QFile::exists(source))
        return result::toVariantMap(result::err(QStringLiteral("There is no LEZ account to back up yet.")));
    const LogosResult r = copyVerified(source, destinationPath,
                                       QStringLiteral("lez-account-backup"), QStringLiteral("json"));
    if (!r.success)
        return result::toVariantMap(r);
    appSettings()->setValue(QStringLiteral("lezAccountBackedUp"), true);
    return result::toVariantMap(r);
}

// ---- windows.8 (UI 0.4.0-windows.8): LEZ public send ---------------------------
// Own LEZ account (lez_account.json) -> any LEZ public account: a LEZ 0.4 native
// transfer built and signed in LezTransfer.cpp exactly as the LEZ wallet's
// `wallet auth-transfer send` does it (checked byte for byte against the lee
// crate of logos-execution-zone v0.4.1), submitted with sendTransaction.
// The secret key is read from lez_account.json only to derive the account's
// current key commitment and to sign, wiped right after, and never logged,
// returned or written anywhere.
namespace {
// The signature system program's account (lee_core signing_key::signature_program_id()):
// a public account's current key, after its first signed transaction, is its actor state there.
const char kLezSignatureProgram[] = "4bfm5whUyngutaHD2uj1kwa6PWtKK6U7URfwq3vHypry";
const char kLezNativeProgram[] = "11111111111111111111111111111111";

QString u128Text(leztx::u128 v) { return QString::fromStdString(leztx::toString(v)); }

// Little-endian bytes of a JSON actor state ([n, n, ...]).
QByteArray actorStateBytes(const QJsonObject& account, const char* program)
{
    const QJsonArray a = account.value(QStringLiteral("data")).toObject()
                             .value(QStringLiteral("actor_states")).toObject()
                             .value(QLatin1String(program)).toArray();
    QByteArray out;
    for (const QJsonValue& v : a)
        out.append(char(v.toInt() & 0xff));
    return out;
}

bool readLezSecret(const QString& path, lezkeys::Bytes32* sk)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    QByteArray all = f.readAll();
    f.close();
    QJsonObject o = QJsonDocument::fromJson(all).object();
    all.fill('\0');
    QByteArray hexKey = o.value(QStringLiteral("private_key")).toString().toLatin1();
    o = QJsonObject();
    QByteArray secret = QByteArray::fromHex(hexKey);
    hexKey.fill('\0');
    const bool ok = secret.size() == 32;
    if (ok)
        std::memcpy(sk->data(), secret.constData(), 32);
    secret.fill('\0');
    return ok && lezkeys::isValidSecret(*sk);
}

QString rpcErrorText(const QJsonObject& reply)
{
    const QJsonObject e = reply.value(QStringLiteral("error")).toObject();
    QString msg = e.value(QStringLiteral("message")).toString();
    const QJsonValue data = e.value(QStringLiteral("data"));
    if (data.isString() && !data.toString().isEmpty())
        msg += QStringLiteral(": ") + data.toString();
    else if (data.isObject())
        msg += QStringLiteral(": ") + QString::fromUtf8(QJsonDocument(data.toObject()).toJson(QJsonDocument::Compact));
    else if (data.isArray())
        msg += QStringLiteral(": ") + QString::fromUtf8(QJsonDocument(data.toArray()).toJson(QJsonDocument::Compact));
    return msg.isEmpty() ? QStringLiteral("LEZ RPC error") : msg;
}

// A u128 in a JSON reply: the digits from the raw text when a double would lose them.
QString jsonU128(const QJsonValue& v, const QByteArray& raw, const QString& key)
{
    if (v.isString())
        return v.toString();
    if (!v.isDouble())
        return {};
    const QRegularExpression re(QStringLiteral("\"%1\"\\s*:\\s*([0-9]+)").arg(QRegularExpression::escape(key)));
    const QRegularExpressionMatch m = re.match(QString::fromUtf8(raw));
    return m.hasMatch() ? m.captured(1) : QString::number(static_cast<qint64>(v.toDouble()));
}
} // namespace

struct BlockchainBackend::LezSendPlan {
    leztx::Transfer t;
    lezkeys::Bytes32 zone{};
    bool ready = false; // complete and affordable: may be signed
};

// Checks one send asynchronously and fills `out` for the view. Fans out
// getAccount(recipient), getAccount(sender), getFeeState, and (when uncached
// for the current RPC URL) getZoneId in parallel so cold-cache prepare takes at
// most 2 round trips and warm-cache prepare takes 1 round trip. Reads the
// network only; never signs.
void BlockchainBackend::lezSendPlanAsync(
    const QString& recipient, const QString& amount, const QString& key,
    const std::shared_ptr<LezCancelToken>& cancel,
    std::function<void(bool ok, const LezSendPlan& plan, QVariantMap out, const QString& error)> callback)
{
    QPointer<BlockchainBackend> self(this);
    const auto fail = [callback](QVariantMap out, const QString& why, const char* stage) {
        out.insert(QStringLiteral("stage"), QString::fromLatin1(stage));
        if (callback)
            callback(false, LezSendPlan{}, std::move(out), why);
    };

    lezNetworkFetch([self, recipient, amount, key, cancel, callback, fail](const QVariantMap& net) {
        if (!self || (cancel && cancel->cancelled)) {
            if (callback)
                callback(false, LezSendPlan{}, QVariantMap{}, QStringLiteral("Cancelled."));
            return;
        }
        QVariantMap out;
        if (!net.value(QStringLiteral("success")).toBool()) {
            fail(std::move(out), QStringLiteral("LEZ is not answering: %1").arg(net.value(QStringLiteral("error")).toString()), "network");
            return;
        }
        if (net.value(QStringLiteral("value")).toMap().value(QStringLiteral("lez_version")).toString() != QLatin1String("0.4")) {
            fail(std::move(out), QStringLiteral("This send needs LEZ 0.4; the RPC runs an older LEZ."), "network");
            return;
        }

        const QVariantMap acc = self->lezAccount().value(QStringLiteral("value")).toMap();
        if (!acc.value(QStringLiteral("exists")).toBool()) {
            fail(std::move(out), QStringLiteral("There is no LEZ account on this node yet. Create one under Accounts."), "from");
            return;
        }
        const QByteArray pkBytes = QByteArray::fromHex(acc.value(QStringLiteral("public_key")).toString().toLatin1());
        if (pkBytes.size() != 32) {
            fail(std::move(out), QStringLiteral("The LEZ account file is damaged."), "from");
            return;
        }
        lezkeys::Bytes32 pk{};
        std::memcpy(pk.data(), pkBytes.constData(), 32);
        LezSendPlan plan;
        leztx::Transfer& t = plan.t;
        t = leztx::Transfer();
        t.sender = lezkeys::accountIdV04(pk);
        const QString senderId = b58Text(t.sender);
        out.insert(QStringLiteral("sender"), senderId);

        // ---- To (local validation) ----
        const QString text = recipient.trimmed();
        if (text.startsWith(QLatin1String("Private/"), Qt::CaseInsensitive)) {
            fail(std::move(out), QStringLiteral("That is a private account. This sends to public accounts only (Public/<id>)."), "to");
            return;
        }
        if (!leztx::parseAccountId(text.toStdString(), &t.recipient)) {
            fail(std::move(out), QStringLiteral("Not a LEZ account id. Paste Public/<id> or the id alone: 32 bytes in base58, about 44 characters."), "to");
            return;
        }
        const QString recipientId = b58Text(t.recipient);
        out.insert(QStringLiteral("recipient"), recipientId);
        if (t.recipient == t.sender) {
            fail(std::move(out), QStringLiteral("That is this node's own LEZ account."), "to");
            return;
        }

        const QString trimmedAmount = amount.trimmed();
        leztx::u128 parsedAmount = 0;
        const bool needFullPlan = !trimmedAmount.isEmpty()
                                  && leztx::parseU128(trimmedAmount.toStdString(), &parsedAmount)
                                  && parsedAmount != 0;
        const QString url = self->lezRpcUrl();
        const bool haveCachedZone = (self->m_lezZoneIdUrl == url && self->m_lezZoneId.size() == 64);

        struct RpcReply {
            bool ok = false;
            QJsonObject obj;
            QByteArray raw;
            QString err;
        };
        struct BatchState {
            LezSendPlan plan;
            QVariantMap out;
            QVariantMap acc;
            QString recipientId;
            QString senderId;
            QString trimmedAmount;
            QString key;
            QString url;
            bool needFullPlan = false;
            bool haveCachedZone = false;
            QString cachedZone;
            int pending = 0;
            RpcReply recipientAcc;
            RpcReply senderAcc;
            RpcReply feeState;
            RpcReply zoneId;
        };
        auto st = std::make_shared<BatchState>();
        st->plan = plan;
        st->out = std::move(out);
        st->acc = acc;
        st->recipientId = recipientId;
        st->senderId = senderId;
        st->trimmedAmount = trimmedAmount;
        st->key = key;
        st->url = url;
        st->needFullPlan = needFullPlan;
        st->haveCachedZone = haveCachedZone;
        st->cachedZone = haveCachedZone ? self->m_lezZoneId : QString();
        st->pending = needFullPlan ? (haveCachedZone ? 3 : 4) : 1;

        const auto finalize = [self, st, cancel, callback, fail]() {
            if (!self || (cancel && cancel->cancelled)) {
                if (callback)
                    callback(false, LezSendPlan{}, QVariantMap{}, QStringLiteral("Cancelled."));
                return;
            }
            LezSendPlan& pl = st->plan;
            leztx::Transfer& tr = pl.t;
            QVariantMap& resOut = st->out;

            // ---- To (RPC reply) ----
            if (!st->recipientAcc.ok) {
                fail(std::move(resOut), st->recipientAcc.err, "to");
                return;
            }
            if (st->recipientAcc.obj.contains(QStringLiteral("error"))) {
                fail(std::move(resOut), QStringLiteral("LEZ RPC (getAccount): ") + rpcErrorText(st->recipientAcc.obj), "to");
                return;
            }
            const bool exists = st->recipientAcc.obj.value(QStringLiteral("result")).isObject();
            resOut.insert(QStringLiteral("recipient_exists"), exists);
            if (!exists) {
                lezkeys::Bytes32 commitment{};
                QString source;
                if (!st->key.trimmed().isEmpty()) {
                    if (!leztx::parseInitialKey(st->key.trimmed().toStdString(), &commitment)) {
                        fail(std::move(resOut), QStringLiteral("That is not a LEZ initial key: paste the 66 hex characters after \"initial key\" in "
                                                               "`wallet account show`, or the account's 64-hex public key."), "key");
                        return;
                    }
                    if (lezkeys::accountIdFromCommitment(commitment) != tr.recipient) {
                        fail(std::move(resOut), QStringLiteral("That key belongs to %1, not to %2. Check both with the recipient.")
                                                    .arg(b58Text(lezkeys::accountIdFromCommitment(commitment)), st->recipientId), "key");
                        return;
                    }
                    source = QStringLiteral("given");
                } else {
                    self->lezIndexKick();
                    if (const lezkeys::DepositIndex::Entry* e = self->m_lezIndex.find(tr.recipient)) {
                        commitment = e->commitment;
                        source = QStringLiteral("l1_deposit");
                    }
                }
                if (source.isEmpty()) {
                    resOut.insert(QStringLiteral("needs_key"), true);
                    resOut.insert(QStringLiteral("stage"), QStringLiteral("key"));
                    resOut.insert(QStringLiteral("message"), QStringLiteral(
                        "This account has never been used on LEZ. LEZ credits it only with its initial key: ask the recipient for "
                        "the \"initial key\" line of `wallet account show` (66 hex)."));
                    if (callback)
                        callback(true, pl, std::move(resOut), QString());
                    return;
                }
                if (lezkeys::accountIdFromCommitment(commitment) != tr.recipient) {
                    fail(std::move(resOut), QStringLiteral("The key found for %1 does not give that account id.").arg(st->recipientId), "key");
                    return;
                }
                tr.recipientKeyCommitment = commitment;
                resOut.insert(QStringLiteral("key_source"), source);
            }
            resOut.insert(QStringLiteral("needs_key"), false);

            // ---- Amount ----
            if (st->trimmedAmount.isEmpty()) {
                resOut.insert(QStringLiteral("stage"), QStringLiteral("amount"));
                if (callback)
                    callback(true, pl, std::move(resOut), QString());
                return;
            }
            if (!leztx::parseU128(st->trimmedAmount.toStdString(), &tr.amount) || tr.amount == 0) {
                fail(std::move(resOut), QStringLiteral("The amount is a whole number of LEZ base units (as the balance shows), above 0."), "amount");
                return;
            }

            // ---- From: nonce, balance, current key ----
            if (!st->senderAcc.ok) {
                fail(std::move(resOut), st->senderAcc.err, "amount");
                return;
            }
            if (st->senderAcc.obj.contains(QStringLiteral("error"))) {
                fail(std::move(resOut), QStringLiteral("LEZ RPC (getAccount): ") + rpcErrorText(st->senderAcc.obj), "amount");
                return;
            }
            if (!st->senderAcc.obj.value(QStringLiteral("result")).isObject()) {
                fail(std::move(resOut), QStringLiteral("Your LEZ account holds nothing yet. Bridge LGO to it first (LEZ Bridge)."), "amount");
                return;
            }
            const QJsonObject sa = st->senderAcc.obj.value(QStringLiteral("result")).toObject();
            const QString nonceText = jsonU128(sa.value(QStringLiteral("nonce")), st->senderAcc.raw, QStringLiteral("nonce"));
            if (!leztx::parseU128(nonceText.toStdString(), &tr.nonce)) {
                fail(std::move(resOut), QStringLiteral("LEZ RPC: unexpected account answer (nonce)."), "amount");
                return;
            }
            const QByteArray bal = actorStateBytes(sa, kLezNativeProgram);
            if (bal.size() > 16) {
                fail(std::move(resOut), QStringLiteral("LEZ RPC: unexpected account answer (balance)."), "amount");
                return;
            }
            leztx::u128 balance = 0;
            for (int i = bal.size() - 1; i >= 0; --i)
                balance = (balance << 8) | static_cast<uint8_t>(bal[i]);
            const QByteArray storedKey = actorStateBytes(sa, kLezSignatureProgram);
            resOut.insert(QStringLiteral("balance"), u128Text(balance));
            resOut.insert(QStringLiteral("nonce"), u128Text(tr.nonce));

            lezkeys::Bytes32 sk{};
            if (!readLezSecret(st->acc.value(QStringLiteral("path")).toString().isEmpty()
                                   ? QString() : QDir::fromNativeSeparators(st->acc.value(QStringLiteral("path")).toString()), &sk)) {
                fail(std::move(resOut), QStringLiteral("Cannot read the LEZ account key."), "from");
                return;
            }
            const lezkeys::Bytes32 current = leztx::commitmentAt(sk, tr.nonce);
            sk.fill(0);
            const auto expected = leztx::keyState(current);
            const QByteArray expectedKey(reinterpret_cast<const char*>(expected.data()), int(expected.size()));
            if (tr.nonce == 0 ? (!storedKey.isEmpty() && storedKey != expectedKey) : storedKey != expectedKey) {
                fail(std::move(resOut), QStringLiteral("LEZ holds a different signing key for your account than this node derives "
                                                       "(was it used from another wallet?). Nothing is sent."), "from");
                return;
            }

            if (!self->m_lezSentHash.isEmpty() && self->m_lezSentNonce == u128Text(tr.nonce)) {
                resOut.insert(QStringLiteral("pending_tx"), self->m_lezSentHash);
                fail(std::move(resOut), QStringLiteral("Your previous send is still waiting for LEZ. Send again once it is in."), "wait");
                return;
            }

            // ---- Fee & Zone ----
            if (!st->feeState.ok) {
                fail(std::move(resOut), st->feeState.err, "amount");
                return;
            }
            if (st->feeState.obj.contains(QStringLiteral("error"))
                || !st->feeState.obj.value(QStringLiteral("result")).isObject()) {
                fail(std::move(resOut), QStringLiteral("LEZ RPC (getFeeState): ") + rpcErrorText(st->feeState.obj), "amount");
                return;
            }
            const QJsonObject fs = st->feeState.obj.value(QStringLiteral("result")).toObject();
            const double baseStorD = fs.value(QStringLiteral("base_fee_stor")).toDouble(-1);
            if (baseStorD < 1 || baseStorD > 1e15) {
                fail(std::move(resOut), QStringLiteral("LEZ RPC: unexpected fee state."), "amount");
                return;
            }
            const uint64_t baseStor = static_cast<uint64_t>(baseStorD);

            QString zoneHex = st->cachedZone;
            if (!st->haveCachedZone) {
                if (!st->zoneId.ok) {
                    fail(std::move(resOut), st->zoneId.err, "amount");
                    return;
                }
                zoneHex = st->zoneId.obj.value(QStringLiteral("result")).toString().trimmed();
            }
            const QByteArray zone = QByteArray::fromHex(zoneHex.toLatin1());
            if (zone.size() != 32) {
                fail(std::move(resOut), QStringLiteral("LEZ RPC (getZoneId): unexpected answer."), "amount");
                return;
            }
            if (!st->haveCachedZone && self->lezRpcUrl() == st->url) {
                self->m_lezZoneId = zoneHex;
                self->m_lezZoneIdUrl = st->url;
            }
            std::memcpy(pl.zone.data(), zone.constData(), 32);

            tr.gasLimit = 0;
            tr.tip = 0;
            const uint64_t bytes = leztx::signedWireBytes(tr);
            tr.maxFee = leztx::feeFor(0, bytes, 0, 0, leztx::storFeeCeiling(baseStor));
            const leztx::u128 feeNow = leztx::feeFor(0, bytes, 0, 0, baseStor);
            resOut.insert(QStringLiteral("wire_bytes"), QString::number(bytes));
            resOut.insert(QStringLiteral("fee"), u128Text(feeNow));
            resOut.insert(QStringLiteral("max_fee"), u128Text(tr.maxFee));
            resOut.insert(QStringLiteral("base_fee_stor"), QString::number(baseStor));
            resOut.insert(QStringLiteral("amount"), u128Text(tr.amount));
            const leztx::u128 sendable = balance > tr.maxFee ? balance - tr.maxFee : 0;
            resOut.insert(QStringLiteral("max_sendable"), u128Text(sendable));
            if (tr.amount > sendable) {
                fail(std::move(resOut), QStringLiteral("Not enough: %1 + fee up to %2 is more than the balance %3.")
                                            .arg(u128Text(tr.amount), u128Text(tr.maxFee), u128Text(balance)), "amount");
                return;
            }
            resOut.insert(QStringLiteral("stage"), QStringLiteral("review"));
            pl.ready = true;
            if (callback)
                callback(true, pl, std::move(resOut), QString());
        };

        const auto onOneDone = [st, finalize]() {
            if (--st->pending == 0)
                finalize();
        };

        self->lezRpcAsync(QStringLiteral("getAccount"), QJsonArray{ recipientId }, cancel,
                          [st, onOneDone](bool ok, const QJsonObject& o, const QByteArray& raw, const QString& err) {
                              st->recipientAcc = { ok, o, raw, err };
                              onOneDone();
                          },
                          url);

        if (needFullPlan) {
            self->lezRpcAsync(QStringLiteral("getAccount"), QJsonArray{ senderId }, cancel,
                              [st, onOneDone](bool ok, const QJsonObject& o, const QByteArray& raw, const QString& err) {
                                  st->senderAcc = { ok, o, raw, err };
                                  onOneDone();
                              },
                              url);
            self->lezRpcAsync(QStringLiteral("getFeeState"), QJsonArray{}, cancel,
                              [st, onOneDone](bool ok, const QJsonObject& o, const QByteArray& raw, const QString& err) {
                                  st->feeState = { ok, o, raw, err };
                                  onOneDone();
                              },
                              url);
            if (!haveCachedZone) {
                self->lezRpcAsync(QStringLiteral("getZoneId"), QJsonArray{}, cancel,
                                  [st, onOneDone](bool ok, const QJsonObject& o, const QByteArray& raw, const QString& err) {
                                      st->zoneId = { ok, o, raw, err };
                                      onOneDone();
                                  },
                                  url);
            }
        }
    });
}

void BlockchainBackend::lezSendPrepareAsync(QString requestId, QString recipient, QString amount, QString key)
{
    if (m_lezPrepareCancel) {
        const QString prevId = m_lezPrepareReqId;
        m_lezPrepareCancel->cancel();
        m_lezPrepareCancel.reset();
        m_lezPrepareReqId.clear();
        if (!prevId.isEmpty())
            emit lezRequestFinished(prevId, result::toVariantMap(result::err(QStringLiteral("Cancelled."))));
    }
    auto cancel = std::make_shared<LezCancelToken>();
    m_lezPrepareReqId = requestId;
    m_lezPrepareCancel = cancel;

    QPointer<BlockchainBackend> self(this);
    lezSendPlanAsync(recipient, amount, key, cancel,
                     [self, requestId, cancel](bool ok, const LezSendPlan& plan, QVariantMap out, const QString& error) {
                         if (!self || cancel->cancelled || self->m_lezPrepareReqId != requestId)
                             return;
                         self->m_lezPrepareCancel.reset();
                         self->m_lezPrepareReqId.clear();
                         if (!ok) {
                             out.insert(QStringLiteral("error"), error);
                             out.insert(QStringLiteral("ready"), false);
                         } else {
                             out.insert(QStringLiteral("ready"), plan.ready);
                         }
                         emit self->lezRequestFinished(requestId, result::toVariantMap(LogosResult{true, out, QVariant()}));
                     });
}

QVariantMap BlockchainBackend::lezSendPrepare(QString /*recipient*/, QString /*amount*/, QString /*key*/)
{
    return result::toVariantMap(result::err(QStringLiteral("This LEZ operation requires the async API.")));
}

void BlockchainBackend::lezSendSubmitAsync(QString requestId, QString recipient, QString amount, QString key, QString maxFee)
{
    if (m_lezSendBusy) {
        emit lezRequestFinished(requestId, result::toVariantMap(result::err(QStringLiteral("A send is already in progress."))));
        return;
    }
    m_lezSendBusy = true;

    QPointer<BlockchainBackend> self(this);
    const auto finishSubmit = [self, requestId](const QVariantMap& res) {
        if (!self)
            return;
        self->m_lezSendBusy = false;
        emit self->lezRequestFinished(requestId, res);
    };

    lezSendPlanAsync(recipient, amount, key, nullptr,
                     [self, maxFee, finishSubmit](bool ok, const LezSendPlan& plan, QVariantMap out, const QString& error) {
                         if (!self)
                             return;
                         if (!ok) {
                             finishSubmit(result::toVariantMap(result::err(error)));
                             return;
                         }
                         if (!plan.ready) {
                             finishSubmit(result::toVariantMap(result::err(
                                 out.value(QStringLiteral("message")).toString().isEmpty()
                                     ? QStringLiteral("The send is not complete.")
                                     : out.value(QStringLiteral("message")).toString())));
                             return;
                         }
                         leztx::u128 confirmed = 0;
                         if (!leztx::parseU128(maxFee.trimmed().toStdString(), &confirmed) || plan.t.maxFee > confirmed) {
                             finishSubmit(result::toVariantMap(result::err(
                                 QStringLiteral("The LEZ fee went up since the review (now up to %1). Review again.")
                                     .arg(u128Text(plan.t.maxFee)))));
                             return;
                         }

                         const QVariantMap acc = self->lezAccount().value(QStringLiteral("value")).toMap();
                         lezkeys::Bytes32 sk{};
                         if (!readLezSecret(QDir::fromNativeSeparators(acc.value(QStringLiteral("path")).toString()), &sk)) {
                             finishSubmit(result::toVariantMap(result::err(QStringLiteral("Cannot read the LEZ account key."))));
                             return;
                         }
                         lezkeys::Bytes32 aux{};
                         {
                             quint32 words[8];
                             QRandomGenerator::system()->fillRange(words, 8);
                             std::memcpy(aux.data(), words, 32);
                             std::memset(words, 0, sizeof words);
                         }
                         leztx::Signed s;
                         std::string signError;
                         const bool signedOk = leztx::sign(plan.t, sk, plan.zone, aux, &s, &signError);
                         sk.fill(0);
                         if (!signedOk) {
                             finishSubmit(result::toVariantMap(result::err(
                                 QStringLiteral("Not signed: %1").arg(QString::fromStdString(signError)))));
                             return;
                         }
                         const QString ourHash = QString::fromStdString(lezkeys::hex(s.txHash.data(), 32));
                         out.insert(QStringLiteral("tx_hash"), ourHash);
                         out.insert(QStringLiteral("wire_bytes"), QString::number(s.wire.size()));

                         if (qEnvironmentVariableIntValue("LOGOS_LEZ_SEND_DRYRUN") == 1) {
                             out.insert(QStringLiteral("dry_run"), true);
                             out.insert(QStringLiteral("submitted"), false);
                             finishSubmit(result::toVariantMap(LogosResult{true, out, QVariant()}));
                             return;
                         }
                         const QByteArray wire(reinterpret_cast<const char*>(s.wire.data()), int(s.wire.size()));
                         const QString nonceStr = u128Text(plan.t.nonce);
                         self->lezRpcAsync(
                             QStringLiteral("sendTransaction"),
                             QJsonArray{ QString::fromLatin1(wire.toBase64()) },
                             nullptr,
                             [self, out, ourHash, nonceStr, finishSubmit](bool sendOk, const QJsonObject& o,
                                                                          const QByteArray&, const QString& err) mutable {
                                 if (!self)
                                     return;
                                 if (!sendOk) {
                                     finishSubmit(result::toVariantMap(result::err(QStringLiteral("Not sent: %1").arg(err))));
                                     return;
                                 }
                                 if (o.contains(QStringLiteral("error"))) {
                                     finishSubmit(result::toVariantMap(result::err(
                                         QStringLiteral("LEZ refused the transaction: %1").arg(rpcErrorText(o)))));
                                     return;
                                 }
                                 const QString theirHash = o.value(QStringLiteral("result")).toString().toLower();
                                 out.insert(QStringLiteral("submitted"), true);
                                 out.insert(QStringLiteral("dry_run"), false);
                                 if (!theirHash.isEmpty())
                                     out.insert(QStringLiteral("tx_hash"), theirHash);
                                 out.insert(QStringLiteral("hash_matches"), theirHash.isEmpty() || theirHash == ourHash);
                                 self->m_lezSentHash = theirHash.isEmpty() ? ourHash : theirHash;
                                 self->m_lezSentNonce = nonceStr;
                                 finishSubmit(result::toVariantMap(LogosResult{true, out, QVariant()}));
                             });
                     });
}

QVariantMap BlockchainBackend::lezSendSubmit(QString /*recipient*/, QString /*amount*/, QString /*key*/, QString /*maxFee*/)
{
    return result::toVariantMap(result::err(QStringLiteral("This LEZ operation requires the async API.")));
}

void BlockchainBackend::lezSendStatusAsync(QString requestId, QString txHash)
{
    static const QRegularExpression hex64(QStringLiteral("^[0-9a-f]{64}$"));
    const QString h = txHash.trimmed().toLower();
    if (!hex64.match(h).hasMatch()) {
        emit lezRequestFinished(requestId, result::toVariantMap(result::err(QStringLiteral("Not a LEZ transaction hash."))));
        return;
    }
    QPointer<BlockchainBackend> self(this);
    lezRpcAsync(QStringLiteral("getTransactionReceipt"), QJsonArray{ h }, nullptr,
                [self, requestId, h](bool ok, const QJsonObject& o, const QByteArray& raw, const QString& err) {
                    if (!self)
                        return;
                    if (!ok) {
                        emit self->lezRequestFinished(requestId, result::toVariantMap(result::err(err)));
                        return;
                    }
                    if (o.contains(QStringLiteral("error"))) {
                        emit self->lezRequestFinished(requestId, result::toVariantMap(result::err(
                            QStringLiteral("LEZ RPC (getTransactionReceipt): ") + rpcErrorText(o))));
                        return;
                    }
                    QVariantMap out;
                    out.insert(QStringLiteral("tx_hash"), h);
                    const QJsonValue r = o.value(QStringLiteral("result"));
                    if (!r.isObject()) {
                        out.insert(QStringLiteral("state"), QStringLiteral("pending"));
                        emit self->lezRequestFinished(requestId, result::toVariantMap(LogosResult{true, out, QVariant()}));
                        return;
                    }
                    const QJsonObject rec = r.toObject();
                    const bool success = rec.value(QStringLiteral("success")).toBool();
                    const QJsonObject fee = rec.value(QStringLiteral("fee")).toObject();
                    leztx::u128 base = 0, tip = 0;
                    leztx::parseU128(jsonU128(fee.value(QStringLiteral("fee_base")), raw, QStringLiteral("fee_base")).toStdString(), &base);
                    leztx::parseU128(jsonU128(fee.value(QStringLiteral("tip")), raw, QStringLiteral("tip")).toStdString(), &tip);
                    out.insert(QStringLiteral("state"), success ? QStringLiteral("ok") : QStringLiteral("reverted"));
                    out.insert(QStringLiteral("fee_paid"), u128Text(base + tip));
                    if (h == self->m_lezSentHash) {
                        self->m_lezSentHash.clear();
                        self->m_lezSentNonce.clear();
                    }
                    emit self->lezRequestFinished(requestId, result::toVariantMap(LogosResult{true, out, QVariant()}));
                });
}

QVariantMap BlockchainBackend::lezSendStatus(QString txHash)
{
    static const QRegularExpression hex64(QStringLiteral("^[0-9a-f]{64}$"));
    const QString h = txHash.trimmed().toLower();
    if (!hex64.match(h).hasMatch())
        return result::toVariantMap(result::err(QStringLiteral("Not a LEZ transaction hash.")));
    return result::toVariantMap(result::err(QStringLiteral("This LEZ operation requires the async API.")));
}

// ---- windows.16: accounts, receive, about ------------------------------------

static const char* const kUiBuild = "0.4.1-windows.5";
static const char* const kModuleMin = "0.4.0-windows.1";

QVariantMap BlockchainBackend::createAccount(QString title)
{
    const auto fail = [](const QString& m) { return result::toVariantMap(result::err(m)); };
    if (!m_blockchainClient)
        return fail(tr("The blockchain module is not connected."));
    const QString cfg = userConfig().trimmed();
    const QString cfgLocal = toLocalPath(cfg);
    const QString configPath = cfgLocal.isEmpty() ? cfg : cfgLocal;
    if (configPath.isEmpty() || !QFile::exists(configPath))
        return fail(tr("No node config yet. Set up the node first."));
    const QString keystore = nodeKeystorePath();
    if (keystore.isEmpty())
        return fail(tr("No keystore.yaml next to the config, so a new account cannot be added."));

    // 1. Verified backups of everything a key lives in, before anything changes.
    QStringList backups;
    const LogosResult ks = copyVerified(keystore, QString(), QStringLiteral("keystore-backup"),
                                        QStringLiteral("yaml"));
    if (!ks.success)
        return fail(tr("Backup failed, nothing changed: %1").arg(ks.error.toString()));
    backups << ks.value.toString();
    const LogosResult cf = copyVerified(configPath, QString(), QStringLiteral("user-config-backup"),
                                        QStringLiteral("yaml"));
    if (!cf.success)
        return fail(tr("Backup failed, nothing changed: %1").arg(cf.error.toString()));
    backups << cf.value.toString();
    const QString lez = lezAccountFileIn(lezBaseDir(keystore, configDir()));
    if (!lez.isEmpty() && QFile::exists(lez)) {
        const LogosResult lz = copyVerified(lez, QString(), QStringLiteral("lez-account-backup"),
                                            QStringLiteral("json"));
        if (!lz.success)
            return fail(tr("Backup failed, nothing changed: %1").arg(lz.error.toString()));
        backups << lz.value.toString();
    }

    // 2. The module generates the key and appends it to known_keys.
    const QVariant raw = m_blockchainClient->invokeRemoteMethod(
        BLOCKCHAIN_MODULE_NAME, QStringLiteral("wallet_create_account"), configPath, title.trimmed());
    if (!raw.isValid())
        return fail(tr("The blockchain module did not answer. It may be older than %1: update it "
                       "(Package Manager › Reinstall), then try again.").arg(QString::fromLatin1(kModuleMin)));
    const LogosResult r = result::toLogosResult(raw);
    if (!r.success) {
        const QString e = r.error.toString();
        if (e.contains(QStringLiteral("wallet_create_account")) || e.contains(QStringLiteral("not found"), Qt::CaseInsensitive)
            || e.contains(QStringLiteral("unknown"), Qt::CaseInsensitive))
            return fail(tr("This needs Blockchain Module %1 or newer. Update it, then try again.")
                            .arg(QString::fromLatin1(kModuleMin)));
        return fail(e);
    }
    const QJsonObject out = QJsonDocument::fromJson(r.value.toString().toUtf8()).object();

    // 3. The keystore changed: back it up again so the new key is saved too.
    setKeysBackedUp(false);
    const LogosResult after = copyVerified(keystore, QString(), QStringLiteral("keystore-backup"),
                                           QStringLiteral("yaml"));
    if (after.success) {
        backups << after.value.toString();
        markKeysBackedUp();
    }

    refreshAccountRoles();
    const QString newPk = normalizeHex(out.value(QStringLiteral("public_key")).toString());
    if (!newPk.isEmpty()) {
        loadPendingAccounts();
        m_pendingAccounts.insert(newPk, QDateTime::currentMSecsSinceEpoch());
        savePendingAccounts();
        // Lists it at once (as pending) instead of after the next node start.
        refreshAccounts();
    }
    QVariantMap value{
        {QStringLiteral("title"), out.value(QStringLiteral("title")).toString()},
        {QStringLiteral("public_key"), out.value(QStringLiteral("public_key")).toString()},
        {QStringLiteral("backups"), backups},
        {QStringLiteral("backup_after_ok"), after.success},
        {QStringLiteral("restart_required"), false},
    };
    return result::toVariantMap(LogosResult{true, value, QVariant()});
}

QVariantMap BlockchainBackend::setAccountLabel(QString address, QString label)
{
    const QString key = normalizeHex(address);
    static const QRegularExpression hex64(QStringLiteral("^[0-9a-f]{64}$"));
    if (!hex64.match(key).hasMatch())
        return result::toVariantMap(result::err(tr("Not an account address.")));
    label = label.trimmed().left(32);
    if (label.isEmpty())
        appSettings()->remove(QStringLiteral("accountLabels/") + key);
    else
        appSettings()->setValue(QStringLiteral("accountLabels/") + key, label);
    refreshAccountRoles();
    return result::toVariantMap(LogosResult{true, label, QVariant()});
}

QVariantMap BlockchainBackend::qrMatrix(QString text)
{
    if (text.isEmpty() || text.size() > 512)
        return result::toVariantMap(result::err(tr("Nothing to encode.")));
    try {
        const qrcodegen::QrCode qr =
            qrcodegen::QrCode::encodeText(text.toUtf8().constData(), qrcodegen::QrCode::Ecc::MEDIUM);
        const int size = qr.getSize();
        QStringList rows;
        rows.reserve(size);
        for (int y = 0; y < size; ++y) {
            QString row(size, QLatin1Char('0'));
            for (int x = 0; x < size; ++x)
                if (qr.getModule(x, y))
                    row[x] = QLatin1Char('1');
            rows << row;
        }
        return result::toVariantMap(LogosResult{
            true, QVariantMap{{QStringLiteral("size"), size}, {QStringLiteral("rows"), rows}}, QVariant()});
    } catch (const std::exception& e) {
        return result::toVariantMap(result::err(QString::fromUtf8(e.what())));
    }
}

QVariantMap BlockchainBackend::aboutInfo()
{
    const QString cfg = userConfig().trimmed();
    const QString local = toLocalPath(cfg);
    QVariantMap v{
        {QStringLiteral("ui_version"), QString::fromLatin1(kUiBuild)},
        {QStringLiteral("build"), tr("Unofficial Windows build")},
        {QStringLiteral("module_min"), QString::fromLatin1(kModuleMin)},
        {QStringLiteral("config_path"), QDir::toNativeSeparators(local.isEmpty() ? cfg : local)},
        {QStringLiteral("keystore_present"), !nodeKeystorePath().isEmpty()},
    };
    return result::toVariantMap(LogosResult{true, v, QVariant()});
}

// ---- One-click update (0.4.0-windows.1+) ----
//
// The work is done by updater/Update-LogosBlockchain.ps1, shipped inside this
// plugin: it checks the RSA signature of the release manifest against the
// release key built into it, verifies every package's SHA-256 and root hash,
// and only then asks Basecamp to close, swaps the packages in and starts
// Basecamp again. Nothing here downloads or installs by itself.

QString BlockchainBackend::updaterScriptPath() const
{
    if (m_modulePath.isEmpty())
        return {};
    const QString p = QDir(m_modulePath).filePath(QStringLiteral("qml/updater/Update-LogosBlockchain.ps1"));
    return QFileInfo::exists(p) ? p : QString();
}

QString BlockchainBackend::basecampUserDir() const
{
    // plugins/blockchain_ui -> the Basecamp user directory (holds modules/ and plugins/).
    const QString env = qEnvironmentVariable("LOGOS_USER_DIR");
    if (!env.isEmpty())
        return QDir::toNativeSeparators(QDir(env).absolutePath());
    if (m_modulePath.isEmpty())
        return {};
    QDir d(m_modulePath);
    if (!d.cdUp() || !d.cdUp())
        return {};
    return QDir::toNativeSeparators(d.absolutePath());
}

// The plugin folder is replaced during the update, so the script runs from a
// private copy in the temp folder.
QString BlockchainBackend::stagedUpdaterScript(QString* error) const
{
    const QString src = updaterScriptPath();
    if (src.isEmpty()) {
        *error = tr("The updater is missing from this installation (qml/updater). Reinstall the Blockchain UI once by hand.");
        return {};
    }
    const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("logos-blockchain-update"));
    if (!QDir().mkpath(dir)) {
        *error = tr("Could not create %1.").arg(QDir::toNativeSeparators(dir));
        return {};
    }
    const QString dst = QDir(dir).filePath(QStringLiteral("Update-LogosBlockchain.ps1"));
    QFile::remove(dst);
    if (!QFile::copy(src, dst)) {
        *error = tr("Could not copy the updater to %1.").arg(QDir::toNativeSeparators(dst));
        return {};
    }
    return dst;
}

QVariantMap BlockchainBackend::checkForUpdate()
{
#ifndef Q_OS_WIN
    QVariantMap st{{QStringLiteral("status"), QStringLiteral("error")},
                   {QStringLiteral("error"), tr("The one-click update is for the Windows build.")}};
    setUpdateState(st);
    return result::toVariantMap(LogosResult{true, st, QVariant()});
#else
    if (m_updateCheckRunning)
        return result::toVariantMap(LogosResult{true, updateState(), QVariant()});
    QString error;
    const QString script = stagedUpdaterScript(&error);
    const QString userDir = basecampUserDir();
    if (script.isEmpty() || userDir.isEmpty()) {
        QVariantMap st{{QStringLiteral("status"), QStringLiteral("error")},
                       {QStringLiteral("error"), error.isEmpty() ? tr("Could not find the Basecamp user directory.") : error}};
        setUpdateState(st);
        return result::toVariantMap(LogosResult{true, st, QVariant()});
    }
    m_updateCheckRunning = true;
    setUpdateState(QVariantMap{{QStringLiteral("status"), QStringLiteral("checking")}});
    auto* proc = new QProcess(this);
    proc->setProcessChannelMode(QProcess::SeparateChannels);
    connect(proc, &QProcess::finished, this, [this, proc](int code, QProcess::ExitStatus) {
        m_updateCheckRunning = false;
        const QByteArray out = proc->readAllStandardOutput();
        proc->deleteLater();
        QVariantMap st;
        // The script prints one JSON line (the last non-empty one).
        const QList<QByteArray> lines = out.split('\n');
        for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
            const QByteArray l = it->trimmed();
            if (l.startsWith('{')) {
                st = QJsonDocument::fromJson(l).object().toVariantMap();
                break;
            }
        }
        if (st.isEmpty())
            st = QVariantMap{{QStringLiteral("status"), QStringLiteral("error")},
                             {QStringLiteral("error"), tr("The update check did not answer (exit %1).").arg(code)}};
        setUpdateState(st);
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError) {
        if (proc->state() != QProcess::NotRunning)
            return;
        m_updateCheckRunning = false;
        setUpdateState(QVariantMap{{QStringLiteral("status"), QStringLiteral("error")},
                                   {QStringLiteral("error"), tr("Could not run PowerShell: %1").arg(proc->errorString())}});
        proc->deleteLater();
    });
    proc->start(QStringLiteral("powershell.exe"),
                {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                 QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                 QStringLiteral("-File"), QDir::toNativeSeparators(script),
                 QStringLiteral("-UserDir"), userDir, QStringLiteral("-InstalledBuild"), QString::fromLatin1(kUiBuild),
                 QStringLiteral("-CheckOnly")});
    QTimer::singleShot(120000, proc, [proc]() { if (proc->state() != QProcess::NotRunning) proc->kill(); });
    return result::toVariantMap(LogosResult{true, updateState(), QVariant()});
#endif
}

QVariantMap BlockchainBackend::startUpdate()
{
#ifndef Q_OS_WIN
    return result::toVariantMap(result::err(tr("The one-click update is for the Windows build.")));
#else
    QString error;
    const QString script = stagedUpdaterScript(&error);
    const QString userDir = basecampUserDir();
    if (script.isEmpty())
        return result::toVariantMap(result::err(error));
    if (userDir.isEmpty())
        return result::toVariantMap(result::err(tr("Could not find the Basecamp user directory.")));
    // Its own console window, so the progress stays visible while Basecamp closes.
    // Started through WMI (Win32_Process.Create) so it runs outside Basecamp's
    // process tree and job object: closing Basecamp must not take the updater with it.
    const QString appPid = QString::number(QCoreApplication::applicationPid());
    const QString cmd = QStringLiteral("powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"%1\" -UserDir \"%2\" -BasecampPid %3 -InstalledBuild \"%4\" -Yes")
                            .arg(QDir::toNativeSeparators(script), userDir, appPid, QString::fromLatin1(kUiBuild));
    qint64 pid = 0;
    bool ok = false;
    {
        QProcess launcher;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("LOGOS_BC_UPDATE_CMD"), cmd);
        env.insert(QStringLiteral("LOGOS_BC_UPDATE_DIR"), QDir::toNativeSeparators(QDir::tempPath()));
        launcher.setProcessEnvironment(env);
        launcher.start(QStringLiteral("powershell.exe"),
                       {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                        QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"), QStringLiteral("-Command"),
                        QStringLiteral("$r = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{ CommandLine = $env:LOGOS_BC_UPDATE_CMD; CurrentDirectory = $env:LOGOS_BC_UPDATE_DIR }; "
                                       "if ($r.ReturnValue -eq 0) { Write-Output $r.ProcessId; exit 0 } else { exit 1 }")});
        if (launcher.waitForFinished(30000) && launcher.exitStatus() == QProcess::NormalExit && launcher.exitCode() == 0) {
            pid = QString::fromLatin1(launcher.readAllStandardOutput()).trimmed().toLongLong();
            ok = pid > 0;
        } else if (launcher.state() != QProcess::NotRunning) {
            launcher.kill();
            launcher.waitForFinished(2000);
        }
    }
    if (!ok)
        ok = QProcess::startDetached(
            QStringLiteral("powershell.exe"),
            {QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
             QStringLiteral("-File"), QDir::toNativeSeparators(script),
             QStringLiteral("-UserDir"), userDir,
             QStringLiteral("-BasecampPid"), appPid,
             QStringLiteral("-InstalledBuild"), QString::fromLatin1(kUiBuild),
             QStringLiteral("-Yes")},
            QDir::tempPath(), &pid);
    if (!ok)
        return result::toVariantMap(result::err(tr("Could not start the updater.")));
    QVariantMap st = updateState();
    st.insert(QStringLiteral("status"), QStringLiteral("started"));
    setUpdateState(st);
    return result::toVariantMap(LogosResult{true, QVariantMap{{QStringLiteral("pid"), pid}}, QVariant()});
#endif
}

// ---- windows.17: accounts created while the node runs ----

void BlockchainBackend::loadPendingAccounts()
{
    if (m_pendingLoaded)
        return;
    m_pendingLoaded = true;
    auto settings = appSettings();
    settings->beginGroup(QStringLiteral("pendingAccounts"));
    for (const QString& pk : settings->childKeys())
        m_pendingAccounts.insert(pk, settings->value(pk).toLongLong());
    settings->endGroup();
    settings->beginGroup(QStringLiteral("pendingIncoming"));
    for (const QString& pk : settings->childKeys()) {
        const QStringList f = settings->value(pk).toString().split(QLatin1Char('|'));
        if (f.size() < 2 || !m_pendingAccounts.contains(pk))
            continue;
        PendingIncoming in;
        in.lepta = f.at(0).toULongLong();
        in.firstSlot = f.at(1).toULongLong();
        if (f.size() > 2 && !f.at(2).isEmpty())
            in.seen = f.at(2).split(QLatin1Char(','));
        m_pendingIncoming.insert(pk, in);
    }
    settings->endGroup();
}

void BlockchainBackend::savePendingAccounts()
{
    auto settings = appSettings();
    settings->remove(QStringLiteral("pendingAccounts"));
    settings->remove(QStringLiteral("pendingIncoming"));
    settings->beginGroup(QStringLiteral("pendingAccounts"));
    for (auto it = m_pendingAccounts.constBegin(); it != m_pendingAccounts.constEnd(); ++it)
        settings->setValue(it.key(), it.value());
    settings->endGroup();
    settings->beginGroup(QStringLiteral("pendingIncoming"));
    for (auto it = m_pendingIncoming.constBegin(); it != m_pendingIncoming.constEnd(); ++it) {
        settings->setValue(it.key(), QStringLiteral("%1|%2|%3")
                                         .arg(it.value().lepta)
                                         .arg(it.value().firstSlot)
                                         .arg(it.value().seen.mid(qMax(0, int(it.value().seen.size()) - 64))
                                                  .join(QLatin1Char(','))));
    }
    settings->endGroup();
}

// Transfers paying a pending account. Outputs of the transfer op carry
// { pk, value }; nothing here is income accounting, only "this arrived".
void BlockchainBackend::notePendingIncoming(const QJsonObject& block)
{
    const quint64 slot = jsonUint(block.value(QStringLiteral("header")).toObject().value(QStringLiteral("slot")));
    bool changed = false;
    for (const QJsonValue txValue : block.value(QStringLiteral("transactions")).toArray()) {
        const QJsonObject tx = txValue.toObject();
        const QJsonObject mantleTx = tx.value(QStringLiteral("mantle_tx")).toObject();
        QString txHash = tx.value(QStringLiteral("id")).toString();
        if (txHash.isEmpty())
            txHash = mantleTx.value(QStringLiteral("hash")).toString();
        int opIndex = 0;
        for (const QJsonValue opValue : mantleTx.value(QStringLiteral("ops")).toArray()) {
            const QJsonObject op = opValue.toObject();
            ++opIndex;
            if (op.value(QStringLiteral("opcode")).toInt(-1) != kTransferOpcode)
                continue;
            int outIndex = 0;
            for (const QJsonValue outValue :
                 op.value(QStringLiteral("payload")).toObject().value(QStringLiteral("outputs")).toArray()) {
                const QJsonObject o = outValue.toObject();
                ++outIndex;
                const QString pk = normalizeHex(o.value(QStringLiteral("pk")).toString());
                if (!m_pendingAccounts.contains(pk))
                    continue;
                // Without a hash, the block slot and position still identify it.
                const QString tag = QStringLiteral("%1:%2:%3:%4")
                                        .arg(txHash.isEmpty() ? QString::number(slot) : normalizeHex(txHash))
                                        .arg(opIndex).arg(outIndex).arg(pk.left(8));
                PendingIncoming& in = m_pendingIncoming[pk];
                if (in.seen.contains(tag))
                    continue;
                in.seen << tag;
                in.lepta += jsonUint(o.value(QStringLiteral("value")));
                if (in.firstSlot == 0 || (slot > 0 && slot < in.firstSlot))
                    in.firstSlot = slot;
                m_accountsModel->setBalanceForAddress(pk, QString::number(in.lepta));
                changed = true;
            }
        }
    }
    if (changed)
        savePendingAccounts();
}

QVariantMap BlockchainBackend::pendingAccountsInfo()
{
    loadPendingAccounts();
    QVariantList accounts;
    for (auto it = m_pendingAccounts.constBegin(); it != m_pendingAccounts.constEnd(); ++it) {
        const PendingIncoming in = m_pendingIncoming.value(it.key());
        accounts.append(QVariantMap{
            {QStringLiteral("public_key"), it.key()},
            {QStringLiteral("created_ms"), it.value()},
            {QStringLiteral("received_lepta"), QString::number(in.lepta)},
            {QStringLiteral("first_slot"), static_cast<qint64>(in.firstSlot)},
        });
    }
    QVariantMap value{
        {QStringLiteral("lib_slot"), static_cast<qint64>(m_libSlot)},
        {QStringLiteral("accounts"), accounts},
    };
    return result::toVariantMap(LogosResult{true, value, QVariant()});
}
