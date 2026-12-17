#include "SecureChannel.h"
#include <QtEndian>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <sys/random.h>
#endif

namespace {
const QByteArray kMagic("DISPV\x02", 6);
constexpr int kMac = 16;

QByteArray framed(const QByteArray &payload) {
    QByteArray out(4, Qt::Uninitialized);
    qToLittleEndian<quint32>(quint32(payload.size()), out.data());
    return out + payload;
}
void append(QByteArray &b, const Key &k) {
    b.append(reinterpret_cast<const char *>(k.data()), qsizetype(k.size()));
}
void take(const QByteArray &b, qsizetype at, Key &k) {
    memcpy(k.data(), b.constData() + at, k.size());
}
QByteArray hash(const QByteArray &in, int size) {
    QByteArray out(size, Qt::Uninitialized);
    crypto_blake2b(reinterpret_cast<uint8_t *>(out.data()), size_t(size),
                   reinterpret_cast<const uint8_t *>(in.constData()), size_t(in.size()));
    return out;
}
} // namespace

void secureRandom(uint8_t *out, size_t n) {
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, out, ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        abort();
#else
    while (n > 0) {
        const ssize_t got = getrandom(out, n, 0);
        if (got < 0) {
            if (errno == EINTR) continue;
            abort();
        }
        out += got;
        n -= size_t(got);
    }
#endif
}

Identity Identity::generate() {
    Identity id;
    secureRandom(id.secret.data(), id.secret.size());
    crypto_x25519_public_key(id.pub.data(), id.secret.data());
    return id;
}

Identity Identity::fromSecret(const QByteArray &secret) {
    if (secret.size() != 32) return generate();
    Identity id;
    take(secret, 0, id.secret);
    crypto_x25519_public_key(id.pub.data(), id.secret.data());
    return id;
}

SecureChannel::SecureChannel(Role role, const Identity &id)
    : m_role(role), m_state(role == Client ? WaitServerKeys : WaitCommit), m_id(id),
      m_eph(Identity::generate()) {}

SecureChannel::~SecureChannel() {
    crypto_wipe(&m_tx, sizeof m_tx);
    crypto_wipe(&m_rx, sizeof m_rx);
    crypto_wipe(m_mediaKeys.data(), size_t(m_mediaKeys.size()));
    crypto_wipe(m_eph.secret.data(), 32);
    crypto_wipe(m_id.secret.data(), 32);
}

QByteArray SecureChannel::start() {
    if (m_role != Client) return {};
    QByteArray keys;
    append(keys, m_eph.pub);
    append(keys, m_id.pub);
    return framed(kMagic + hash(keys, 32));
}

QByteArray SecureChannel::peerKey() const {
    return QByteArray(reinterpret_cast<const char *>(m_peerStatic.data()), 32);
}

bool SecureChannel::handshake(const QByteArray &msg, QByteArray &reply) {
    switch (m_state) {
    case WaitCommit: {
        if (msg.size() != kMagic.size() + 32 || !msg.startsWith(kMagic)) return false;
        m_commit = msg.mid(kMagic.size());
        QByteArray keys = kMagic;
        append(keys, m_eph.pub);
        append(keys, m_id.pub);
        reply += framed(keys);
        m_state = WaitClientKeys;
        return true;
    }
    case WaitServerKeys: {
        if (msg.size() != kMagic.size() + 64 || !msg.startsWith(kMagic)) return false;
        take(msg, kMagic.size(), m_peerEph);
        take(msg, kMagic.size() + 32, m_peerStatic);
        QByteArray keys;
        append(keys, m_eph.pub);
        append(keys, m_id.pub);
        reply += framed(keys);
        return deriveKeys();
    }
    case WaitClientKeys: {
        if (msg.size() != 64 || hash(msg, 32) != m_commit) return false;
        take(msg, 0, m_peerEph);
        take(msg, 32, m_peerStatic);
        return deriveKeys();
    }
    default:
        return false;
    }
}

