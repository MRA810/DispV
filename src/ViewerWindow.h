#pragma once
#include "Frame.h"
#include "SenderPipeline.h"
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QTimer>

// Shows the other computer's picture. Double-click or F11 toggles full screen.
class ViewerWindow : public QOpenGLWidget, protected QOpenGLFunctions {
    Q_OBJECT
public:
    explicit ViewerWindow(const QString &peerName);
    ~ViewerWindow() override;
    void setFrame(FramePtr f);
    void setStats(const StreamStats &s);
    void setStretch(bool on);
    void setShowStats(bool on);
    void setFullscreen(bool on);

signals:
    void closedByUser();

protected:
    void initializeGL() override;
    void paintGL() override;
    void keyPressEvent(QKeyEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void closeEvent(QCloseEvent *e) override;

private:
    void keepAwake(bool on);
    void showHint();
    FramePtr m_frame;
    bool m_dirty = false, m_stretch = false, m_showStats = false, m_hint = true;
    StreamStats m_stats;
    QOpenGLShaderProgram m_program;
    GLuint m_tex[3] = {};
    QSize m_texSize;
    QTimer m_hintTimer;
    uint m_inhibitCookie = 0;
};
