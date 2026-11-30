// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MELONDS_LAN_PRIVATE_LINK_H
#define MELONDS_LAN_PRIVATE_LINK_H

#include <algorithm>
#include "../frontend/qt_sdl/PrivateRoom/Protocol.h"
#include "LocalMP.h"
#include <cstdio>
#include <enet/time.h>

namespace melonDS
{

struct LAN::PrivateLink
{
    enum Received { Ignored, Authenticated, Payload };

    PrivateLink(std::string& passphrase, bool hosted) : Hosted(hosted),
        Radio(hosted ? std::make_unique<LocalMP>() : nullptr), Cipher(passphrase)
    {
        if (Radio) Radio->SetRecvTimeout(100);
    }

    bool Attach(ENetPeer* peer, bool host)
    {
        if (Peer)
            return false;
        try
        {
            WiiDS::Random(Local);
        }
        catch (const std::exception&)
        {
            return false;
        }
        Peer = peer;
        ++Generation;
        Peer->data = nullptr;
        AttachedAt = enet_time_get();
        return host || SendFrame(WiiDS::Kind::Join, 0);
    }

    void Detach(ENetPeer* peer)
    {
        if (Peer != peer)
            return;
        Peer = nullptr;
        Remote = {};
        Replay = {};
        Sequence = 0;
        Ready = false;
    }

    void Expire()
    {
        if (Peer && !Ready && enet_time_get() - AttachedAt >= 5000)
        {
            enet_peer_disconnect_now(Peer, 0);
            Detach(Peer);
        }
    }

    int ServiceRadio(ENetHost* host, ENetEvent* event, enet_uint32 timeout)
    {
        const auto started = enet_time_get();
        auto remaining = timeout;
        for (;;)
        {
            auto wait = remaining;
            if (Peer && !enet_list_empty(&Peer->sentReliableCommands))
            {
                // ENet checks retries when serviced, but a quiet socket can
                // sleep until the caller's entire radio timeout elapses.
                const auto now = enet_time_get();
                const auto untilRetry = ENET_TIME_LESS(now, Peer->nextTimeout)
                    ? Peer->nextTimeout - now : 1u;
                wait = std::min(wait, untilRetry);
            }
            const int result = enet_host_service(host, event, wait);
            if (result != 0 || wait == remaining)
                return result;

            const auto elapsed = enet_time_get() - started;
            if (elapsed >= timeout)
                return 0;
            remaining = timeout - elapsed;
        }
    }

    void Send(ENetPeer* peer, u8 channel, ENetPacket* packet)
    {
        const std::unique_ptr<ENetPacket, decltype(&enet_packet_destroy)> plain(packet,
                                                                              enet_packet_destroy);
        if (Ready && (!peer || peer == Peer) &&
            SendFrame(WiiDS::Kind::Radio, channel, {packet->data, packet->dataLength}, packet->flags) &&
            channel == 1 && packet->dataLength >= sizeof(MPPacketHeader))
        {
            const auto* header = reinterpret_cast<const MPPacketHeader*>(packet->data);
            ++SentRadio[header->Type & 3];
        }
    }

    Received Receive(ENetEvent& event, bool host)
    {
        const std::unique_ptr<ENetPacket, decltype(&enet_packet_destroy)> encrypted(event.packet,
                                                                                  enet_packet_destroy);
        event.packet = nullptr;
        if (event.peer != Peer)
            return Ignored;

        WiiDS::Message message;
        if (!Cipher.Open({encrypted->data, encrypted->dataLength}, message))
        {
            if (!Ready)
            {
                enet_peer_disconnect_now(Peer, 0);
                Detach(Peer);
            }
            return Ignored;
        }
        if (message.seat != event.channelID)
            return Ignored;

        if (!Ready)
        {
            if (event.channelID != 0)
                return Ignored;
            // Each join uses a fresh ID on both ends. The guest proves it received
            // the host's ID before the host assigns a player slot.
            if (Remote == WiiDS::SessionId{})
            {
                const bool opening = host
                    ? message.kind == WiiDS::Kind::Join && message.target == WiiDS::SessionId{}
                    : message.kind == WiiDS::Kind::Offer && message.target == Local;
                if (!opening || !Replay.Accept(message.sequence))
                    return Ignored;
                Remote = message.sender;
                const bool sent = SendFrame(host ? WiiDS::Kind::Offer : WiiDS::Kind::Heartbeat, 0);
                Ready = sent && !host;
                return Ignored;
            }
            if (host && message.kind == WiiDS::Kind::Heartbeat &&
                message.sender == Remote && message.target == Local && Replay.Accept(message.sequence))
            {
                Ready = true;
                return Authenticated;
            }
            return Ignored;
        }

        if (message.kind != WiiDS::Kind::Radio || message.sender != Remote ||
            message.target != Local || !Replay.Accept(message.sequence))
            return Ignored;

        event.packet = enet_packet_create(message.radio.data(), message.radio.size(), 0);
        return event.packet ? Payload : Ignored;
    }

