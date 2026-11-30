// SPDX-License-Identifier: MIT
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "Protocol.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

namespace WiiDS
{
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

constexpr std::string_view DolphinHello = "WIIDSBRIDGE/1 DOLPHIN HELLO";
constexpr std::string_view MelonAck = "WIIDSBRIDGE/1 MELONDS ACK";
constexpr std::string_view RadioMagic = "WDSB0001";
constexpr auto PingInterval = 750ms;
constexpr auto PeerTimeout = 5s;

sockaddr_in Address(unsigned long ipv4, unsigned short port)
{
    sockaddr_in result{};
    result.sin_family = AF_INET;
    result.sin_addr.s_addr = ipv4;
    result.sin_port = htons(port);
    return result;
}

sockaddr_in Local(unsigned short port) { return Address(htonl(INADDR_LOOPBACK), port); }

bool SameAddress(const sockaddr_in& a, const sockaddr_in& b)
{
    return a.sin_family == b.sin_family && a.sin_port == b.sin_port &&
           a.sin_addr.s_addr == b.sin_addr.s_addr;
}

class Winsock
{
public:
    Winsock()
    {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
            throw std::runtime_error("Windows sockets could not start.");
    }
    ~Winsock() { WSACleanup(); }
};

std::vector<std::wstring> LocalIPv4Addresses()
{
    Winsock winsock;
    constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                            GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG size = 16384;
    std::vector<Byte> buffer(size);
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    auto result = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
    if (result == ERROR_BUFFER_OVERFLOW)
    {
        buffer.resize(size);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        result = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
    }
    std::vector<std::wstring> addresses;
    if (result == NO_ERROR)
    {
        for (auto* adapter = adapters; adapter; adapter = adapter->Next)
        {
            if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
                continue;
            for (auto* item = adapter->FirstUnicastAddress; item; item = item->Next)
            {
                const auto* address = reinterpret_cast<const sockaddr_in*>(item->Address.lpSockaddr);
                if (!address || address->sin_family != AF_INET)
                    continue;
                wchar_t text[INET_ADDRSTRLEN]{};
                if (!InetNtopW(AF_INET, &address->sin_addr, text, std::size(text)) ||
                    std::wstring_view(text).starts_with(L"169.254."))
                    continue;
                if (adapter->FirstGatewayAddress)
                    addresses.insert(addresses.begin(), text);
                else
                    addresses.emplace_back(text);
            }
        }
    }
    addresses.emplace_back(L"127.0.0.1");
    return addresses;
}

class UdpSocket
{
public:
    explicit UdpSocket(const sockaddr_in& address)
    {
        m_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (m_socket == INVALID_SOCKET)
            throw std::runtime_error("Could not create UDP socket.");
        const BOOL exclusive = TRUE;
        u_long nonblocking = 1;
        if (setsockopt(m_socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                       reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == SOCKET_ERROR ||
            bind(m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
            ioctlsocket(m_socket, FIONBIO, &nonblocking) == SOCKET_ERROR)
        {
            const int error = WSAGetLastError();
            closesocket(m_socket);
            throw std::runtime_error("Could not open UDP port " +
                                     std::to_string(ntohs(address.sin_port)) +
                                     " (Windows error " + std::to_string(error) + ").");
        }
    }
    ~UdpSocket() { closesocket(m_socket); }
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    void Watch(fd_set& readable) const { FD_SET(m_socket, &readable); }
    bool Ready(fd_set& readable) const { return FD_ISSET(m_socket, &readable); }

    int Receive(std::span<Byte> buffer, sockaddr_in& from) const
    {
        int addressSize = sizeof(from);
        return recvfrom(m_socket, reinterpret_cast<char*>(buffer.data()),
                        static_cast<int>(buffer.size()), 0,
                        reinterpret_cast<sockaddr*>(&from), &addressSize);
    }

    void Send(View packet, const sockaddr_in& to) const
    {
        const int sent = sendto(m_socket, reinterpret_cast<const char*>(packet.data()),
                                static_cast<int>(packet.size()), 0,
                                reinterpret_cast<const sockaddr*>(&to), sizeof(to));
        if (sent == SOCKET_ERROR)
        {
            const int error = WSAGetLastError();
            if (error != WSAEWOULDBLOCK && error != WSAECONNRESET &&
                error != WSAEHOSTUNREACH && error != WSAENETUNREACH)
                throw std::runtime_error("UDP send failed (Windows error " +
                                         std::to_string(error) + ").");
        }
    }

private:
    SOCKET m_socket = INVALID_SOCKET;
};

void WaitForInput(fd_set& readable)
{
    timeval timeout{0, 20000};
    if (select(0, &readable, nullptr, nullptr, &timeout) == SOCKET_ERROR)
        throw std::runtime_error("Could not poll the UDP sockets.");
}

std::string_view AsText(View packet)
{
    return {reinterpret_cast<const char*>(packet.data()), packet.size()};
}

bool IsBridgePacket(View packet)
{
    const auto text = AsText(packet);
    if (text == DolphinHello || (text.starts_with(MelonAck) && text.size() <= 128))
        return true;
    return packet.size() >= 11 && text.starts_with(RadioMagic) &&
           packet.size() == 11u + (static_cast<unsigned>(packet[9]) << 8) + packet[10];
}

Emulator::~Emulator()
{
    if (m_process)
        CloseHandle(m_process);
}

bool Emulator::Alive() const
{
    return m_process && WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT;
}

fs::path PackageDirectory()
{
    std::wstring module(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (length == 0 || length == module.size())
        throw std::runtime_error("Could not find the test package folder.");
    module.resize(length);
    return fs::path(module).parent_path();
}

void Emulator::Start(const fs::path& relativePath, unsigned seat)
{
    if (Alive())
        return;
    if (m_process)
    {
        CloseHandle(m_process);
        m_process = nullptr;
    }
    const auto executable = PackageDirectory() / relativePath;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr,
                        executable.parent_path().c_str(), &startup, &process))
        throw std::runtime_error("Could not start the emulator (Windows error " +
                                 std::to_string(GetLastError()) + "). Extract the whole package.");
    CloseHandle(process.hThread);
    m_process = process.hProcess;
    m_seat = seat;
}

struct RadioStatus
{
    Clock::time_point lastReply{};
    Clock::time_point lastData{};
    uint64_t replies = 0;

