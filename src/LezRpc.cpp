#include "LezRpc.h"

#include <QAbstractSocket>
#include <QEventLoop>
#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace lezrpc {

namespace {

bool isGlobalIPv4(quint32 v4)
{
    if ((v4 & 0xFF000000u) == 0x00000000u) // 0.0.0.0/8 ("this network")
        return false;
    if ((v4 & 0xFF000000u) == 0x0A000000u) // 10.0.0.0/8 (RFC 1918)
        return false;
    if ((v4 & 0xFFC00000u) == 0x64400000u) // 100.64.0.0/10 (RFC 6598 CGNAT)
        return false;
    if ((v4 & 0xFF000000u) == 0x7F000000u) // 127.0.0.0/8 (loopback)
        return false;
    if ((v4 & 0xFFFF0000u) == 0xA9FE0000u) // 169.254.0.0/16 (RFC 3927 link-local)
        return false;
    if ((v4 & 0xFFF00000u) == 0xAC100000u) // 172.16.0.0/12 (RFC 1918)
        return false;
    if ((v4 & 0xFFFFFF00u) == 0xC0000000u) // 192.0.0.0/24 (IETF protocol assignments)
        return false;
    if ((v4 & 0xFFFFFF00u) == 0xC0000200u) // 192.0.2.0/24 (TEST-NET-1)
        return false;
    if ((v4 & 0xFFFF0000u) == 0xC0A80000u) // 192.168.0.0/16 (RFC 1918)
        return false;
    if ((v4 & 0xFFFE0000u) == 0xC6120000u) // 198.18.0.0/15 (benchmarking)
        return false;
    if ((v4 & 0xFFFFFF00u) == 0xC6336400u) // 198.51.100.0/24 (TEST-NET-2)
        return false;
    if ((v4 & 0xFFFFFF00u) == 0xCB007100u) // 203.0.113.0/24 (TEST-NET-3)
        return false;
    if ((v4 & 0xF0000000u) == 0xE0000000u) // 224.0.0.0/4 (multicast)
        return false;
    if ((v4 & 0xF0000000u) == 0xF0000000u) // 240.0.0.0/4 (reserved / broadcast)
        return false;
    return true;
}

bool isGlobalHostAddress(const QHostAddress& addr)
{
    if (addr.isNull() || !addr.isGlobal())
        return false;
    if (addr.isLoopback() || addr.isLinkLocal() || addr.isSiteLocal()
        || addr.isUniqueLocalUnicast() || addr.isMulticast() || addr.isBroadcast()) {
        return false;
    }

    bool okV4 = false;
    const quint32 v4 = addr.toIPv4Address(&okV4);
    if (okV4)
        return isGlobalIPv4(v4);

    if (addr.protocol() == QAbstractSocket::IPv6Protocol) {
        const Q_IPV6ADDR ip6 = addr.toIPv6Address();
        // Reject ::/96 (unspecified, loopback, deprecated IPv4-compatible).
        bool first12Zero = true;
        for (int i = 0; i < 12; ++i) {
            if (ip6[i] != 0) {
                first12Zero = false;
                break;
            }
        }
        if (first12Zero)
            return false;
        // Reject 100::/64 (RFC 6666 discard-only).
        if (ip6[0] == 0x01 && ip6[1] == 0x00 && ip6[2] == 0x00 && ip6[3] == 0x00
            && ip6[4] == 0x00 && ip6[5] == 0x00 && ip6[6] == 0x00 && ip6[7] == 0x00) {
            return false;
        }
        // Reject 2001:db8::/32 (RFC 3849 documentation).
        if (ip6[0] == 0x20 && ip6[1] == 0x01 && ip6[2] == 0x0d && ip6[3] == 0xb8)
            return false;
        // Reject 64:ff9b::/96 and 64:ff9b:1::/48 (NAT64) when embedding non-global IPv4.
        if (ip6[0] == 0x00 && ip6[1] == 0x64 && ip6[2] == 0xff && ip6[3] == 0x9b)
            return false;
        return true;
    }

    return false;
}

bool isAllNumericOrHexLabel(const QString& label)
{
    if (label.isEmpty())
        return false;
    bool allDigits = true;
    for (const QChar ch : label) {
        if (!ch.isDigit()) {
            allDigits = false;
            break;
        }
    }
    if (allDigits)
        return true;
    if (label.startsWith(QLatin1String("0x")) && label.size() > 2) {
        for (int i = 2; i < label.size(); ++i) {
            const QChar ch = label.at(i);
            const bool isHex = ch.isDigit() || (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'));
            if (!isHex)
                return false;
        }
        return true;
    }
    return false;
}

} // namespace

bool urlAllowed(const QString& text)
{
    if (text.isEmpty())
        return false;

    const QUrl url(text, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative())
        return false;

    // Reject userinfo (e.g. https://user:pass@host or https://@host) and fragments.
    if (!url.userInfo().isEmpty() || !url.userName().isEmpty() || !url.password().isEmpty()
        || url.authority(QUrl::FullyEncoded).contains(QLatin1Char('@'))) {
        return false;
    }
    if (url.hasFragment())
        return false;
    if (url.port() == 0)
        return false;

    const QString scheme = url.scheme().toLower();
    const QString host = url.host(QUrl::FullyDecoded).toLower();
    if (host.isEmpty())
        return false;

    if (scheme == QLatin1String("http")) {
        return host == QLatin1String("localhost")
               || host == QLatin1String("127.0.0.1")
               || host == QLatin1String("::1");
    }

    if (scheme != QLatin1String("https"))
        return false;

    // Reject IPv6 zone IDs (only meaningful on link-local/non-global scopes).
    if (host.contains(QLatin1Char('%')))
        return false;

    QString normalizedHost = host;
    while (normalizedHost.endsWith(QLatin1Char('.')))
        normalizedHost.chop(1);
    if (normalizedHost.isEmpty())
        return false;

    // Reject localhost and *.localhost on https://.
    if (normalizedHost == QLatin1String("localhost")
        || normalizedHost.endsWith(QLatin1String(".localhost"))) {
        return false;
    }

    // Parse IP literals with QHostAddress and allow only globally routable addresses.
    QHostAddress addr;
    if (addr.setAddress(normalizedHost) || addr.setAddress(host))
        return isGlobalHostAddress(addr);

    // Reject disguised numeric/hex IPv4 forms (e.g. 2852039166, 0xa9fea9fe, 127.1)
    // whose final label is numeric or 0x-hex (invalid as a public DNS TLD).
    const int lastDot = normalizedHost.lastIndexOf(QLatin1Char('.'));
    const QString tld = lastDot >= 0 ? normalizedHost.mid(lastDot + 1) : normalizedHost;
    if (isAllNumericOrHexLabel(tld))
        return false;

    return true;
}

bool post(QNetworkAccessManager* net,
          const QString& rpcUrl,
          const QString& method,
          const QJsonArray& params,
          QJsonObject* reply,
          QByteArray* raw,
          QString* error,
          int timeoutMs)
{
    auto setErr = [error](const QString& msg) {
        if (error)
            *error = msg;
    };

    if (!urlAllowed(rpcUrl)) {
        setErr(QStringLiteral("The LEZ RPC URL must be a public https URL (or http://localhost)."));
        return false;
    }
    if (!net) {
        setErr(QStringLiteral("LEZ RPC: network manager unavailable."));
        return false;
    }

    QNetworkRequest req{QUrl(rpcUrl, QUrl::StrictMode)};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("logos-blockchain-ui"));
    req.setTransferTimeout(timeoutMs);

