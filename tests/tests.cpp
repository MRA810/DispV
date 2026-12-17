#include "CursorOverlay.h"
#include "SecureChannel.h"
#include "MediaLink.h"
#include "SenderPipeline.h"
#include "ReceiverPipeline.h"
#include "VideoCodec.h"
#include <QCoreApplication>
#include <QtEndian>
#include <cstdio>
#include <thread>

static int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static void testChannel() {
    const Identity a = Identity::generate(), b = Identity::generate();
    SecureChannel c(SecureChannel::Client, a), s(SecureChannel::Server, b);
    QList<Message> in;
    QByteArray m1 = c.start(), m2, m3, none;
    for (char ch : m1) CHECK(s.feed(QByteArray(1, ch), in, m2)); // one byte at a time
    CHECK(c.feed(m2, in, m3));
    CHECK(c.established() && !s.established());
    CHECK(s.feed(m3, in, none));
    CHECK(s.established() && none.isEmpty());
    CHECK(c.mediaKeys() == s.mediaKeys() && c.mediaKeys().size() == 64);
    CHECK(c.code() == s.code() && c.code().size() == 7);
    CHECK(memcmp(c.peerKey().constData(), b.pub.data(), 32) == 0);
    CHECK(memcmp(s.peerKey().constData(), a.pub.data(), 32) == 0);

    const QByteArray big(60000, 'x');
    QByteArray wire = c.seal(1, "hello");
    wire += c.seal(2, big);
    CHECK(!wire.contains("hello"));
    CHECK(s.feed(wire, in, none) && in.size() == 2 && in[0].body == "hello" && in[1].type == 2 && in[1].body == big);
    in.clear();
    CHECK(c.feed(s.seal(3, "back"), in, none) && in.size() == 1 && in[0].body == "back");
    in.clear();

    QByteArray bad = c.seal(1, "tamper");
    bad[bad.size() - 1] = char(bad[bad.size() - 1] ^ 1);
    CHECK(!s.feed(bad, in, none) && in.isEmpty());
    CHECK(!s.feed(c.seal(1, "after"), in, none)); // stays failed
}

static void testChannelRejects() {
    const Identity a = Identity::generate(), b = Identity::generate(), m = Identity::generate();
    QList<Message> in;
    { // revealed keys must match the commitment
        SecureChannel c(SecureChannel::Client, a), other(SecureChannel::Client, m), s(SecureChannel::Server, b);
        QByteArray r, r1, r2;
        s.feed(c.start(), in, r);
        other.feed(r, in, r2);
        CHECK(!s.feed(r2, in, r1) && !s.established());
    }
    { // someone in the middle causes different codes on the two screens
        SecureChannel c(SecureChannel::Client, a), ms(SecureChannel::Server, m), mc(SecureChannel::Client, m), s(SecureChannel::Server, b);
        QByteArray r1, r2, r3, r4, n;
        ms.feed(c.start(), in, r1); c.feed(r1, in, r2); ms.feed(r2, in, n);
        s.feed(mc.start(), in, r3); mc.feed(r3, in, r4); s.feed(r4, in, n);
        CHECK(c.established() && s.established() && c.code() != s.code());
    }
    { // replayed message
        SecureChannel c(SecureChannel::Client, a), s(SecureChannel::Server, b);
        QByteArray r1, r2, n;
        s.feed(c.start(), in, r1); c.feed(r1, in, r2); s.feed(r2, in, n);
        const QByteArray w = c.seal(1, "once");
        CHECK(s.feed(w, in, n) && !s.feed(w, in, n));
    }
    { // junk and oversized lengths
        SecureChannel s(SecureChannel::Server, b);
        QByteArray n;
        CHECK(!s.feed(QByteArray(64, '\xff'), in, n));
    }
}

static void paint(AVFrame *f, int t) {
    for (int y = 0; y < f->height; ++y) {
        auto *p = reinterpret_cast<uint32_t *>(f->data[0] + y * f->linesize[0]);
        for (int x = 0; x < f->width; ++x) p[x] = x < f->width / 2 ? 0x00C83214 : (((x + t * 8) / 32 + y / 32) & 1 ? 0xF0F0F0 : 0x202020);
    }
}

static void testCursor() {
    FrameMailbox box;
    FramePtr f = box.blank(64, 48);
    auto px = [&](int x, int y) { return reinterpret_cast<uint32_t *>(f->data[0] + y * f->linesize[0])[x] & 0xFFFFFF; };
    auto clean = [&] {
        for (int y = 0; y < 48; ++y)
            for (int x = 0; x < 64; ++x)
                if (px(x, y) != 0x204060) return false;
        return true;
    };
    for (int y = 0; y < 48; ++y)
        for (int x = 0; x < 64; ++x) reinterpret_cast<uint32_t *>(f->data[0] + y * f->linesize[0])[x] = 0x204060;
    std::vector<uint8_t> shape; // 8x8: opaque RGB(255,128,0), last column transparent
    for (int i = 0; i < 64; ++i)
        for (int v : {255, 128, 0, 255}) shape.push_back(i % 8 == 7 ? 0 : uint8_t(v));
    CursorOverlay c;
    c.setShape(shape.data(), 8, 8, 32, 2, 3);
    c.draw(f.get());
    CHECK(clean()); // no position yet
    CHECK(c.moveTo(20, 20) && !c.moveTo(20, 20));
    c.draw(f.get());
    CHECK(px(18, 17) == 0xFF8000 && px(24, 24) == 0xFF8000);
    CHECK(px(17, 17) == 0x204060 && px(25, 20) == 0x204060 && px(18, 25) == 0x204060);
    c.erase(f.get());
    CHECK(clean());
    for (auto [x, y] : {std::pair{0, 0}, {63, 47}, {-50, 10}, {500, 500}}) { // over and past the edges
        c.moveTo(x, y);
        c.draw(f.get());
        CHECK(clean() == (x < 0 || x > 63));
        c.erase(f.get());
        CHECK(clean());
    }
    c.moveTo(20, 20);
    c.draw(f.get());
    c.setShape(nullptr, 0, 0, 0, 0, 0); // erasing must not depend on the new shape
    c.erase(f.get());
    CHECK(clean());
    CHECK(c.hide() && !c.hide());
}