    void ObserveDS(View packet, Clock::time_point now)
    {
        if (AsText(packet).starts_with(MelonAck))
            lastReply = now;
        // Type 10 contains the DS's reply to a Wii multiplayer round.
        if (packet.size() > 11 && AsText(packet).starts_with(RadioMagic) && packet[8] == 10)
        {
            lastReply = lastData = now;
            ++replies;
        }
    }

    SlotStatus Status(Clock::time_point now, Clock::time_point lastWiiHello) const
    {
        if (lastWiiHello == Clock::time_point{} || now - lastWiiHello >= 3s)
            return {LinkStage::InRoom, replies};
        if (lastData != Clock::time_point{} && now - lastData < 2s)
            return {LinkStage::GameTraffic, replies};
        if (lastReply != Clock::time_point{} && now - lastReply < 3s)
            return {LinkStage::DSReplied, replies};
        return {LinkStage::WiiSearching, replies};
    }
};

class LocalRadio
{
public:
    LocalRadio(bool wii, unsigned seat, unsigned short dsPort)
        : m_wii(wii), m_socket(Local(wii ? static_cast<unsigned short>(HostFirstPort + seat) : 0)),
          m_peer(wii ? sockaddr_in{} : Local(dsPort))
    {
    }

    void Watch(fd_set& readable) const { m_socket.Watch(readable); }
    bool Ready(fd_set& readable) const { return m_socket.Ready(readable); }

    int Receive(std::span<Byte> buffer)
    {
        sockaddr_in from{};
        const int size = m_socket.Receive(buffer, from);
        if (size <= 0)
            return size;
        const auto radio = View(buffer).first(size);
        if (from.sin_addr.s_addr != htonl(INADDR_LOOPBACK) || !IsBridgePacket(radio))
            return 0;
        const auto now = Clock::now();
        if (m_wii && AsText(radio) == DolphinHello &&
            (!m_peer.sin_port || SameAddress(m_peer, from) || now - m_lastHello >= 3s))
            m_peer = from;
        if (!SameAddress(m_peer, from))
            return 0;
        Observe(radio, m_wii, now);
        return size;
    }

    void Deliver(View radio)
    {
        const auto now = Clock::now();
        if (!m_peer.sin_port || (m_wii && now - m_lastHello >= 3s))
            return;
        m_socket.Send(radio, m_peer);
        Observe(radio, !m_wii, now);
    }

    SlotStatus Status(Clock::time_point now) const
    {
        return m_radio.Status(now, m_searching ? m_lastHello : Clock::time_point{});
    }

