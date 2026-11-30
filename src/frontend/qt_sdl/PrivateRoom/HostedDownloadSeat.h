// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>
#include <string>
#include <thread>
#include <atomic>
#include "HostedDownloadPlay.h"

namespace melonDS
{
struct NDSArgs;
class LAN;
class MPInterface;
}

// Owns the cart-free console that runs next to the host DS. The worker also
// owns the room's ENet pump while active, including when the host game pauses.
class HostedDownloadSeat
{
public:
    static std::unique_ptr<melonDS::NDSArgs> LoadFirmware();
    HostedDownloadSeat(melonDS::LAN& room, std::unique_ptr<melonDS::NDSArgs> firmware);
    ~HostedDownloadSeat();

private:
    melonDS::MPInterface& Radio;
    melonDS::HostedDownloadOutput Output;
    melonDS::HostedDownloadInput Input;
    std::atomic<melonDS::u64> Peer{0};
    std::jthread Network;
    std::jthread Worker;
};
