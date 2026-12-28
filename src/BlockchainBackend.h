#ifndef BLOCKCHAIN_BACKEND_H
#define BLOCKCHAIN_BACKEND_H

class QNetworkAccessManager;
class QNetworkReply;
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <functional>
#include <memory>

#include "rep_BlockchainBackend_source.h"

#include "AccountsModel.h"
#include "BlockModel.h"
#include "ClaimLedger.h"
#include "ClaimsModel.h"
#include "LezDepositIndex.h"

class LogosAPI;
class LogosAPIClient;
class QJsonObject;
class QTimer;

// Source-side implementation of the BlockchainBackend .rep interface.
//
// Inheriting from BlockchainBackendSimpleSource gives us the generated PROPs,
// SLOTs and SIGNALs from BlockchainBackend.rep.
//
// AccountsModel* / BlockModel* are subclass-only Q_PROPERTYs — QAbstractItemModel*
// can't flow through a .rep, so ui-host auto-remotes each such property as
// "<module>/<propertyName>" (see logos-view-module-runtime/ui-host/main.cpp).
// QML acquires them via logos.model("blockchain_ui",
// "accounts"|"blocks"|"claims"|"miningClaims").
class BlockchainBackend : public BlockchainBackendSimpleSource
{
    Q_OBJECT
    Q_PROPERTY(AccountsModel* accounts READ accounts CONSTANT)
    Q_PROPERTY(BlockModel* blocks READ blocks CONSTANT)
    Q_PROPERTY(ClaimsModel* claims READ claims CONSTANT)
    Q_PROPERTY(ClaimsModel* miningClaims READ miningClaims CONSTANT)

public:
    explicit BlockchainBackend(LogosAPI* logosAPI, QObject* parent = nullptr);
    ~BlockchainBackend() override;

    AccountsModel* accounts() const { return m_accountsModel; }
    BlockModel* blocks() const { return m_blockModel; }
    ClaimsModel* claims() const { return m_claimsModel; }
    ClaimsModel* miningClaims() const { return m_miningClaimsModel; }

    // One node-log signature and what to tell the user when it is seen.
    // `recovering` marks progress rather than failure (replaying stored
    // blocks): those match at any log level, failures only on ERROR/WARN.
    // How specific a rule's verdict is. A dying node logs the reason and then
    // the crash, and the crash line is newer — so newest-match-wins reports the
    // consequence and buries the cause. Lower priority wins regardless of age;
    // newest wins within a priority.
    enum RulePriority {
        RootCause = 0,    // the thing that actually went wrong
        Summary = 1,      // a roll-up of root causes ("all peers failed")
        Consequence = 2,  // what happened next (crash, panic)
    };

    struct Rule {
        const char* needle;
        const char* message;
        bool recovering;
        int priority;
    };

