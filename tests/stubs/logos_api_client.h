#pragma once
#include "logos_api.h"
#include <functional>
#include <QObject>
#include <QString>
#include <QVariant>
#include <QVariantList>

class LogosObject;

class LogosAPIClient {
public:
    virtual ~LogosAPIClient() = default;
    virtual LogosObject* requestObject(const QString& /*moduleName*/, Timeout /*timeout*/ = Timeout()) {
        return nullptr;
    }
    virtual void onEvent(QObject* /*origin*/, const QString& /*eventName*/,
                         std::function<void(const QString&, const QVariantList&)> /*cb*/) {}
    virtual void onEvent(QObject* /*origin*/, QObject* /*dest*/, const QString& /*eventName*/,
                         std::function<void(const QString&, const QVariantList&)> /*cb*/) {}
    virtual QVariant invokeRemoteMethod(const QString& /*moduleName*/, const QString& /*method*/,
                                        const QVariantList& /*args*/ = {},
                                        Timeout /*timeout*/ = Timeout(),
                                        logos::CallError* /*err*/ = nullptr) {
        return QVariant::fromValue(LogosResult{false, QVariant(), QStringLiteral("stub")});
    }
    template <typename... Args>
    QVariant invokeRemoteMethod(const QString& moduleName, const QString& method, Args&&... args) {
        QVariantList list;
        (list.append(QVariant::fromValue(std::forward<Args>(args))), ...);
        const QVariantList& constList = list;
        return invokeRemoteMethod(moduleName, method, constList, Timeout(),
                                  static_cast<logos::CallError*>(nullptr));
    }
    virtual void invokeRemoteMethodAsync(const QString& /*moduleName*/, const QString& /*method*/,
                                         const QVariantList& /*args*/,
                                         std::function<void(QVariant)> cb,
                                         Timeout /*timeout*/ = Timeout()) {
        if (cb)
            cb(QVariant::fromValue(LogosResult{false, QVariant(), QStringLiteral("stub")}));
    }
};
