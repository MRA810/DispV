#pragma once
#include "Frame.h"
#include <QByteArray>
#include <QList>
#include <QSize>
#include <QString>
#include <QStringList>

struct AVCodecContext;
struct AVPacket;
struct AVBufferRef;
struct SwsContext;

enum CodecId : quint8 { CodecH264 = 0, CodecHevc = 1 };

struct EncoderConfig {
    QSize size;
    int fps = 60;
    qint64 bitrate = 10000000;
    QString codec = "h264";
    QString preference = "auto";
};

struct EncodedPacket {
    QByteArray data;
    bool key = false;
};

class VideoEncoder {
public:
    ~VideoEncoder() { close(); }
    // Tries each suitable encoder in turn, hardware first.
    bool open(const EncoderConfig &cfg, QString *error = nullptr);
    void close();
    bool setBitrate(qint64 bitrate);
    // Starts over, so that the next frame can be decoded on its own. Unlike a
    // key-frame flag, this works the same with every encoder.
    bool restart() { return open(m_cfg); }
    // Scales and converts as needed. Falls through to the next encoder if one
    // opens but then fails on a real frame, as some hardware encoders do.
    bool encode(const AVFrame *bgr, QList<EncodedPacket> &out);

    QString name() const { return m_name; }
    CodecId codecId() const { return m_codecId; }
    bool isOpen() const { return m_ctx != nullptr; }

private:
    bool tryOpen(const QString &name);
    bool encodeOnce(const AVFrame *bgr, QList<EncodedPacket> &out);

    EncoderConfig m_cfg;
    QString m_name;
    QStringList m_broken;
    CodecId m_codecId = CodecH264;
    AVCodecContext *m_ctx = nullptr;
    AVBufferRef *m_hwDevice = nullptr;
    SwsContext *m_sws = nullptr;
    AVPacket *m_pkt = nullptr;
    FramePtr m_yuv;
    QSize m_srcSize;
    qint64 m_pts = 0;
};

class VideoDecoder {
public:
    ~VideoDecoder() { close(); }
    bool open(CodecId codec);
    void close();
    bool isOpen() const { return m_ctx != nullptr; }
    CodecId codecId() const { return m_codecId; }
    bool decode(const char *data, int size, QList<FramePtr> &out);

private:
    AVCodecContext *m_ctx = nullptr;
    AVPacket *m_pkt = nullptr;
    CodecId m_codecId = CodecH264;
};
