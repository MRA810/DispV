#include "AppController.h"
#include "ViewerWindow.h"
#include <QGuiApplication>
#include <QNetworkInterface>
#include <QScreen>
#include <algorithm>

AppController::AppController(Settings &settings) : m_settings(settings) {
    m_displaySpec = [] { return specOf(QGuiApplication::primaryScreen()); };
    m_net.setObjectName("dispv-net");
    m_net.start(QThread::HighPriority);
    connect(&m_discovery, &Discovery::changed, this, &AppController::devicesChanged);
    connect(&m_listener, &Listener::incoming, this, [this](qintptr d) {
        if (m_in.conn) { // one at a time
            QTcpSocket s;
            s.setSocketDescriptor(d);
            s.abort();
            return;
        }
        m_in = {};
        m_in.conn = makeConnection(SecureChannel::Server, true);
        m_in.phase = Phase::Connecting;
        m_in.conn->openFrom(d);
    });
}

AppController::~AppController() {
    end(false, {}, true);
    end(true, {}, true);
    m_net.quit();
    m_net.wait();
}

void AppController::start() {
    if (!m_listener.listen(QHostAddress::AnyIPv4, m_settings.port) && !m_listener.listen(QHostAddress::AnyIPv4, 0))
        emit error(tr("Other devices cannot connect: %1").arg(m_listener.errorString()));
    m_discovery.start(m_settings.id(), m_settings.deviceName, m_listener.serverPort());
}

QStringList AppController::localAddresses() {
    QStringList l;
    for (const QNetworkInterface &nic : QNetworkInterface::allInterfaces()) {
        const auto f = nic.flags();
        if (!(f & QNetworkInterface::IsRunning) || (f & QNetworkInterface::IsLoopBack)) continue;
        if (nic.type() != QNetworkInterface::Wifi && nic.type() != QNetworkInterface::Ethernet) continue;
        if (nic.name().startsWith("docker") || nic.name().startsWith("veth")) continue;
        for (const QNetworkAddressEntry &e : nic.addressEntries())
            if (e.ip().protocol() == QAbstractSocket::IPv4Protocol) l << e.ip().toString();
    }
    return l;
}

Connection *AppController::makeConnection(SecureChannel::Role role, bool incoming) {
    QStringList known;
    for (const auto &p : m_settings.paired) known << p.id;
    const QJsonObject hello{{"t", "hello"}, {"name", m_settings.deviceName}, {"os", Discovery::osName()},
                            {"version", DISPV_VERSION}};
    auto *c = new Connection(role, m_settings.identity, hello, [known](const QString &id) { return known.contains(id); });
    c->moveToThread(&m_net);
    // Ignore late events from a connection that has already been replaced.
    auto current = [this, c, incoming] { return (incoming ? m_in : m_out).conn == c; };
    connect(c, &Connection::ready, this, [=, this](const QString &id, const QJsonObject &h, const QString &code, bool needs) {
        if (current()) onReady(incoming, id, h, code, needs);
    });
    connect(c, &Connection::json, this, [=, this](const QJsonObject &o) {
        if (current()) onJson(incoming, o);
    });
    connect(c, &Connection::closed, this, [=, this](const QString &why) {
        if (current()) end(incoming, why, false);
    });
    return c;
}

void AppController::shareTo(const QString &name, const QString &host, quint16 port, Mode mode, const QString &monitor) {
    if (m_out.conn) return;
    m_out = {};
    m_out.peerName = name;
    m_out.phase = Phase::Connecting;
    m_mode = mode;
    m_monitor = monitor;
    m_out.conn = makeConnection(SecureChannel::Client, false);
    m_out.conn->openTo(host, port);
    emit stateChanged();
}

void AppController::onReady(bool incoming, const QString &id, const QJsonObject &hello, const QString &code, bool needsCode) {
    Link &l = incoming ? m_in : m_out;
    l.peerId = id;
    l.peerName = hello["name"].toString().left(64);
    if (l.peerName.isEmpty()) l.peerName = tr("Unnamed device");
    l.code = code;
    l.needsCode = needsCode;
    l.phase = Phase::Confirming;
    if (!needsCode && (!incoming || m_settings.autoAccept)) {
        approve(incoming);
    } else {
        emit stateChanged();
        emit attention();
    }
}

void AppController::approve(bool incoming) {
    Link &l = incoming ? m_in : m_out;
    if (!l.conn || l.phase != Phase::Confirming || l.localOk) return;
    l.localOk = true;
    if (incoming) l.conn->allowLargeMessages();
    l.conn->sendJson({{"t", "approve"}});
    checkApproved(incoming);
}

