#include "CaptureLinux.h"
#include <QDBusArgument>
#include <QDBusInterface>
#include <QDBusMetaType>
#include <QDBusReply>
#include <cstring>
#include <utility>

#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>

struct ModeSize {
    uint w = 0, h = 0;
};
Q_DECLARE_METATYPE(ModeSize)
QDBusArgument &operator<<(QDBusArgument &a, const ModeSize &s) {
    a.beginStructure();
    a << s.w << s.h;
    a.endStructure();
    return a;
}
const QDBusArgument &operator>>(const QDBusArgument &a, ModeSize &s) {
    a.beginStructure();
    a >> s.w >> s.h;
    a.endStructure();
    return a;
}
using ModeList = QList<QVariantMap>;

namespace {
const QString kService = "org.gnome.Mutter.ScreenCast";
const QString kPath = "/org/gnome/Mutter/ScreenCast";

const pw_stream_events kEvents = [] {
    pw_stream_events e{};
    e.version = PW_VERSION_STREAM_EVENTS;
    e.state_changed = [](void *d, pw_stream_state, pw_stream_state s, const char *err) {
        static_cast<CaptureLinux *>(d)->onState(s, err);
    };
    e.param_changed = [](void *d, uint32_t id, const spa_pod *p) {
        static_cast<CaptureLinux *>(d)->onFormat(id, p);
    };
    e.process = [](void *d) { static_cast<CaptureLinux *>(d)->onProcess(); };
    return e;
}();
} // namespace

Capture *Capture::create(FrameMailbox &out) { return new CaptureLinux(out); }

// Asks GNOME rather than Qt: with fractional scaling Qt reports a rounded-up
// scale for screens, which gives the wrong pixel size.
QList<MonitorInfo> Capture::monitors() {
    QList<MonitorInfo> l;
    QDBusInterface config("org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
                          "org.gnome.Mutter.DisplayConfig");
    const QDBusMessage reply = config.call("GetCurrentState");
    if (reply.type() == QDBusMessage::ReplyMessage && reply.arguments().size() >= 2) {
        // a((ssss) a(siiddada{sv}) a{sv}): monitor names, modes, properties
        const auto a = reply.arguments().at(1).value<QDBusArgument>();
        a.beginArray();
        while (!a.atEnd()) {
            MonitorInfo m;
            QString vendor, product, serial;
            QVariantMap props;
            a.beginStructure();
            a.beginStructure();
            a >> m.id >> vendor >> product >> serial;
            a.endStructure();
            a.beginArray();
            while (!a.atEnd()) {
                QString id;
                int w = 0, h = 0;
                double hz = 0, scale = 0;
                QList<double> scales;
                QVariantMap mode;
                a.beginStructure();
                a >> id >> w >> h >> hz >> scale >> scales >> mode;
                a.endStructure();
                if (mode.value("is-current").toBool()) {
                    m.size = QSize(w, h);
                    m.hz = hz;
                }
            }
            a.endArray();
            a >> props;
            a.endStructure();
            if (m.size.isEmpty() || m.id.startsWith("Meta-")) continue; // off, or one of our own
            const QString name = props.value("display-name", m.id).toString();
            m.label = QString("%1 (%2 × %3)").arg(name).arg(m.size.width()).arg(m.size.height());
            l.append(m);
        }
        a.endArray();
    }
    return l;
}

CaptureLinux::CaptureLinux(FrameMailbox &out) : Capture(out), m_bus(QDBusConnection::sessionBus()) {
    qDBusRegisterMetaType<ModeSize>();
    qDBusRegisterMetaType<ModeList>();
    pw_init(nullptr, nullptr);
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this,
            [this] { emit failed(tr("GNOME did not start the screen stream.")); });
}

CaptureLinux::~CaptureLinux() { stop(); }