    void Reset()
    {
        m_radio = {};
        if (!m_wii)
        {
            m_lastHello = {};
            m_searching = false;
        }
    }

private:
    void Observe(View radio, bool fromWii, Clock::time_point now)
    {
        if (!fromWii)
        {
            m_radio.ObserveDS(radio, now);
            return;
        }
        if (AsText(radio) == DolphinHello)
        {
            m_lastHello = now;
            m_searching = true;
        }
        if (radio.size() == 11 && radio[8] == 8)
        {
            m_searching = false;
            m_radio.lastReply = {};
            m_radio.lastData = {};
        }
    }

    bool m_wii;
    UdpSocket m_socket;
    sockaddr_in m_peer;
    Clock::time_point m_lastHello{};
    bool m_searching = false;
    RadioStatus m_radio;
};

struct Connection
{
    sockaddr_in remote{};
    SessionId client{};
    SessionId host{};
    ReplayWindow received;
    uint64_t sent = 0;
    Clock::time_point lastSeen;
    bool active = false;
};

struct HostSeat
{
    HostSeat(bool wii, unsigned seat, unsigned short radioPort) : bridge(wii, seat, radioPort) {}
    LocalRadio bridge;
    std::optional<Connection> peer;
};

void SendToGuest(const UdpSocket& lan, const Cipher& cipher, Connection& peer,
                 Byte seat, Kind kind, View radio = {})
{
    lan.Send(cipher.Seal(kind, seat, peer.host, peer.client, ++peer.sent, radio), peer.remote);
}

void ReceiveGuest(const UdpSocket& lan, const Cipher& cipher,
                  std::vector<std::unique_ptr<HostSeat>>& seats, bool wii, RoomStatus& status)
{
    for (unsigned read = 0; read < 128; ++read)
    {
        std::array<Byte, PacketLimit> wire{};
        sockaddr_in from{};
        const int size = lan.Receive(wire, from);
        if (size <= 0)
            break;
        Message message;
        if (!cipher.Open(std::span<Byte>(wire).first(size), message))
            continue;
        const auto now = Clock::now();
        if ((message.kind == Kind::Join || message.kind == Kind::JoinWii) &&
            message.target == SessionId{})
        {
            if ((message.kind == Kind::Join) != wii || message.seat >= seats.size())
            {
                SessionId nonce{};
                Random(nonce);
                lan.Send(cipher.Seal(Kind::WrongRole, message.seat, nonce, message.sender,
                                     message.sequence), from);
                continue;
            }
            auto& seat = *seats[message.seat];
            if (seat.peer && (!SameAddress(seat.peer->remote, from) || seat.peer->client != message.sender))
            {
                lan.Send(cipher.Seal(Kind::Busy, message.seat, seat.peer->host, message.sender,
                                     message.sequence), from);
                continue;
            }
            if (!seat.peer)
            {
                auto& peer = seat.peer.emplace();
                seat.bridge.Reset();
                peer.remote = from;
                peer.client = message.sender;
                Random(peer.host);
                peer.lastSeen = now;
            }
            auto& peer = *seat.peer;
            if (peer.received.Accept(message.sequence))
                SendToGuest(lan, cipher, peer, message.seat, Kind::Offer);
            continue;
        }
        if (message.seat >= seats.size())
            continue;
        auto& seat = *seats[message.seat];
        if (!seat.peer)
            continue;
        auto& peer = *seat.peer;
        if (!SameAddress(peer.remote, from) || message.sender != peer.client ||
            message.target != peer.host || !peer.received.Accept(message.sequence))
            continue;
        if (message.kind == Kind::Heartbeat)
        {
            if (!peer.active)
            {
                peer.active = true;
                status.message = "Player " + std::to_string(message.seat + 1) + " connected.";
            }
            peer.lastSeen = now;
            SendToGuest(lan, cipher, peer, message.seat, Kind::Heartbeat);
        }
        else if (message.kind == Kind::Leave)
        {
            if (peer.active)
                status.message = "Player " + std::to_string(message.seat + 1) + " left.";
            seat.peer.reset();
        }
        else if (message.kind == Kind::Radio && peer.active && IsBridgePacket(message.radio))
        {
            peer.lastSeen = now;
            seat.bridge.Deliver(message.radio);
        }
    }
}

void ReceiveLocalRadio(HostSeat& seat, Byte index, const UdpSocket& lan, const Cipher& cipher)
{
    for (unsigned read = 0; read < 64; ++read)
    {
        std::array<Byte, RadioLimit> packet{};
        const int size = seat.bridge.Receive(packet);
        if (size <= 0)
            break;
        const auto radio = View(packet).first(size);
        if (seat.peer && seat.peer->active)
            SendToGuest(lan, cipher, *seat.peer, index, Kind::Radio, radio);
    }
}

void Host(const sockaddr_in& address, const Cipher& cipher, Emulator& emulator, const RoomOptions& options,
          std::stop_token stop, const StatusSink& report)
{
    UdpSocket lan(address);
    std::vector<std::unique_ptr<HostSeat>> seats;
    for (unsigned index = 0; index < (options.wii ? Seats : 1); ++index)
        seats.emplace_back(std::make_unique<HostSeat>(options.wii, index, options.radioPort));
    if (options.launch && !stop.stop_requested())
        emulator.Start(options.wii ? L"Dolphin-2609a-WiiDS-Link/Dolphin.exe" :
                                     L"melonDS-1.1-WiiDS-Link/melonDS.exe");
    RoomStatus status{Phase::Hosting, "Room open on UDP port " +
                                      std::to_string(ntohs(address.sin_port)) + "."};
    report(status);
    auto nextReport = Clock::now();

    while (!stop.stop_requested() && (!options.launch || emulator.Alive()))
    {
        fd_set readable{};
        lan.Watch(readable);
        for (auto& seat : seats)
            seat->bridge.Watch(readable);
        WaitForInput(readable);

        for (Byte index = 0; index < seats.size(); ++index)
        {
            auto& seat = *seats[index];
            if (seat.peer && Clock::now() - seat.peer->lastSeen >= PeerTimeout)
            {
                if (seat.peer->active)
                    status.message = "Player " + std::to_string(index + 1) + " timed out.";
                seat.peer.reset();
            }
            if (seat.bridge.Ready(readable))
                ReceiveLocalRadio(seat, index, lan, cipher);
        }
        if (lan.Ready(readable))
            ReceiveGuest(lan, cipher, seats, options.wii, status);
        const auto now = Clock::now();
        if (now >= nextReport)
        {
            for (unsigned index = 0; index < seats.size(); ++index)
            {
                const auto& seat = *seats[index];
                status.players[index] = seat.peer && seat.peer->active ?
                    seat.bridge.Status(now) : SlotStatus{};
            }
            report(status);
            nextReport = now + 100ms;
        }
    }
    for (Byte index = 0; index < seats.size(); ++index)
    {
        if (seats[index]->peer && seats[index]->peer->active)
            SendToGuest(lan, cipher, *seats[index]->peer, index, Kind::Leave);
    }
}

class Guest
{
public:
    Guest(const sockaddr_in& host, const Cipher& cipher, Emulator& emulator, const RoomOptions& options)
        : m_host(host), m_seat(static_cast<Byte>(options.seat)), m_cipher(cipher), m_emulator(emulator),
          m_wii(options.wii), m_launch(options.launch), m_lan(Address(htonl(INADDR_ANY), 0)),
          m_bridge(options.wii, options.seat, options.radioPort)
    {
        if (m_launch && !m_wii && m_emulator.Alive() && m_emulator.Seat() != m_seat)
            throw std::runtime_error("Close melonDS before changing player slots.");
        Reset();
    }

