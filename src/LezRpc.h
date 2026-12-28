#pragma once

// LEZ JSON-RPC URL validation and HTTP POST transport helper.
//
// Enforces SSRF protections on LEZ RPC endpoints:
//   - Only public https:// URLs (rejecting userinfo, fragments, localhost,
//     and non-global IPv4/IPv6 literals) or local loopback http://
//     (localhost, 127.0.0.1, [::1]) for a local sequencer.
//   - Automatic HTTP redirects are disabled (ManualRedirectPolicy) and any
//     3xx response is rejected with an explicit error so signed transactions
//     and RPC payloads are never redirected to another host.

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

class QNetworkAccessManager;

namespace lezrpc {

bool urlAllowed(const QString& text);

bool post(QNetworkAccessManager* net,
          const QString& rpcUrl,
          const QString& method,
          const QJsonArray& params,
          QJsonObject* reply,
          QByteArray* raw,
          QString* error,
          int timeoutMs = 15000);

} // namespace lezrpc