    // What the operating system says about the node module's process, which is
    // the thing nodeModuleReachable actually claims to report. Three answers,
    // not two: Unknown is not Gone, and must never be treated as one.
    enum class ProcessEvidence { Alive, Gone, Unknown };

public slots:
    // Overrides of the pure-virtual slots generated from the .rep.
    void startBlockchain() override;
    void stopBlockchain() override;
    void restartBlockchain() override;
    void resetDatabase(QString path) override;
    void refreshAccounts() override;
    QVariantMap getBalance(QString addressHex) override;
    QVariantMap transferFunds(QString fromKeyHex, QString toKeyHex, QString amountStr) override;
    QVariantMap claimLeaderRewards() override;
    QVariantMap getCryptarchiaInfo() override;
    QVariantMap getTimeInfo() override;
    QVariantMap getBlock(QString headerIdHex) override;
    QVariantMap getTransaction(QString txHashHex) override;
    QVariantMap findTransactionInBlocks(QString txHashHex) override;
    QVariantMap getPeerId() override;
    QVariantMap getClaimableVouchers() override;
    QVariantMap generateConfig(QString outputPath, QStringList initialPeers, int netPort,
                       int blendPort, QString httpAddr, QString externalAddress,
                       bool noPublicIpCheck, int deploymentMode,
                       QString deploymentConfigPath, bool newNode) override;
    QVariantMap getNotes(QString walletAddressHex, QString optionalTipHex) override;
    QVariantMap channelDepositWithNotes(QString channelIdHex,
                                    QStringList inputNoteIdHexes,
                                    QString metadataBase58,
                                    QString changePublicKeyHex,
                                    QStringList fundingPublicKeyHexes,
                                    QString maxTxFee,
                                    QString optionalTipHex) override;
    QVariantMap channelInscribe(QString requestJson) override;
    QVariantMap channelWithdraw(QString requestJson) override;
    QVariantMap channelKeygen(QString keyPath) override;
    QVariantMap channelKeyIdent(QString keyPath) override;
    QVariantMap getGasPrices() override;
    QVariantMap sdpGetDeclarations() override;
    QVariantMap sdpGetSnapshot() override;
    QVariantMap sdpGetFinalizedDeclarations(QString serviceType) override;
    QVariantMap sdpPostDeclaration(QString requestJson) override;
    QVariantMap sdpPostActivity(QString requestJson) override;
    QVariantMap sdpPostWithdrawal(QString requestJson) override;
    QVariantMap setNodeAutostart(bool enabled) override;
    QVariantMap getNodeAutostart() override;
    QVariantMap lezGetAccountBalance(QString accountBase58) override;
    QVariantMap powSetMaxThreads(QString maxThreads) override;
    QVariantMap inspectFile(QString path) override;
    QVariantMap imagePreviewFromHex(QString hex) override;
    QVariantMap lezAccount() override;
    QVariantMap lezCreateAccount() override;
    QVariantMap backupLezAccount(QString destinationPath) override;
    QVariantMap lezDepositRecipient(QString recipient) override;
    QVariantMap lezNetwork() override;
    QVariantMap lezSetRpcUrl(QString url) override;
    QVariantMap lezSendPrepare(QString recipient, QString amount, QString key) override;
    QVariantMap lezSendSubmit(QString recipient, QString amount, QString key, QString maxFee) override;
    QVariantMap lezSendStatus(QString txHash) override;
    void lezNetworkAsync(QString requestId) override;
    void lezSetRpcUrlAsync(QString requestId, QString url) override;
    void lezGetAccountBalanceAsync(QString requestId, QString accountBase58) override;
    void lezDepositRecipientAsync(QString requestId, QString recipient) override;
    void lezSendPrepareAsync(QString requestId, QString recipient, QString amount, QString key) override;
    void lezSendSubmitAsync(QString requestId, QString recipient, QString amount, QString key, QString maxFee) override;
    void lezSendStatusAsync(QString requestId, QString txHash) override;
    QVariantMap createAccount(QString title) override;
    QVariantMap setAccountLabel(QString address, QString label) override;
    QVariantMap qrMatrix(QString text) override;
    QVariantMap aboutInfo() override;
    QVariantMap checkForUpdate() override;
    QVariantMap startUpdate() override;
    QVariantMap pendingAccountsInfo() override;
    // Folder of the current user config (where keystore.yaml lives).
    [[nodiscard]] QString configDir() const;
    QVariantMap powStartMining() override;
    QVariantMap powStopMining() override;
    QVariantMap powClaimableRewards() override;
    QVariantMap powClaim(QString claimAddressHex) override;
    QVariantMap powStartAutoClaim() override;
    QVariantMap powStopAutoClaim() override;
    QVariantMap getConfigWalletKeys(QString configPath) override;
    QVariantMap getPowConfig(QString configPath) override;
    void refreshAccountRoles();
    QVariantMap powConfigure(QString configPath, QString configJson) override;
    QVariantMap powConfigureAndRestart(QString configJson) override;
    QVariantMap backupKeystore(QString destinationPath) override;
    QVariantMap showInFolder(QString path) override;
    QVariantMap getKeystoreKeys(QString configPath) override;


public:
    void setModuleContext(const QString& modulePath);
    void setClaimHistoryFilter(int mode) override;
    void setMiningHistoryFilter(int mode) override;
    void clearBlocks() override;
    void copyToClipboard(QString text) override;

private:
    QVariantMap invokeJsonMethod(const QString& method, const QVariantList& args);
    // A node the module kept running while this UI was reloaded: take it over
    // instead of offering Start Node for a node that is already up.
    void adoptRunningNode();
    void completeNodeAdoption(const QString& configPath);
    bool m_moduleAutostart = false; // last known module autostart flag (set/get)
    QString m_lezRpcUrl = QStringLiteral("https://testnet.lez.logos.co/");
    // windows.15: LEZ version of the RPC in use ("0.3" / "0.4"), probed once per URL.
    QString m_lezVersion;
    QString m_lezVersionUrl;
    QString m_lezRpcChannelId;
    // Cached getZoneId per RPC URL (64-char hex).
    QString m_lezZoneId;
    QString m_lezZoneIdUrl;
    int m_lezRpcTimeoutMs = 15000;
    // windows.5: the LEZ 0.4 deposit format is only used once recent deposits on
    // the chain show it is the one the live sequencer credits.
    qint64 m_lezFormatOkUntilMs = 0;
    qint64 m_lezFormatBadUntilMs = 0;
    QString m_lezFormatWhy;
    // Non-blocking LEZ RPC cancellation token, in-flight batch coalescing, and active reply tracking.
    struct LezCancelToken;
    struct LezNetworkBatch;
    struct LezFormatBatch;
    using LezRpcCallback = std::function<void(bool ok, const QJsonObject& reply,
                                              const QByteArray& raw, const QString& error)>;
    std::shared_ptr<LezNetworkBatch> m_lezNetworkBatch;
    std::shared_ptr<LezFormatBatch> m_lezFormatBatch;
    QVector<QPointer<QNetworkReply>> m_lezActiveReplies;
    QString m_lezPrepareReqId;
    std::shared_ptr<LezCancelToken> m_lezPrepareCancel;
    QString m_lezDepositReqId;
    std::shared_ptr<LezCancelToken> m_lezDepositCancel;
    void abortAllLezReplies();
    void lezNetworkFetch(std::function<void(const QVariantMap&)> callback);
    // 1 confirmed, 0 not (why), -1 still reading deposits from the chain (why = progress).
    void lezDepositFormatStateAsync(std::function<void(int state, const QString& why)> callback);
    // windows.6: LEZ 0.4 bridge deposits on final L1 blocks, account id ->
    // key commitment, so a deposit can credit any account that was credited
    // through the bridge before, without its public key. Filled in the
    // background, one asynchronous get_blocks slice at a time; kept in the
    // app settings per channel.
    lezkeys::DepositIndex m_lezIndex;
    QString m_lezIndexChannel;   // channel the index belongs to
    bool m_lezIndexLoaded = false;
    bool m_lezIndexBusy = false; // a get_blocks slice is in flight
    QString m_lezIndexError;     // last read error ("" = fine)
    qint64 m_lezIndexWantedUntilMs = 0; // keep following the LIB until then
    quint64 m_lezIndexLib = 0;
    void lezIndexEnsureLoaded();
    void lezIndexSave();
    void lezIndexKick();
    void lezIndexStep();
    [[nodiscard]] quint64 lezIndexFloor(quint64 lib) const;
    [[nodiscard]] QString lezIndexProgressText() const;
    // getAccount on the LEZ RPC: 1 the account exists, 0 it does not (null), -1 error.
    void lezAccountExistsAsync(const QString& accountBase58,
                               const std::shared_ptr<LezCancelToken>& cancel,
                               std::function<void(int exists, const QString& error)> callback);
    // windows.8: one checked LEZ public send, built but not signed (see .cpp).
    struct LezSendPlan;
    void lezSendPlanAsync(const QString& recipient, const QString& amount, const QString& key,
                          const std::shared_ptr<LezCancelToken>& cancel,
                          std::function<void(bool ok, const LezSendPlan& plan,
                                             QVariantMap out, const QString& error)> callback);
    QString m_lezSentHash;      // last send this session, until LEZ has it
    QString m_lezSentNonce;     // sender nonce it used
    bool m_lezSendBusy = false;
    // Account id (base58) of an x-only key on the LEZ the RPC runs.
    QString lezAccountIdText(const std::array<uint8_t, 32>& xonly) const;
    [[nodiscard]] QString lezRpcUrl() const;
    static bool lezRpcUrlAllowed(const QString& text);
    void lezRpcAsync(const QString& method, const QJsonArray& params,
                     const std::shared_ptr<LezCancelToken>& cancel,
                     LezRpcCallback callback,
                     const QString& urlOverride = QString());
    // The plugin folder from the host (setModuleContext). Image previews are
    // cached under it because the QML sandbox only loads files from there.
    QString m_modulePath;
    [[nodiscard]] QString cacheImageBytes(const QByteArray& bytes, const QString& kind);
    QNetworkAccessManager* m_net = nullptr;
    void fetchBalancesForAccounts(const QStringList& list);
    // Re-reads every tracked balance, throttled. Without this walletFunded is a
    // snapshot from node-start and the lifecycle lane never leaves "Fund your
    // wallet", however much the node pays in afterwards.
    void refreshBalancesIfStale();
    QElapsedTimer m_balancesSampled;
    void setError(const QString& message);
    void refreshBlendRole();
    void refreshStake();
    void clearStake();
    void refreshNetwork();
    void clearNetwork();
    void refreshChainId();
    // Reads pow.auto_claim.targets out of the config so the switch can report
    // auto-claim the node armed itself, which is how most of them are armed —
    // the UI's own start/stop calls are a runtime override on top. Only used
    // when pow_status cannot be read; the node's own answer wins over the file.
    void seedAutoClaimFromConfig();
    // Applies that reading once the chain is online. Deferred rather than done
    // at Running because the node's PoW service waits for online too, and the
    // wait is not short: a whole hour of ProlongedBootstrapPeriod is normal, and
    // a switch reading On through it describes nothing that exists yet.
    void applyAutoClaimSeed(bool modeOnline);