    void Run(std::stop_token stop, const StatusSink& report)
    {
        m_status = {Phase::Joining, "Connecting as player " + std::to_string(m_seat + 1) + "..."};
        report(m_status);
        auto nextReport = Clock::now();
        while (!stop.stop_requested() && (!m_startedEmulator || m_emulator.Alive()))
        {
            const auto now = Clock::now();
            if (m_hostSession != SessionId{} && now - m_lastHost >= PeerTimeout)
            {
                m_status = {Phase::Reconnecting, "Host stopped responding. Reconnecting..."};
                Reset();
            }
            if (now >= m_nextPing)
            {
                Send(m_hostSession == SessionId{} ? (m_wii ? Kind::JoinWii : Kind::Join) : Kind::Heartbeat);
                m_nextPing = now + PingInterval;
            }
            if (!m_active && !m_waitNotice && now - m_started >= 8s)
            {
                if (!m_busyNotice)
                    m_status.message = "Still waiting. Check the host IPv4, port, passphrase and firewall.";
                m_waitNotice = true;
            }
            fd_set readable{};
            m_lan.Watch(readable);
            m_bridge.Watch(readable);
            WaitForInput(readable);
            if (stop.stop_requested())
                break;
            if (m_lan.Ready(readable))
                ReceiveHost();
            if (m_bridge.Ready(readable))
                ReceiveLocal();
            if (now >= nextReport)
            {
                m_status.players[m_seat] = m_active ? m_bridge.Status(now) : SlotStatus{};
                report(m_status);
                nextReport = now + 100ms;
            }
        }
        if (m_active)
            Send(Kind::Leave);
    }

private:
    void Reset()
    {
        Random(m_client);
        m_hostSession = {};
        m_received = {};
        m_sent = 0;
        m_active = false;
        m_waitNotice = false;
        m_busyNotice = false;
        m_started = Clock::now();
        m_nextPing = {};
        m_bridge.Reset();
    }

