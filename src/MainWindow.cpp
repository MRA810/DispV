#include "MainWindow.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSlider>
#include <QStackedWidget>
#include <QStyleHints>
#include <QUrl>
#include <QVBoxLayout>
#ifdef _WIN32
#include "VirtualDisplayWindows.h"
#endif

namespace {
QLabel *label(const QString &text, const char *role = nullptr, bool wrap = false) {
    auto *l = new QLabel(text);
    l->setTextFormat(Qt::PlainText); // names come from other devices
    if (role) l->setProperty("role", role);
    l->setWordWrap(wrap);
    return l;
}
QPushButton *button(const QString &text, const char *kind = "secondary") {
    auto *b = new QPushButton(text);
    b->setProperty("kind", kind);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}
// A check box drawn as an on/off switch.
class Switch : public QCheckBox {
public:
    static inline QColor on, off, knob;
    QSize sizeHint() const override { return {46, 28}; }

protected:
    bool hitButton(const QPoint &p) const override { return rect().contains(p); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF track(2, (height() - 22) / 2.0, 42, 22);
        p.setPen(Qt::NoPen);
        p.setBrush(isChecked() ? on : off);
        p.drawRoundedRect(track, 11, 11);
        p.setBrush(knob);
        p.drawEllipse(QPointF(isChecked() ? track.right() - 11 : track.left() + 11, track.center().y()), 8, 8);
        if (hasFocus()) {
            p.setPen(QPen(on, 1.5));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(track.adjusted(-1.5, -1.5, 1.5, 1.5), 12.5, 12.5);
        }
    }
};
QFrame *card(const char *tone = "plain") {
    auto *f = new QFrame;
    f->setProperty("card", tone);
    return f;
}
void clear(QLayout *l) {
    while (QLayoutItem *i = l->takeAt(0)) {
        if (QWidget *w = i->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete i;
    }
}
QWidget *scrollPage(QVBoxLayout *&layout) {
    auto *area = new QScrollArea;
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *inner = new QWidget;
    inner->setObjectName("page");
    layout = new QVBoxLayout(inner);
    layout->setContentsMargins(28, 20, 28, 24);
    layout->setSpacing(12);
    area->setWidget(inner);
    return area;
}
// A setting: name and explanation on the left, control on the right.
QWidget *row(const QString &title, const QString &help, QWidget *control) {
    auto *w = new QWidget;
    auto *h = new QHBoxLayout(w);
    h->setContentsMargins(0, 6, 0, 6);
    h->setSpacing(20);
    auto *v = new QVBoxLayout;
    v->setSpacing(2);
    v->addWidget(label(title, "strong"));
    if (!help.isEmpty()) v->addWidget(label(help, "muted", true));
    h->addLayout(v, 1);
    h->addWidget(control, 0, Qt::AlignVCenter);
    control->setAccessibleName(title);
    return w;
}
} // namespace

MainWindow::MainWindow(AppController &app) : m_app(app), m_s(app.settings()) {
    setWindowTitle("DispV");
    setObjectName("root");
    resize(780, 680);
    setMinimumSize(620, 480);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *bar = new QFrame;
    bar->setObjectName("bar");
    auto *h = new QHBoxLayout(bar);
    h->setContentsMargins(28, 14, 28, 0);
    h->setSpacing(4);
    m_tabs = new QButtonGroup(this);
    const QStringList names{tr("Share"), tr("Picture quality"), tr("This device")};
    for (int i = 0; i < names.size(); ++i) {
        auto *b = button(names[i], "tab");
        b->setCheckable(true);
        m_tabs->addButton(b, i);
        h->addWidget(b);
    }
    h->addStretch();
    m_nameLabel = label({}, "muted");
    h->addWidget(m_nameLabel);
    root->addWidget(bar);

    m_errorCard = card("error");
    auto *eh = new QHBoxLayout(m_errorCard);
    eh->setContentsMargins(28, 10, 20, 10);
    m_errorText = label({}, nullptr, true);
    auto *dismiss = button(tr("Dismiss"), "link");
    connect(dismiss, &QPushButton::clicked, m_errorCard, &QWidget::hide);
    eh->addWidget(m_errorText, 1);
    eh->addWidget(dismiss);
    m_errorCard->hide();
    root->addWidget(m_errorCard);

    m_pages = new QStackedWidget;
    m_pages->addWidget(buildShare());
    m_pages->addWidget(buildQuality());
    m_pages->addWidget(buildDevice());
    root->addWidget(m_pages, 1);

    connect(m_tabs, &QButtonGroup::idClicked, this, &MainWindow::showPage);
    showPage(0);

    m_applyTimer.setSingleShot(true); // so that dragging a slider restarts the video once
    connect(&m_applyTimer, &QTimer::timeout, this, [this] { m_app.applySettings(); });

    connect(&m_app, &AppController::devicesChanged, this, &MainWindow::refreshDevices);
    connect(&m_app, &AppController::stateChanged, this, [this] {
        refreshSessions();
        refreshDevices();
        refreshPaired();
    });
    connect(&m_app, &AppController::statsChanged, this, &MainWindow::refreshStats);
    connect(&m_app, &AppController::error, this, &MainWindow::showError);
    connect(&m_app, &AppController::attention, this, [this] {
        showPage(0);
        showNormal();
        raise();
        activateWindow();
        QApplication::alert(this);
    });

    // Offer the monitor this window is on, not always the main one.
    m_app.setDisplaySpec([this] { return AppController::specOf(screen()); });

    applyStyle();
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &MainWindow::applyStyle);
    refreshSessions();
    refreshDevices();
    refreshPaired();
    refreshSummary();
}

