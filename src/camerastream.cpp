#include "camerastream.h"

#include <QSslConfiguration>
#include <QtEndian>

namespace {
constexpr int port = 6000;
constexpr int headerSize = 16;
constexpr int maxFrame = 4 * 1024 * 1024;
constexpr int maxDelay = 30000;

class Provider : public QQuickImageProvider {
public:
    explicit Provider(std::shared_ptr<CameraFrames::Shared> shared)
        : QQuickImageProvider(QQuickImageProvider::Image), m_shared(std::move(shared)) {}
    QImage requestImage(const QString &, QSize *size, const QSize &) override {
        QMutexLocker locker(&m_shared->lock);
        if (size)
            *size = m_shared->image.size();
        return m_shared->image;
    }

private:
    std::shared_ptr<CameraFrames::Shared> m_shared;
};
} // namespace

CameraStream::CameraStream(QObject *parent) : QObject(parent) {
    // Same as the MQTT link: the printer's certificate can't be checked by
    // name, and this only ever goes to the address the user typed.
    QSslConfiguration tls = m_socket.sslConfiguration();
    tls.setPeerVerifyMode(QSslSocket::VerifyNone);
    m_socket.setSslConfiguration(tls);

    connect(&m_socket, &QSslSocket::encrypted, this, [this] { m_socket.write(authPacket(m_code)); });
    connect(&m_socket, &QSslSocket::readyRead, this, &CameraStream::readFrames);
    connect(&m_socket, &QAbstractSocket::errorOccurred, this, [this] { drop(); });
    connect(&m_socket, &QAbstractSocket::disconnected, this, [this] { drop(); });

    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &CameraStream::open);
}

QByteArray CameraStream::authPacket(const QString &accessCode) {
    QByteArray out(headerSize, '\0');
    qToLittleEndian<quint32>(0x40, out.data());
    qToLittleEndian<quint32>(0x3000, out.data() + 4);
    out += QByteArray("bblp").leftJustified(32, '\0', true);
    out += accessCode.toUtf8().leftJustified(32, '\0', true);
    return out;
}

bool CameraStream::takeFrame(QByteArray &buffer, QByteArray *jpeg, bool *bad) {
    *bad = false;
    if (buffer.size() < headerSize)
        return false;
    const quint32 size = qFromLittleEndian<quint32>(buffer.constData());
    if (size < 4 || size > maxFrame) {
        *bad = true;
        return false;
    }
    if (buffer.size() < headerSize + qsizetype(size))
        return false;
    *jpeg = buffer.mid(headerSize, size);
    buffer.remove(0, headerSize + size);
    if (!jpeg->startsWith("\xff\xd8")) {
        *bad = true;
        return false;
    }
    return true;
}

void CameraStream::start(const QString &host, const QString &accessCode) {
    if (m_wanted && host == m_host && accessCode == m_code)
        return;
    m_wanted = true;
    m_host = host;
    m_code = accessCode;
    m_delay = 2000;
    open();
}

void CameraStream::stop() {
    m_wanted = false;
    m_retry.stop();
    m_socket.abort();
    m_buffer.clear();
    if (m_live) {
        m_live = false;
        emit liveChanged();
    }
}

void CameraStream::open() {
    if (!m_wanted || m_host.isEmpty())
        return;
    m_socket.abort();
    m_buffer.clear();
    m_socket.connectToHostEncrypted(m_host, port);
}

void CameraStream::drop() {
    m_socket.abort();
    m_buffer.clear();
    if (m_live) {
        m_live = false;
        emit liveChanged();
    }
    if (m_wanted && !m_retry.isActive()) {
        m_retry.start(m_delay);
        m_delay = qMin(m_delay * 2, maxDelay);
    }
}

void CameraStream::readFrames() {
    m_buffer += m_socket.readAll();
    QByteArray jpeg;
    bool bad = false;
    QImage latest;
    while (takeFrame(m_buffer, &jpeg, &bad))
        latest = QImage::fromData(jpeg, "JPG");
    if (bad) {
        drop();
        return;
    }
    if (!latest.isNull()) {
        m_delay = 2000;
        if (!m_live) {
            m_live = true;
            emit liveChanged();
        }
        emit frame(latest);
    }
}

void CameraFrames::set(const QImage &image) {
    QMutexLocker locker(&m_shared->lock);
    m_shared->image = image;
}

QImage CameraFrames::get() const {
    QMutexLocker locker(&m_shared->lock);
    return m_shared->image;
}

QQuickImageProvider *CameraFrames::makeProvider() const {
    return new Provider(m_shared);
}
