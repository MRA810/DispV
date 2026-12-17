#include "MediaLink.h"
#include <QtEndian>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen_type = int;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using socklen_type = socklen_t;
#endif
extern "C" {
#include "monocypher.h"
}

using namespace std::chrono;

namespace {
enum Type : char { Ping = 1, Pong, Video, Ack, Nack, KeyRequest };
constexpr int kChunk = 1350; // stays under a 1500-byte Wi-Fi packet with all headers
constexpr int kVideoHeader = 9, kCipherHeader = 8 + 16;
constexpr int kMaxFragments = 24000; // about 32 MB, the same limit as over TCP

template <class T> void put(QByteArray &b, T v) {
    v = qToLittleEndian(v);
    b.append(reinterpret_cast<const char *>(&v), sizeof v);
}
template <class T> T get(const QByteArray &b, int at) { return qFromLittleEndian<T>(b.constData() + at); }
int fragments(const QByteArray &body) { return int((body.size() + kChunk - 1) / kChunk); }

sockaddr_in toSockaddr(const UdpSocket::Address &a) {
    sockaddr_in s{};
    s.sin_family = AF_INET;
    s.sin_addr.s_addr = htonl(a.ip);
    s.sin_port = htons(a.port);
    return s;
}
} // namespace

// ---- UdpSocket -------------------------------------------------------------

UdpSocket::UdpSocket() {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    m_fd = qintptr(::socket(AF_INET, SOCK_DGRAM, 0));
    const int size = 4 * 1024 * 1024;
    setsockopt(m_fd, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&size), sizeof size);
    setsockopt(m_fd, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&size), sizeof size);
}

UdpSocket::~UdpSocket() {
#ifdef _WIN32
    closesocket(SOCKET(m_fd));
    WSACleanup();
#else
    ::close(int(m_fd));
#endif
}

bool UdpSocket::bind(quint16 preferredPort) {
    for (const quint16 p : {preferredPort, quint16(0)}) {
        const sockaddr_in a = toSockaddr({INADDR_ANY, p});
        if (::bind(m_fd, reinterpret_cast<const sockaddr *>(&a), sizeof a) == 0) return true;
    }
    return false;
}

quint16 UdpSocket::port() const {
    sockaddr_in a{};
    socklen_type len = sizeof a;
    getsockname(m_fd, reinterpret_cast<sockaddr *>(&a), &len);
    return ntohs(a.sin_port);
}

void UdpSocket::send(const Address &to, const QByteArray &data) {
    if (const int loss = testLossPercent; loss > 0 && std::rand() % 100 < loss) return;
    const sockaddr_in a = toSockaddr(to);
    ::sendto(m_fd, data.constData(), int(data.size()), 0, reinterpret_cast<const sockaddr *>(&a), sizeof a);
}

int UdpSocket::receive(char *buf, int size, int timeoutMs, Address &from) {
#ifdef _WIN32
    WSAPOLLFD p{SOCKET(m_fd), POLLRDNORM, 0};
    if (WSAPoll(&p, 1, timeoutMs) <= 0) return -1;
#else
    pollfd p{int(m_fd), POLLIN, 0};
    if (::poll(&p, 1, timeoutMs) <= 0) return -1;
#endif
    sockaddr_in a{};
    socklen_type len = sizeof a;
    const int n = int(::recvfrom(m_fd, buf, size, 0, reinterpret_cast<sockaddr *>(&a), &len));
    from = {ntohl(a.sin_addr.s_addr), ntohs(a.sin_port)};
    return n;
}

// ---- DatagramCipher --------------------------------------------------------