void MainWindow::showPage(int i) {
    m_tabs->button(i)->setChecked(true);
    m_pages->setCurrentIndex(i);
}

// ---- Share -----------------------------------------------------------------

QWidget *MainWindow::buildShare() {
    QVBoxLayout *v;
    QWidget *page = scrollPage(v);
    m_sessions = new QVBoxLayout;
    m_sessions->setSpacing(12);
    v->addLayout(m_sessions);
    v->addWidget(label(tr("Nearby devices"), "title"));
    m_devices = new QVBoxLayout;
    m_devices->setSpacing(10);
    v->addLayout(m_devices);
    v->addStretch();

    auto *foot = new QHBoxLayout;
    auto *quality = button({}, "link");
    quality->setObjectName("summaryLink");
    connect(quality, &QPushButton::clicked, this, [this] { showPage(1); });
    auto *manual = button(tr("Connect by address"), "link");
    connect(manual, &QPushButton::clicked, this, &MainWindow::connectByAddress);
    foot->addWidget(quality);
    foot->addStretch();
    foot->addWidget(manual);
    v->addLayout(foot);
    return page;
}

void MainWindow::refreshDevices() {
    clear(m_devices);
    const auto devices = m_app.devices();
    const bool busy = m_app.outgoing().conn != nullptr;
    for (const DeviceInfo &d : devices) {
        auto *c = card();
        auto *h = new QHBoxLayout(c);
        h->setContentsMargins(18, 14, 14, 14);
        h->setSpacing(10);
        auto *v = new QVBoxLayout;
        v->setSpacing(2);
        v->addWidget(label(d.name, "strong"));
        v->addWidget(label(m_s.isPaired(d.id) ? tr("%1, paired").arg(d.os) : d.os, "muted"));
        h->addLayout(v, 1);
        auto *mirror = button(tr("Copy my screen"));
        mirror->setToolTip(tr("%1 shows the same picture as this computer").arg(d.name));
        auto *extend = button(tr("Use as second display"), "primary");
        extend->setToolTip(tr("%1 becomes an extra monitor that you can drag windows onto").arg(d.name));
        mirror->setEnabled(!busy);
        extend->setEnabled(!busy);
        const QString host = d.address.toString();
        connect(mirror, &QPushButton::clicked, this, [=, this] { share(d.name, host, d.port, Mode::Mirror, mirror); });
        connect(extend, &QPushButton::clicked, this, [=, this] { share(d.name, host, d.port, Mode::Extend, extend); });
        h->addWidget(mirror);
        h->addWidget(extend);
        m_devices->addWidget(c);
    }
    if (devices.isEmpty()) {
        auto *c = card("empty");
        auto *v = new QVBoxLayout(c);
        v->setContentsMargins(24, 28, 24, 28);
        v->setSpacing(6);
        auto *t = label(tr("Looking for devices…"), "strong");
        auto *s = label(tr("Open DispV on the other computer and connect it to the same Wi-Fi. It appears here by itself."),
                        "muted", true);
        t->setAlignment(Qt::AlignCenter);
        s->setAlignment(Qt::AlignCenter);
        v->addWidget(t);
        v->addWidget(s);
        m_devices->addWidget(c);
    }
}

