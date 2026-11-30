/*
    Copyright 2016-2025 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#include <stdio.h>
#include <string.h>

#ifdef __WIN32__
    #include <winsock2.h>
    #include <ws2tcpip.h>

    #define socket_t    SOCKET
    #define sockaddr_t  SOCKADDR
    #define sockaddr_in_t  SOCKADDR_IN
#else
    #include <unistd.h>
    #include <netinet/in.h>
    #include <sys/select.h>
    #include <sys/socket.h>

    #define socket_t    int
    #define sockaddr_t  struct sockaddr
    #define sockaddr_in_t  struct sockaddr_in
    #define closesocket close
#endif

#ifndef INVALID_SOCKET
    #define INVALID_SOCKET  (socket_t)-1
#endif

#include "LAN.h"

#ifdef _WIN32
#include "LANPrivateLink.h"
#endif

namespace melonDS
{

const u32 kDiscoveryMagic = 0x444E414C; // LAND
const u32 kLANMagic = 0x504E414C; // LANP
const u32 kPacketMagic = 0x4946494E; // NIFI

const u32 kProtocolVersion = 1;

const u32 kLocalhost = 0x0100007F;

enum
{
    Chan_Cmd = 0,           // channel 0 -- control commands
    Chan_MP,                // channel 1 -- MP data exchange
    Chan_Hosted,            // private Download Play media and controls
};

#ifdef _WIN32
static bool IsRadioBeacon(u32 type, const u8* packet, u32 length)
{
    // The 802.11 frame starts after the 12-byte melonDS TX header.
    return type == 0 && length >= 14 && (packet[12] & 0xFC) == 0x80;
}

static bool IsRadioHandshake(u32 type, const u8* packet, u32 length)
{
    if (type != 0 || length < 12 + 24)
        return false;

    // Probe, authentication, association and reassociation management frames.
    const auto subtype = packet[12] & 0xFC;
    return subtype <= 0x50 ? (subtype & 0x0F) == 0 : subtype == 0xB0;
}
#endif

enum
{
    Cmd_ClientInit = 1,     // 01 -- host->client -- init new client and assign ID
    Cmd_PlayerInfo,         // 02 -- client->host -- send client player info to host
    Cmd_PlayerList,         // 03 -- host->client -- broadcast updated player list
    Cmd_PlayerConnect,      // 04 -- both -- signal connected state (ready to receive MP frames)
    Cmd_PlayerDisconnect,   // 05 -- both -- signal disconnected state (not receiving MP frames)
};

const int kDiscoveryPort = 7063;
const int kLANPort = 7064;


LAN::LAN() noexcept : Inited(false)
{
    DiscoveryMutex = Platform::Mutex_Create();
    PlayersMutex = Platform::Mutex_Create();

    DiscoverySocket = INVALID_SOCKET;
    DiscoveryLastTick = 0;

    Active = false;
    IsHost = false;
    Host = nullptr;
    //Lag = false;

    memset(RemotePeers, 0, sizeof(RemotePeers));
    memset(Players, 0, sizeof(Players));
    NumPlayers = 0;
    MaxPlayers = 0;

    ConnectedBitmask = 0;

    MPRecvTimeout = 25;
    LastHostID = -1;
    LastHostPeer = nullptr;

    FrameCount = 0;

    // TODO make this somewhat nicer
    if (enet_initialize() != 0)
    {
        Platform::Log(Platform::LogLevel::Error, "LAN: failed to initialize enet\n");
        return;
    }

    Platform::Log(Platform::LogLevel::Info, "LAN: enet initialized\n");
    Inited = true;
}

LAN::~LAN() noexcept
{
    EndSession();

    Inited = false;
    enet_deinitialize();

    Platform::Mutex_Free(DiscoveryMutex);
    Platform::Mutex_Free(PlayersMutex);

    Platform::Log(Platform::LogLevel::Info, "LAN: enet deinitialized\n");
}


std::map<u32, LAN::DiscoveryData> LAN::GetDiscoveryList()
{
    Platform::Mutex_Lock(DiscoveryMutex);
    auto ret = DiscoveryList;
    Platform::Mutex_Unlock(DiscoveryMutex);
    return ret;
}

std::vector<LAN::Player> LAN::GetPlayerList()
{
    Platform::Mutex_Lock(PlayersMutex);

    std::vector<Player> ret;
    for (int i = 0; i < 16; i++)
    {
        if (Players[i].Status == Player_None) continue;

        // make a copy of the player entry, fix up the address field
        Player newp = Players[i];
        if (newp.ID == MyPlayer.ID)
        {
            newp.IsLocalPlayer = true;
            newp.Address = kLocalhost;
        }
        else
        {
            newp.IsLocalPlayer = false;
            if (newp.Status == Player_Host)
                newp.Address = HostAddress;
        }

        ret.push_back(newp);
    }

    Platform::Mutex_Unlock(PlayersMutex);
    return ret;
}


bool LAN::StartDiscovery()
{
    if (!Inited) return false;

    int res;

    DiscoverySocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (DiscoverySocket < 0)
    {
        DiscoverySocket = INVALID_SOCKET;
        return false;
    }

    sockaddr_in_t saddr;
    memset(&saddr, 0, sizeof(saddr));
    saddr.sin_family = AF_INET;
    saddr.sin_addr.s_addr = htonl(INADDR_ANY);
    saddr.sin_port = htons(kDiscoveryPort);
    res = bind(DiscoverySocket, (const sockaddr_t*)&saddr, sizeof(saddr));
    if (res < 0)
    {
        closesocket(DiscoverySocket);
        DiscoverySocket = INVALID_SOCKET;
        return false;
    }

    int opt_true = 1;
    res = setsockopt(DiscoverySocket, SOL_SOCKET, SO_BROADCAST, (const char*)&opt_true, sizeof(int));
    if (res < 0)
    {
        closesocket(DiscoverySocket);
        DiscoverySocket = INVALID_SOCKET;
        return false;
    }

    DiscoveryLastTick = (u32)Platform::GetMSCount();
    DiscoveryList.clear();

    Active = true;
    return true;
}

void LAN::EndDiscovery()
{
    if (!Inited) return;

    if (DiscoverySocket != INVALID_SOCKET)
    {
        closesocket(DiscoverySocket);
        DiscoverySocket = INVALID_SOCKET;
    }

    if (!IsHost)
        Active = false;
}

bool LAN::StartHost(const char* playername, int numplayers)
{
    return StartHostOn(playername, numplayers, nullptr, kLANPort);
}

bool LAN::StartHostOn(const char* playername, int numplayers, const char* address, u16 port)
{
    if (!Inited || Host || numplayers < 2 || numplayers > 16) return false;

    ENetAddress addr{};
    addr.host = ENET_HOST_ANY;
    addr.port = port;
    if (address && enet_address_set_host_ip(&addr, address) != 0)
        return false;

    const size_t channels =
#ifdef _WIN32
        IsHostedDownloadPlay() ? 3 :
#endif
        2;
    Host = enet_host_create(&addr, 16, channels, 0, 0);
    if (!Host)
    {
        return false;
    }

    Platform::Mutex_Lock(PlayersMutex);

    Player* player = &Players[0];
    memset(player, 0, sizeof(Player));
    player->ID = 0;
    strncpy(player->Name, playername, 31);
    player->Status = Player_Host;
    player->Address = kLocalhost;
    NumPlayers = 1;
    MaxPlayers = numplayers;
    memcpy(&MyPlayer, player, sizeof(Player));

    Platform::Mutex_Unlock(PlayersMutex);

    HostAddress = kLocalhost;
    LastHostID = -1;
    LastHostPeer = nullptr;

    Active = true;
    IsHost = true;

#ifdef _WIN32
    if (Private)
        return true;
#endif
    StartDiscovery();
    return true;
}

bool LAN::StartClient(const char* playername, const char* host)
{
    return StartClientOn(playername, host, kLANPort);
}

bool LAN::StartClientOn(const char* playername, const char* host, u16 port)
{
    if (!Inited || Host) return false;

    ENetAddress addr{};
    if (enet_address_set_host(&addr, host) != 0)
        return false;
    addr.port = port;

    const size_t channels =
#ifdef _WIN32
        IsHostedDownloadPlay() ? 3 :
#endif
        2;
    Host = enet_host_create(nullptr, 16, channels, 0, 0);
    if (!Host)
    {
        return false;
    }

    ENetPeer* peer = enet_host_connect(Host, &addr, channels, 0);
    if (!peer)
    {
        enet_host_destroy(Host);
        Host = nullptr;
        return false;
    }

    Platform::Mutex_Lock(PlayersMutex);

    Player* player = &MyPlayer;
    memset(player, 0, sizeof(Player));
    player->ID = 0;
    strncpy(player->Name, playername, 31);
    player->Status = Player_Connecting;

    Platform::Mutex_Unlock(PlayersMutex);

    ENetEvent event;
    int conn = 0;
    u32 starttick = (u32)Platform::GetMSCount();
    const int conntimeout = 5000;
    for (;;)
    {
        u32 curtick = (u32)Platform::GetMSCount();
        if (curtick < starttick) break;
        int timeout = conntimeout - (int)(curtick - starttick);
        if (timeout < 0) break;
        if (enet_host_service(Host, &event, timeout) > 0)
        {
            if (conn == 0 && event.type == ENET_EVENT_TYPE_CONNECT)
            {
#ifdef _WIN32
                if (Private && !Private->Attach(peer, false))
                    break;
#endif
                conn = 1;
            }
            else if (event.type == ENET_EVENT_TYPE_RECEIVE)
            {
#ifdef _WIN32
                if (Private && Private->Receive(event, false) != PrivateLink::Payload)
                    continue;
#endif
                const std::unique_ptr<ENetPacket, decltype(&enet_packet_destroy)> packet(event.packet,
                                                                                       enet_packet_destroy);
                if (conn != 1 || event.channelID != Chan_Cmd || packet->dataLength != 11)
                    continue;
                u8* data = event.packet->data;
                if (data[0] != Cmd_ClientInit) continue;

                u32 magic = data[1] | (data[2] << 8) | (data[3] << 16) | (data[4] << 24);
                u32 version = data[5] | (data[6] << 8) | (data[7] << 16) | (data[8] << 24);
                if (magic != kLANMagic) continue;
                if (version != kProtocolVersion
#ifdef _WIN32
                    + (IsHostedDownloadPlay() ? 2 : 0)
#endif
                ) continue;
                if (data[9] == 0 || data[10] < 2 || data[10] > 16 || data[9] >= data[10]) continue;
#ifdef _WIN32
            if (Private && (data[9] != 1 || data[10] != 2)) continue;
#endif

                MaxPlayers = data[10];

                // send player information
                MyPlayer.ID = data[9];
                u8 cmd[9+sizeof(Player)];
                cmd[0] = Cmd_PlayerInfo;
                cmd[1] = (u8)kLANMagic;
                cmd[2] = (u8)(kLANMagic >> 8);
                cmd[3] = (u8)(kLANMagic >> 16);
                cmd[4] = (u8)(kLANMagic >> 24);
                cmd[5] = (u8)kProtocolVersion;
                cmd[6] = (u8)(kProtocolVersion >> 8);
                cmd[7] = (u8)(kProtocolVersion >> 16);
                cmd[8] = (u8)(kProtocolVersion >> 24);
                memcpy(&cmd[9], &MyPlayer, sizeof(Player));
                ENetPacket* pkt = enet_packet_create(cmd, 9+sizeof(Player), ENET_PACKET_FLAG_RELIABLE);
                SendTo(event.peer, Chan_Cmd, pkt);
                enet_host_flush(Host);

                conn = 2;
                break;
            }
            else if (event.type == ENET_EVENT_TYPE_DISCONNECT)
            {
                conn = 0;
                break;
            }
        }
        else
            break;
    }

    if (conn != 2)
    {
        enet_peer_reset(peer);
        enet_host_destroy(Host);
        Host = nullptr;
        return false;
    }

    HostAddress = addr.host;
    LastHostID = -1;
    LastHostPeer = nullptr;
    RemotePeers[0] = peer;
    peer->data = &Players[0];

    Active = true;
    IsHost = false;
    return true;
}

void LAN::EndSession()
{
    if (!Active) return;
    if (IsHost) EndDiscovery();

    Active = false;

#ifdef _WIN32
    if (Private)
    {
        Private->LogRadio(IsHost, "close");
        HostedDatagrams.clear();
        if (Private->Peer)
            enet_peer_disconnect_now(Private->Peer, 0);
    }
#endif

    while (!RXQueue.empty())
    {
        ENetPacket* packet = RXQueue.front();
        RXQueue.pop();
        enet_packet_destroy(packet);
    }

    for (int i = 0; i < 16; i++)
    {
        if (i == MyPlayer.ID) continue;

        if (RemotePeers[i])
            enet_peer_disconnect(RemotePeers[i], 0);

        RemotePeers[i] = nullptr;
    }

    if (Host) enet_host_destroy(Host);
    Host = nullptr;
    IsHost = false;
#ifdef _WIN32
    Private.reset();
#endif
    ConnectedBitmask = 0;
    LastHostID = -1;
    LastHostPeer = nullptr;
    NumPlayers = 0;
    MaxPlayers = 0;
    memset(Players, 0, sizeof(Players));
}

#ifdef _WIN32
bool LAN::StartPrivateHost(const char* player, const char* address, u16 port, std::string passphrase,
                           bool hostedDownloadPlay)
{
    if (Host || port < 1024 || passphrase.size() < 12 || passphrase.size() > 256)
        return false;
    try
    {
        Private = std::make_unique<PrivateLink>(passphrase, hostedDownloadPlay);
        if (StartHostOn(player, 2, address, port))
        {
            Private->LogRadio(true, "open");
            return true;
        }
    }
    catch (const std::exception& error)
    {
        Platform::Log(Platform::LogLevel::Error, "DS Private Room: %s\n", error.what());
    }
    if (Host)
    {
        enet_host_destroy(Host);
        Host = nullptr;
    }
    Private.reset();
    return false;
}

bool LAN::StartPrivateClient(const char* player, const char* host, u16 port, std::string passphrase,
                             bool hostedDownloadPlay)
{
    if (Host || port < 1024 || passphrase.size() < 12 || passphrase.size() > 256)
        return false;
    try
    {
        Private = std::make_unique<PrivateLink>(passphrase, hostedDownloadPlay);
        if (StartClientOn(player, host, port))
        {
            Private->LogRadio(false, "open");
            return true;
        }
    }
    catch (const std::exception& error)
    {
        Platform::Log(Platform::LogLevel::Error, "DS Private Room: %s\n", error.what());
    }
    if (Host)
    {
        enet_host_destroy(Host);
        Host = nullptr;
    }
    Private.reset();
    return false;
}

bool LAN::IsHostedDownloadPlay() const { return Private && Private->Hosted; }
MPInterface& LAN::HostedRadio() { return *Private->Radio; }
u64 LAN::HostedPeerGeneration() const { return HasHostedPeer() ? Private->Generation : 0; }

bool LAN::HasHostedPeer() const
{
    return IsHostedDownloadPlay() && Private->IsReady() && (IsHost ? Players[1].Status == Player_Client
                                                                  : Players[0].Status == Player_Host);
}

void LAN::SendHostedDatagram(const u8* data, size_t size)
{
    // Keep datagrams below the path MTU, including the authenticated envelope.
    if (!HasHostedPeer() || size == 0 || size > 1050) return;
    SendTo(nullptr, Chan_Hosted, enet_packet_create(data, size, ENET_PACKET_FLAG_UNSEQUENCED));
}

void LAN::FlushHostedDatagrams()
{
    if (IsHostedDownloadPlay() && Host) enet_host_flush(Host);
}

std::vector<std::vector<u8>> LAN::TakeHostedDatagrams()
{
    std::vector<std::vector<u8>> received;
    received.swap(HostedDatagrams);
    return received;
}
#endif

void LAN::SendTo(ENetPeer* peer, u8 channel, ENetPacket* packet)
{
    if (!packet) return;
#ifdef _WIN32
    if (Private)
    {
        Private->Send(peer, channel, packet);
        return;
    }
#endif
    if (!peer)
        enet_host_broadcast(Host, channel, packet);
    else if (enet_peer_send(peer, channel, packet) < 0)
        enet_packet_destroy(packet);
}


void LAN::ProcessDiscovery()
{
    if (DiscoverySocket == INVALID_SOCKET)
        return;

    u32 tick = (u32)Platform::GetMSCount();
    if ((tick - DiscoveryLastTick) < 1000)
        return;

    DiscoveryLastTick = tick;

    if (IsHost)
    {
        // advertise this LAN session over the network

        DiscoveryData beacon;
        memset(&beacon, 0, sizeof(beacon));
        beacon.Magic = kDiscoveryMagic;
        beacon.Version = kProtocolVersion;
        beacon.Tick = tick;
        snprintf(beacon.SessionName, 64, "%s's game", MyPlayer.Name);
        beacon.NumPlayers = NumPlayers;
        beacon.MaxPlayers = MaxPlayers;
        beacon.Status = 0; // TODO

        sockaddr_in_t saddr;
        memset(&saddr, 0, sizeof(saddr));
        saddr.sin_family = AF_INET;
        saddr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        saddr.sin_port = htons(kDiscoveryPort);

        sendto(DiscoverySocket, (const char*)&beacon, sizeof(beacon), 0, (const sockaddr_t*)&saddr, sizeof(saddr));
    }
    else
    {
        Platform::Mutex_Lock(DiscoveryMutex);

        // listen for LAN sessions

        fd_set fd;
        struct timeval tv;
        for (;;)
        {
            FD_ZERO(&fd); FD_SET(DiscoverySocket, &fd);
            tv.tv_sec = 0; tv.tv_usec = 0;
            if (!select(DiscoverySocket+1, &fd, nullptr, nullptr, &tv))
                break;

            DiscoveryData beacon;
            sockaddr_in_t raddr;
            socklen_t ralen = sizeof(raddr);

            int rlen = recvfrom(DiscoverySocket, (char*)&beacon, sizeof(beacon), 0, (sockaddr_t*)&raddr, &ralen);
            if (rlen < sizeof(beacon)) continue;
            if (beacon.Magic != kDiscoveryMagic) continue;
            if (beacon.Version != kProtocolVersion) continue;
            if (beacon.MaxPlayers > 16) continue;
            if (beacon.NumPlayers > beacon.MaxPlayers) continue;

            u32 key = ntohl(raddr.sin_addr.s_addr);

            if (DiscoveryList.find(key) != DiscoveryList.end())
            {
                if (beacon.Tick <= DiscoveryList[key].Tick)
                    continue;
            }

            beacon.Magic = tick;
            beacon.SessionName[63] = '\0';
            DiscoveryList[key] = beacon;
        }

        // cleanup: remove hosts that haven't given a sign of life in the last 5 seconds

        std::vector<u32> deletelist;

        for (const auto& [key, data] : DiscoveryList)
        {
            u32 age = tick - data.Magic;
            if (age < 5000) continue;

            deletelist.push_back(key);
        }

        for (const auto& key : deletelist)
        {
            DiscoveryList.erase(key);
        }

        Platform::Mutex_Unlock(DiscoveryMutex);
    }
}

void LAN::HostUpdatePlayerList()
{
    u8 cmd[2+sizeof(Players)];
    cmd[0] = Cmd_PlayerList;
    cmd[1] = (u8)NumPlayers;
    memcpy(&cmd[2], Players, sizeof(Players));
    ENetPacket* pkt = enet_packet_create(cmd, 2+sizeof(Players), ENET_PACKET_FLAG_RELIABLE);
    SendTo(nullptr, Chan_Cmd, pkt);
}

void LAN::ClientUpdatePlayerList()
{
}

void LAN::AdmitHostPeer(ENetPeer* peer)
{
    if (NumPlayers >= MaxPlayers || NumPlayers >= 16
#ifdef _WIN32
        || (IsHostedDownloadPlay() && peer->channelCount != 3)
#endif
    )
    {
        enet_peer_disconnect(peer, 0);
        return;
    }

    int id = 0;
    while (id < NumPlayers && Players[id].Status != Player_None)
        ++id;

    const u32 version = kProtocolVersion
#ifdef _WIN32
        + (IsHostedDownloadPlay() ? 2 : 0)
#endif
        ;
    const u8 cmd[] = {
        Cmd_ClientInit,
        static_cast<u8>(kLANMagic), static_cast<u8>(kLANMagic >> 8),
        static_cast<u8>(kLANMagic >> 16), static_cast<u8>(kLANMagic >> 24),
        static_cast<u8>(version), static_cast<u8>(version >> 8),
        static_cast<u8>(version >> 16), static_cast<u8>(version >> 24),
        static_cast<u8>(id), static_cast<u8>(MaxPlayers),
    };
    SendTo(peer, Chan_Cmd, enet_packet_create(cmd, sizeof(cmd), ENET_PACKET_FLAG_RELIABLE));

    Platform::Mutex_Lock(PlayersMutex);
    Players[id].ID = id;
    Players[id].Status = Player_Connecting;
    Players[id].Address = peer->address.host;
    peer->data = &Players[id];
    NumPlayers++;
    Platform::Mutex_Unlock(PlayersMutex);

    RemotePeers[id] = peer;
}

void LAN::ProcessHostEvent(ENetEvent& event)
{
    switch (event.type)
    {
    case ENET_EVENT_TYPE_CONNECT:
#ifdef _WIN32
        if (Private)
        {
            if (!Private->Attach(event.peer, true))
                enet_peer_disconnect_now(event.peer, 0);
            break;
        }
#endif
        AdmitHostPeer(event.peer);
        break;

    case ENET_EVENT_TYPE_DISCONNECT:
        {
#ifdef _WIN32
            if (Private)
            {
                HostedDatagrams.clear();
                Private->Detach(event.peer);
            }
#endif
            Player* player = (Player*)event.peer->data;
            if (!player) break;

            ConnectedBitmask &= ~(1 << player->ID);

            int id = player->ID;
            RemotePeers[id] = nullptr;
            if (LastHostPeer == event.peer)
                LastHostPeer = nullptr;

            Platform::Mutex_Lock(PlayersMutex);
            player->ID = 0;
            player->Status = Player_None;
            NumPlayers--;
            Platform::Mutex_Unlock(PlayersMutex);

            // broadcast updated player list
            HostUpdatePlayerList();
        }
        break;

    case ENET_EVENT_TYPE_RECEIVE:
        {
            if (event.packet->dataLength < 1) break;

            u8* data = (u8*)event.packet->data;
            switch (data[0])
            {
            case Cmd_PlayerInfo: // client sending player info
                {
                    if (event.packet->dataLength != (9+sizeof(Player))) break;

                    u32 magic = data[1] | (data[2] << 8) | (data[3] << 16) | (data[4] << 24);
                    u32 version = data[5] | (data[6] << 8) | (data[7] << 16) | (data[8] << 24);
                    if ((magic != kLANMagic) || (version != kProtocolVersion))
                    {
                        enet_peer_disconnect(event.peer, 0);
                        break;
                    }

                    Player player;
                    memcpy(&player, &data[9], sizeof(Player));
                    player.Name[31] = '\0';

                    Player* hostside = (Player*)event.peer->data;
                    if (!hostside || player.ID != hostside->ID)
                    {
                        enet_peer_disconnect(event.peer, 0);
                        break;
                    }

                    Platform::Mutex_Lock(PlayersMutex);

                    player.Status = Player_Client;
                    player.Address = event.peer->address.host;
                    memcpy(hostside, &player, sizeof(Player));

                    Platform::Mutex_Unlock(PlayersMutex);

                    // broadcast updated player list
                    HostUpdatePlayerList();
#ifdef _WIN32
                    if (Private && (ConnectedBitmask & (1 << MyPlayer.ID)))
                    {
                        const u8 command = Cmd_PlayerConnect;
                        SendTo(event.peer, Chan_Cmd,
                               enet_packet_create(&command, 1, ENET_PACKET_FLAG_RELIABLE));
                    }
#endif
                }
                break;

            case Cmd_PlayerConnect: // player connected
                {
                    if (event.packet->dataLength != 1) break;
                    Player* player = (Player*)event.peer->data;
                    if (!player) break;

                    ConnectedBitmask |= (1 << player->ID);
                }
                break;

            case Cmd_PlayerDisconnect: // player disconnected
                {
                    if (event.packet->dataLength != 1) break;
                    Player* player = (Player*)event.peer->data;
                    if (!player) break;

                    ConnectedBitmask &= ~(1 << player->ID);
                }
                break;
            }

            enet_packet_destroy(event.packet);
        }
        break;
    case ENET_EVENT_TYPE_NONE:
        break;
    }
}

void LAN::ProcessClientEvent(ENetEvent& event)
{
    switch (event.type)
    {
    case ENET_EVENT_TYPE_CONNECT:
        {
#ifdef _WIN32
            if (Private)
            {
                enet_peer_disconnect_now(event.peer, 0);
                break;
            }
#endif
            // another client is establishing a direct connection to us

            int playerid = -1;
            for (int i = 0; i < 16; i++)
            {
                Player* player = &Players[i];
                if (i == MyPlayer.ID) continue;
                if (player->Status != Player_Client) continue;

                if (player->Address == event.peer->address.host)
                {
                    playerid = i;
                    break;
                }
            }

            if (playerid < 0)
            {
                enet_peer_disconnect(event.peer, 0);
                break;
            }

            RemotePeers[playerid] = event.peer;
            event.peer->data = &Players[playerid];
        }
        break;

    case ENET_EVENT_TYPE_DISCONNECT:
        {
#ifdef _WIN32
            if (Private)
                Private->Detach(event.peer);
#endif
            Player* player = (Player*)event.peer->data;
            if (!player) break;

            ConnectedBitmask &= ~(1 << player->ID);

            int id = player->ID;
            RemotePeers[id] = nullptr;
            if (LastHostPeer == event.peer)
                LastHostPeer = nullptr;

            Platform::Mutex_Lock(PlayersMutex);
            player->Status = Player_Disconnected;
            Platform::Mutex_Unlock(PlayersMutex);

            ClientUpdatePlayerList();
        }
        break;

    case ENET_EVENT_TYPE_RECEIVE:
        {
            if (event.packet->dataLength < 1) break;

            u8* data = (u8*)event.packet->data;
            switch (data[0])
            {
            case Cmd_PlayerList: // host sending player list
                {
                    if (event.packet->dataLength != (2+sizeof(Players))) break;
                    if (data[1] > 16) break;

                    Platform::Mutex_Lock(PlayersMutex);

                    NumPlayers = data[1];
                    memcpy(Players, &data[2], sizeof(Players));
                    for (int i = 0; i < 16; i++)
                    {
                        Players[i].Name[31] = '\0';
                    }

                    Platform::Mutex_Unlock(PlayersMutex);

#ifdef _WIN32
                    if (Private) break;
#endif
                    // establish connections to any new clients
                    for (int i = 0; i < 16; i++)
                    {
                        Player* player = &Players[i];
                        if (i == MyPlayer.ID) continue;
                        if (player->Status != Player_Client) continue;

                        if (!RemotePeers[i])
                        {
                            ENetAddress peeraddr;
                            peeraddr.host = player->Address;
                            peeraddr.port = kLANPort;
                            ENetPeer* peer = enet_host_connect(Host, &peeraddr, 2, 0);
                            if (!peer)
                            {
                                // TODO deal with this
                                continue;
                            }
                        }
                    }
                }
                break;

            case Cmd_PlayerConnect: // player connected
                {
                    if (event.packet->dataLength != 1) break;
                    Player* player = (Player*)event.peer->data;
                    if (!player) break;

                    ConnectedBitmask |= (1 << player->ID);
                }
                break;

            case Cmd_PlayerDisconnect: // player disconnected
                {
                    if (event.packet->dataLength != 1) break;
                    Player* player = (Player*)event.peer->data;
                    if (!player) break;

                    ConnectedBitmask &= ~(1 << player->ID);
                }
                break;
            }

            enet_packet_destroy(event.packet);
        }
        break;
    case ENET_EVENT_TYPE_NONE:
        break;
    }
}

void LAN::ProcessEvent(ENetEvent& event)
{
    if (IsHost)
        ProcessHostEvent(event);
    else
        ProcessClientEvent(event);
}

// 0 = per-frame processing of events and eventual misc. frame
// 1 = checking if a misc. frame has arrived
// 2 = waiting for a MP frame
void LAN::ProcessLAN(int type, int timeoutOverride)
{
    if (!Host) return;
#ifdef _WIN32
    if (Private)
        Private->Expire();
#endif

    u32 time_last = (u32)Platform::GetMSCount();

    // see if we have queued packets already, get rid of the stale ones
    // any incoming packet should be consumed by the core quickly, so if
    // they've been sitting in the queue for more than one frame's time,
    // we can assume they're stale
    while (!RXQueue.empty())
    {
        ENetPacket* enetpacket = RXQueue.front();
        MPPacketHeader* header = (MPPacketHeader*)&enetpacket->data[0];
        u32 packettime = header->Magic;
        u32 maxAge = 16;
#ifdef _WIN32
        const auto* radio = enetpacket->data + sizeof(MPPacketHeader);
        const bool handshake = Private && IsRadioHandshake(header->Type, radio, header->Length);
        if (handshake)
        {
            // A Download Play host can turn RX off between beacons. Give a
            // late management frame time to reach the next listen window.
            maxAge = 750;
        }
        else if (Private && !IsRadioBeacon(header->Type, radio, header->Length))
            maxAge = std::max(16, GetRecvTimeout());
#endif
        if (time_last - packettime > maxAge)
        {
#ifdef _WIN32
            if (Private)
            {
                ++Private->ExpiredRadio;
                if (handshake) ++Private->ExpiredHandshake;
            }
#endif
            RXQueue.pop();
            enet_packet_destroy(enetpacket);
        }
        else
        {
            // we got a packet, depending on what the caller wants we might be able to return now
            if (type == 2) return;
            if (type == 1)
            {
                // if looking for a misc. frame, we shouldn't be receiving a MP frame
                if (header->Type == 0)
                    return;

                RXQueue.pop();
                enet_packet_destroy(enetpacket);
            }

            break;
        }
    }

    int timeout = (type == 2) ? MPRecvTimeout : 0;
#ifdef _WIN32
    if (type == 2 && Private)
        timeout = timeoutOverride < 0 ? GetRecvTimeout() : timeoutOverride;
#endif
    time_last = (u32)Platform::GetMSCount();

    const auto service = [&] (ENetEvent& event) {
#ifdef _WIN32
        if (type == 2 && timeout > 0 && Private && !Private->Hosted)
            return Private->ServiceRadio(Host, &event, timeout);
#endif
        return enet_host_service(Host, &event, timeout);
    };
    ENetEvent event;
    while (service(event) > 0)
    {
#ifdef _WIN32
        if (Private && event.type == ENET_EVENT_TYPE_RECEIVE)
        {
            const auto received = Private->Receive(event, IsHost);
            if (received == PrivateLink::Authenticated)
                AdmitHostPeer(event.peer);
        }
#endif
        if (event.type == ENET_EVENT_TYPE_RECEIVE && !event.packet)
        {
            // Private-room handshake and rejected packets have already been consumed.
        }
#ifdef _WIN32
        else if (event.type == ENET_EVENT_TYPE_RECEIVE && IsHostedDownloadPlay() &&
                 event.channelID != Chan_Cmd)
        {
            auto* packet = event.packet;
            if (event.channelID == Chan_Hosted && HostedDatagrams.size() < 384 &&
                packet->dataLength > 0 && packet->dataLength <= 1050)
                HostedDatagrams.emplace_back(packet->data, packet->data + packet->dataLength);
            enet_packet_destroy(packet);
        }
#endif
        else if (event.type == ENET_EVENT_TYPE_RECEIVE && event.channelID == Chan_MP)
        {
            MPPacketHeader* header = (MPPacketHeader*)&event.packet->data[0];

            bool good = true;
            if (event.packet->dataLength < sizeof(MPPacketHeader))
                good = false;
            else if (header->Magic != 0x4946494E)
                good = false;
            else if (header->SenderID >= 16 || header->SenderID == MyPlayer.ID ||
                     header->Length > event.packet->dataLength - sizeof(MPPacketHeader))
                good = false;
#ifdef _WIN32
            else if (Private && header->SenderID != static_cast<u32>(IsHost ? 1 : 0))
                good = false;
#endif

            if (!good)
            {
                enet_packet_destroy(event.packet);
            }
            else
            {
#ifdef _WIN32
                if (Private)
                {
                    ++Private->ReceivedRadio[header->Type & 3];
                    if (IsRadioHandshake(header->Type, event.packet->data + sizeof(MPPacketHeader), header->Length))
                        ++Private->ReceivedHandshake;
                }
#endif
                // mark this packet with the time it was received
                header->Magic = (u32)Platform::GetMSCount();

                event.packet->userData = event.peer;
                RXQueue.push(event.packet);

                // return now -- if we are receiving MP frames, if we keep going
                // we'll consume too many even if we have no timeout set
                return;
            }
        }
        else
        {
            ProcessEvent(event);
        }

        if (type == 2)
        {
#ifdef _WIN32
            if (Private && timeoutOverride >= 0 &&
                (!Private->Peer || (ConnectedBitmask & ~(1 << MyPlayer.ID)) == 0))
                return;
#endif
            u32 time = (u32)Platform::GetMSCount();
            if (time < time_last) return;
            timeout -= (int)(time - time_last);
            if (timeout <= 0) return;
            time_last = time;
        }
    }
}

void LAN::Process()
{
    if (!Active) return;

    ProcessDiscovery();
    ProcessLAN(0);
#ifdef _WIN32
    if (Private) Private->LogRadio(IsHost);
#endif

    FrameCount++;
    if (FrameCount >= 60)
    {
        FrameCount = 0;

        Platform::Mutex_Lock(PlayersMutex);

        for (int i = 0; i < 16; i++)
        {
            if (Players[i].Status == Player_None) continue;
            if (i == MyPlayer.ID) continue;
            if (!RemotePeers[i]) continue;

            Players[i].Ping = RemotePeers[i]->roundTripTime;
        }

        Platform::Mutex_Unlock(PlayersMutex);
    }
}


void LAN::Begin(int inst)
{
    if (!Host) return;

    ConnectedBitmask |= (1 << MyPlayer.ID);
    LastHostID = -1;
    LastHostPeer = nullptr;

    u8 cmd = Cmd_PlayerConnect;
    ENetPacket* pkt = enet_packet_create(&cmd, 1, ENET_PACKET_FLAG_RELIABLE);
    SendTo(nullptr, Chan_Cmd, pkt);
}

void LAN::End(int inst)
{
    if (!Host) return;

#ifdef _WIN32
    if (Private)
    {
        while (!RXQueue.empty())
        {
            enet_packet_destroy(RXQueue.front());
            RXQueue.pop();
        }
    }
#endif

    ConnectedBitmask &= ~(1 << MyPlayer.ID);

    u8 cmd = Cmd_PlayerDisconnect;
    ENetPacket* pkt = enet_packet_create(&cmd, 1, ENET_PACKET_FLAG_RELIABLE);
    SendTo(nullptr, Chan_Cmd, pkt);
}


int LAN::SendPacketGeneric(u32 type, u8* packet, int len, u64 timestamp)
{
    if (!Host) return 0;

    u32 flags = ENET_PACKET_FLAG_UNSEQUENCED;
#ifdef _WIN32
    // Beacons repeat on their own. Download data and the command, reply and
    // ACK sequence need ordered delivery across the network.
    if (Private && !IsRadioBeacon(type, packet, len))
        flags = ENET_PACKET_FLAG_RELIABLE;
#endif

    ENetPacket* enetpacket = enet_packet_create(nullptr, sizeof(MPPacketHeader)+len, flags);
    if (!enetpacket) return 0;

    MPPacketHeader pktheader;
    pktheader.Magic = 0x4946494E;
    pktheader.SenderID = MyPlayer.ID;
    pktheader.Type = type;
    pktheader.Length = len;
    pktheader.Timestamp = timestamp;
    memcpy(&enetpacket->data[0], &pktheader, sizeof(MPPacketHeader));
    if (len)
        memcpy(&enetpacket->data[sizeof(MPPacketHeader)], packet, len);

    ENetPeer* recipient = (type & 0xFFFF) == 2 ? LastHostPeer : nullptr;
    SendTo(recipient, Chan_MP, enetpacket);
    enet_host_flush(Host);

    return len;
}

int LAN::RecvPacketGeneric(u8* packet, bool block, u64* timestamp)
{
    if (!Host) return 0;

    ProcessLAN(block ? 2 : 1);
    if (RXQueue.empty()) return 0;

    ENetPacket* enetpacket = RXQueue.front();
    RXQueue.pop();
    MPPacketHeader* header = (MPPacketHeader*)&enetpacket->data[0];

    u32 len = header->Length;
    if (len)
    {
        if (len > 2048) len = 2048;

        memcpy(packet, &enetpacket->data[sizeof(MPPacketHeader)], len);

        if (header->Type == 1)
        {
            LastHostID = header->SenderID;
            LastHostPeer = (ENetPeer*)enetpacket->userData;
        }
    }

    if (timestamp) *timestamp = header->Timestamp;
    enet_packet_destroy(enetpacket);
    return len;
}


int LAN::SendPacket(int inst, u8* packet, int len, u64 timestamp)
{
    return SendPacketGeneric(0, packet, len, timestamp);
}

int LAN::RecvPacket(int inst, u8* packet, u64* timestamp)
{
    return RecvPacketGeneric(packet, false, timestamp);
}


int LAN::SendCmd(int inst, u8* packet, int len, u64 timestamp)
{
    return SendPacketGeneric(1, packet, len, timestamp);
}

int LAN::SendReply(int inst, u8* packet, int len, u64 timestamp, u16 aid)
{
    return SendPacketGeneric(2 | (aid<<16), packet, len, timestamp);
}

int LAN::SendAck(int inst, u8* packet, int len, u64 timestamp)
{
    return SendPacketGeneric(3, packet, len, timestamp);
}

int LAN::RecvHostPacket(int inst, u8* packet, u64* timestamp)
{
    if (LastHostID != -1)
    {
        // check if the host is still connected

        if (!(ConnectedBitmask & (1<<LastHostID)))
            return -1;
    }

    return RecvPacketGeneric(packet, true, timestamp);
}

u16 LAN::RecvReplies(int inst, u8* packets, u64 timestamp, u16 aidmask)
{
    if (!Host) return 0;

#ifdef _WIN32
    if (Private) ++Private->ReplyWaits;
#endif

    u16 ret = 0;
    u16 myinstmask = 1 << MyPlayer.ID;

    if ((myinstmask & ConnectedBitmask) == ConnectedBitmask)
        return 0;

#ifdef _WIN32
    const u64 started = Private ? Platform::GetMSCount() : 0;
#endif
    for (;;)
    {
        int timeoutOverride = -1;
#ifdef _WIN32
        if (Private)
        {
            const auto elapsed = Platform::GetMSCount() - started;
            const auto budget = static_cast<u64>(std::max(0, GetRecvTimeout()));
            if (elapsed > budget)
            {
                ++Private->MissedReplies;
                return ret;
            }
            // Unrelated packets share the current command's deadline.
            timeoutOverride = static_cast<int>(budget - elapsed);
        }
#endif
        ProcessLAN(2, timeoutOverride);
        if (RXQueue.empty())
        {
            // no more replies available
#ifdef _WIN32
            if (Private && !ret) ++Private->MissedReplies;
#endif
            return ret;
        }

        ENetPacket* enetpacket = RXQueue.front();
        RXQueue.pop();
        MPPacketHeader* header = (MPPacketHeader*)&enetpacket->data[0];
        const u32 aid = header->Type >> 16;
        bool blankReply = false;
#ifdef _WIN32
        // The DS core sends an empty reply with AID 0 when it has no reply
        // data for this command. It still ends the wait for this peer.
        blankReply = Private && header->Type == 2 && header->Length == 0;
#endif
        bool stale;
#ifdef _WIN32
        // Private sessions can restart the DS radio during Download Play.
        // Avoid subtracting from an unsigned timestamp near the new epoch.
        stale = Private ? (header->Timestamp < timestamp && timestamp - header->Timestamp > 32)
                        : header->Timestamp < (timestamp - 32);
#else
        stale = header->Timestamp < (timestamp - 32);
#endif
        const bool good = (header->Type & 0xFFFF) == 2 && !stale && aid < 16 && (aid != 0 || blankReply);

        if (good)
        {
#ifdef _WIN32
            if (blankReply) ++Private->BlankReplies;
#endif
            u32 len = header->Length;
            if (len)
            {
                if (len > 1024) len = 1024;

                memcpy(&packets[(aid-1)*1024], &enetpacket->data[sizeof(MPPacketHeader)], len);

                ret |= (1<<aid);
            }

            myinstmask |= (1<<header->SenderID);
            if (((myinstmask & ConnectedBitmask) == ConnectedBitmask) ||
                ((ret & aidmask) == aidmask))
            {
                // all the clients have sent their reply
                enet_packet_destroy(enetpacket);
                return ret;
            }
        }

        enet_packet_destroy(enetpacket);
    }
}

}
