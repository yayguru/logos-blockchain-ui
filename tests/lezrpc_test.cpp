// LEZ RPC URL validation and HTTP redirect rejection tests.
// Build and run:
//   g++ -std=c++17 -O1 -fPIC -I src tests/lezrpc_test.cpp src/LezRpc.cpp $(pkg-config --cflags --libs Qt6Core Qt6Network) -o /tmp/lezrpc_test && /tmp/lezrpc_test

#include "LezRpc.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QTcpServer>
#include <QTcpSocket>

#include <cstdio>

static int fails = 0;

static void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++fails;
}

static bool testRedirectCode(int statusCode,
                             const char* reasonPhrase,
                             bool managerManualPolicy,
                             bool withJsonBody)
{
    int targetHits = 0;
    QTcpServer targetServer;
    if (!targetServer.listen(QHostAddress::LocalHost, 0))
        return false;
    QObject::connect(&targetServer, &QTcpServer::newConnection, [&]() {
        while (QTcpSocket* sock = targetServer.nextPendingConnection()) {
            ++targetHits;
            QObject::connect(sock, &QTcpSocket::readyRead, [sock]() {
                sock->readAll();
                const QByteArray body = R"({"jsonrpc":"2.0","id":1,"result":"redirected"})";
                const QByteArray resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                    "Connection: close\r\n\r\n" + body;
                sock->write(resp);
                sock->disconnectFromHost();
            });
            QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        }
    });

    QTcpServer redirectServer;
    if (!redirectServer.listen(QHostAddress::LocalHost, 0))
        return false;
    const QByteArray location =
        QStringLiteral("http://127.0.0.1:%1/redirected").arg(targetServer.serverPort()).toUtf8();
    QObject::connect(&redirectServer, &QTcpServer::newConnection, [&]() {
        while (QTcpSocket* sock = redirectServer.nextPendingConnection()) {
            QObject::connect(sock, &QTcpSocket::readyRead, [sock, statusCode, reasonPhrase, location, withJsonBody]() {
                sock->readAll();
                const QByteArray body = withJsonBody
                                            ? QByteArray(R"({"jsonrpc":"2.0","id":1,"result":"should-ignore"})")
                                            : QByteArray("Redirecting");
                const QByteArray resp =
                    "HTTP/1.1 " + QByteArray::number(statusCode) + " " + reasonPhrase + "\r\n"
                    "Location: " + location + "\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                    "Connection: close\r\n\r\n" + body;
                sock->write(resp);
                sock->disconnectFromHost();
            });
            QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        }
    });

    QNetworkAccessManager net;
    if (managerManualPolicy)
        net.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);

    const QString url = QStringLiteral("http://127.0.0.1:%1/").arg(redirectServer.serverPort());
    QJsonObject reply;
    QByteArray raw;
    QString err;
    const bool ok = lezrpc::post(&net, url, QStringLiteral("sendTransaction"),
                                 QJsonArray{ QStringLiteral("signed-tx-payload") },
                                 &reply, &raw, &err, 5000);
    QCoreApplication::processEvents();
    const QString expectedCode = QString::number(statusCode);
    return !ok
           && targetHits == 0
           && err.contains(QStringLiteral("redirect"), Qt::CaseInsensitive)
           && err.contains(expectedCode);
}