    // ---- Claims: the app's own tally of settled rewards, staking and mining ----
    // A block the processed-block stream delivered that might carry a claim,
    // waiting for its events to be fetched. Lives in the ledger so it survives
    // a stop.
    using PendingBlock = ClaimLedger::Pending;
    // What each claim in a block could pay, keyed by transaction hash, or by
    // beneficiary for a raw block that has none (get_blocks). Empty if the
    // block holds no claim of either kind. Finding claims needs only the opcode
    // — no wallet keys — which is what lets a block be judged the moment it
    // arrives rather than kept on the chance it might matter.
    [[nodiscard]] static QHash<QString, PendingBlock::TxClaim> claimPayeesByTx(
        const QJsonObject& block);
    // Parses one processed-block event and queues the block if it could hold a
    // claim. Parsing ONLY: this runs inside the module's own delivery path, so
    // it must not make a module call.
    void noteProcessedBlock(const QString& eventJson);
    // Queues our claims from immutable blocks the stream never delivered to
    // this app — it was closed, reinstalled, or the node restarted past them.
    // One slot window per poll, resuming from the ledger's scanned slot.
    void catchUpClaims();
    // Whether `candidate` is the block at `slot` with `parent`. NotThisBlock is
    // the node's answer (not found, or a different block) and is safe to give
    // up on after retries; Unavailable is anything else, and must be retried.
    // Blocks in a nested event loop — check stillRunning after.
    enum class BlockCheck { Verified, NotThisBlock, Unavailable };
    [[nodiscard]] BlockCheck checkBlockId(const QString& candidate, quint64 slot,
                                          const QString& parent);
    // Fetches events for queued blocks and records the claims that are ours.
    // Driven from the status poll for the same reason refreshStake is.
    void drainClaimEvents();
    void recordClaimsFrom(const QString& eventsJson, const PendingBlock& block);
    // Notes a claim this app just sent, so the views can say it is in flight
    // before the chain has anything to say about it. Takes the module's reply
    // verbatim; a reply that is not a transaction hash is ignored.
    void noteSubmittedClaim(ClaimLedger::Kind kind, const QVariantMap& reply);
    // Opens the ledger once the node has said which chain it is on — the file
    // is discarded when that disagrees with what it was written against.
    void loadClaimLedger();
    void publishClaims();
    // Writes records and the pending queue together — they are one state, and a
    // queue that outlived its records would re-count what they already hold.
    // Throttled unless forced; force on the way out of Running. A throttled
    // save marks the ledger dirty and the next status poll writes it.
    void saveClaims(bool force = false);
    [[nodiscard]] QString claimLedgerPath() const;
    // The chain this ledger belongs to. chain_id alone is a release string —
    // "0.3.0-rc.3" — so a devnet rebuilt at the same release would inherit the
    // previous chain's totals. Pairing it with the genesis block id makes the
    // identity actually unique to a chain.
    [[nodiscard]] QString chainIdentity();
    void refreshGenesisId();
    // TODO(logos-co/logos-liblogos#219): both of these go away when liblogos
    // publishes its per-module stats to modules. It already measures them — the
    // same figures Basecamp's Core Inspector shows — but only a host can read
    // them, so until then this resolves the node module's PID through
    // modules_state and samples it here with the library liblogos itself uses.
    void resolveNodePid();
    void refreshResourceUsage();
    // Disk is NOT part of that TODO: nothing in the stack measures it, so this
    // stays once liblogos exposes CPU and memory.
    [[nodiscard]] QString nodeFolder() const;
    // The directory the chain database actually sits in, which is not the same
    // place in both layouts — see the .cpp.
    [[nodiscard]] QString nodeDatabaseDir() const;
    // The keystore for the current config, or empty when there is none. Looks
    // beside the config before it looks beside the node's data: the file is
    // written when the config is generated, and the data directory only exists
    // once the node has run — waiting for that would put the backup out of
    // reach for the whole of setup, which is when it matters most.
    [[nodiscard]] QString nodeKeystorePath() const;
    // Re-derives keysBackedUp from what was persisted for the current config.
    void refreshKeysBackedUp();
    [[nodiscard]] static QString keysBackedUpSettingsKey();
    void markKeysBackedUp();
    // Fills bootstrapPeers from the module's own metadata. Quiet on failure —
    // an empty list is a state the UI already handles (it drops Quick start),
    // and is not worth refusing to start over.
    void loadBootstrapPeers(const QVariantMap& metadata);
    // Fills lezChannelId from the same metadata. A malformed value is dropped,
    // not passed on: the field validates it the moment it lands, so a preset
    // that cannot pass is only a value the operator has to clear again.
    void loadLezChannelId(const QVariantMap& metadata);
    // Where a new node would go — <root>/node-2, then node-3. Private: the
    // view asks for "a new node", not for a path.
    [[nodiscard]] QString nextNodeFolder() const;
    void refreshDiskUsage();
    // Re-checked AFTER every blocking module call, not just before one. See the
    // definition: the sync call spins a nested event loop, so a stop can run to
    // completion while the reply is in flight.
    [[nodiscard]] bool stillRunning() const;
    const Rule* diagnoseNode() const; // cached; call this
    bool moduleIsAlive();
    // True when the node's log has been written to since the last look, which
    // proves the process is alive however unreachable it is over the transport.
    bool nodeLogAdvanced();
    // Whether the module's PROCESS exists, asked of the OS rather than of the
    // transport. This is the authority on "is the module gone": a module buried
    // under a block backlog answers no call and passes no probe while its
    // process is plainly there, and QtRO cannot tell that apart from a crash.
    ProcessEvidence nodeProcessEvidence();
    // The whole verdict, in one place: probe, then the OS, then the log. Every
    // caller of declareModuleGone() goes through this.
    bool moduleConfirmedGone();
    // Record that the module's process is gone: one place, so the poll path and
    // the liveness timer cannot drift into telling different stories.
    void declareModuleGone();
    const Rule* scanNodeLog() const;
    // The newest kLogTailBytes of the node log, line by line, oldest first.
    QStringList nodeLogTailLines() const;
    // Whether the node logged its own shutdown since this run started.
    bool nodeShutDownItself() const;
    QDateTime m_runStartedAt;
    bool m_selfStopTried = false;
    // Why the node stopped by itself, said once the reconciling stop lands.
    QString m_selfStopReason;
    QString newestNodeLogPath() const;

