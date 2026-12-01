#include "mqttclient.h"

#include <QSslConfiguration>

namespace {
constexpr int keepAliveSeconds = 60;
}

MqttClient::MqttClient(QObject *parent) : QObject(parent) {
    // The printer's certificate is signed by Bambu Lab's own authority for a
    // name that isn't its address, so it can't be checked the usual way. The
    // link only ever goes to the address the user typed, on their network.
    QSslConfiguration tls = m_socket.sslConfiguration();
    tls.setPeerVerifyMode(QSslSocket::VerifyNone);
    m_socket.setSslConfiguration(tls);

    connect(&m_socket, &QSslSocket::encrypted, this, [this] { m_socket.write(m_connect); });
    connect(&m_socket, &QSslSocket::readyRead, this, &MqttClient::readPackets);
    connect(&m_socket, &QAbstractSocket::errorOccurred, this, [this] { fail(m_up ? Lost : Unreachable); });
    connect(&m_socket, &QAbstractSocket::disconnected, this, [this] {
        if (m_up)
            fail(Lost);
    });

    // MQTT asks the client to speak at least once per keep-alive period, and
    // a printer that stops reporting for longer has gone away.
    m_keepAlive.setInterval(keepAliveSeconds * 1000 / 2);
    connect(&m_keepAlive, &QTimer::timeout, this, [this] {
        if (m_heard.isValid() && m_heard.elapsed() > keepAliveSeconds * 1500)
            fail(Lost);
        else
            m_socket.write(packet(0xC0, {}));
    });
}

void MqttClient::connectToHost(const QString &host, quint16 port, const QString &clientId, const QString &user,
                               const QString &password) {
    disconnectFromHost();
    QByteArray body = string("MQTT");
    body += char(4);    // protocol level 3.1.1
    body += char(0xC2); // username, password, clean session
    body += char(keepAliveSeconds >> 8);
    body += char(keepAliveSeconds & 0xFF);
    body += string(clientId) + string(user) + string(password);
    m_connect = packet(0x10, body);
    m_socket.connectToHostEncrypted(host, port);
}

void MqttClient::disconnectFromHost() {
    m_keepAlive.stop();
    m_heard.invalidate();
    m_buffer.clear();
    const bool wasUp = m_up;
    m_up = false;
    if (wasUp && m_socket.state() == QAbstractSocket::ConnectedState)
        m_socket.write(packet(0xE0, {}));
    m_socket.abort();
}

void MqttClient::subscribe(const QString &topic) {
    const quint16 id = ++m_packetId ? m_packetId : ++m_packetId;
    QByteArray body;
    body += char(id >> 8);
    body += char(id & 0xFF);
    body += string(topic);
    body += char(0); // at most once
    m_socket.write(packet(0x82, body));
}

void MqttClient::publish(const QString &topic, const QByteArray &payload) {
    m_socket.write(packet(0x30, string(topic) + payload));
}

QByteArray MqttClient::packet(quint8 header, const QByteArray &body) {
    QByteArray out;
    out += char(header);
    qsizetype length = body.size();
    do {
        quint8 byte = length % 128;
        length /= 128;
        if (length > 0)
            byte |= 0x80;
        out += char(byte);
    } while (length > 0);
    return out + body;
}

bool MqttClient::takePacket(QByteArray &buffer, quint8 *header, QByteArray *body) {
    qsizetype length = 0, multiplier = 1, at = 1;
    for (;; ++at) {
        if (at >= buffer.size() || at > 4)
            return false;
        const quint8 byte = quint8(buffer[at]);
        length += (byte & 0x7F) * multiplier;
        multiplier *= 128;
        if (!(byte & 0x80))
            break;
    }
    if (buffer.size() < at + 1 + length)
        return false;
    *header = quint8(buffer[0]);
    *body = buffer.mid(at + 1, length);
    buffer.remove(0, at + 1 + length);
    return true;
}

QByteArray MqttClient::string(const QString &text) {
    const QByteArray utf8 = text.toUtf8();
    QByteArray out;
    out += char(utf8.size() >> 8);
    out += char(utf8.size() & 0xFF);
    return out + utf8;
}

void MqttClient::readPackets() {
    m_buffer += m_socket.readAll();
    m_heard.start();
    quint8 header = 0;
    QByteArray body;
    while (takePacket(m_buffer, &header, &body)) {
        switch (header >> 4) {
        case 2: // CONNACK: the second byte is the answer, 0 when let in
            if (body.size() >= 2 && body[1] == 0) {
                m_up = true;
                m_keepAlive.start();
                emit connected();
            } else {
                fail(Refused);
                return;
            }
            break;
        case 3: { // PUBLISH
            if (body.size() < 2)
                break;
            const int topicLength = (quint8(body[0]) << 8) | quint8(body[1]);
            const int qos = (header >> 1) & 3;
            const int payloadStart = 2 + topicLength + (qos ? 2 : 0);
            if (payloadStart > body.size())
                break;
            emit message(QString::fromUtf8(body.mid(2, topicLength)), body.mid(payloadStart));
            break;
        }
        default:
            break;
        }
    }
}

void MqttClient::fail(Failure failure) {
    const bool wasUp = m_up;
    m_up = false;
    m_keepAlive.stop();
    m_socket.abort();
    emit failed(wasUp ? Lost : failure);
}