    void Send(Kind kind, View radio = {})
    {
        m_lan.Send(m_cipher.Seal(kind, m_seat, m_client, m_hostSession, ++m_sent, radio), m_host);
    }

    void ReceiveHost()
    {
        for (unsigned read = 0; read < 128; ++read)
        {
            std::array<Byte, PacketLimit> wire{};
            sockaddr_in from{};
            const int size = m_lan.Receive(wire, from);
            if (size <= 0)
                break;
            Message message;
            if (!SameAddress(m_host, from) || !m_cipher.Open(std::span<Byte>(wire).first(size), message) ||
                message.seat != m_seat || message.target != m_client)
                continue;
            if (m_hostSession == SessionId{})
            {
                if (message.kind == Kind::WrongRole)
                    throw std::runtime_error("Join a room hosted by the other emulator. This room links Dolphin with melonDS.");
                if (message.kind == Kind::Busy && !m_busyNotice)
                {
                    m_status.message = "That player slot is in use. Waiting for it to become free.";
                    m_busyNotice = true;
                }
                if (message.kind != Kind::Offer)
                    continue;
                m_hostSession = message.sender;
                m_nextPing = {};
            }
            if (message.sender != m_hostSession || !m_received.Accept(message.sequence))
                continue;
            m_lastHost = Clock::now();
            if (message.kind == Kind::Heartbeat && !m_active)
            {
                m_active = true;
                if (m_launch && !m_emulator.Alive())
                {
                    if (m_wii)
                        m_emulator.Start(L"Dolphin-2609a-WiiDS-Link/Dolphin.exe");
                    else
                        StartMelon();
                }
                m_startedEmulator = m_launch;
                m_status = {Phase::Connected, "Connected. Start the DS connection in the Wii game."};
            }
            else if (message.kind == Kind::Leave)
            {
                m_status = {Phase::Reconnecting, "Host closed the room. Reconnecting..."};
                Reset();
            }
            else if (message.kind == Kind::Radio && m_active && IsBridgePacket(message.radio))
                m_bridge.Deliver(message.radio);
        }
    }

    void ReceiveLocal()
    {
        for (unsigned read = 0; read < 64; ++read)
        {
            std::array<Byte, RadioLimit> packet{};
            const int size = m_bridge.Receive(packet);
            if (size <= 0)
                break;
            const auto radio = View(packet).first(size);
            if (m_active)
                Send(Kind::Radio, radio);
        }
    }

    void StartMelon()
    {
        // melonDS picks the first available bridge port and derives its DS
        // radio identity from that slot. Reserve the lower ports before boot.
        for (Byte index = 0; index < m_seat; ++index)
            m_reserved[index].emplace(Local(GuestFirstPort + index));
        {
            // Fail early if another emulator is already using this DS slot.
            const UdpSocket probe(Local(GuestFirstPort + m_seat));
        }
        m_emulator.Start(L"melonDS-1.1-WiiDS-Link/melonDS.exe", m_seat);
    }

