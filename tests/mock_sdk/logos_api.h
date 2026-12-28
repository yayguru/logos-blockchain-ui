#pragma once
#include <QHash>
#include <QString>
#include "logos_api_client.h"

class LogosAPI {
public:
    QHash<QString, LogosAPIClient*> clients;

    LogosAPIClient* getClient(const QString& name) const {
        return clients.value(name, nullptr);
    }
};