void CaptureLinux::start(const CaptureRequest &req) {
    m_req = req;
    QDBusInterface cast(kService, kPath, kService, m_bus);
    if (!cast.isValid()) {
        emit failed(tr("Sharing from Linux needs the GNOME desktop (the default on Ubuntu)."));
        return;
    }
    QDBusReply<QDBusObjectPath> session = cast.call("CreateSession", QVariantMap{});
    if (!session.isValid()) {
        emit failed(session.error().message());
        return;
    }
    m_session = session.value().path();
    m_bus.connect(kService, m_session, kService + ".Session", "Closed", this, SLOT(onSessionClosed()));

    QDBusInterface s(kService, m_session, kService + ".Session", m_bus);
    // 0: no pointer, 1: GNOME draws it, 2: GNOME reports it and we draw it.
    // Not 1 for a virtual monitor: while any real monitor has a hardware cursor,
    // GNOME (seen in 50.1) does not redraw the virtual one for pointer movement,
    // so the pointer would stay invisible until a click changes something.
    const uint cursorMode = !req.cursor ? 0 : req.extend ? 2 : 1;
    QVariantMap props{{"cursor-mode", cursorMode}};
    QDBusReply<QDBusObjectPath> stream;
    if (req.extend) {
        QVariantMap mode{{"size", QVariant::fromValue(ModeSize{uint(req.size.width()), uint(req.size.height())})},
                         {"refresh-rate", double(req.fps)},
                         {"is-preferred", true}};
        // GNOME 50+ honours "modes"; older versions ignore it and take the
        // size from the stream format requested in openStream().
        props["modes"] = QVariant::fromValue(ModeList{mode});
        props["is-platform"] = true;
        stream = s.call("RecordVirtual", props);
    } else {
        stream = s.call("RecordMonitor", req.monitor, props);
    }
    if (!stream.isValid()) {
        const QString why = stream.error().message();
        stop();
        emit failed(req.extend ? tr("GNOME could not create a second display: %1").arg(why) : why);
        return;
    }
    m_bus.connect(kService, stream.value().path(), kService + ".Stream", "PipeWireStreamAdded", this,
                  SLOT(onNode(uint)));
    m_timeout.start(8000);
    const QDBusMessage r = s.call("Start");
    if (r.type() == QDBusMessage::ErrorMessage) {
        stop();
        emit failed(r.errorMessage());
    }
}

void CaptureLinux::onNode(uint node) {
    m_timeout.stop();
    if (m_stream) return;
    if (!openStream(node)) {
        stop();
        emit failed(tr("Could not connect to PipeWire."));
    }
}

void CaptureLinux::onSessionClosed() {
    if (m_session.isEmpty()) return;
    m_session.clear();
    closeStream();
    emit failed(tr("Screen sharing was stopped by the system."));
}

void CaptureLinux::stop() {
    m_timeout.stop();
    closeStream();
    if (m_session.isEmpty()) return;
    const QString path = m_session;
    m_session.clear();
    m_bus.call(QDBusMessage::createMethodCall(kService, path, kService + ".Session", "Stop"), QDBus::Block, 2000);
}

bool CaptureLinux::openStream(uint32_t node) {
    m_loop = pw_thread_loop_new("dispv-capture", nullptr);
    if (!m_loop) return false;
    m_context = pw_context_new(pw_thread_loop_get_loop(m_loop), nullptr, 0);
    if (!m_context || pw_thread_loop_start(m_loop) < 0) return false;

    pw_thread_loop_lock(m_loop);
    bool ok = false;
    m_core = pw_context_connect(m_context, nullptr, 0);
    if (m_core) {
        m_stream = pw_stream_new(m_core, "DispV",
                                 pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                                                   PW_KEY_MEDIA_ROLE, "Screen", nullptr));
    }
    if (m_stream) {
        m_listener = std::make_unique<spa_hook>();
        pw_stream_add_listener(m_stream, m_listener.get(), &kEvents, this);

        uint8_t buf[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
        const spa_rectangle want = SPA_RECTANGLE(uint32_t(m_req.extend ? m_req.size.width() : 1920),
                                                 uint32_t(m_req.extend ? m_req.size.height() : 1080));
        const spa_rectangle lo = m_req.extend ? want : SPA_RECTANGLE(1, 1);
        const spa_rectangle hi = m_req.extend ? want : SPA_RECTANGLE(16384, 16384);
        const spa_fraction variable = SPA_FRACTION(0, 1);
        const spa_fraction rate = SPA_FRACTION(uint32_t(m_req.fps), 1);
        const spa_fraction rateLo = SPA_FRACTION(1, 1);
        const spa_pod *params[1];
        params[0] = static_cast<const spa_pod *>(spa_pod_builder_add_object(
            &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&want, &lo, &hi),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&variable),
            SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&rate, &rateLo, &rate)));
        ok = pw_stream_connect(m_stream, PW_DIRECTION_INPUT, node,
                               pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
                               params, 1) == 0;
    }
    pw_thread_loop_unlock(m_loop);
    return ok;
}

void CaptureLinux::closeStream() {
    if (!m_loop) return;
    pw_thread_loop_stop(m_loop);
    if (m_stream) pw_stream_destroy(m_stream);
    if (m_core) pw_core_disconnect(m_core);
    if (m_context) pw_context_destroy(m_context);
    pw_thread_loop_destroy(m_loop);
    m_listener.reset();
    m_stream = nullptr;
    m_core = nullptr;
    m_context = nullptr;
    m_loop = nullptr;
}

void CaptureLinux::onState(int state, const char *error) {
    if (state != PW_STREAM_STATE_ERROR) return;
    const QString why = QString::fromUtf8(error ? error : "stream error");
    QMetaObject::invokeMethod(this, [this, why] { emit failed(tr("Screen capture failed: %1").arg(why)); },
                              Qt::QueuedConnection);
}