static void testReplay() { // a copied packet must not redirect replies
    QByteArray keys(64, 0);
    secureRandom(reinterpret_cast<uint8_t *>(keys.data()), 64);
    MediaReceiver rx(keys, 0, [](const QByteArray &) {});
    DatagramCipher cipher(keys.left(32), keys.mid(32, 32));
    UdpSocket peer, attacker;
    peer.bind(0);
    attacker.bind(0);
    const UdpSocket::Address to{0x7F000001, rx.port()};
    UdpSocket::Address from;
    char buf[2048];
    const QByteArray ping = cipher.seal(QByteArray(1, char(1)));
    peer.send(to, ping);
    CHECK(peer.receive(buf, sizeof buf, 2000, from) > 0);
    attacker.send(to, ping);
    CHECK(attacker.receive(buf, sizeof buf, 300, from) <= 0);
    peer.receive(buf, sizeof buf, 300, from); // the answer to the copy, if any
    CHECK(rx.ack(QByteArray(4, 0)));
    CHECK(peer.receive(buf, sizeof buf, 2000, from) > 0);
}

static void testPipeline(const QString &encoder, int loss = 0, bool blocked = false) {
    FrameMailbox box;
    StreamSettings s;
    s.encoder = encoder;
    s.fps = 60;
    s.adaptive = false;
    QByteArray keys(64, 0);
    secureRandom(reinterpret_cast<uint8_t *>(keys.data()), 64);
    UdpSocket::testLossPercent = loss;
    std::shared_ptr<ReceiverPipeline> rx;
    std::unique_ptr<MediaReceiver> in;
    quint32 lastSeq = 0;
    int disorder = 0;
    std::unique_ptr<SenderPipeline> txp;
    auto seen = [&](const QByteArray &b) {
        const quint32 q = qFromLittleEndian<quint32>(b.constData());
        if (q != lastSeq + 1) ++disorder;
        lastSeq = q;
        rx->push(b);
    };
    rx = std::make_shared<ReceiverPipeline>([&](const QByteArray &b) { if (!in->ack(b)) txp->onAck(b); });
    in = std::make_unique<MediaReceiver>(keys, 0, seen);
    MediaSender out(keys, {0x7F000001, blocked ? quint16(9) : in->port()}, [&](const QByteArray &b) { in->switchToTcp(); seen(b); });
    txp = std::make_unique<SenderPipeline>(box, s, QSize(960, 540), std::make_shared<quint32>(0),
        [&](const QByteArray &b, qint64 r) { out.sendFrame(b, r); }, [&] { return out.takeInfo(); });
    SenderPipeline &tx = *txp;
    out.setSinks([&](const QByteArray &b) { tx.onAck(b); }, [&](bool f) { tx.requestKeyFrame(f); });
    QString used;
    int shown = 0;
    FramePtr got;
    QObject::connect(&tx, &SenderPipeline::stats, &tx, [&](const StreamStats &st) {
        if (!st.encoder.isEmpty()) used = st.encoder;
        std::printf("  %s %dx%d %.1f fps %.2f Mbps %.1f ms %s %.1f%% resent\n", qPrintable(st.encoder), st.size.width(), st.size.height(), st.fps, st.mbps, st.latencyMs, st.udp ? "udp" : "tcp", st.lossPercent);
    }, Qt::DirectConnection);
    QObject::connect(rx.get(), &ReceiverPipeline::frameReady, rx.get(), [&] {
        if (FramePtr f = rx->takeFrame()) { got = f; ++shown; }
    }, Qt::DirectConnection);
    rx->start();
    tx.start();
    for (int i = 0; i < 150; ++i) {
        FramePtr f = box.blank(1920, 1080);
        paint(f.get(), i);
        box.publish(f);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    out.setSinks({}, {});
    tx.requestStop(); tx.wait();
    UdpSocket::testLossPercent = 0;
    rx->requestStop(); rx->wait();
    std::printf("pipeline (%s -> %s): %d frames shown, loss %d%%, %d skips\n", qPrintable(encoder), qPrintable(used), shown, loss, disorder);
    CHECK(shown > (loss || blocked ? 40 : 100));
    CHECK(loss || disorder == 0);
    CHECK(got && got->width == 960 && got->height == 540);
    if (got) { // left half is RGB(200,50,20): BT.709 limited Y=84 U=100 V=195
        const int y = got->data[0][270 * got->linesize[0] + 200], u = got->data[1][135 * got->linesize[1] + 100], v = got->data[2][135 * got->linesize[2] + 100];
        std::printf("  colour Y%d U%d V%d\n", y, u, v);
        CHECK(std::abs(y - 84) < 4 && std::abs(u - 100) < 4 && std::abs(v - 195) < 4);
    }
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    testChannel();
    testChannelRejects();
    testCursor();
    testReplay();
    CHECK(fitSize({2560, 1440}, {1920, 1200}) == QSize(1920, 1080));
    CHECK(fitSize({1280, 720}, {1920, 1080}) == QSize(1280, 720));
    CHECK(fitSize({1367, 769}, {}) == QSize(1366, 768));
    testPipeline("software");
    testPipeline("auto");
    testPipeline("software", 5);
    testPipeline("software", 25);
    testPipeline("software", 0, true); // firewall: falls back to TCP
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures != 0;
}