void MainWindow::share(const QString &name, const QString &host, quint16 port, Mode mode, QWidget *anchor) {
    m_errorCard->hide();
    QString monitor;
    if (mode == Mode::Mirror) {
        const auto all = Capture::monitors();
        if (all.size() > 1) {
            QMenu menu;
            for (const MonitorInfo &m : all) menu.addAction(m.label)->setData(m.id);
            const QAction *a = menu.exec(anchor->mapToGlobal(QPoint(0, anchor->height())));
            if (!a) return;
            monitor = a->data().toString();
        }
    }
    m_app.shareTo(name, host, port, mode, monitor);
}

void MainWindow::connectByAddress() {
    const QStringList mine = AppController::localAddresses();
    bool ok = false;
    const QString text = QInputDialog::getText(
        this, tr("Connect by address"),
        tr("Type the address shown under \"This device\" on the other computer.\nThis computer is %1.")
            .arg(mine.isEmpty() ? tr("not on a network") : mine.join(", ")),
        QLineEdit::Normal, {}, &ok).trimmed();
    if (!ok || text.isEmpty()) return;
    const QString host = text.section(':', 0, 0);
    const int port = text.contains(':') ? text.section(':', 1).toInt() : 47801;
    if (QHostAddress(host).isNull() || port < 1 || port > 65535)
        return showError(tr("\"%1\" is not an address. It should look like 192.168.1.20.").arg(text));
    QMessageBox box(this);
    box.setWindowTitle(tr("Connect by address"));
    box.setText(tr("How do you want to use %1?").arg(host));
    auto *extend = box.addButton(tr("Use as second display"), QMessageBox::AcceptRole);
    auto *mirror = box.addButton(tr("Copy my screen"), QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() == extend) share(host, host, quint16(port), Mode::Extend, this);
    if (box.clickedButton() == mirror) share(host, host, quint16(port), Mode::Mirror, this);
}

