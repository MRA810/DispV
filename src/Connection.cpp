#include "Connection.h"
#include <QJsonDocument>
#include <QMetaObject>

Connection::Connection(SecureChannel::Role role, const Identity &id, QJsonObject hello,
                       std::function<bool(const QString &)> isPaired)
    : m_channel(role, id), m_hello(std::move(hello)), m_isPaired(std::move(isPaired)) {}

void Connection::setup() {
    m_socket = new QTcpSocket(this);
    m_timeout = new QTimer(this);
    m_timeout->setSingleShot(true);
    connect(m_timeout, &QTimer::timeout, this,
            [this] { fail(tr("The other device did not answer. Check that DispV is open there and that "
                             "its firewall allows it.")); });
    m_timeout->start(10000);
    connect(m_socket, &QTcpSocket::readyRead, this, &Connection::onData);
    connect(m_socket, &QTcpSocket::disconnected, this, [this] { fail(tr("The other device disconnected.")); });
    connect(m_socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError e) {
        if (e != QAbstractSocket::RemoteHostClosedError) fail(m_socket->errorString());
    });
}

void Connection::openTo(const QString &host, quint16 port) {
    QMetaObject::invokeMethod(this, [=, this] {
        setup();
        connect(m_socket, &QTcpSocket::connected, this, [this] {
            m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
            m_socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
            m_socket->write(m_channel.start());
        });
        m_socket->connectToHost(host, port);
    });
}

void Connection::openFrom(qintptr descriptor) {
    QMetaObject::invokeMethod(this, [=, this] {
        setup();
        if (!m_socket->setSocketDescriptor(descriptor)) return fail(m_socket->errorString());
        m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        m_socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
    });
}

void Connection::onData() {
    QList<Message> messages;
    QByteArray reply;
    const bool ok = m_channel.feed(m_socket->readAll(), messages, reply);
    if (!reply.isEmpty()) m_socket->write(reply);
    if (!ok) return fail(tr("Could not set up a secure connection. Check that both computers have the same version of DispV."));

    if (m_channel.established() && !m_helloSent) {
        m_helloSent = true;
        m_paired = m_isPaired(QString::fromLatin1(m_channel.peerKey().toHex()));
        QJsonObject hello = m_hello;
        hello["paired"] = m_paired;
        sendJson(hello);
    }
    for (const Message &m : std::as_const(messages)) {
        if (m_closed) return;
        if (!m_ready) {
            // Decrypting this proves the peer owns the key it claims.
            const QJsonObject hello = QJsonDocument::fromJson(m.body).object();
            if (m.type != MsgJson || hello["t"].toString() != "hello")
                return fail(tr("Unexpected reply from the other device."));
            m_ready = true;
            m_mediaKeys = m_channel.mediaKeys();
            m_peerIp = m_socket->peerAddress().toIPv4Address();
            m_timeout->stop();
            emit ready(QString::fromLatin1(m_channel.peerKey().toHex()), hello, m_channel.code(),
                       !m_paired || !hello["paired"].toBool());
            continue;
        }
        if (m.type == MsgJson)
            emit json(QJsonDocument::fromJson(m.body).object());
        else if (m.type == MsgVideo)
            emit video(m.body);
        else if (m.type == MsgAck)
            emit ack(m.body);
    }
}

void Connection::send(quint8 type, const QByteArray &body) {
    QMetaObject::invokeMethod(this, [=, this] {
        if (m_closed || !m_socket || !m_channel.established()) return;
        m_socket->write(m_channel.seal(type, body));
        m_socket->flush();
    });
}

void Connection::sendJson(const QJsonObject &o) {
    send(MsgJson, QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void Connection::allowLargeMessages() {
    QMetaObject::invokeMethod(this, [this] { m_channel.setMaxMessage(32 * 1024 * 1024); });
}

void Connection::shutdown() {
    QMetaObject::invokeMethod(this, [this] {
        m_closed = true;
        if (m_socket) {
            m_socket->disconnect(this);
            m_socket->flush();
            m_socket->disconnectFromHost();
        }
        deleteLater();
    });
}

void Connection::fail(const QString &reason) {
    if (m_closed) return;
    m_closed = true;
    m_socket->abort();
    emit closed(reason);
}