    sockaddr_in m_host;
    Byte m_seat;
    const Cipher& m_cipher;
    Emulator& m_emulator;
    bool m_wii;
    bool m_launch;
    UdpSocket m_lan;
    LocalRadio m_bridge;
    std::array<std::optional<UdpSocket>, Seats - 1> m_reserved;
    SessionId m_client{};
    SessionId m_hostSession{};
    ReplayWindow m_received;
    uint64_t m_sent = 0;
    Clock::time_point m_lastHost{};
    Clock::time_point m_nextPing{};
    Clock::time_point m_started{};
    RoomStatus m_status;
    bool m_active = false;
    bool m_waitNotice = false;
    bool m_busyNotice = false;
    bool m_startedEmulator = false;
};

void RunRoom(RoomOptions options, Emulator& emulator, std::stop_token stop, const StatusSink& report)
{
    Winsock winsock;
    in_addr parsed{};
    if (inet_pton(AF_INET, options.ipv4.c_str(), &parsed) != 1 || (!options.host && !parsed.s_addr))
        throw std::runtime_error("Enter a valid IPv4 address.");
    if (options.port < 1024 || options.seat >= Seats)
        throw std::runtime_error("Enter a port from 1024 to 65535 and a player slot from 1 to 4.");
    if (options.passphrase.size() < 12 || options.passphrase.size() > 256)
        throw std::runtime_error("Enter a room passphrase of at least 12 characters (up to 256 UTF-8 bytes).");
    if (!options.radioPort)
        options.radioPort = static_cast<unsigned short>(GuestFirstPort + options.seat);

    const Cipher cipher(options.passphrase);
    if (stop.stop_requested())
        return;
    const auto address = Address(parsed.s_addr, options.port);
    if (options.host)
        Host(address, cipher, emulator, options, stop, report);
    else
        Guest(address, cipher, emulator, options).Run(stop, report);
}
}

#ifdef WII_DS_TEST_CLI
namespace WiiDS
{
std::stop_source stopSource;

BOOL WINAPI StopRelay(DWORD event)
{
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT)
        return FALSE;
    stopSource.request_stop();
    return TRUE;
}

std::string Input(const char* prompt, bool secret = false)
{
    std::cout << prompt << std::flush;
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    const bool hidden = secret && GetConsoleMode(input, &mode) &&
                        SetConsoleMode(input, mode & ~ENABLE_ECHO_INPUT);
    std::string line;
    const bool read = static_cast<bool>(std::getline(std::cin, line));
    if (hidden)
    {
        SetConsoleMode(input, mode);
        std::cout << '\n';
    }
    if (!read)
        throw std::runtime_error("Input was closed.");
    return line;
}

unsigned Number(const std::string& text, unsigned fallback, unsigned min, unsigned max)
{
    if (text.empty())
        return fallback;
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < min || value > max)
        throw std::runtime_error("Expected a number from " + std::to_string(min) + " to " +
                                 std::to_string(max) + ".");
    return value;
}
}

int main(int argc, char** argv)
{
    using namespace WiiDS;
    const std::string_view role = argc >= 2 ? argv[1] : "";
    if (role != "host" && role != "join" && role != "host-ds" && role != "join-wii")
    {
        std::cerr << "Run WiiDSLan.exe host or WiiDSLan.exe join.\n";
        return 1;
    }
    const bool host = role == "host" || role == "host-ds";
    const bool wii = role == "host" || role == "join-wii";
    const bool test = argc == 3 && std::string_view(argv[2]) == "--transport-only";
    if (argc > 3 || (argc == 3 && !test) || (host != wii && !test))
        return 1;
    try
    {
        std::cout << std::unitbuf << "Wii-DS Link LAN Test\n\n";
        SetConsoleCtrlHandler(StopRelay, TRUE);
        auto ip = Input(host ? "Bind IPv4 (Enter for all interfaces) > " : "Host PC IPv4 > ");
        if (host && ip.empty())
            ip = "0.0.0.0";
        const auto port = Number(Input("UDP port (Enter for 47065) > "), DefaultPort, 1024, 65535);
        const auto seat = host ? 0 : Number(Input("Player slot 1-4 (Enter for 1) > "), 1, 1, Seats) - 1;
        auto password = Input("Room passphrase (12 or more characters) > ", true);
        Emulator emulator;
        RoomStatus previous;
        RunRoom({host, std::move(ip), static_cast<unsigned short>(port), seat, std::move(password), !test, wii},
                emulator, stopSource.get_token(), [&](const RoomStatus& status)
                {
                    if (status.message != previous.message)
                        std::cout << status.message << '\n';
                    constexpr std::array stages{"Open slot", "In room", "Wii searching",
                                                "DS radio replied", "Exchanging game data"};
                    for (unsigned index = 0; index < status.players.size(); ++index)
                    {
                        const auto stage = status.players[index].stage;
                        if (stage != previous.players[index].stage)
                            std::cout << "Player " << index + 1 << ": "
                                      << stages[static_cast<unsigned>(stage)] << '\n';
                    }
                    previous = status;
                });
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
#endif
