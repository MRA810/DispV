#include "Settings.h"
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <algorithm>
#include <cmath>

qint64 StreamSettings::targetBitrate(QSize s) const {
    if (quality == Quality::Custom) return qint64(bitrateMbps) * 1000000;
    double bpp = quality == Quality::Smooth ? 0.055 : quality == Quality::Sharp ? 0.20 : 0.11;
    if (codec == "hevc") bpp *= 0.7;
    // Above 60 fps neighbouring frames differ less, so data grows more slowly.
    const double f = fps <= 0 ? 60 : fps <= 60 ? fps : 60 * std::pow(fps / 60.0, 0.6);
    const double bits = double(s.width()) * s.height() * f * bpp;
    return std::clamp<qint64>(qint64(bits), 2000000, 100000000);
}

Settings::Settings(const QString &profile) {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (!profile.isEmpty()) dir += "/profile-" + profile;
    QDir().mkpath(dir);
    m_file = dir + "/dispv.ini";

    QSettings s(m_file, QSettings::IniFormat);
    const QByteArray secret = QByteArray::fromHex(s.value("identity").toByteArray());
    identity = Identity::fromSecret(secret);
    deviceName = s.value("name", QSysInfo::machineHostName()).toString();
    port = quint16(s.value("port", port).toUInt());
    autoAccept = s.value("autoAccept", autoAccept).toBool();
    fullscreen = s.value("fullscreen", fullscreen).toBool();
    stretch = s.value("stretch", stretch).toBool();
    showStats = s.value("showStats", showStats).toBool();

    s.beginGroup("stream");
    stream.quality = Quality(std::clamp(s.value("quality", 1).toInt(), 0, 3));
    stream.resolution = s.value("resolution", QSize()).toSize();
    // "fps" was used by 0.1, where 60 was a fixed default
    stream.fps = std::clamp(s.value("frameRate", 0).toInt(), 0, 360);
    stream.bitrateMbps = std::clamp(s.value("bitrate", stream.bitrateMbps).toInt(), 1, 100);
    stream.codec = s.value("codec", stream.codec).toString();
    stream.encoder = s.value("encoder", stream.encoder).toString();
    stream.adaptive = s.value("adaptive", stream.adaptive).toBool();
    stream.showCursor = s.value("cursor", stream.showCursor).toBool();
    s.endGroup();

    const int n = s.beginReadArray("paired");
    for (int i = 0; i < n; ++i) {
        s.setArrayIndex(i);
        paired.append({s.value("id").toString(), s.value("name").toString()});
    }
    s.endArray();
    if (secret.size() != 32) save();
}

void Settings::save() const {
    { // The file holds our private key: create it owner-only before writing.
        QFile f(m_file);
        if (!f.exists() && f.open(QIODevice::WriteOnly)) f.close();
        f.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    }
    QSettings s(m_file, QSettings::IniFormat);
    s.setValue("identity", QByteArray(reinterpret_cast<const char *>(identity.secret.data()), 32).toHex());
    s.setValue("name", deviceName);
    s.setValue("port", port);
    s.setValue("autoAccept", autoAccept);
    s.setValue("fullscreen", fullscreen);
    s.setValue("stretch", stretch);
    s.setValue("showStats", showStats);
    s.beginGroup("stream");
    s.setValue("quality", int(stream.quality));
    s.setValue("resolution", stream.resolution);
    s.setValue("frameRate", stream.fps);
    s.setValue("bitrate", stream.bitrateMbps);
    s.setValue("codec", stream.codec);
    s.setValue("encoder", stream.encoder);
    s.setValue("adaptive", stream.adaptive);
    s.setValue("cursor", stream.showCursor);
    s.endGroup();
    s.remove("paired");
    s.beginWriteArray("paired", int(paired.size()));
    for (int i = 0; i < paired.size(); ++i) {
        s.setArrayIndex(i);
        s.setValue("id", paired[i].id);
        s.setValue("name", paired[i].name);
    }
    s.endArray();
    s.sync();
    QFile::setPermissions(m_file, QFile::ReadOwner | QFile::WriteOwner);
}

QString Settings::id() const {
    return QString::fromLatin1(
        QByteArray(reinterpret_cast<const char *>(identity.pub.data()), 32).toHex());
}

bool Settings::isPaired(const QString &id) const {
    return std::any_of(paired.begin(), paired.end(), [&](auto &p) { return p.id == id; });
}

void Settings::addPaired(const QString &id, const QString &name) {
    for (auto &p : paired)
        if (p.id == id) {
            p.name = name;
            save();
            return;
        }
    paired.append({id, name});
    save();
}

void Settings::removePaired(const QString &id) {
    paired.removeIf([&](const PairedDevice &p) { return p.id == id; });
    save();
}
