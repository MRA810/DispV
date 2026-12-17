#include "ViewerWindow.h"
#include <QCloseEvent>
#include <QKeyEvent>
#include <QPainter>
#ifdef _WIN32
#include <windows.h>
#else
#include <QDBusInterface>
#include <QDBusReply>
#endif

#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif

ViewerWindow::ViewerWindow(const QString &peerName) {
    setWindowTitle(tr("%1 — DispV").arg(peerName));
    setAttribute(Qt::WA_QuitOnClose, false);
    setMinimumSize(320, 200);
    resize(1280, 720);
    setMouseTracking(true);
    m_hintTimer.setSingleShot(true);
    connect(&m_hintTimer, &QTimer::timeout, this, [this] {
        m_hint = false;
        if (isFullScreen()) setCursor(Qt::BlankCursor);
        update();
    });
    showHint();
    keepAwake(true);
}

ViewerWindow::~ViewerWindow() {
    keepAwake(false);
    if (m_tex[0]) {
        makeCurrent();
        glDeleteTextures(3, m_tex);
        m_program.removeAllShaders();
        doneCurrent();
    }
}

void ViewerWindow::keepAwake(bool on) {
#ifdef _WIN32
    SetThreadExecutionState(on ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
#else
    QDBusInterface s("org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver");
    if (on) {
        QDBusReply<uint> r = s.call("Inhibit", "DispV", "Showing another computer's screen");
        if (r.isValid()) m_inhibitCookie = r.value();
    } else if (m_inhibitCookie) {
        s.call("UnInhibit", m_inhibitCookie);
    }
#endif
}

void ViewerWindow::setFrame(FramePtr f) {
    if (!f) return;
    m_frame = std::move(f);
    m_dirty = true;
    update();
}
void ViewerWindow::setStats(const StreamStats &s) {
    m_stats = s;
    if (m_showStats) update();
}
void ViewerWindow::setStretch(bool on) {
    m_stretch = on;
    update();
}
void ViewerWindow::setShowStats(bool on) {
    m_showStats = on;
    update();
}
void ViewerWindow::setFullscreen(bool on) {
    if (on)
        showFullScreen();
    else
        showNormal();
    showHint();
}
void ViewerWindow::showHint() {
    m_hint = true;
    unsetCursor();
    m_hintTimer.start(3500);
    update();
}

void ViewerWindow::initializeGL() {
    initializeOpenGLFunctions();
    m_program.addShaderFromSourceCode(QOpenGLShader::Vertex, R"(
        attribute vec2 pos;
        attribute vec2 uv;
        varying vec2 v;
        void main() { v = uv; gl_Position = vec4(pos, 0.0, 1.0); })");
    // BT.709 limited range to RGB
    m_program.addShaderFromSourceCode(QOpenGLShader::Fragment, R"(
        varying vec2 v;
        uniform sampler2D ty;
        uniform sampler2D tu;
        uniform sampler2D tv;
        void main() {
            float y = (texture2D(ty, v).r - 0.062745) * 1.164384;
            float u = texture2D(tu, v).r - 0.501961;
            float w = texture2D(tv, v).r - 0.501961;
            gl_FragColor = vec4(y + 1.792741 * w, y - 0.213249 * u - 0.532909 * w, y + 2.112402 * u, 1.0);
        })");
    m_program.bindAttributeLocation("pos", 0);
    m_program.bindAttributeLocation("uv", 1);
    if (!m_program.link()) qWarning() << "Shader:" << m_program.log();
    glGenTextures(3, m_tex);
    for (GLuint t : m_tex) {
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    m_texSize = {};
    m_dirty = true;
}

void ViewerWindow::paintGL() {
    const qreal dpr = devicePixelRatio();
    const QSizeF win = QSizeF(size()) * dpr;
    glViewport(0, 0, int(win.width()), int(win.height()));
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);

    const bool usable = m_frame && (m_frame->format == AV_PIX_FMT_YUV420P || m_frame->format == AV_PIX_FMT_YUVJ420P);
    if (usable) {
        const QSize fs(m_frame->width, m_frame->height);
        for (int i = 0; i < 3; ++i) {
            glActiveTexture(GLenum(GL_TEXTURE0 + i));
            glBindTexture(GL_TEXTURE_2D, m_tex[i]);
            if (!m_dirty) continue;
            const int w = i ? (fs.width() + 1) / 2 : fs.width(), h = i ? (fs.height() + 1) / 2 : fs.height();
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, m_frame->linesize[i]);
            if (m_texSize != fs)
                glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, m_frame->data[i]);
            else
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RED, GL_UNSIGNED_BYTE, m_frame->data[i]);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4); // the default, which QPainter relies on
        }
        m_texSize = fs;
        m_dirty = false;

        QSizeF s = win;
        if (!m_stretch) s = QSizeF(fs).scaled(win, Qt::KeepAspectRatio);
        const float x = float(s.width() / win.width()), y = float(s.height() / win.height());
        const float pos[] = {-x, -y, x, -y, -x, y, x, y};
        const float uv[] = {0, 1, 1, 1, 0, 0, 1, 0};
        m_program.bind();
        m_program.setUniformValue("ty", 0);
        m_program.setUniformValue("tu", 1);
        m_program.setUniformValue("tv", 2);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        m_program.enableAttributeArray(0);
        m_program.enableAttributeArray(1);
        m_program.setAttributeArray(0, pos, 2);
        m_program.setAttributeArray(1, uv, 2);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        m_program.disableAttributeArray(0);
        m_program.disableAttributeArray(1);
        m_program.release();
        glActiveTexture(GL_TEXTURE0);
    }
    if (!m_hint && !m_showStats) return;

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    auto pill = [&](const QString &text, bool top) {
        QFont f = font();
        f.setPointSizeF(top ? 10 : 12);
        p.setFont(f);
        const QRect t = p.fontMetrics().boundingRect(text).adjusted(-16, -9, 16, 9);
        QRect r(QPoint(0, 0), t.size());
        r.moveCenter({width() / 2, 0});
        top ? r.moveTop(12) : r.moveBottom(height() - 36);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 170));
        p.drawRoundedRect(r, 8, 8);
        p.setPen(Qt::white);
        p.drawText(r, Qt::AlignCenter, text);
    };
    if (m_showStats)
        pill(tr("%1 × %2   %3 fps   %4 Mbps").arg(m_stats.size.width()).arg(m_stats.size.height())
                 .arg(m_stats.fps, 0, 'f', 0).arg(m_stats.mbps, 0, 'f', 1), true);
    if (m_hint)
        pill(isFullScreen() ? tr("Press Esc to leave full screen") : tr("Press F11 for full screen"), false);
}

void ViewerWindow::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_F11)
        setFullscreen(!isFullScreen());
    else if (e->key() == Qt::Key_Escape && isFullScreen())
        setFullscreen(false);
    else
        QOpenGLWidget::keyPressEvent(e);
}
void ViewerWindow::mouseDoubleClickEvent(QMouseEvent *) { setFullscreen(!isFullScreen()); }
void ViewerWindow::mouseMoveEvent(QMouseEvent *) {
    if (!m_hint && isFullScreen()) showHint();
}
void ViewerWindow::closeEvent(QCloseEvent *e) {
    e->accept();
    emit closedByUser();
}