void MainWindow::refreshSessions() {
    clear(m_sessions);
    m_outStats = m_inStats = nullptr;
    for (const bool incoming : {true, false}) {
        const auto &l = incoming ? m_app.incoming() : m_app.outgoing();
        if (!l.conn || (incoming && l.phase == Phase::Connecting)) continue;
        const bool asking = l.phase == Phase::Confirming && !l.localOk;
        auto *c = card(asking ? "ask" : "active");
        auto *v = new QVBoxLayout(c);
        v->setContentsMargins(20, 16, 16, 16);
        v->setSpacing(8);
        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(10);

        if (l.phase == Phase::Confirming && (asking || l.needsCode)) {
            v->addWidget(label(incoming ? tr("%1 wants to show its screen here").arg(l.peerName)
                                        : tr("Connect to %1").arg(l.peerName), "title", true));
            if (l.needsCode) {
                v->addWidget(label(tr("Check that %1 shows the same code:").arg(l.peerName), "muted", true));
                v->addWidget(label(l.code, "code"));
            }
            if (asking) {
                auto *yes = button(l.needsCode ? tr("The codes match") : tr("Allow"), "primary");
                auto *no = button(l.needsCode ? tr("They are different") : tr("Decline"));
                connect(yes, &QPushButton::clicked, this, [=, this] { m_app.approve(incoming); });
                connect(no, &QPushButton::clicked, this, [=, this] { m_app.stop(incoming); });
                buttons->addWidget(yes);
                buttons->addWidget(no);
            } else {
                v->addWidget(label(tr("Now confirm the code on %1.").arg(l.peerName), "muted", true));
                auto *cancel = button(tr("Cancel"));
                connect(cancel, &QPushButton::clicked, this, [=, this] { m_app.stop(incoming); });
                buttons->addWidget(cancel);
            }
            buttons->addStretch();
            v->addLayout(buttons);
        } else {
            QString title, detail;
            if (incoming) {
                title = l.phase == Phase::Live ? tr("Showing %1's screen").arg(l.peerName)
                                               : tr("Waiting for %1's screen…").arg(l.peerName);
            } else if (l.phase == Phase::Live) {
                title = m_app.mode() == Mode::Extend ? tr("%1 is your second display").arg(l.peerName)
                                                     : tr("%1 shows a copy of your screen").arg(l.peerName);
            } else if (l.phase == Phase::Starting) {
                title = m_app.mode() == Mode::Extend ? tr("Adding a second display…") : tr("Starting…");
#ifdef _WIN32
                if (m_app.mode() == Mode::Extend)
                    detail = tr("Windows asks for permission. The first time it also asks to install the display driver.");
#endif
            } else {
                title = tr("Connecting to %1…").arg(l.peerName);
            }
            v->addWidget(label(title, "title", true));
            auto *stats = label(detail, "muted", true);
            v->addWidget(stats);
            (incoming ? m_inStats : m_outStats) = l.phase == Phase::Live ? stats : nullptr;
            if (!incoming && l.phase == Phase::Live && m_app.mode() == Mode::Extend) {
                auto *arrange = button(tr("Arrange displays"));
                connect(arrange, &QPushButton::clicked, this, [] {
#ifdef _WIN32
                    QDesktopServices::openUrl(QUrl("ms-settings:display"));
#else
                    QProcess::startDetached("gnome-control-center", {"display"});
#endif
                });
                buttons->addWidget(arrange);
            }
            buttons->addStretch();
            auto *stop = button(l.phase == Phase::Live ? tr("Stop") : tr("Cancel"), "danger");
            connect(stop, &QPushButton::clicked, this, [=, this] { m_app.stop(incoming); });
            buttons->addWidget(stop);
            v->addLayout(buttons);
        }
        m_sessions->addWidget(c);
    }
    refreshStats();
}

void MainWindow::refreshStats() {
    auto base = [](const StreamStats &s) {
        if (s.size.isEmpty()) return tr("Waiting for the picture");
        if (s.fps < 1) return tr("%1 × %2, nothing is moving").arg(s.size.width()).arg(s.size.height());
        return tr("%1 × %2, %3 fps, %4 Mbps").arg(s.size.width()).arg(s.size.height())
            .arg(s.fps, 0, 'f', 0).arg(s.mbps, 0, 'f', 1);
    };
    if (m_outStats) {
        const StreamStats &s = m_app.outgoing().stats;
        QString t = base(s);
        if (s.latencyMs > 0) t += tr(", %1 ms delay").arg(s.latencyMs, 0, 'f', 0);
        t += s.udp ? tr(", UDP") : tr(", TCP (UDP is blocked by a firewall)");
        if (s.lossPercent >= 1) t += tr(", %1% lost and re-sent").arg(s.lossPercent, 0, 'f', 0);
        t = tr("Their screen: %1 × %2, %3 Hz\nSending: ").arg(m_app.peerScreen().width())
                .arg(m_app.peerScreen().height()).arg(m_app.peerHz()) + t;
        const bool hw = !s.encoder.startsWith("lib");
        m_outStats->setText(t + (hw ? tr(", hardware encoding") : tr(", software encoding")));
    }
    if (m_inStats) m_inStats->setText(base(m_app.incoming().stats));
}

