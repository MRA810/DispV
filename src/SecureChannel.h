#pragma once
#include <QByteArray>
#include <QList>
#include <QString>
#include <array>

extern "C" {
#include "monocypher.h"
}

using Key = std::array<uint8_t, 32>;

struct Identity {
    Key secret{};
    Key pub{};
    static Identity generate();
    static Identity fromSecret(const QByteArray &secret);
};

void secureRandom(uint8_t *out, size_t n);

struct Message {
    quint8 type = 0;
    QByteArray body;
};

// Encrypted, mutually authenticated framing over an ordered byte stream.
//
// The client first commits to its keys, so neither a peer nor someone in the
// middle can search for keys that produce a matching 6-digit code. Both static
// keys and both ephemeral keys feed the session key (triple Diffie-Hellman).
class SecureChannel {
public:
    enum Role { Client, Server };

    SecureChannel(Role role, const Identity &id);
    ~SecureChannel();
    SecureChannel(const SecureChannel &) = delete;
    SecureChannel &operator=(const SecureChannel &) = delete;

    QByteArray start(); // bytes the client sends first (empty for a server)

    // Consumes received bytes. Returns false on a fatal protocol error.
    bool feed(const QByteArray &data, QList<Message> &out, QByteArray &reply);
    QByteArray seal(quint8 type, const QByteArray &body);

    bool established() const { return m_state == Open; }
    QByteArray peerKey() const;
    // Keys for the UDP video link: client-to-server, then server-to-client.
    QByteArray mediaKeys() const { return m_mediaKeys; }
    QString code() const { return m_code; } // "123 456", same on both ends
    void setMaxMessage(quint32 n) { m_maxMessage = n; }

private:
    enum State { WaitCommit, WaitServerKeys, WaitClientKeys, Open, Failed };
    bool handshake(const QByteArray &msg, QByteArray &reply);
    bool deriveKeys();

    Role m_role;
    State m_state;
    Identity m_id;
    Identity m_eph;
    Key m_peerStatic{}, m_peerEph{};
    QByteArray m_commit, m_in;
    QByteArray m_mediaKeys;
    QString m_code;
    quint32 m_maxMessage = 64 * 1024;
    crypto_aead_ctx m_tx{}, m_rx{};
};