static bool testOkJsonRpc()
{
    QTcpServer okServer;
    if (!okServer.listen(QHostAddress::LocalHost, 0))
        return false;
    QObject::connect(&okServer, &QTcpServer::newConnection, [&]() {
        while (QTcpSocket* sock = okServer.nextPendingConnection()) {
            QObject::connect(sock, &QTcpSocket::readyRead, [sock]() {
                sock->readAll();
                const QByteArray body = R"({"jsonrpc":"2.0","id":1,"result":"0.4"})";
                const QByteArray resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                    "Connection: close\r\n\r\n" + body;
                sock->write(resp);
                sock->disconnectFromHost();
            });
            QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        }
    });

    QNetworkAccessManager net;
    net.setRedirectPolicy(QNetworkRequest::ManualRedirectPolicy);

    const QString url = QStringLiteral("http://127.0.0.1:%1/").arg(okServer.serverPort());
    QJsonObject reply;
    QByteArray raw;
    QString err;
    const bool ok = lezrpc::post(&net, url, QStringLiteral("getChannelId"),
                                 QJsonArray{}, &reply, &raw, &err, 5000);
    return ok && err.isEmpty() && reply.value(QStringLiteral("result")).toString() == QLatin1String("0.4")
           && !raw.isEmpty();
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // Allowed public https URLs
    check(lezrpc::urlAllowed(QStringLiteral("https://testnet.lez.logos.co/")),
          "allows public https testnet URL");
    check(lezrpc::urlAllowed(QStringLiteral("https://testnet.lez.logos.co:8443/rpc")),
          "allows public https URL with port and path");
    check(lezrpc::urlAllowed(QStringLiteral("https://1.1.1.1/")),
          "allows public global IPv4 https URL");
    check(lezrpc::urlAllowed(QStringLiteral("https://[2606:4700:4700::1111]/")),
          "allows public global IPv6 https URL");

    // Allowed local loopback http URLs
    check(lezrpc::urlAllowed(QStringLiteral("http://127.0.0.1:8080")),
          "allows loopback http://127.0.0.1:<port>");
    check(lezrpc::urlAllowed(QStringLiteral("http://127.0.0.1:8080/")),
          "allows loopback http://127.0.0.1:<port>/");
    check(lezrpc::urlAllowed(QStringLiteral("http://localhost:3040")),
          "allows loopback http://localhost:<port>");
    check(lezrpc::urlAllowed(QStringLiteral("http://[::1]:3040/")),
          "allows loopback http://[::1]:<port>/");

    // Rejected link-local / cloud metadata
    check(!lezrpc::urlAllowed(QStringLiteral("https://169.254.169.254/")),
          "rejects https://169.254.169.254/");
    check(!lezrpc::urlAllowed(QStringLiteral("https://169.254.169.254/latest/meta-data/")),
          "rejects AWS metadata endpoint over https");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[fe80::1]/")),
          "rejects IPv6 link-local fe80::/10");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[fe80::1%25eth0]/")),
          "rejects IPv6 link-local with zone ID");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[::ffff:169.254.169.254]/")),
          "rejects IPv4-mapped IPv6 link-local");

    // Rejected RFC1918 private and non-global IPv4/IPv6
    check(!lezrpc::urlAllowed(QStringLiteral("https://10.0.0.1/")),
          "rejects RFC1918 10.0.0.0/8");
    check(!lezrpc::urlAllowed(QStringLiteral("https://172.16.0.1/")),
          "rejects RFC1918 172.16.0.0/12");
    check(!lezrpc::urlAllowed(QStringLiteral("https://172.31.255.254/")),
          "rejects RFC1918 172.31.255.254");
    check(!lezrpc::urlAllowed(QStringLiteral("https://192.168.1.1/")),
          "rejects RFC1918 192.168.0.0/16");
    check(!lezrpc::urlAllowed(QStringLiteral("https://0.0.0.0/")),
          "rejects 0.0.0.0/8");
    check(!lezrpc::urlAllowed(QStringLiteral("https://0.1.2.3/")),
          "rejects 0.1.2.3 in 0.0.0.0/8");
    check(!lezrpc::urlAllowed(QStringLiteral("https://100.64.0.1/")),
          "rejects CGNAT 100.64.0.0/10");
    check(!lezrpc::urlAllowed(QStringLiteral("https://224.0.0.1/")),
          "rejects IPv4 multicast");
    check(!lezrpc::urlAllowed(QStringLiteral("https://255.255.255.255/")),
          "rejects IPv4 broadcast");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[fc00::1]/")),
          "rejects IPv6 unique local fc00::/7");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[fd12:3456::1]/")),
          "rejects IPv6 unique local fd00::/8");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[ff02::1]/")),
          "rejects IPv6 multicast");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[::]/")),
          "rejects IPv6 unspecified");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[::ffff:10.0.0.1]/")),
          "rejects IPv4-mapped IPv6 RFC1918");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[::ffff:127.0.0.1]/")),
          "rejects IPv4-mapped IPv6 loopback");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[64:ff9b::169.254.169.254]/")),
          "rejects NAT64 embedded link-local");

    // Rejected loopback on https://
    check(!lezrpc::urlAllowed(QStringLiteral("https://127.0.0.1/")),
          "rejects https://127.0.0.1/");
    check(!lezrpc::urlAllowed(QStringLiteral("https://127.0.0.2/")),
          "rejects https://127.0.0.2/");
    check(!lezrpc::urlAllowed(QStringLiteral("https://localhost/")),
          "rejects https://localhost/");
    check(!lezrpc::urlAllowed(QStringLiteral("https://sub.localhost/")),
          "rejects https://sub.localhost/");
    check(!lezrpc::urlAllowed(QStringLiteral("https://localhost./")),
          "rejects https://localhost./");
    check(!lezrpc::urlAllowed(QStringLiteral("https://[::1]/")),
          "rejects https://[::1]/");

    // Rejected disguised IPv4 literals
    check(!lezrpc::urlAllowed(QStringLiteral("https://2852039166/")),
          "rejects decimal IPv4 literal");
    check(!lezrpc::urlAllowed(QStringLiteral("https://0xa9fea9fe/")),
          "rejects hex IPv4 literal");
    check(!lezrpc::urlAllowed(QStringLiteral("https://127.1/")),
          "rejects short IPv4 literal");
    check(!lezrpc::urlAllowed(QStringLiteral("https://0251.0376.0251.0376/")),
          "rejects octal IPv4 literal");

    // Rejected userinfo URLs
    check(!lezrpc::urlAllowed(QStringLiteral("https://user:pass@testnet.lez.logos.co/")),
          "rejects https URL with user:pass");
    check(!lezrpc::urlAllowed(QStringLiteral("https://user@testnet.lez.logos.co/")),
          "rejects https URL with username");
    check(!lezrpc::urlAllowed(QStringLiteral("https://@testnet.lez.logos.co/")),
          "rejects https URL with empty userinfo @");
    check(!lezrpc::urlAllowed(QStringLiteral("https://169.254.169.254@testnet.lez.logos.co/")),
          "rejects userinfo spoofing");
    check(!lezrpc::urlAllowed(QStringLiteral("http://user@127.0.0.1:8080/")),
          "rejects loopback http URL with userinfo");

    // Rejected fragments
    check(!lezrpc::urlAllowed(QStringLiteral("https://testnet.lez.logos.co/#frag")),
          "rejects https URL with fragment");
    check(!lezrpc::urlAllowed(QStringLiteral("https://testnet.lez.logos.co/#")),
          "rejects https URL with empty fragment");
    check(!lezrpc::urlAllowed(QStringLiteral("http://127.0.0.1:8080/#frag")),
          "rejects loopback http URL with fragment");

    // Rejected non-loopback http:// URLs
    check(!lezrpc::urlAllowed(QStringLiteral("http://testnet.lez.logos.co/")),
          "rejects non-loopback http domain");
    check(!lezrpc::urlAllowed(QStringLiteral("http://169.254.169.254/")),
          "rejects http link-local");
    check(!lezrpc::urlAllowed(QStringLiteral("http://10.0.0.1/")),
          "rejects http RFC1918");
    check(!lezrpc::urlAllowed(QStringLiteral("http://0.0.0.0:8080/")),
          "rejects http 0.0.0.0");
    check(!lezrpc::urlAllowed(QStringLiteral("http://127.0.0.2:8080/")),
          "rejects http 127.0.0.2");
    check(!lezrpc::urlAllowed(QStringLiteral("http://localhost.evil.com/")),
          "rejects http localhost.evil.com");

    // Rejected unexpected schemes / malformed URLs
    check(!lezrpc::urlAllowed(QStringLiteral("")), "rejects empty URL");
    check(!lezrpc::urlAllowed(QStringLiteral("file:///etc/passwd")), "rejects file:// scheme");
    check(!lezrpc::urlAllowed(QStringLiteral("ftp://testnet.lez.logos.co/")), "rejects ftp:// scheme");
    check(!lezrpc::urlAllowed(QStringLiteral("gopher://127.0.0.1:8080/")), "rejects gopher:// scheme");
    check(!lezrpc::urlAllowed(QStringLiteral("javascript:alert(1)")), "rejects javascript: scheme");
    check(!lezrpc::urlAllowed(QStringLiteral("https://testnet.lez.logos.co:0/")), "rejects port 0");
    check(!lezrpc::urlAllowed(QStringLiteral("https://")), "rejects empty host");

    // Redirect rejection tests (307, 308, 301, 302)
    check(testRedirectCode(307, "Temporary Redirect", true, false),
          "rejects HTTP 307 redirect without following Location");
    check(testRedirectCode(308, "Permanent Redirect", true, false),
          "rejects HTTP 308 redirect without following Location");
    check(testRedirectCode(307, "Temporary Redirect", false, true),
          "rejects HTTP 307 with JSON body even when QNAM uses default policy");
    check(testRedirectCode(308, "Permanent Redirect", false, true),
          "rejects HTTP 308 with JSON body even when QNAM uses default policy");
    check(testRedirectCode(301, "Moved Permanently", true, false),
          "rejects HTTP 301 redirect without following Location");
    check(testRedirectCode(302, "Found", true, false),
          "rejects HTTP 302 redirect without following Location");

    // Disallowed URL rejected before sending
    {
        QNetworkAccessManager net;
        QJsonObject reply;
        QString err;
        const bool ok = lezrpc::post(&net, QStringLiteral("https://169.254.169.254/"),
                                     QStringLiteral("getChannelId"), QJsonArray{},
                                     &reply, nullptr, &err, 1000);
        check(!ok && !err.isEmpty(), "lezrpc::post rejects disallowed URL before network call");
    }

    // Normal 200 OK JSON-RPC still works
    check(testOkJsonRpc(), "normal HTTP 200 JSON-RPC on http://127.0.0.1:<port> succeeds");

    std::printf("%s\n", fails ? "FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}
