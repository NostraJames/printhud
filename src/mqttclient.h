#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QSslSocket>
#include <QTimer>

// The little of MQTT 3.1.1 that a Bambu Lab printer's own broker needs: log in
// over TLS, subscribe to the printer's reports, publish a request, and keep
// the connection alive.
class MqttClient : public QObject {
    Q_OBJECT

public:
    enum Failure { Refused, Unreachable, Lost };
    Q_ENUM(Failure)

    explicit MqttClient(QObject *parent = nullptr);

    void connectToHost(const QString &host, quint16 port, const QString &clientId, const QString &user,
                       const QString &password);
    void disconnectFromHost();
    void subscribe(const QString &topic);
    void publish(const QString &topic, const QByteArray &payload);

    // One packet: its first byte, the remaining length, and the body.
    static QByteArray packet(quint8 header, const QByteArray &body);
    // Takes the first whole packet off the front of `buffer`, if there is one.
    static bool takePacket(QByteArray &buffer, quint8 *header, QByteArray *body);
    static QByteArray string(const QString &text);

signals:
    void connected();
    void message(const QString &topic, const QByteArray &payload);
    void failed(MqttClient::Failure failure);

private:
    void readPackets();
    void fail(Failure failure);

    QSslSocket m_socket;
    QTimer m_keepAlive;
    QElapsedTimer m_heard;
    QByteArray m_buffer;
    QByteArray m_connect;
    quint16 m_packetId = 0;
    bool m_up = false;
};