QByteArray DatagramCipher::seal(const QByteArray &plain) {
    QByteArray out(kCipherHeader + plain.size(), Qt::Uninitialized);
    auto *p = reinterpret_cast<uint8_t *>(out.data());
    uint8_t nonce[24] = {};
    qToLittleEndian<quint64>(m_counter.fetch_add(1), nonce);
    memcpy(p, nonce, 8);
    crypto_aead_lock(p + kCipherHeader, p + 8, reinterpret_cast<const uint8_t *>(m_tx.constData()), nonce, nullptr, 0,
                     reinterpret_cast<const uint8_t *>(plain.constData()), size_t(plain.size()));
    return out;
}

bool DatagramCipher::open(const char *data, int size, QByteArray &plain) const {
    if (size <= kCipherHeader) return false;
    const auto *p = reinterpret_cast<const uint8_t *>(data);
    uint8_t nonce[24] = {};
    memcpy(nonce, p, 8);
    plain.resize(size - kCipherHeader);
    return crypto_aead_unlock(reinterpret_cast<uint8_t *>(plain.data()), p + 8,
                              reinterpret_cast<const uint8_t *>(m_rx.constData()), nonce, nullptr, 0,
                              p + kCipherHeader, size_t(plain.size())) == 0;
}

// ---- MediaSender -----------------------------------------------------------

MediaSender::MediaSender(const QByteArray &keys, UdpSocket::Address peer, BytesFn tcpFallback)
    : m_cipher(keys.left(32), keys.mid(32, 32)), m_peer(peer), m_tcp(std::move(tcpFallback)) {
    m_socket.bind(0);
    m_thread = std::thread([this] { run(); });
}

MediaSender::~MediaSender() {
    m_stop = true;
    m_cv.notify_all();
    m_thread.join();
}

void MediaSender::setSinks(BytesFn onAck, std::function<void(bool)> onKeyRequest) {
    std::lock_guard l(m_sinkMutex);
    m_onAck = std::move(onAck);
    m_onKey = std::move(onKeyRequest);
}

LinkInfo MediaSender::takeInfo() {
    const int sent = m_sent.exchange(0), resent = m_resent.exchange(0);
    std::lock_guard l(m_mutex);
    return {m_mode == Udp, sent ? 100.0 * resent / sent : 0};
}

void MediaSender::sendFragment(const QByteArray &body, quint32 seq, int index) {
    QByteArray p;
    p.reserve(kVideoHeader + kChunk);
    p.append(char(Video));
    put<quint32>(p, seq);
    put<quint16>(p, quint16(index));
    put<quint16>(p, quint16(fragments(body)));
    p.append(body.constData() + qsizetype(index) * kChunk, std::min<qsizetype>(kChunk, body.size() - qsizetype(index) * kChunk));
    m_socket.send(m_peer, m_cipher.seal(p));
}

void MediaSender::sendFrame(const QByteArray &body, qint64 bitrate) {
    const quint32 seq = get<quint32>(body, 0);
    const int count = fragments(body);
    {
        std::unique_lock l(m_mutex);
        m_cv.wait(l, [this] { return m_stop || m_mode != Probing; });
        if (m_stop || count > kMaxFragments) return;
        if (m_mode == Tcp) {
            l.unlock();
            m_tcp(body);
            return;
        }
        if (m_unacked.empty()) m_lastHeard = Clock::now(); // silence only counts while waiting
        m_unacked[seq] = body;
        m_lastSent = Clock::now();
    }
    // Spread large frames out a little: a sudden burst overflows Wi-Fi queues.
    constexpr int burst = 24;
    const double rate = double(std::max<qint64>(bitrate * 4, 120000000));
    const auto gap = duration_cast<Clock::duration>(duration<double>(burst * kChunk * 8 / rate));
    auto due = Clock::now();
    for (int i = 0; i < count && !m_stop; ++i) {
        sendFragment(body, seq, i);
        if (i % burst == burst - 1) std::this_thread::sleep_until(due += gap);
    }
    m_sent += count;
}

void MediaSender::useTcp() {
    {
        std::lock_guard l(m_mutex);
        m_mode = Tcp;
        m_unacked.clear();
    }
    m_cv.notify_all();
    std::lock_guard l(m_sinkMutex);
    if (m_onKey) m_onKey(true);
}