    // One reading of the node's `mode`, debounced. Rising is immediate — good
    // news needs no confirming — while a fall needs three consecutive readings,
    // so one blip cannot reset a clock that has been running for hours.
    void applyOnlineReading(bool modeOnline);
    void startUptime();
    void stopUptime();

    mutable QElapsedTimer m_diagnosisAge;
    mutable const Rule* m_lastDiagnosis = nullptr;

    // Monotonic on purpose: an NTP step or a manual clock change must not make
    // the node look like it has been up for a day, or for negative time.
    // Validity IS the online state: there is no separate flag to disagree with.
    QElapsedTimer m_uptime;
    QTimer* m_uptimeTimer = nullptr;
    int m_offlineReadings = 0;
    int m_consecutivePollFailures = 0;
    // Last mtime seen on the node's log, for nodeLogAdvanced().
    QDateTime m_lastNodeLogWrite;
    // Previous claimable reading, for powActive. -1 means nothing read yet, which
    // is not the same as a count of zero and must not be mistaken for one.
    int m_lastClaimableTickets = -1;
    // Since the claimable count last moved in either direction, for powActive.
    QElapsedTimer m_sinceClaimableMoved;
    void noteClaimableReading(int tickets);
    void restartClaimStallWatch();

    // Asks whether the module is still there while the node is meant to be up.
    // The status poll only runs once the node reaches Running, so without this
    // a module that dies mid-start is never contradicted by anything.
    QTimer* m_livenessTimer = nullptr;
    QTimer* m_adoptTimer = nullptr;
    bool m_adoptPollInFlight = false;
    bool m_autostartQueried = false;
    // Consecutive probe misses. Reset by a successful probe and by any block
    // arriving, since a module pushing blocks is alive whatever the probe says.
    int m_livenessMisses = 0;

