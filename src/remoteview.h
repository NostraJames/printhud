#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QObject>
#include <QTcpServer>
#include <QTimer>

class Backend;
class Theme;

// Lets you look at the printer's camera from another device on your tailnet:
// a small read-only web page (the picture, the progress, the watchdog) in the
// colours of the current Omarchy theme. It listens on the Tailscale address
// only, never on the LAN or the internet, and every request needs the random
// token that is part of the link (kept in remote.json, readable by you only).
// It can only look: no pause, abort or light.
class RemoteView : public QObject {
    Q_OBJECT
public:
    // `configPath` is the remote.json that keeps the token; tests pass a temp one.
    RemoteView(Backend *backend, Theme *theme, const QString &configPath = {}, QObject *parent = nullptr);

    // Listens on the Tailscale address (retrying every 30 s while Tailscale is
    // down). PRINTHUD_NO_REMOTE=1 turns it off, PRINTHUD_REMOTE_PORT picks the port (8765).
    void start();
    // Listens on a given address; port 0 picks a free one. Returns false if it can't.
    bool listenOn(const QHostAddress &address, quint16 port);
    quint16 port() const { return m_server.serverPort(); }
    QString token() const { return QString::fromLatin1(m_token); }
    QString url() const;

    // The IPv4 address of the tailscale0 interface, or a null address.
    static QHostAddress tailscaleAddress();
    // Compares without stopping at the first difference.
    static bool tokensEqual(const QByteArray &a, const QByteArray &b);
    // The whole HTTP response for the head of one request.
    QByteArray respond(const QByteArray &requestHead);

private:
    void accept();
    QByteArray page() const;
    QByteArray status() const;
    QByteArray frame();
    QByteArray loadOrMakeToken(const QString &path) const;
    static QByteArray reply(int code, const QByteArray &type, const QByteArray &body);

    Backend *m_backend;
    Theme *m_theme;
    QTcpServer m_server;
    QTimer m_retry;
    QByteArray m_token;
    // The last picture as a JPEG, kept until a newer one arrives.
    int m_jpegSerial = -1;
    QByteArray m_jpeg;
};