bool SecureChannel::deriveKeys() {
    if (m_peerStatic == m_id.pub) return false; // talking to ourselves
    Key ee, es, se; // ephemeral-ephemeral, client eph-server static, client static-server eph
    crypto_x25519(ee.data(), m_eph.secret.data(), m_peerEph.data());
    if (m_role == Client) {
        crypto_x25519(es.data(), m_eph.secret.data(), m_peerStatic.data());
        crypto_x25519(se.data(), m_id.secret.data(), m_peerEph.data());
    } else {
        crypto_x25519(es.data(), m_id.secret.data(), m_peerEph.data());
        crypto_x25519(se.data(), m_eph.secret.data(), m_peerStatic.data());
    }
    const Key zero{};
    for (const Key *k : {&ee, &es, &se})
        if (crypto_verify32(k->data(), zero.data()) == 0) return false;

    QByteArray transcript = kMagic;
    const bool c = m_role == Client;
    append(transcript, c ? m_eph.pub : m_peerEph);
    append(transcript, c ? m_id.pub : m_peerStatic);
    append(transcript, c ? m_peerEph : m_eph.pub);
    append(transcript, c ? m_peerStatic : m_id.pub);

    QByteArray ikm;
    append(ikm, ee);
    append(ikm, es);
    append(ikm, se);
    ikm += transcript;
    QByteArray okm = hash(ikm, 64);
    const auto *k = reinterpret_cast<const uint8_t *>(okm.constData());
    const uint8_t nonce[24] = {}; // fine: both keys are unique to this session
    crypto_aead_init_x(&m_tx, c ? k : k + 32, nonce);
    crypto_aead_init_x(&m_rx, c ? k + 32 : k, nonce);

    m_mediaKeys = hash(ikm + "media", 64);

    const QByteArray sas = hash(transcript + "code", 8);
    const quint64 n = qFromLittleEndian<quint64>(sas.constData()) % 1000000;
    const QString digits = QString::number(n).rightJustified(6, '0');
    m_code = digits.left(3) + ' ' + digits.mid(3);

    crypto_wipe(okm.data(), size_t(okm.size()));
    crypto_wipe(ikm.data(), size_t(ikm.size()));
    for (Key *key : {&ee, &es, &se}) crypto_wipe(key->data(), 32);
    m_state = Open;
    return true;
}

bool SecureChannel::feed(const QByteArray &data, QList<Message> &out, QByteArray &reply) {
    if (m_state == Failed) return false;
    m_in += data;
    qsizetype pos = 0;
    while (m_in.size() - pos >= 4) {
        const quint32 len = qFromLittleEndian<quint32>(m_in.constData() + pos);
        const quint32 limit = m_state == Open ? m_maxMessage + kMac + 1 : 256;
        if (len > limit) {
            m_state = Failed;
            return false;
        }
        if (m_in.size() - pos - 4 < qsizetype(len)) break;
        const char *p = m_in.constData() + pos + 4;
        pos += 4 + len;
        if (m_state != Open) {
            if (!handshake(QByteArray(p, len), reply)) {
                m_state = Failed;
                return false;
            }
            continue;
        }
        if (len < kMac + 1) {
            m_state = Failed;
            return false;
        }
        const auto *mac = reinterpret_cast<const uint8_t *>(p);
        QByteArray plain(len - kMac, Qt::Uninitialized);
        if (crypto_aead_read(&m_rx, reinterpret_cast<uint8_t *>(plain.data()), mac, nullptr, 0,
                             mac + kMac, size_t(plain.size())) != 0) {
            m_state = Failed;
            return false;
        }
        out.append({quint8(plain[0]), plain.mid(1)});
    }
    m_in.remove(0, pos);
    return true;
}

QByteArray SecureChannel::seal(quint8 type, const QByteArray &body) {
    if (m_state != Open) return {};
    const QByteArray plain = char(type) + body;
    QByteArray out(4 + kMac + plain.size(), Qt::Uninitialized);
    qToLittleEndian<quint32>(quint32(kMac + plain.size()), out.data());
    auto *p = reinterpret_cast<uint8_t *>(out.data()) + 4;
    crypto_aead_write(&m_tx, p + kMac, p, nullptr, 0,
                      reinterpret_cast<const uint8_t *>(plain.constData()), size_t(plain.size()));
    return out;
}
