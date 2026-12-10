#pragma once

#include <QByteArray>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QQuickImageProvider>
#include <QSslSocket>
#include <QTimer>
#include <memory>

// The A1's camera: after logging in on port 6000 over TLS, the printer sends
// JPEG pictures, each behind a 16-byte header that starts with its size.
class CameraStream : public QObject {
    Q_OBJECT

public:
    explicit CameraStream(QObject *parent = nullptr);

    // Starts (or restarts) the stream; it reconnects by itself until stopped.
    void start(const QString &host, const QString &accessCode);
    void stop();
    bool running() const { return m_wanted; }
    bool live() const { return m_live; }

    // The 80 bytes that log in: the user "bblp" and the access code, each in 32.
    static QByteArray authPacket(const QString &accessCode);
    // Takes the first whole picture off the front of `buffer`; false when more
    // must arrive, or when `*bad` is set because what came is not a stream.
    static bool takeFrame(QByteArray &buffer, QByteArray *jpeg, bool *bad);

signals:
    void frame(const QImage &image);
    void liveChanged();

private:
    void open();
    void readFrames();
    void drop();

    QSslSocket m_socket;
    QTimer m_retry;
    QByteArray m_buffer;
    QString m_host, m_code;
    int m_delay = 2000;
    bool m_wanted = false;
    bool m_live = false;
};

// Hands the latest picture to QML as image://camera/...
class CameraFrames {
public:
    struct Shared {
        QMutex lock;
        QImage image;
    };
    void set(const QImage &image);
    QImage get() const;
    QQuickImageProvider *makeProvider() const;

private:
    std::shared_ptr<Shared> m_shared = std::make_shared<Shared>();
};