    ENetPeer* Peer = nullptr;
    u64 Generation = 0;
    const bool Hosted;
    const std::unique_ptr<LocalMP> Radio;
    bool IsReady() const { return Ready; }
    std::array<unsigned, 4> ReceivedRadio{};
    unsigned ExpiredRadio = 0;
    unsigned ReceivedHandshake = 0;
    unsigned ExpiredHandshake = 0;
    unsigned ReplyWaits = 0;
    unsigned MissedReplies = 0;
    unsigned BlankReplies = 0;

    void LogRadio(bool host, const char* event = nullptr)
    {
        const auto now = enet_time_get();
        const unsigned traffic = SentRadio[0] + SentRadio[1] + SentRadio[2] + SentRadio[3] +
                                 ReceivedRadio[0] + ReceivedRadio[1] + ReceivedRadio[2] + ReceivedRadio[3] +
                                 ExpiredRadio + ReplyWaits;
        if (!event && (now - LastLogTime < 2000 || LastLoggedTraffic == traffic))
            return;

        LastLogTime = now;
        LastLoggedTraffic = traffic;
        static const std::string logName = "ds-private-room.log";
        auto* file = Platform::OpenLocalFile(logName, Platform::FileMode::Append);
        if (!file) return;
        char line[360];
        const auto length = std::snprintf(line, sizeof(line),
            "ms=%u role=%s event=%s peer=%u rtt-ms=%u tx=%u/%u/%u/%u rx=%u/%u/%u/%u "
            "expired=%u handshake-rx=%u handshake-expired=%u reply-waits=%u missed-replies=%u blank-replies=%u\n",
            now, host ? "host" : "guest", event ? event : "radio", unsigned(Ready),
            Peer ? Peer->roundTripTime : 0, SentRadio[0], SentRadio[1], SentRadio[2], SentRadio[3],
            ReceivedRadio[0], ReceivedRadio[1], ReceivedRadio[2], ReceivedRadio[3],
            ExpiredRadio, ReceivedHandshake, ExpiredHandshake, ReplyWaits, MissedReplies, BlankReplies);
        if (length > 0 && static_cast<size_t>(length) < sizeof(line))
            Platform::FileWrite(line, 1, length, file);
        Platform::CloseFile(file);
    }

private:
    bool SendFrame(WiiDS::Kind kind, u8 channel, WiiDS::View data = {},
                   enet_uint32 flags = ENET_PACKET_FLAG_RELIABLE)
    {
        try
        {
            auto bytes = Cipher.Seal(kind, channel, Local, Remote, ++Sequence, data);
            ENetPacket* packet = enet_packet_create(bytes.data(), bytes.size(), flags);
            if (!packet)
                return false;
            if (enet_peer_send(Peer, channel, packet) == 0)
                return true;
            enet_packet_destroy(packet);
        }
        catch (const std::exception&)
        {
            return false;
        }
        return false;
    }

    WiiDS::Cipher Cipher;
    WiiDS::SessionId Local{};
    WiiDS::SessionId Remote{};
    WiiDS::ReplayWindow Replay;
    uint64_t Sequence = 0;
    enet_uint32 AttachedAt = 0;
    enet_uint32 LastLogTime = 0;
    unsigned LastLoggedTraffic = 0;
    std::array<unsigned, 4> SentRadio{};
    bool Ready = false;
};

}
#endif