    LogosAPI* m_logosAPI = nullptr;
    LogosAPIClient* m_blockchainClient = nullptr;
    // TODO(logos-co/logos-liblogos#219): scaffolding for the CPU/memory tiles.
    // The PID belongs to the module's process, not the node, so it outlives a
    // node stop/start and is only re-resolved when sampling starts failing.
    LogosAPIClient* m_modulesStateClient = nullptr;
    qint64 m_nodePid = 0;
    int m_pidLookupFailures = 0;
    // Whether a CPU sample has been taken for the current PID. The first one of
    // any process has nothing to diff against and reports 0.0.
    bool m_cpuSampledOnce = false;
    // When the data-dir walk last ran. Invalid until the first one.
    QElapsedTimer m_diskSampled;
    QVariantMap readAccountRoles(const QString& configPath);
    // Public-half keystore titles, or empty. Never fails loudly: titles are
    // decoration and the keystore is expected to become password-protected.
    // Republishes accountRows from the model. Called after anything that
    // changes which addresses exist or what they are called.
    void publishAccountRows();
    void publishAccountBalances();
    // One reading of pow_claimable_rewards, straight onto the properties above.
    void pollClaimableRewards();
    // One reading of pow_status. Rides the status poll rather than the claimable
    // timer: that timer only runs while the app believes mining is on, which is
    // exactly the belief this call exists to correct.
    void pollPowStatus();
    // The node's PoW service does not read its inbox until the chain has first
    // gone online, and the module waits on it with no timeout, on its own thread:
    // a pow_* call before then stalls every other call and every event, blocks
    // included. Latched per run; the service keeps answering after that.
    bool m_powServiceUp = false;
    // The last status poll's mode was Online.
    bool m_chainOnline = false;
    void stopNode(bool evenIfStopped = false);
    void finishStop();
    // restartBlockchain's start, due once its stop lands.
    bool m_restartPending = false;
    // resetDatabase's delete, due between that stop and that start.
    bool m_resetDatabasePending = false;
    QString m_resetDatabasePath;
    bool removeNodeDatabase();
    bool m_resumeMining = false;
    // Resolves miningActive/autoClaimArmed from the readback when there is one
    // and from the intent flags when there is not. Called from both sides so the
    // two can never disagree about which source is in force.
    void publishPowState();
    // Last readback. Meaningless unless powStatusKnown().
    bool m_powIsMining = false;
    bool m_powAutoClaimArmed = false;
    // There is at least one claim target and every one of them has reached its
    // threshold — the node's own reason for standing auto-claim down.
    bool m_powEveryTargetReached = false;