void AppController::checkApproved(bool incoming) {
    Link &l = incoming ? m_in : m_out;
    if (l.localOk && l.remoteOk && l.phase == Phase::Confirming) {
        m_settings.addPaired(l.peerId, l.peerName);
        l.phase = Phase::Starting;
        if (incoming) startReceiving();
    }
    emit stateChanged();
}

void AppController::onJson(bool incoming, const QJsonObject &o) {
    Link &l = incoming ? m_in : m_out;
    const QString t = o["t"].toString();
    if (t == "approve") {
        l.remoteOk = true;
        checkApproved(incoming);
    } else if (t == "bye") {
        end(incoming, o["reason"].toString().left(300), false);
    } else if (t == "screen" && !incoming && l.phase == Phase::Starting && !m_capture) {
        m_peerScreen = QSize(std::clamp(o["w"].toInt(), 640, 7680) & ~1, std::clamp(o["h"].toInt(), 480, 4320) & ~1);
        m_peerHz = std::clamp(o["hz"].toInt(), 30, 360);
        m_seq = std::make_shared<quint32>(0);
        Connection *c = l.conn;
        m_mediaOut = std::make_shared<MediaSender>(c->mediaKeys(), UdpSocket::Address{c->peerIp(), quint16(o["udp"].toInt())},
                                                   [c](const QByteArray &b) { c->send(MsgVideo, b); });
        startSharing();
    }
}

// ---- receiving -------------------------------------------------------------

void AppController::startReceiving() {
    Connection *c = m_in.conn;
    // The pipeline acknowledges through the link, and the link feeds the pipeline.
    auto link = std::make_shared<std::weak_ptr<MediaReceiver>>();
    m_receiver = std::make_shared<ReceiverPipeline>([c, link](const QByteArray &seq) {
        const auto m = link->lock();
        if (!m || !m->ack(seq)) c->send(MsgAck, seq);
    });
    auto r = m_receiver;
    m_mediaIn = std::make_shared<MediaReceiver>(c->mediaKeys(), m_listener.serverPort(),
                                                [r](const QByteArray &b) { r->push(b); });
    *link = m_mediaIn;
    connect(c, &Connection::video, c, [r, link](const QByteArray &b) {
        if (const auto m = link->lock()) m->switchToTcp();
        r->push(b);
    }, Qt::DirectConnection);
    connect(r.get(), &ReceiverPipeline::frameReady, this, [this] {
        if (!m_receiver) return;
        FramePtr f = m_receiver->takeFrame();
        if (!f) return;
        if (!m_viewer) {
            m_viewer = std::make_unique<ViewerWindow>(m_in.peerName);
            connect(m_viewer.get(), &ViewerWindow::closedByUser, this, [this] { stop(true); }, Qt::QueuedConnection);
            m_viewer->setStretch(m_settings.stretch);
            m_viewer->setShowStats(m_settings.showStats);
            if (QScreen *s = m_displaySpec().screen) {
                m_viewer->setScreen(s);
                m_viewer->move(s->availableGeometry().topLeft() + QPoint(40, 40));
            }
            m_viewer->setFullscreen(m_settings.fullscreen);
            m_in.phase = Phase::Live;
            emit stateChanged();
        }
        m_viewer->setFrame(std::move(f));
    });
    connect(r.get(), &ReceiverPipeline::stats, this, [this](const StreamStats &s) {
        m_in.stats = s;
        if (m_viewer) m_viewer->setStats(s);
        emit statsChanged();
    });
    connect(r.get(), &ReceiverPipeline::failed, this, [this](const QString &why) { end(true, why, true); });
    r->start(QThread::HighPriority);

    const DisplaySpec spec = m_displaySpec();
    c->sendJson({{"t", "screen"}, {"w", spec.size.width()}, {"h", spec.size.height()}, {"hz", spec.hz},
                 {"udp", m_mediaIn->port()}});
}

DisplaySpec AppController::specOf(QScreen *s) {
    DisplaySpec d{s, (QSizeF(s->size()) * s->devicePixelRatio()).toSize(), qRound(s->refreshRate())};
#ifndef _WIN32 // GNOME knows the exact mode; on Windows Qt's values are already exact
    for (const MonitorInfo &m : Capture::monitors())
        if (m.id == s->name()) {
            d.size = m.size;
            d.hz = qRound(m.hz);
        }
#endif
    return d;
}

// ---- sharing ---------------------------------------------------------------

