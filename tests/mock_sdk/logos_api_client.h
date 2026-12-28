#pragma once
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <functional>
#include <string>

class LogosObject;

struct Timeout {
    int ms = 20000;
    constexpr Timeout() = default;
    constexpr explicit Timeout(int milliseconds) : ms(milliseconds) {}
};

struct LogosResult {
    bool success = false;
    QVariant value;
    QVariant error;
};
Q_DECLARE_METATYPE(LogosResult)

namespace logos {
struct CallError {
    std::string code;
    std::string message;
    bool ok() const { return code.empty(); }
};
} // namespace logos

class LogosAPIClient {
public:
    using SyncHandler = std::function<QVariant(const QString& module,
                                               const QString& method,
                                               const QVariantList& args,
                                               Timeout timeout,
                                               logos::CallError* err)>;
    using AsyncHandler = std::function<void(const QString& module,
                                            const QString& method,
                                            const QVariantList& args,
                                            std::function<void(QVariant)> callback,
                                            Timeout timeout)>;
    using EventHandler = std::function<void(const QString& eventName, const QVariantList& data)>;

    virtual ~LogosAPIClient() = default;

    SyncHandler syncHandler;
    AsyncHandler asyncHandler;
    EventHandler processedBlockHandler;

    LogosObject* requestObject(const QString& /*module*/, Timeout /*timeout*/ = Timeout());

    void onEvent(LogosObject* /*obj*/, const QString& eventName, EventHandler cb) {
        if (eventName == QLatin1String("processedBlock"))
            processedBlockHandler = std::move(cb);
    }

    // Overload 1: (module, method, QVariantList, Timeout, CallError*)
    QVariant invokeRemoteMethod(const QString& module,
                                const QString& method,
                                const QVariantList& args,
                                Timeout timeout = Timeout(),
                                logos::CallError* err = nullptr) {
        return syncHandler ? syncHandler(module, method, args, timeout, err) : QVariant();
    }

    // Overload 2: (module, method)
    QVariant invokeRemoteMethod(const QString& module, const QString& method) {
        return invokeRemoteMethod(module, method, QVariantList{}, Timeout(), nullptr);
    }

    // Overload 3: variadic args (e.g. (module, method, arg1, arg2, ...))
    template <typename First, typename... Rest,
              typename = std::enable_if_t<
                  !std::is_same_v<std::decay_t<First>, QVariantList> &&
                  !std::is_same_v<std::decay_t<First>, Timeout>>>
    QVariant invokeRemoteMethod(const QString& module,
                                const QString& method,
                                First&& first,
                                Rest&&... rest) {
        QVariantList args;
        args.append(QVariant::fromValue(std::forward<First>(first)));
        (args.append(QVariant::fromValue(std::forward<Rest>(rest))), ...);
        return invokeRemoteMethod(module, method, args, Timeout(), nullptr);
    }

    void invokeRemoteMethodAsync(const QString& module,
                                 const QString& method,
                                 const QVariantList& args,
                                 std::function<void(QVariant)> callback,
                                 Timeout timeout = Timeout()) {
        if (asyncHandler)
            asyncHandler(module, method, args, std::move(callback), timeout);
        else if (callback)
            callback(QVariant());
    }
};
