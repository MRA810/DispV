#pragma once
#include "Capture.h"
#include "Connection.h"
#include "Discovery.h"
#include "ReceiverPipeline.h"
#include "SenderPipeline.h"
#include "Settings.h"
#include <QObject>
#include <QPointer>
#include <QThread>

class QScreen;
class ViewerWindow;

// The monitor this computer offers to others.
struct DisplaySpec {
    QScreen *screen = nullptr;
    QSize size; // real pixels
    int hz = 60;
};

enum class Mode { Extend, Mirror };
enum class Phase { Idle, Connecting, Confirming, Starting, Live };

// Owns at most one outgoing share (our screen on their display) and one
// incoming share (their screen on ours). They can run at the same time.
class AppController : public QObject {
    Q_OBJECT
public:
    struct Link {
        Connection *conn = nullptr;
        Phase phase = Phase::Idle;
        QString peerId, peerName, code;
        bool needsCode = false, localOk = false, remoteOk = false;
        StreamStats stats;
    };

    explicit AppController(Settings &settings);
    ~AppController() override;

    void start();
    void shareTo(const QString &name, const QString &host, quint16 port, Mode mode, const QString &monitor = {});
    void approve(bool incoming);
    void stop(bool incoming);
    void applySettings(); // after the settings object was edited

    Settings &settings() { return m_settings; }
    const Link &outgoing() const { return m_out; }
    const Link &incoming() const { return m_in; }
    Mode mode() const { return m_mode; }
    QList<DeviceInfo> devices() const { return m_discovery.devices(); }
    quint16 listenPort() const { return m_listener.serverPort(); }
    static QStringList localAddresses();
    static DisplaySpec specOf(QScreen *screen);
    void setDisplaySpec(std::function<DisplaySpec()> f) { m_displaySpec = std::move(f); }
    QSize peerScreen() const { return m_peerScreen; }
    int peerHz() const { return m_peerHz; }

signals:
    void devicesChanged();
    void stateChanged();
    void statsChanged();
    void attention(); // something needs an answer from the user
    void error(const QString &text);

private:
    Connection *makeConnection(SecureChannel::Role role, bool incoming);
    void onReady(bool incoming, const QString &id, const QJsonObject &hello, const QString &code, bool needsCode);
    void onJson(bool incoming, const QJsonObject &o);
    void checkApproved(bool incoming);
    void startReceiving();
    void startSharing();
    StreamSettings resolved() const; // "match the other screen" filled in
    void startPipeline();
    void stopPipeline();
    void end(bool incoming, const QString &reason, bool tellPeer);

    Settings &m_settings;
    Discovery m_discovery;
    Listener m_listener;
    QThread m_net;

    Link m_out, m_in;
    Mode m_mode = Mode::Extend;
    QString m_monitor;
    QSize m_peerScreen;
    int m_peerHz = 60;
    std::function<DisplaySpec()> m_displaySpec;
    StreamSettings m_active; // what the running share uses

    std::unique_ptr<FrameMailbox> m_mailbox;
    std::unique_ptr<Capture> m_capture;
    std::shared_ptr<quint32> m_seq;
    std::shared_ptr<MediaSender> m_mediaOut;
    std::shared_ptr<MediaReceiver> m_mediaIn;
    std::shared_ptr<SenderPipeline> m_sender;
    QMetaObject::Connection m_ackLink;
    std::shared_ptr<ReceiverPipeline> m_receiver;
    std::unique_ptr<ViewerWindow> m_viewer;
};