void MainWindow::showError(const QString &text) {
    m_errorText->setText(text);
    m_errorCard->show();
}

// ---- Picture quality -------------------------------------------------------

QWidget *MainWindow::buildQuality() {
    QVBoxLayout *v;
    QWidget *page = scrollPage(v);
    v->addWidget(label(tr("What matters most?"), "title"));

    auto *presets = new QHBoxLayout;
    presets->setSpacing(10);
    m_presets = new QButtonGroup(this);
    const QList<QPair<QString, QString>> options{{tr("Smooth"), tr("Least delay, for slow networks")},
                                                 {tr("Balanced"), tr("Good for everyday use")},
                                                 {tr("Sharp"), tr("Clearest text, for fast networks")},
                                                 {tr("Custom"), tr("Choose your own data rate")}};
    for (int i = 0; i < options.size(); ++i) {
        auto *b = button({}, "choice");
        b->setCheckable(true);
        b->setAccessibleName(options[i].first);
        b->setMinimumHeight(92);
        auto *bl = new QVBoxLayout(b);
        bl->setContentsMargins(14, 10, 10, 10);
        bl->setSpacing(2);
        bl->addWidget(label(options[i].first, "strong"));
        bl->addWidget(label(options[i].second, "muted", true));
        bl->addStretch();
        for (QLabel *l : b->findChildren<QLabel *>()) l->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_presets->addButton(b, i);
        presets->addWidget(b, 1);
    }
    v->addLayout(presets);
    m_presets->button(int(m_s.stream.quality))->setChecked(true);
    connect(m_presets, &QButtonGroup::idClicked, this, [this](int i) {
        m_s.stream.quality = Quality(i);
        changed();
    });

    auto *rate = new QWidget;
    auto *rh = new QHBoxLayout(rate);
    rh->setContentsMargins(0, 0, 0, 0);
    m_bitrate = new QSlider(Qt::Horizontal);
    m_bitrate->setRange(2, 100);
    m_bitrate->setValue(m_s.stream.bitrateMbps);
    m_bitrate->setFixedWidth(200);
    m_bitrateValue = label({}, "strong");
    m_bitrateValue->setFixedWidth(80);
    m_bitrateValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    rh->addWidget(m_bitrate);
    rh->addWidget(m_bitrateValue);
    m_bitrateRow = row(tr("Data rate"), tr("Higher looks better but needs faster Wi-Fi."), rate);
    v->addWidget(m_bitrateRow);
    connect(m_bitrate, &QSlider::valueChanged, this, [this](int x) {
        m_s.stream.bitrateMbps = x;
        changed();
    });

    m_resolution = new QComboBox;
    m_resolution->addItem(tr("Match the other screen"), QSize());
    for (const QSize s : {QSize(1280, 720), QSize(1366, 768), QSize(1600, 900), QSize(1920, 1080), QSize(1920, 1200),
                          QSize(2560, 1440), QSize(2560, 1600), QSize(3840, 2160)})
        m_resolution->addItem(QString("%1 × %2").arg(s.width()).arg(s.height()), s);
    m_fps = new QComboBox;
    m_fps->addItem(tr("Match the other screen"), 0);
    for (int f : {240, 165, 144, 120, 90, 75, 60, 45, 30, 24}) m_fps->addItem(tr("%1 fps").arg(f), f);
    m_codec = new QComboBox;
    m_codec->addItem(tr("H.264, works everywhere"), "h264");
    m_codec->addItem(tr("H.265, clearer at the same data rate"), "hevc");
    m_encoder = new QComboBox;
    m_encoder->addItem(tr("Automatic"), "auto");
    m_encoder->addItem(tr("Software only"), "software");

    auto bind = [this](QComboBox *box, const QVariant &value, auto setter) {
        box->setCurrentIndex(std::max(0, box->findData(value)));
        box->setMinimumWidth(230);
        connect(box, &QComboBox::currentIndexChanged, this, [=, this] {
            setter(box->currentData());
            changed();
        });
    };
    bind(m_resolution, m_s.stream.resolution, [this](const QVariant &x) { m_s.stream.resolution = x.toSize(); });
    bind(m_fps, m_s.stream.fps, [this](const QVariant &x) { m_s.stream.fps = x.toInt(); });
    bind(m_codec, m_s.stream.codec, [this](const QVariant &x) { m_s.stream.codec = x.toString(); });
    bind(m_encoder, m_s.stream.encoder, [this](const QVariant &x) { m_s.stream.encoder = x.toString(); });

    auto *adaptive = new Switch;
    adaptive->setChecked(m_s.stream.adaptive);
    connect(adaptive, &QCheckBox::toggled, this, [this](bool on) {
        m_s.stream.adaptive = on;
        changed();
    });
    auto *cursor = new Switch;
    cursor->setChecked(m_s.stream.showCursor);
    connect(cursor, &QCheckBox::toggled, this, [this](bool on) {
        m_s.stream.showCursor = on;
        changed();
    });

    v->addWidget(row(tr("Resolution"), tr("Lower resolutions are lighter on Wi-Fi."), m_resolution));
    v->addWidget(row(tr("Frame rate"), tr("Matching uses everything the screen can do, such as 144 Hz. Lower it to save Wi-Fi and processor."), m_fps));
    v->addWidget(row(tr("Adjust to Wi-Fi automatically"), tr("Lowers the data rate for a while when the connection is slow."), adaptive));
    v->addWidget(row(tr("Show mouse pointer"), {}, cursor));
    v->addWidget(row(tr("Video format"), tr("H.265 needs a supported graphics card. Without one, H.264 is used."), m_codec));
    v->addWidget(row(tr("Video encoder"), tr("Choose software if the picture has glitches."), m_encoder));
    m_summary = label({}, "muted", true);
    v->addWidget(m_summary);
    v->addStretch();
    return page;
}