void MediaSender::run() {
    char buf[2048];
    QByteArray p;
    UdpSocket::Address from;
    const auto started = Clock::now();
    auto lastPing = started - seconds(1);
    while (!m_stop) {
        const auto now = Clock::now();
        bool waiting = false, probing = false;
        QByteArray probe;
        {
            std::lock_guard l(m_mutex);
            if (m_mode == Tcp) return;
            probing = m_mode == Probing;
            waiting = !m_unacked.empty();
            if (waiting && now - m_lastHeard > milliseconds(2500)) {
                probing = false;
            } else if (waiting && now - m_lastSent > milliseconds(40)) {
                // The end of the newest frame, or its acknowledgement, may be lost.
                probe = m_unacked.rbegin()->second;
                m_lastSent = now;
            }
            waiting = waiting && now - m_lastHeard > milliseconds(2500);
        }
        if (waiting || (probing && now - started > milliseconds(1500))) return useTcp();
        if (probing && now - lastPing > milliseconds(50)) {
            lastPing = now;
            m_socket.send(m_peer, m_cipher.seal(QByteArray(1, char(Ping))));
        }
        if (!probe.isEmpty()) sendFragment(probe, get<quint32>(probe, 0), fragments(probe) - 1);

        const int n = m_socket.receive(buf, sizeof buf, 10, from);
        if (n <= 0 || !m_cipher.open(buf, n, p)) continue;
        {
            std::lock_guard l(m_mutex);
            m_lastHeard = Clock::now();
            if (m_mode == Probing) {
                m_mode = Udp;
                m_cv.notify_all();
            }
        }
        if (p[0] == Ack && p.size() == 5) {
            const quint32 seq = get<quint32>(p, 1);
            {
                std::lock_guard l(m_mutex);
                m_unacked.erase(m_unacked.begin(), m_unacked.upper_bound(seq));
            }
            std::lock_guard l(m_sinkMutex);
            if (m_onAck) m_onAck(p.mid(1));
        } else if (p[0] == Nack && p.size() >= 5) {
            QByteArray body;
            const quint32 seq = get<quint32>(p, 1);
            {
                std::lock_guard l(m_mutex);
                if (auto it = m_unacked.find(seq); it != m_unacked.end()) body = it->second;
            }
            if (body.isEmpty()) continue;
            const int count = fragments(body);
            if (p.size() == 5) { // nothing of it arrived: its start is enough to learn the rest
                for (int i = 0; i < std::min(count, 64); ++i) sendFragment(body, seq, i);
                m_resent += std::min(count, 64);
            }
            for (int at = 5; at + 2 <= p.size(); at += 2)
                if (const int i = get<quint16>(p, at); i < count) {
                    sendFragment(body, seq, i);
                    ++m_resent;
                }
        } else if (p[0] == KeyRequest) {
            std::lock_guard l(m_sinkMutex);
            if (m_onKey) m_onKey(false);
        }
    }
}

// ---- MediaReceiver ---------------------------------------------------------

MediaReceiver::MediaReceiver(const QByteArray &keys, quint16 preferredPort, BytesFn onFrame)
    : m_cipher(keys.mid(32, 32), keys.left(32)), m_onFrame(std::move(onFrame)) {
    m_socket.bind(preferredPort);
    m_thread = std::thread([this] { run(); });
}

MediaReceiver::~MediaReceiver() {
    m_stop = true;
    m_thread.join();
}

void MediaReceiver::send(const QByteArray &plain) {
    UdpSocket::Address to;
    {
        std::lock_guard l(m_peerMutex);
        to = m_peer;
    }
    if (to.port) m_socket.send(to, m_cipher.seal(plain));
}

bool MediaReceiver::ack(const QByteArray &seq) {
    if (m_tcp) return false;
    m_lastAck = get<quint32>(seq, 0);
    send(char(Ack) + seq);
    return true;
}

