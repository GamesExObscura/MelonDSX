// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

namespace WiiDS
{
inline constexpr unsigned Seats = 4;
inline constexpr unsigned short DefaultPort = 47065;

enum class Phase { Idle, Opening, Hosting, Joining, Connected, Reconnecting, Closed, Error };
enum class LinkStage { Empty, InRoom, WiiSearching, DSReplied, GameTraffic };

struct SlotStatus
{
    LinkStage stage = LinkStage::Empty;
    uint64_t replies = 0;
    bool operator==(const SlotStatus&) const = default;
};

struct RoomStatus
{
    Phase phase = Phase::Idle;
    std::string message;
    std::array<SlotStatus, Seats> players{};
    bool operator==(const RoomStatus&) const = default;
};

struct RoomOptions
{
    bool host = false;
    std::string ipv4;
    unsigned short port = DefaultPort;
    unsigned seat = 0;
    std::string passphrase;
    bool launch = true;
    bool wii = false;
    unsigned short radioPort = 0;
};

class Emulator
{
public:
    Emulator() = default;
    ~Emulator();
    Emulator(const Emulator&) = delete;
    Emulator& operator=(const Emulator&) = delete;

    void Start(const std::filesystem::path& relativePath, unsigned seat = 0);
    bool Alive() const;
    unsigned Seat() const { return m_seat; }

private:
    void* m_process = nullptr;
    unsigned m_seat = 0;
};

using StatusSink = std::function<void(const RoomStatus&)>;
void RunRoom(RoomOptions options, Emulator& emulator, std::stop_token stop, const StatusSink& status);
std::vector<std::wstring> LocalIPv4Addresses();
std::filesystem::path PackageDirectory();
}
