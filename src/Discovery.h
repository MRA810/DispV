#pragma once
#include <QDateTime>
#include <QHash>
#include <QHostAddress>
#include <QObject>
#include <QTimer>
#include <QUdpSocket>

struct DeviceInfo {
    QString id, name, os;
    QHostAddress address;
    quint16 port = 0;
    qint64 lastSeen = 0;
};

// Finds other copies of the app on the local network with small UDP broadcasts.
class Discovery : public QObject {
    Q_OBJECT
public:
    static constexpr quint16 Port = 47800;
    explicit Discovery(QObject *parent = nullptr);
    void start(const QString &id, const QString &name, quint16 tcpPort);
    void setName(const QString &name);
    QList<DeviceInfo> devices() const;
    static QString osName();

signals:
    void changed();

private:
    QByteArray beacon(bool reply) const;
    void broadcast();
    void read();
    void expire();

    QUdpSocket m_socket;
    QTimer m_timer;
    QString m_id, m_name;
    quint16 m_port = 0;
    QHash<QString, DeviceInfo> m_devices;
};