void MainWindow::changed() {
    refreshSummary();
    m_applyTimer.start(400);
}

void MainWindow::refreshSummary() {
    const StreamSettings &s = m_s.stream;
    m_bitrateRow->setVisible(s.quality == Quality::Custom);
    m_bitrateValue->setText(tr("%1 Mbps").arg(s.bitrateMbps));
    const QString size = s.resolution.isEmpty() ? tr("the other screen's resolution")
                                                : QString("%1 × %2").arg(s.resolution.width()).arg(s.resolution.height());
    const double mbps = double(s.targetBitrate(s.resolution.isEmpty() ? QSize(1920, 1080) : s.resolution)) / 1e6;
    m_summary->setText(tr("Uses up to about %1 Mbps at %2 fps%3.").arg(mbps, 0, 'f', 0).arg(s.fps ? s.fps : 60)
                           .arg(s.resolution.isEmpty() ? tr(" on a 1920 × 1080 screen") : QString()));
    const QStringList names{tr("Smooth"), tr("Balanced"), tr("Sharp"), tr("Custom")};
    if (auto *b = findChild<QPushButton *>("summaryLink"))
        b->setText(s.fps == 0 && s.resolution.isEmpty()
                       ? tr("Quality: %1, matches the other screen").arg(names[int(s.quality)])
                       : tr("Quality: %1, %2, %3").arg(names[int(s.quality)],
                             s.fps ? tr("%1 fps").arg(s.fps) : tr("the other screen's frame rate"), size));
    m_nameLabel->setText(m_s.deviceName);
}

// ---- This device -----------------------------------------------------------

