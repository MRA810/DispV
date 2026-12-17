#pragma once
#include "AppController.h"
#include <QWidget>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QStackedWidget;
class QVBoxLayout;

class MainWindow : public QWidget {
    Q_OBJECT
public:
    explicit MainWindow(AppController &app);
    void showPage(int index);

protected:
    void closeEvent(QCloseEvent *e) override;

private:
    QWidget *buildShare();
    QWidget *buildQuality();
    QWidget *buildDevice();
    void applyStyle();
    void refreshSessions();
    void refreshStats();
    void refreshDevices();
    void refreshPaired();
    void refreshSummary();
    void share(const QString &name, const QString &host, quint16 port, Mode mode, QWidget *anchor);
    void connectByAddress();
    void showError(const QString &text);
    void changed(); // a setting was edited

    AppController &m_app;
    Settings &m_s;
    QButtonGroup *m_tabs;
    QStackedWidget *m_pages;
    QFrame *m_errorCard;
    QLabel *m_errorText;
    QVBoxLayout *m_sessions, *m_devices, *m_paired;
    QLabel *m_outStats = nullptr, *m_inStats = nullptr;
    QLabel *m_nameLabel, *m_summary, *m_bitrateValue;
    QWidget *m_bitrateRow;
    QButtonGroup *m_presets;
    QComboBox *m_resolution, *m_fps, *m_codec, *m_encoder;
    QSlider *m_bitrate;
    QTimer m_applyTimer;
};