    const QJsonObject body{
        { QStringLiteral("jsonrpc"), QStringLiteral("2.0") },
        { QStringLiteral("id"), 1 },
        { QStringLiteral("method"), method },
        { QStringLiteral("params"), params },
    };

    QNetworkReply* r = net->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QEventLoop loop;
    QObject::connect(r, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(timeoutMs + 1000, &loop, &QEventLoop::quit);
    if (!r->isFinished())
        loop.exec();
    if (!r->isFinished()) {
        r->abort();
        r->deleteLater();
        setErr(QStringLiteral("The LEZ RPC did not answer in time."));
        return false;
    }

    const QVariant statusAttr = r->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    const int httpStatus = statusAttr.isValid() ? statusAttr.toInt() : 0;
    const bool isRedirect = (httpStatus >= 300 && httpStatus < 400)
                            || r->attribute(QNetworkRequest::RedirectionTargetAttribute).isValid();
    if (isRedirect) {
        r->deleteLater();
        setErr(httpStatus >= 300 && httpStatus < 400
                   ? QStringLiteral("LEZ RPC: HTTP redirects are not allowed (HTTP %1).").arg(httpStatus)
                   : QStringLiteral("LEZ RPC: HTTP redirects are not allowed."));
        return false;
    }

    const QByteArray data = r->readAll();
    const QString netError = r->error() == QNetworkReply::NoError ? QString() : r->errorString();
    r->deleteLater();
    if (!netError.isEmpty() && data.isEmpty()) {
        setErr(QStringLiteral("LEZ RPC: ") + netError);
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) {
        setErr(QStringLiteral("LEZ RPC: unexpected answer"));
        return false;
    }
    if (reply)
        *reply = doc.object();
    if (raw)
        *raw = data;
    return true;
}

} // namespace lezrpc