void CaptureLinux::onFormat(uint32_t id, const void *p) {
    if (!p || id != SPA_PARAM_Format) return;
    spa_video_info_raw info{};
    if (spa_format_video_raw_parse(static_cast<const spa_pod *>(p), &info) < 0) return;
    m_width = int(info.size.width);
    m_height = int(info.size.height);

    uint8_t buf[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const spa_pod *params[3];
    params[0] = static_cast<const spa_pod *>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr))));
    params[1] = static_cast<const spa_pod *>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int(int(sizeof(spa_meta_header)))));
    const auto cursorSize = [](int side) {
        return int(sizeof(spa_meta_cursor) + sizeof(spa_meta_bitmap)) + side * side * 4;
    };
    params[2] = static_cast<const spa_pod *>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Cursor),
        SPA_PARAM_META_size, SPA_POD_CHOICE_RANGE_Int(cursorSize(384), cursorSize(1), cursorSize(1024))));
    pw_stream_update_params(m_stream, params, 3);
}

// Takes in what GNOME reports about the pointer; returns whether it changed.
bool CaptureLinux::readCursor(const spa_buffer *buffer) {
    const spa_meta *meta = spa_buffer_find_meta(buffer, SPA_META_Cursor);
    if (!meta || !meta->data || meta->size < sizeof(spa_meta_cursor)) return false;
    const auto *c = static_cast<const spa_meta_cursor *>(meta->data);
    if (!spa_meta_cursor_is_valid(c)) return m_cursor.hide(); // on another monitor, or hidden
    bool changed = m_cursor.moveTo(c->position.x, c->position.y);
    // The shape, with its hotspot, is only included when it is new.
    const size_t at = c->bitmap_offset;
    if (at < sizeof(spa_meta_cursor) || at + sizeof(spa_meta_bitmap) > meta->size) return changed;
    const auto *bitmap = SPA_PTROFF(c, at, const spa_meta_bitmap);
    const size_t w = bitmap->size.width, h = bitmap->size.height, room = meta->size - at;
    if (w == 0 || h == 0) {
        m_cursor.setShape(nullptr, 0, 0, 0, 0, 0);
        return true;
    }
    if (bitmap->format != SPA_VIDEO_FORMAT_RGBA || w > 1024 || h > 1024 || bitmap->stride < int(w * 4) ||
        bitmap->offset > room || size_t(bitmap->stride) * h > room - bitmap->offset)
        return changed;
    m_cursor.setShape(SPA_PTROFF(bitmap, bitmap->offset, const uint8_t), int(w), int(h), bitmap->stride,
                      c->hotspot.x, c->hotspot.y);
    return true;
}

void CaptureLinux::onProcess() {
    // Pointer movement arrives in buffers without a picture, so look at every
    // buffer and keep the newest one that has a picture.
    pw_buffer *newest = nullptr;
    bool moved = false;
    while (pw_buffer *b = pw_stream_dequeue_buffer(m_stream)) {
        const spa_buffer *sb = b->buffer;
        const auto *header = static_cast<const spa_meta_header *>(
            spa_buffer_find_meta_data(sb, SPA_META_Header, sizeof(spa_meta_header)));
        const bool broken = header && (header->flags & SPA_META_HEADER_FLAG_CORRUPTED);
        if (!broken) moved |= readCursor(sb);
        const spa_data &d = sb->datas[0];
        const bool picture = !broken && d.data && d.chunk && d.chunk->size > 0 &&
                             !(d.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) && m_width > 0 &&
                             d.chunk->stride >= m_width * 4 &&
                             d.chunk->offset + size_t(d.chunk->stride) * size_t(m_height) <= d.maxsize;
        if (picture) std::swap(newest, b);
        if (b) pw_stream_queue_buffer(m_stream, b);
    }

    const bool reuse = !newest && moved && m_shown && m_shown->width == m_width && m_shown->height == m_height;
    if (!newest && !reuse) return;
    if (FramePtr f = m_out.blank(m_width, m_height)) {
        const uint8_t *src = reuse ? m_shown->data[0] : nullptr;
        ptrdiff_t stride = reuse ? m_shown->linesize[0] : 0;
        if (newest) {
            const spa_data &d = newest->buffer->datas[0];
            src = static_cast<const uint8_t *>(d.data) + d.chunk->offset;
            stride = d.chunk->stride;
        }
        for (int y = 0; y < m_height; ++y)
            memcpy(f->data[0] + y * f->linesize[0], src + y * stride, size_t(m_width) * 4);
        if (reuse) m_cursor.erase(f.get());
        m_cursor.draw(f.get());
        m_shown = f;
        m_out.publish(std::move(f));
    }
    if (newest) pw_stream_queue_buffer(m_stream, newest);
}
