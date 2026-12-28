#pragma once
#include <QString>
#include <QVariant>
#include <QVariantList>

struct LogosResult {
    bool success = false;
    QVariant value;
    QVariant error;
};
Q_DECLARE_METATYPE(LogosResult)

struct Timeout {
    int ms = 20000;
    explicit Timeout(int milliseconds = 20000) : ms(milliseconds) {}
};

namespace logos {
struct CallError {
    std::string code;
    std::string message;
    bool ok() const { return code.empty(); }
};
} // namespace logos

class LogosAPIClient;

class LogosAPI {
public:
    virtual ~LogosAPI() = default;
    virtual LogosAPIClient* getClient(const QString& /*moduleName*/) { return nullptr; }
};