void MediaReceiver::run() {
    char buf[2048];
    QByteArray p;
    UdpSocket::Address from;
    quint64 newest = 0;
    while (!m_stop) {
        const int n = m_socket.receive(buf, sizeof buf, m_frames.empty() ? 50 : 3, from);
        if (n > 0 && m_cipher.open(buf, n, p)) {
            // Only the peer can make a valid packet, but anyone can send a copy of an
            // old one, so only a new packet may change where replies go.
            if (const quint64 counter = qFromLittleEndian<quint64>(buf) + 1; counter > newest) {
                newest = counter;
                std::lock_guard l(m_peerMutex);
                m_peer = from;
            }
            if (p[0] == Ping)
                send(QByteArray(1, char(Pong)));
            else if (p[0] == Video && p.size() > kVideoHeader && !m_tcp)
                onFragment(p);
        }
        requestMissing();
    }
}

void MediaReceiver::onFragment(const QByteArray &p) {
    const quint32 seq = get<quint32>(p, 1);
    const int index = get<quint16>(p, 5), count = get<quint16>(p, 7);
    if (seq < m_expected) { // a repeat: our acknowledgement must have been lost
        QByteArray a(1, char(Ack));
        put<quint32>(a, m_lastAck);
        send(a);
        return;
    }
    if (count < 1 || count > kMaxFragments || index >= count || seq - m_expected > 512) return;
    const auto now = Clock::now();
    if (m_frames.empty()) m_lastProgress = now;
    for (quint32 s = std::max(m_newest + 1, m_expected); s <= seq; ++s) m_frames[s].lastPacket = now; // notes gaps too
    m_newest = std::max(m_newest, seq);
    Partial &f = m_frames[seq];
    if (f.count == 0) {
        f.count = count;
        f.parts.resize(size_t(count));
    }
    if (f.count != count || !f.parts[size_t(index)].isEmpty()) return;
    f.parts[size_t(index)] = p.mid(kVideoHeader);
    f.lastPacket = now;
    if (++f.have == f.count) deliver();
}

void MediaReceiver::deliver() {
    auto complete = [](const Partial &f) { return f.count > 0 && f.have == f.count; };
    for (;;) {
        auto it = m_frames.find(m_expected);
        if (it == m_frames.end() || !complete(it->second)) {
            // A finished key frame makes everything before it unnecessary.
            it = std::find_if(m_frames.begin(), m_frames.end(), [&](const auto &e) {
                return complete(e.second) && e.second.parts[0].size() > 4 && (quint8(e.second.parts[0][4]) & kKeyFrameFlag);
            });
            if (it == m_frames.end()) return;
        }
        QByteArray body;
        body.reserve(qsizetype(it->second.count) * kChunk);
        for (const QByteArray &part : it->second.parts) body += part;
        m_expected = it->first + 1;
        m_frames.erase(m_frames.begin(), std::next(it));
        m_lastProgress = Clock::now();
        m_onFrame(body);
    }
}

void MediaReceiver::requestMissing() {
    if (m_frames.empty() || m_tcp) return;
    const auto now = Clock::now();
    for (auto &[seq, f] : m_frames) {
        if (f.count > 0 && f.have == f.count) continue;
        if (now - f.lastPacket < milliseconds(5) || now - f.lastNack < milliseconds(12)) continue;
        f.lastNack = now;
        QByteArray n(1, char(Nack));
        put<quint32>(n, seq);
        for (int i = 0, listed = 0; i < f.count && listed < 600; ++i)
            if (f.parts[size_t(i)].isEmpty()) {
                put<quint16>(n, quint16(i));
                ++listed;
            }
        send(n);
    }
    if (now - m_lastProgress > milliseconds(300) && now - m_lastKeyRequest > milliseconds(300)) {
        m_lastKeyRequest = now;
        send(QByteArray(1, char(KeyRequest)));
    }
}