QWidget *MainWindow::buildDevice() {
    QVBoxLayout *v;
    QWidget *page = scrollPage(v);
    v->addWidget(label(tr("This device"), "title"));

    auto *name = new QLineEdit(m_s.deviceName);
    name->setMaxLength(40);
    name->setFixedWidth(230);
    connect(name, &QLineEdit::editingFinished, this, [=, this] {
        const QString n = name->text().trimmed();
        if (n.isEmpty()) return name->setText(m_s.deviceName);
        if (n == m_s.deviceName) return;
        m_s.deviceName = n;
        m_s.save();
        changed();
    });
    v->addWidget(row(tr("Name"), tr("What other devices see."), name));

    const QStringList ips = AppController::localAddresses();
    auto *address = label(ips.isEmpty() ? tr("Not connected") : ips.join(", "), "strong");
    address->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(row(tr("Address"), tr("For \"Connect by address\" on the other computer."), address));

    v->addSpacing(8);
    v->addWidget(label(tr("When another computer uses this screen"), "title"));
    auto check = [&](const QString &title, const QString &help, bool Settings::*field) {
        auto *c = new Switch;
        c->setChecked(m_s.*field);
        connect(c, &QCheckBox::toggled, this, [=, this](bool on) {
            m_s.*field = on;
            changed();
        });
        v->addWidget(row(title, help, c));
    };
    check(tr("Let paired devices connect without asking"), {}, &Settings::autoAccept);
    check(tr("Open in full screen"), tr("Press Esc to leave, F11 to return."), &Settings::fullscreen);
    check(tr("Stretch to fill the screen"), tr("Removes black bars but can distort the picture."), &Settings::stretch);
    check(tr("Show speed on the picture"), tr("Resolution, frames per second and data rate."), &Settings::showStats);

    v->addSpacing(8);
    v->addWidget(label(tr("Paired devices"), "title"));
    m_paired = new QVBoxLayout;
    v->addLayout(m_paired);

#ifdef _WIN32
    if (VirtualDisplayWindows::driverInstalled()) {
        auto *remove = button(tr("Remove"));
        connect(remove, &QPushButton::clicked, this, [this, remove] {
            if (m_app.outgoing().conn) return showError(tr("Stop sharing first."));
            if (VirtualDisplayWindows::removeDriver())
                remove->setEnabled(false);
            else
                showError(tr("The display driver was not removed."));
        });
        v->addSpacing(8);
        v->addWidget(row(tr("Virtual display driver"), tr("Needed to use another device as a second display."), remove));
    }
#endif
    v->addStretch();
    return page;
}

void MainWindow::refreshPaired() {
    clear(m_paired);
    for (const PairedDevice &p : std::as_const(m_s.paired)) {
        auto *b = button(tr("Forget"));
        connect(b, &QPushButton::clicked, this, [=, this] {
            m_s.removePaired(p.id);
            refreshPaired();
            refreshDevices();
        }, Qt::QueuedConnection);
        m_paired->addWidget(row(p.name, {}, b));
    }
    if (m_s.paired.isEmpty())
        m_paired->addWidget(label(tr("None yet. Devices are added here the first time you connect them."), "muted", true));
}

void MainWindow::closeEvent(QCloseEvent *e) {
    if (m_app.outgoing().phase == Phase::Live &&
        QMessageBox::question(this, tr("Quit DispV?"), tr("This stops sharing your screen."),
                              QMessageBox::Yes | QMessageBox::Cancel) != QMessageBox::Yes) {
        e->ignore();
        return;
    }
    if (m_applyTimer.isActive()) m_s.save();
    e->accept();
    qApp->quit();
}

