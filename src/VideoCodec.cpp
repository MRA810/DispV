#include "VideoCodec.h"
#include <QDebug>
#include <algorithm>
#include <cstring>
#include <thread>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace {
QString errorText(int e) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, buf, sizeof buf);
    return QString::fromUtf8(buf);
}

QStringList candidates(const EncoderConfig &cfg) {
    const bool hevc = cfg.codec == "hevc";
    const QString p = hevc ? "hevc" : "h264";
    QStringList hw, sw;
#ifdef _WIN32
    hw = {p + "_nvenc", p + "_amf", p + "_qsv", p + "_mf"};
    sw = {"libx264", "libopenh264"};
#else
    hw = {p + "_nvenc", p + "_vaapi"};
    sw = {"libx264", "libopenh264"};
#endif
    QStringList out;
    if (cfg.preference != "software") out += hw;
    // Software HEVC is too slow for live use, so without hardware use H.264.
    if (hevc && cfg.preference != "software") out += candidates({cfg.size, cfg.fps, cfg.bitrate, "h264", "hardware"});
    out += sw;
    out.removeDuplicates();
    return out;
}

void setRate(AVCodecContext *c, qint64 bitrate, int fps) {
    c->bit_rate = bitrate;
    c->rc_max_rate = bitrate;
    // A small buffer keeps every frame small enough to send promptly.
    c->rc_buffer_size = int(qMin<qint64>(bitrate * 6 / fps, 200000000));
}
} // namespace

bool VideoEncoder::tryOpen(const QString &name) {
    close();
    const AVCodec *codec = avcodec_find_encoder_by_name(name.toUtf8().constData());
    if (!codec) return false;
    const bool vaapi = name.endsWith("_vaapi");

    AVCodecContext *c = avcodec_alloc_context3(codec);
    c->width = m_cfg.size.width();
    c->height = m_cfg.size.height();
    c->time_base = {1, m_cfg.fps};
    c->framerate = {m_cfg.fps, 1};
    c->gop_size = m_cfg.fps * 10; // the link is reliable, so key frames are rarely needed
    c->max_b_frames = 0;
    c->flags |= AV_CODEC_FLAG_LOW_DELAY;
    c->color_range = AVCOL_RANGE_MPEG;
    c->colorspace = AVCOL_SPC_BT709;
    c->color_primaries = AVCOL_PRI_BT709;
    c->color_trc = AVCOL_TRC_BT709;
    c->pix_fmt = name.startsWith("lib") ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
    setRate(c, m_cfg.bitrate, m_cfg.fps);

    if (vaapi) {
        if (av_hwdevice_ctx_create(&m_hwDevice, AV_HWDEVICE_TYPE_VAAPI, nullptr, nullptr, 0) < 0) {
            avcodec_free_context(&c);
            return false;
        }
        AVBufferRef *ref = av_hwframe_ctx_alloc(m_hwDevice);
        auto *fc = reinterpret_cast<AVHWFramesContext *>(ref->data);
        fc->format = AV_PIX_FMT_VAAPI;
        fc->sw_format = AV_PIX_FMT_NV12;
        fc->width = c->width;
        fc->height = c->height;
        fc->initial_pool_size = 8;
        if (av_hwframe_ctx_init(ref) < 0) {
            av_buffer_unref(&ref);
            av_buffer_unref(&m_hwDevice);
            avcodec_free_context(&c);
            return false;
        }
        c->pix_fmt = AV_PIX_FMT_VAAPI;
        c->hw_frames_ctx = ref;
    }

    AVDictionary *o = nullptr;
    auto opt = [&](const char *k, const char *v) { av_dict_set(&o, k, v, 0); };
    if (name == "libx264") {
        const double load = double(c->width) * c->height * m_cfg.fps;
        opt("preset", load <= 1920.0 * 1080 * 61 ? "veryfast" : load <= 2560.0 * 1440 * 61 ? "superfast" : "ultrafast");
        opt("tune", "zerolatency");
        opt("forced-idr", "1");
    } else if (name == "libopenh264") {
        opt("rc_mode", "bitrate");
        opt("allow_skip_frames", "0");
        c->thread_count = 4;
        c->slices = 4;
    } else if (name.endsWith("_nvenc")) {
        opt("preset", "p3");
        opt("tune", "ull");
        opt("rc", "cbr");
        opt("zerolatency", "1");
        opt("delay", "0");
    } else if (name.endsWith("_amf")) {
        opt("usage", "ultralowlatency");
        opt("quality", "balanced");
        opt("rc", "cbr");
    } else if (name.endsWith("_qsv")) {
        opt("preset", "veryfast");
        opt("async_depth", "1");
    } else if (name.endsWith("_mf")) {
        opt("hw_encoding", "1");
        opt("scenario", "display_remoting");
        opt("rate_control", "cbr");
    } else if (vaapi) {
        opt("async_depth", "1");
    }
    const int r = avcodec_open2(c, codec, &o);
    av_dict_free(&o);
    if (r < 0) {
        qInfo().noquote() << "Encoder" << name << "not available:" << errorText(r);
        avcodec_free_context(&c);
        av_buffer_unref(&m_hwDevice);
        return false;
    }
    m_ctx = c;
    m_name = name;
    m_codecId = codec->id == AV_CODEC_ID_HEVC ? CodecHevc : CodecH264;
    m_pkt = av_packet_alloc();
    m_pts = 0;

    m_yuv = makeFrame();
    m_yuv->format = vaapi ? AV_PIX_FMT_NV12 : c->pix_fmt;
    m_yuv->width = c->width;
    m_yuv->height = c->height;
    m_yuv->color_range = AVCOL_RANGE_MPEG;
    m_yuv->colorspace = AVCOL_SPC_BT709;
    return true;
}