void AppController::startSharing() {
    m_active = resolved();
    const QSize size = m_active.resolution.isEmpty() ? m_peerScreen : m_active.resolution;

    m_mailbox = std::make_unique<FrameMailbox>();
    m_capture.reset(Capture::create(*m_mailbox));
    connect(m_capture.get(), &Capture::failed, this, [this](const QString &why) { end(false, why, true); },
            Qt::QueuedConnection);
    startPipeline();

    CaptureRequest req;
    req.extend = m_mode == Mode::Extend;
    req.size = size;
    req.fps = m_peerHz; // always the full rate; a lower choice only thins out what is sent
    req.cursor = m_active.showCursor;
    req.monitor = m_monitor;
    if (!req.extend && req.monitor.isEmpty()) {
        const auto all = Capture::monitors();
        if (!all.isEmpty()) req.monitor = all.first().id;
    }
    m_capture->start(req);
}

StreamSettings AppController::resolved() const {
    StreamSettings s = m_settings.stream;
    s.fps = s.fps > 0 ? std::min(s.fps, m_peerHz) : m_peerHz;
    return s;
}

void AppController::startPipeline() {
    Connection *c = m_out.conn;
    const QSize size = m_active.resolution.isEmpty() ? m_peerScreen : m_active.resolution;
    auto m = m_mediaOut;
    m_sender = std::make_shared<SenderPipeline>(*m_mailbox, m_active, m_mode == Mode::Mirror ? size : QSize(),
                                                m_seq, [m](const QByteArray &b, qint64 rate) { m->sendFrame(b, rate); },
                                                [m] { return m->takeInfo(); });
    auto p = m_sender;
    m->setSinks([p](const QByteArray &b) { p->onAck(b); }, [p](bool force) { p->requestKeyFrame(force); });
    m_ackLink = connect(c, &Connection::ack, c, [p](const QByteArray &b) { p->onAck(b); }, Qt::DirectConnection);
    connect(p.get(), &SenderPipeline::stats, this, [this](const StreamStats &s) {
        m_out.stats = s;
        if (m_out.phase == Phase::Starting && !s.size.isEmpty()) {
            m_out.phase = Phase::Live;
            emit stateChanged();
        }
        emit statsChanged();
    });
    connect(p.get(), &SenderPipeline::failed, this, [this](const QString &why) { end(false, why, true); });
    p->start(QThread::HighPriority);
    m_mailbox->republish();
}

void AppController::stopPipeline() {
    if (!m_sender) return;
    disconnect(m_ackLink);
    if (m_mediaOut) m_mediaOut->setSinks({}, {});
    m_sender->requestStop();
    m_sender->wait();
    m_sender.reset();
}

void AppController::applySettings() {
    m_settings.save();
    m_discovery.setName(m_settings.deviceName);
    if (m_viewer) {
        m_viewer->setStretch(m_settings.stretch);
        m_viewer->setShowStats(m_settings.showStats);
    }
    if (!m_capture || !m_sender) return;
    const StreamSettings next = resolved();
    const bool display = next.resolution != m_active.resolution;
    stopPipeline();
    if ((m_mode == Mode::Extend && display) || next.showCursor != m_active.showCursor) {
        m_capture->stop();
        m_capture.reset();
        startSharing();
    } else {
        m_active = next;
        startPipeline();
    }
}

// ---- ending ----------------------------------------------------------------

void AppController::stop(bool incoming) { end(incoming, {}, true); }

void AppController::end(bool incoming, const QString &reason, bool tellPeer) {
    Link &l = incoming ? m_in : m_out;
    if (!l.conn) return;
    const bool wasQuiet = incoming && l.peerId.isEmpty(); // e.g. a port scan; not worth an error
    Connection *c = l.conn;
    l = {};
    if (incoming) {
        if (m_receiver) {
            m_receiver->requestStop();
            m_receiver->wait();
            m_mediaIn.reset();
            m_receiver.reset();
        }
        m_viewer.reset();
    } else {
        stopPipeline();
        m_mediaOut.reset();
        if (m_capture) m_capture->stop();
        // end() can be running inside one of the capture's own signals
        if (m_capture) m_capture.release()->deleteLater();
        m_mailbox.reset();
    }
    if (tellPeer)
        c->sendJson({{"t", "bye"}, {"reason", reason.isEmpty() ? QString() : tr("The other device reported: %1").arg(reason)}});
    c->shutdown();
    emit stateChanged();
    if (!reason.isEmpty() && !wasQuiet) emit error(reason);
}
