#pragma once
#include <QByteArray>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

// Video over UDP.
//
// Each frame is cut into encrypted datagrams. The receiver asks again for the
// ones that did not arrive, hands frames on in order, and asks for a fresh key
// frame if a gap cannot be filled in time. A frame ("body") starts with its
// 32-bit sequence number and a byte holding the codec and the key-frame flag.
// If UDP gets no answer (a firewall), frames go over the TCP link instead.

constexpr quint8 kKeyFrameFlag = 0x80;

class UdpSocket {
public:
    struct Address {
        quint32 ip = 0; // host byte order
        quint16 port = 0;
    };
    UdpSocket();
    ~UdpSocket();
    UdpSocket(const UdpSocket &) = delete;
    UdpSocket &operator=(const UdpSocket &) = delete;
    bool bind(quint16 preferredPort); // falls back to any free port
    quint16 port() const;
    void send(const Address &to, const QByteArray &data); // any thread
    int receive(char *buf, int size, int timeoutMs, Address &from); // -1 if nothing came

    static inline std::atomic<int> testLossPercent{0};

private:
    qintptr m_fd = -1;
};

// Seals datagrams. Every one has its own counter, used as the nonce. Replays
// need no extra check: repeated fragments and control messages change nothing.
class DatagramCipher {
public:
    DatagramCipher(const QByteArray &txKey, const QByteArray &rxKey) : m_tx(txKey), m_rx(rxKey) {}
    QByteArray seal(const QByteArray &plain);
    bool open(const char *data, int size, QByteArray &plain) const;

private:
    QByteArray m_tx, m_rx;
    std::atomic<quint64> m_counter{0};
};

struct LinkInfo {
    bool udp = false;
    double lossPercent = 0; // since the previous call
};

class MediaSender {
public:
    using BytesFn = std::function<void(const QByteArray &)>;
    // keys: 64 bytes, sender-to-receiver then receiver-to-sender.
    MediaSender(const QByteArray &keys, UdpSocket::Address peer, BytesFn tcpFallback);
    ~MediaSender();
    // Where acknowledgements and key-frame requests go. Replaced when settings change.
    void setSinks(BytesFn onAck, std::function<void(bool force)> onKeyRequest);
    void sendFrame(const QByteArray &body, qint64 bitrate);
    LinkInfo takeInfo();

private:
    using Clock = std::chrono::steady_clock;
    enum Mode { Probing, Udp, Tcp };
    void run();
    void sendFragment(const QByteArray &body, quint32 seq, int index);
    void useTcp();

    UdpSocket m_socket;
    DatagramCipher m_cipher;
    UdpSocket::Address m_peer;
    BytesFn m_tcp;
    std::mutex m_sinkMutex;
    BytesFn m_onAck;
    std::function<void(bool)> m_onKey;
    std::atomic<bool> m_stop{false};
    std::mutex m_mutex;
    std::condition_variable m_cv;
    Mode m_mode = Probing;
    std::map<quint32, QByteArray> m_unacked;
    Clock::time_point m_lastHeard, m_lastSent;
    std::atomic<int> m_sent{0}, m_resent{0};
    std::thread m_thread;
};

class MediaReceiver {
public:
    using BytesFn = std::function<void(const QByteArray &)>;
    MediaReceiver(const QByteArray &keys, quint16 preferredPort, BytesFn onFrame);
    ~MediaReceiver();
    quint16 port() const { return m_socket.port(); }
    bool ack(const QByteArray &seq); // false: the sender is using TCP, acknowledge there
    void switchToTcp() { m_tcp = true; }

private:
    using Clock = std::chrono::steady_clock;
    struct Partial {
        int count = 0; // 0: nothing has arrived yet
        std::vector<QByteArray> parts;
        int have = 0;
        Clock::time_point lastPacket, lastNack;
    };
    void run();
    void onFragment(const QByteArray &p);
    void deliver();
    void requestMissing();
    void send(const QByteArray &plain);

    UdpSocket m_socket;
    DatagramCipher m_cipher;
    BytesFn m_onFrame;
    std::mutex m_peerMutex;
    UdpSocket::Address m_peer;
    std::atomic<bool> m_stop{false}, m_tcp{false};
    std::atomic<quint32> m_lastAck{0};
    std::map<quint32, Partial> m_frames;
    quint32 m_expected = 1, m_newest = 0;
    Clock::time_point m_lastProgress, m_lastKeyRequest;
    std::thread m_thread;
};
