#include "Discovery.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <algorithm>

QString Discovery::osName() {
#ifdef _WIN32
    return "Windows";
#else
    return QSysInfo::productType() == "ubuntu" ? "Ubuntu" : "Linux";
#endif
}

Discovery::Discovery(QObject *parent) : QObject(parent) {
    connect(&m_socket, &QUdpSocket::readyRead, this, &Discovery::read);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        broadcast();
        expire();
    });
}

void Discovery::start(const QString &id, const QString &name, quint16 tcpPort) {
    m_id = id;
    m_name = name;
    m_port = tcpPort;
    m_socket.bind(QHostAddress::AnyIPv4, Port,
                  QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint);
    m_timer.start(2000);
    broadcast();
}

void Discovery::setName(const QString &name) {
    m_name = name;
    broadcast();
}

QByteArray Discovery::beacon(bool reply) const {
    return QJsonDocument(QJsonObject{{"app", "dispv"}, {"v", 1}, {"id", m_id}, {"name", m_name},
                                     {"os", osName()}, {"port", m_port}, {"reply", reply}})
        .toJson(QJsonDocument::Compact);
}

void Discovery::broadcast() {
    const QByteArray msg = beacon(false);
    for (const QNetworkInterface &nic : QNetworkInterface::allInterfaces()) {
        const auto flags = nic.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning) ||
            (flags & QNetworkInterface::IsLoopBack))
            continue;
        for (const QNetworkAddressEntry &e : nic.addressEntries())
            if (!e.broadcast().isNull()) m_socket.writeDatagram(msg, e.broadcast(), Port);
    }
}

void Discovery::read() {
    while (m_socket.hasPendingDatagrams()) {
        QByteArray buf(qMin<qint64>(m_socket.pendingDatagramSize(), 2048), Qt::Uninitialized);
        QHostAddress from;
        quint16 fromPort = 0;
        const qint64 n = m_socket.readDatagram(buf.data(), buf.size(), &from, &fromPort);
        if (n <= 0) continue;
        const QJsonObject o = QJsonDocument::fromJson(buf.left(n)).object();
        const QString id = o["id"].toString();
        if (o["app"].toString() != "dispv" || id.size() != 64 || id == m_id) continue;
        if (!m_devices.contains(id) && m_devices.size() >= 64) continue;

        DeviceInfo d;
        d.id = id;
        d.name = o["name"].toString().left(64);
        d.os = o["os"].toString().left(16);
        d.address = QHostAddress(from.toIPv4Address());
        d.port = quint16(o["port"].toInt());
        d.lastSeen = QDateTime::currentMSecsSinceEpoch();
        const DeviceInfo old = m_devices.value(id);
        m_devices[id] = d;
        // Answer directly, in case broadcasts only get through one way.
        if (old.id.isEmpty() && !o["reply"].toBool()) m_socket.writeDatagram(beacon(true), from, Port);
        if (old.name != d.name || old.address != d.address || old.port != d.port) emit changed();
    }
}

void Discovery::expire() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_devices.removeIf([&](auto it) { return now - it.value().lastSeen > 8000; }) > 0)
        emit changed();
}

QList<DeviceInfo> Discovery::devices() const {
    QList<DeviceInfo> l = m_devices.values();
    std::sort(l.begin(), l.end(), [](auto &a, auto &b) {
        return a.name == b.name ? a.id < b.id : a.name.localeAwareCompare(b.name) < 0;
    });
    return l;
}