void MainWindow::applyStyle() {
    const bool dark = QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark ||
                      QGuiApplication::palette().color(QPalette::Window).lightness() < 110;
    QHash<QString, QString> c;
    if (dark)
        c = {{"bg", "#17191c"}, {"surface", "#212429"}, {"line", "#363b42"}, {"text", "#eceef0"}, {"muted", "#a3abb5"},
             {"accent", "#4d9fff"}, {"onaccent", "#08182b"}, {"accenth", "#74b4ff"}, {"tint", "#1b2d43"},
             {"danger", "#ff8a80"}, {"errbg", "#46211f"}, {"hover", "#2b3037"}};
    else
        c = {{"bg", "#f4f5f7"}, {"surface", "#ffffff"}, {"line", "#d5d9df"}, {"text", "#1b1f24"}, {"muted", "#5b6571"},
             {"accent", "#1663c7"}, {"onaccent", "#ffffff"}, {"accenth", "#0f4fa3"}, {"tint", "#e4eefb"},
             {"danger", "#b3261e"}, {"errbg", "#fbe3e1"}, {"hover", "#eceff3"}};
    QString q = R"(
        #root, #page, QScrollArea { background: @bg; color: @text; }
        QLabel { color: @text; background: transparent; font-size: 14px; }
        QLabel[role="title"] { font-size: 18px; font-weight: 600; }
        QLabel[role="strong"] { font-weight: 600; }
        QLabel[role="muted"] { color: @muted; font-size: 13px; }
        QLabel[role="code"] { font-size: 38px; font-weight: 700; letter-spacing: 3px; padding: 2px 0 6px 0; }
        #bar { background: @surface; border: none; border-bottom: 1px solid @line; }
        QFrame[card] { background: @surface; border: 1px solid @line; border-radius: 10px; }
        QFrame[card="empty"] { background: transparent; border: 1px dashed @line; }
        QFrame[card="active"], QFrame[card="ask"] { background: @tint; border: 1px solid @accent; }
        QFrame[card="error"] { background: @errbg; border: none; border-radius: 0; }
        QPushButton { font-size: 14px; border-radius: 7px; padding: 8px 14px; color: @text; }
        QPushButton[kind="secondary"] { background: @surface; border: 1px solid @line; }
        QPushButton[kind="secondary"]:hover { background: @hover; }
        QPushButton[kind="primary"] { background: @accent; color: @onaccent; border: 1px solid @accent; font-weight: 600; }
        QPushButton[kind="primary"]:hover { background: @accenth; border-color: @accenth; }
        QPushButton[kind="danger"] { background: @surface; color: @danger; border: 1px solid @danger; font-weight: 600; }
        QPushButton[kind="danger"]:hover { background: @errbg; }
        QPushButton[kind="link"] { background: transparent; border: 1px solid transparent; color: @accent; padding: 6px 4px; }
        QPushButton[kind="link"]:hover { text-decoration: underline; }
        QPushButton[kind="tab"] { background: transparent; border: none; border-bottom: 3px solid transparent;
                                  border-radius: 0; padding: 9px 12px; color: @muted; }
        QPushButton[kind="tab"]:hover { color: @text; }
        QPushButton[kind="tab"]:focus { color: @accent; border-color: transparent; }
        QPushButton[kind="tab"]:checked { color: @text; border-bottom: 3px solid @accent; }
        QPushButton[kind="choice"] { background: @surface; border: 1px solid @line; border-radius: 10px; }
        QPushButton[kind="choice"]:hover { background: @hover; }
        QPushButton[kind="choice"]:checked { background: @tint; border: 2px solid @accent; }
        QPushButton[kind="secondary"]:focus, QPushButton[kind="choice"]:focus { border-color: @accent; }
        QPushButton[kind="primary"]:focus { border-color: @text; }
        QPushButton:disabled { color: @muted; background: @hover; border-color: @line; }
        QComboBox, QLineEdit { background: @surface; color: @text; border: 1px solid @line; border-radius: 7px;
                               padding: 7px 10px; font-size: 14px; }
        QComboBox::drop-down { border: none; width: 30px; }
        QComboBox::down-arrow { image: url(:/dispv/arrow.png); width: 12px; height: 12px; }
        QComboBox:focus, QLineEdit:focus { border-color: @accent; }
        QComboBox QAbstractItemView { background: @surface; color: @text; selection-background-color: @tint;
                                      selection-color: @text; }
    )";
    for (auto it = c.begin(); it != c.end(); ++it)
        q.replace(QRegularExpression("@" + it.key() + "\\b"), it.value());
    Switch::on = QColor(c["accent"]);
    Switch::off = QColor(c["muted"]);
    Switch::knob = QColor(c["surface"]);
    setStyleSheet(q);
}