    QTimer* m_claimablePollTimer = nullptr;

    AccountsModel* m_accountsModel = nullptr;
    BlockModel* m_blockModel = nullptr;
    ClaimsModel* m_claimsModel = nullptr;
    ClaimsModel* m_miningClaimsModel = nullptr;
    // Wallet addresses as the node reports them, normalised for comparison
    // against the claim beneficiaries named in incoming blocks.
    QSet<QString> m_knownAddresses;

    // windows.17: accounts created while the node runs. The node only learns
    // keys when it starts (0.3.4 has no runtime add), so until then they are
    // listed from here, and transfers paying them are tallied off the block
    // stream so the user sees what arrived. Persisted in the app settings.
    struct PendingIncoming {
        quint64 lepta = 0;
        quint64 firstSlot = 0;
        QStringList seen; // "txhash:index", so a re-delivered block counts once
    };
    QHash<QString, qint64> m_pendingAccounts; // normalised pk -> created (ms)
    QHash<QString, PendingIncoming> m_pendingIncoming;
    bool m_pendingLoaded = false;
    void loadPendingAccounts();
    void savePendingAccounts();
    void notePendingIncoming(const QJsonObject& block);

    ClaimLedger m_claims;
    bool m_claimsLoaded = false;
    // When the ledger last reached disk. Throttles the rewrite-whole save so a
    // replay that finds many claims does not pay for one write per claim.
    QElapsedTimer m_claimsSaved;
    // A save was skipped by the throttle and memory is ahead of the file.
    bool m_claimsDirty = false;
    // LIB block id and slot from the last status poll that reported them.
    QString m_libId;
    quint64 m_libIdSlot = 0;
    // Slots the next catch-up asks for; widened past a gap with no blocks.
    quint64 m_catchUpSpan = 2000; // kCatchUpSlotsPerPoll
    // The block the node said is not the one we need, and polls spent on it.
    quint64 m_catchUpStuckSlot = 0;
    int m_catchUpStuckAttempts = 0;
    // Last slot whose check failed without an answer; warns once per slot.
    quint64 m_catchUpUnavailableSlot = 0;
    // Genesis block id, fetched once per run. Empty when the node could not be
    // asked — the guard then falls back to chain_id alone, which is what it
    // used to be, rather than refusing to open the ledger at all.
    QString m_genesisId;
    QVector<PendingBlock> m_pendingEventBlocks;
    // The last irreversible slot, straight off the processed-block stream. What
    // decides whether a recorded claim is counted yet.
    quint64 m_libSlot = 0;
    // A block carrying our claims arrived without a header id, so it could not
    // be queued. Latched: the schema does not change mid-run.
    bool m_warnedBlockIdMissing = false;
    // The config names accounts for auto-claim to pay, read once when the node
    // starts. The node reads its pow section at that same moment and not again,
    // so re-reading the file later would report intent the node never saw.
    bool m_autoClaimConfigured = false;
    // The switch was used this run, so the config no longer decides it. Without
    // this, the seed below would undo a stop the user had just asked for.
    bool m_autoClaimUserToggled = false;

    static const QString BLOCKCHAIN_MODULE_NAME;
    // TODO(logos-co/logos-liblogos#219): only reached for the PID behind the
    // CPU/memory tiles.
    static const QString MODULES_STATE_MODULE_NAME;
    // One-click update helpers.
    QString updaterScriptPath() const;
    QString basecampUserDir() const;
    QString stagedUpdaterScript(QString* error) const;
    bool m_updateCheckRunning = false;
};

#endif // BLOCKCHAIN_BACKEND_H