bool VideoEncoder::open(const EncoderConfig &cfg, QString *error) {
    m_cfg = cfg;
    av_log_set_level(AV_LOG_ERROR);
    for (const QString &name : candidates(cfg)) {
        if (m_broken.contains(name)) continue;
        if (tryOpen(name)) return true;
    }
    if (error) *error = QStringLiteral("No working video encoder was found.");
    return false;
}

void VideoEncoder::close() {
    avcodec_free_context(&m_ctx);
    av_buffer_unref(&m_hwDevice);
    av_packet_free(&m_pkt);
    if (m_sws) sws_free_context(&m_sws);
    m_yuv.reset();
    m_srcSize = {};
}

bool VideoEncoder::setBitrate(qint64 bitrate) {
    m_cfg.bitrate = bitrate;
    if (!m_ctx) return false;
    if (m_name == "libx264" || m_name.endsWith("_nvenc")) { // these can change while running
        setRate(m_ctx, bitrate, m_cfg.fps);
        return true;
    }
    return open(m_cfg);
}

bool VideoEncoder::encode(const AVFrame *bgr, QList<EncodedPacket> &out) {
    while (m_ctx) {
        if (encodeOnce(bgr, out)) return true;
        qWarning().noquote() << "Encoder" << m_name << "failed, trying the next one";
        m_broken << m_name;
        out.clear();
        if (!open(m_cfg)) break;
    }
    return false;
}

bool VideoEncoder::encodeOnce(const AVFrame *bgr, QList<EncodedPacket> &out) {
    const QSize src(bgr->width, bgr->height);
    if (!m_sws || src != m_srcSize) {
        if (m_sws) sws_free_context(&m_sws);
        m_sws = sws_alloc_context();
        av_opt_set_int(m_sws, "srcw", src.width(), 0);
        av_opt_set_int(m_sws, "srch", src.height(), 0);
        av_opt_set_int(m_sws, "src_format", bgr->format, 0);
        av_opt_set_int(m_sws, "dstw", m_yuv->width, 0);
        av_opt_set_int(m_sws, "dsth", m_yuv->height, 0);
        av_opt_set_int(m_sws, "dst_format", m_yuv->format, 0);
        av_opt_set_int(m_sws, "sws_flags", src == m_cfg.size ? SWS_POINT : SWS_BILINEAR, 0);
        av_opt_set_int(m_sws, "threads", 4, 0);
        if (sws_init_context(m_sws, nullptr, nullptr) < 0) return false;
        // Must come after init, which resets the matrix to BT.601.
        const int *k = sws_getCoefficients(SWS_CS_ITU709);
        sws_setColorspaceDetails(m_sws, k, 1, k, 0, 0, 1 << 16, 1 << 16);
        m_srcSize = src;
    }
    // Encoders may keep a reference to the previous frame.
    if (!m_yuv->buf[0] || !av_frame_is_writable(m_yuv.get())) {
        FramePtr f = makeFrame();
        f->format = m_yuv->format;
        f->width = m_yuv->width;
        f->height = m_yuv->height;
        f->color_range = m_yuv->color_range;
        f->colorspace = m_yuv->colorspace;
        if (av_frame_get_buffer(f.get(), 0) < 0) return false;
        m_yuv = f;
    }
    if (sws_scale_frame(m_sws, m_yuv.get(), bgr) < 0) return false;
    m_yuv->pts = m_pts++;

    AVFrame *input = m_yuv.get();
    FramePtr hw;
    if (m_ctx->hw_frames_ctx) {
        hw = makeFrame();
        if (av_hwframe_get_buffer(m_ctx->hw_frames_ctx, hw.get(), 0) < 0 ||
            av_hwframe_transfer_data(hw.get(), m_yuv.get(), 0) < 0)
            return false;
        hw->pts = m_yuv->pts;
        hw->color_range = m_yuv->color_range;
        hw->colorspace = m_yuv->colorspace;
        input = hw.get();
    }
    if (avcodec_send_frame(m_ctx, input) < 0) return false;
    for (;;) {
        const int r = avcodec_receive_packet(m_ctx, m_pkt);
        if (r == AVERROR(EAGAIN)) return true;
        if (r < 0) return false;
        out.append({QByteArray(reinterpret_cast<const char *>(m_pkt->data), m_pkt->size),
                    bool(m_pkt->flags & AV_PKT_FLAG_KEY)});
        av_packet_unref(m_pkt);
    }
}

bool VideoDecoder::open(CodecId id) {
    close();
    const AVCodec *codec = avcodec_find_decoder(id == CodecHevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
    if (!codec) return false;
    m_ctx = avcodec_alloc_context3(codec);
    m_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    m_ctx->thread_type = FF_THREAD_SLICE; // frame threading would add latency
    m_ctx->thread_count = std::clamp(int(std::thread::hardware_concurrency()), 2, 8);
    if (avcodec_open2(m_ctx, codec, nullptr) < 0) {
        close();
        return false;
    }
    m_pkt = av_packet_alloc();
    m_codecId = id;
    return true;
}

void VideoDecoder::close() {
    avcodec_free_context(&m_ctx);
    av_packet_free(&m_pkt);
}

bool VideoDecoder::decode(const char *data, int size, QList<FramePtr> &out) {
    if (!m_ctx || av_new_packet(m_pkt, size) < 0) return false;
    memcpy(m_pkt->data, data, size_t(size));
    const int r = avcodec_send_packet(m_ctx, m_pkt);
    av_packet_unref(m_pkt);
    if (r < 0) return false;
    for (;;) {
        FramePtr f = makeFrame();
        if (avcodec_receive_frame(m_ctx, f.get()) < 0) return true;
        out.append(f);
    }
}
