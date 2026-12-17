#pragma once
#include "SecureChannel.h"
#include <QList>
#include <QSize>
#include <QString>
#include <QStringList>

enum class Quality { Smooth, Balanced, Sharp, Custom };

struct StreamSettings {
    Quality quality = Quality::Balanced;
    QSize resolution;        // empty = match the other screen
    int fps = 0;             // 0 = match the other screen
    int bitrateMbps = 15;    // used only with Quality::Custom
    QString codec = "h264";  // h264 | hevc
    QString encoder = "auto"; // auto | hardware | software
    bool adaptive = true;    // lower bitrate when the Wi-Fi is struggling
    bool showCursor = true;

    qint64 targetBitrate(QSize size) const;
};

struct PairedDevice {
    QString id; // hex public key
    QString name;
};

class Settings {
public:
    explicit Settings(const QString &profile = {});

    void save() const;
    QString id() const;
    bool isPaired(const QString &id) const;
    void addPaired(const QString &id, const QString &name);
    void removePaired(const QString &id);

    Identity identity;
    QString deviceName;
    quint16 port = 47801;
    bool autoAccept = true;
    bool fullscreen = true;
    bool stretch = false;
    bool showStats = false;
    StreamSettings stream;
    QList<PairedDevice> paired;

private:
    QString m_file;
};
