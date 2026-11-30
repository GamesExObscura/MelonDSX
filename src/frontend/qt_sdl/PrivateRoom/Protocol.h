// SPDX-License-Identifier: MIT
#pragma once

#include "Room.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace WiiDS
{
using Byte = unsigned char;
using Bytes = std::vector<Byte>;
using View = std::span<const Byte>;
using SessionId = std::array<Byte, 16>;

constexpr size_t RadioLimit = 4096;
constexpr unsigned short GuestFirstPort = 7065;
constexpr unsigned short HostFirstPort = 7077;
constexpr std::array<Byte, 8> Magic{'W', 'D', 'L', 'A', 'N', '0', '0', '1'};
constexpr size_t NonceSize = 12;
constexpr size_t TagSize = 16;
constexpr size_t EnvelopeSize = Magic.size() + NonceSize + TagSize;
constexpr size_t HeaderSize = 2 + 2 * SessionId{}.size() + sizeof(uint64_t);
constexpr size_t PacketLimit = EnvelopeSize + HeaderSize + RadioLimit;

enum class Kind : Byte { Join = 1, Offer, Heartbeat, Radio, Leave, Busy, JoinWii, WrongRole };

inline void CheckCrypto(NTSTATUS status)
{
    if (status < 0)
        throw std::runtime_error("Windows cryptography failed (" + std::to_string(status) + ").");
}

inline void Random(std::span<Byte> bytes)
{
    CheckCrypto(BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                               BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

struct Message
{
    Kind kind{};
    Byte seat{};
    SessionId sender{};
    SessionId target{};
    uint64_t sequence{};
    Bytes radio;
};

// Retain a window so a late UDP datagram can still be delivered once.
class ReplayWindow
{
public:
    bool Accept(uint64_t sequence)
    {
        if (sequence == 0)
            return false;
        if (sequence > m_highest)
        {
            const auto shift = sequence - m_highest;
            m_seen = shift >= 64 ? 1 : (m_seen << shift) | 1;
            m_highest = sequence;
            return true;
        }
        const auto distance = m_highest - sequence;
        if (distance >= 64 || (m_seen & (uint64_t{1} << distance)))
            return false;
        m_seen |= uint64_t{1} << distance;
        return true;
    }

private:
    uint64_t m_highest = 0;
    uint64_t m_seen = 0;
};

class Algorithm
{
public:
    Algorithm(const wchar_t* name, ULONG flags = 0)
    {
        CheckCrypto(BCryptOpenAlgorithmProvider(&handle, name, nullptr, flags));
    }
    ~Algorithm() { BCryptCloseAlgorithmProvider(handle, 0); }
    Algorithm(const Algorithm&) = delete;
    Algorithm& operator=(const Algorithm&) = delete;
    BCRYPT_ALG_HANDLE handle = nullptr;
};

class Cipher
{
public:
    explicit Cipher(std::string& passphrase) : m_aes(BCRYPT_AES_ALGORITHM)
    {
        Algorithm sha256(BCRYPT_SHA256_ALGORITHM, BCRYPT_ALG_HANDLE_HMAC_FLAG);
        std::array<Byte, 32> key{};
        Byte salt[] = "Wii-DS private LAN AES-256 v1";
        const auto derived = BCryptDeriveKeyPBKDF2(
            sha256.handle, reinterpret_cast<Byte*>(passphrase.data()),
            static_cast<ULONG>(passphrase.size()), salt, sizeof(salt) - 1,
            300000, key.data(), static_cast<ULONG>(key.size()), 0);
        SecureZeroMemory(passphrase.data(), passphrase.size());
        passphrase.clear();
        CheckCrypto(derived);

        auto mode = BCRYPT_CHAIN_MODE_GCM;
        CheckCrypto(BCryptSetProperty(m_aes.handle, BCRYPT_CHAINING_MODE,
                                     reinterpret_cast<Byte*>(const_cast<wchar_t*>(mode)),
                                     sizeof(BCRYPT_CHAIN_MODE_GCM), 0));
        const auto created = BCryptGenerateSymmetricKey(m_aes.handle, &m_key, nullptr, 0,
                                                         key.data(), static_cast<ULONG>(key.size()), 0);
        SecureZeroMemory(key.data(), key.size());
        CheckCrypto(created);
    }
    ~Cipher() { BCryptDestroyKey(m_key); }
    Cipher(const Cipher&) = delete;
    Cipher& operator=(const Cipher&) = delete;

    Bytes Seal(Kind kind, Byte seat, const SessionId& sender, const SessionId& target,
               uint64_t sequence, View radio = {}) const
    {
        Bytes plain;
        plain.reserve(HeaderSize + radio.size());
        plain.push_back(static_cast<Byte>(kind));
        plain.push_back(seat);
        plain.insert(plain.end(), sender.begin(), sender.end());
        plain.insert(plain.end(), target.begin(), target.end());
        for (int shift = 56; shift >= 0; shift -= 8)
            plain.push_back(static_cast<Byte>(sequence >> shift));
        plain.insert(plain.end(), radio.begin(), radio.end());

        Bytes wire(EnvelopeSize + plain.size());
        std::copy(Magic.begin(), Magic.end(), wire.begin());
        Random(std::span<Byte>(wire).subspan(Magic.size(), NonceSize));
        auto info = AuthInfo(wire.data());
        ULONG written = 0;
        CheckCrypto(BCryptEncrypt(m_key, plain.data(), static_cast<ULONG>(plain.size()), &info,
                                 nullptr, 0, wire.data() + EnvelopeSize,
                                 static_cast<ULONG>(plain.size()), &written, 0));
        if (written != plain.size())
            throw std::runtime_error("Unexpected encrypted message length.");
        return wire;
    }

    bool Open(std::span<Byte> wire, Message& message) const
    {
        if (wire.size() < EnvelopeSize + HeaderSize || wire.size() > PacketLimit ||
            !std::equal(Magic.begin(), Magic.end(), wire.begin()))
            return false;
        Bytes plain(wire.size() - EnvelopeSize);
        auto info = AuthInfo(wire.data());
        ULONG written = 0;
        if (BCryptDecrypt(m_key, wire.data() + EnvelopeSize, static_cast<ULONG>(plain.size()), &info,
                         nullptr, 0, plain.data(), static_cast<ULONG>(plain.size()), &written, 0) < 0 ||
            written != plain.size())
            return false;

        if (plain[0] < static_cast<Byte>(Kind::Join) || plain[0] > static_cast<Byte>(Kind::WrongRole) ||
            plain[1] >= Seats)
            return false;
        message.kind = static_cast<Kind>(plain[0]);
        message.seat = plain[1];
        if ((message.kind == Kind::Radio) != (plain.size() > HeaderSize))
            return false;
        std::copy_n(plain.begin() + 2, message.sender.size(), message.sender.begin());
        std::copy_n(plain.begin() + 2 + message.sender.size(), message.target.size(), message.target.begin());
        message.sequence = 0;
        for (size_t index = HeaderSize - sizeof(uint64_t); index < HeaderSize; ++index)
            message.sequence = (message.sequence << 8) | plain[index];
        message.radio.assign(plain.begin() + HeaderSize, plain.end());
        return message.sender != SessionId{} && message.sequence != 0;
    }

private:
    static BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO AuthInfo(Byte* wire)
    {
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbAuthData = wire;
        info.cbAuthData = static_cast<ULONG>(Magic.size());
        info.pbNonce = wire + Magic.size();
        info.cbNonce = NonceSize;
        info.pbTag = info.pbNonce + NonceSize;
        info.cbTag = TagSize;
        return info;
    }

    Algorithm m_aes;
    BCRYPT_KEY_HANDLE m_key = nullptr;
};
}
