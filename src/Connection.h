#pragma once
#include "SecureChannel.h"
#include <QJsonObject>
#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>

enum MsgType : quint8 { MsgJson = 1, MsgVideo = 2, MsgAck = 3 };

// One encrypted link to a peer. Lives on the network thread; send(), allowVideo()
// and shutdown() may be called from any thread.
class Connection : public QObject {
    Q_OBJECT
public:
    Connection(SecureChannel::Role role, const Identity &id, QJsonObject hello,
               std::function<bool(const QString &)> isPaired);

    void openTo(const QString &host, quint16 port);
    void openFrom(qintptr descriptor);

    void send(quint8 type, const QByteArray &body);
    void sendJson(const QJsonObject &o);
    void shutdown();
    // Valid once ready() has been emitted.
    QByteArray mediaKeys() const { return m_mediaKeys; }
    quint32 peerIp() const { return m_peerIp; }
    void allowLargeMessages(); // once the peer has been approved

signals:
    // needsCode: at least one side has not paired with the other yet.
    void ready(const QString &peerId, const QJsonObject &hello, const QString &code, bool needsCode);
    void json(const QJsonObject &o);
    void video(const QByteArray &body);
    void ack(const QByteArray &body);
    void closed(const QString &reason);

private:
    void setup();
    void onData();
    void fail(const QString &reason);

    QTcpSocket *m_socket = nullptr;
    QTimer *m_timeout = nullptr;
    SecureChannel m_channel;
    QJsonObject m_hello;
    std::function<bool(const QString &)> m_isPaired;
    QByteArray m_mediaKeys;
    quint32 m_peerIp = 0;
    bool m_helloSent = false, m_ready = false, m_closed = false, m_paired = false;
};

class Listener : public QTcpServer {
    Q_OBJECT
signals:
    void incoming(qintptr descriptor);

protected:
    void incomingConnection(qintptr d) override { emit incoming(d); }
};
