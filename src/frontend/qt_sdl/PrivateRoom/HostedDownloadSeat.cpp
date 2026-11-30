// SPDX-License-Identifier: GPL-3.0-or-later
#include "HostedDownloadSeat.h"
#include "Config.h"
#include "HostedDownloadPlay.h"
#include "LAN.h"
#include "NDS.h"

#include <chrono>
#include <stdexcept>

using namespace melonDS;
using namespace std::chrono;

std::unique_ptr<NDSArgs> HostedDownloadSeat::LoadFirmware()
{
    auto cfg = Config::GetGlobalTable();
    auto read = [&](const char* setting) {
        return std::unique_ptr<Platform::FileHandle, decltype(&Platform::CloseFile)>(
            Platform::OpenLocalFile(cfg.GetString(setting), Platform::FileMode::Read), Platform::CloseFile);
    };
    auto args = std::make_unique<NDSArgs>();
    auto bios9 = read("DS.BIOS9Path");
    auto bios7 = read("DS.BIOS7Path");
    auto fw = read("DS.FirmwarePath");
    if (!bios9 || !bios7 || !fw || Platform::FileLength(bios9.get()) != args->ARM9BIOS->size() ||
        Platform::FileLength(bios7.get()) != args->ARM7BIOS->size() ||
        Platform::FileRead(args->ARM9BIOS->data(), args->ARM9BIOS->size(), 1, bios9.get()) != 1 ||
        Platform::FileRead(args->ARM7BIOS->data(), args->ARM7BIOS->size(), 1, bios7.get()) != 1)
        throw std::runtime_error("Configure both DS BIOS files and a bootable DS firmware dump before hosting Download Play.");

    const auto length = Platform::FileLength(fw.get());
    if (length != 0x40000 && length != 0x80000)
        throw std::runtime_error("Hosted Download Play needs a bootable 256 or 512 KiB DS firmware dump.");
    std::vector<u8> bytes(length);
    if (Platform::FileRead(bytes.data(), length, 1, fw.get()) != 1)
        throw std::runtime_error("Could not read the configured DS firmware.");
    args->Firmware = Firmware(bytes.data(), bytes.size());
    // Keep the guest's radio address distinct without touching the dump.
    args->Firmware.GetHeader().MacAddr[5] ^= 0x80;
    args->Firmware.UpdateChecksums();
    args->OutputSampleRate = HostedDownloadPlay::SampleRate;
    return args;
}

HostedDownloadSeat::HostedDownloadSeat(LAN& room, std::unique_ptr<NDSArgs> firmware)
    : Radio(room.HostedRadio())
{
    auto console = std::make_unique<NDS>(std::move(*firmware), nullptr);
    if (!console->IsLoadedARM9BIOSKnownNative() || !console->IsLoadedARM7BIOSKnownNative())
        throw std::runtime_error("Hosted Download Play needs native DS BIOS dumps to boot the guest firmware.");

    Network = std::jthread([this, &room](std::stop_token stop) {
        HostedDownloadPlay stream(room);
        u64 previousPeer = 0;
        while (!stop.stop_requested())
        {
            room.Process();
            const auto peer = room.HostedPeerGeneration();
            if (peer != previousPeer)
            {
                stream.ResetGuestInput();
                previousPeer = peer;
            }
            Input.Update(stream.ReceiveInput());
            Peer = peer;
            Output.Send(stream);
            std::this_thread::sleep_for(milliseconds(2));
        }
    });

    Worker = std::jthread([this, guest = std::move(console), &room](std::stop_token stop) {
        u64 lastPeer = 0;
        u8 lastBoot = 0;
        bool video = true;
        constexpr auto frame = microseconds(16715);
        auto next = steady_clock::now();
        while (!stop.stop_requested())
        {
            const auto input = Input.Latest();
            const auto peer = input.Running ? Peer.load() : 0;
            if (peer != lastPeer || (peer && input.BootID != lastBoot))
            {
                if (lastPeer) room.HostedRadio().End(1);
                if (peer)
                {
                    guest->Reset();
                    guest->SPI.GetPowerMan()->SetBatteryLevelOkay(true);
                    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                    std::tm wall{};
                    if (localtime_s(&wall, &now) == 0)
                        guest->RTC.SetDateTime(wall.tm_year + 1900, wall.tm_mon + 1, wall.tm_mday,
                                               wall.tm_hour, wall.tm_min, wall.tm_sec);
                    guest->Start();
                }
                lastPeer = peer;
                lastBoot = input.BootID;
            }
            if (peer)
            {
                guest->SetKeyMask(input.Keys);
                if (input.Touching) guest->TouchScreen(input.X, input.Y);
                else guest->ReleaseScreen();
                guest->RunFrame();
                std::array<s16, 2048> samples;
                auto count = guest->SPU.ReadOutput(samples.data(), samples.size() / 2);
                const auto& buffers = guest->GPU.Framebuffer[guest->GPU.FrontBuffer];
                Output.Publish(video ? buffers[0].get() : nullptr, video ? buffers[1].get() : nullptr,
                               {samples.data(), size_t(count) * 2});
                video = !video;
            }
            next = std::max(next + frame, steady_clock::now() - frame);
            std::this_thread::sleep_until(next);
        }
        if (lastPeer) room.HostedRadio().End(1);
    });
}

HostedDownloadSeat::~HostedDownloadSeat()
{
    Worker.request_stop();
    // Release the guest's parent wait even when the host game is paused.
    Radio.End(0);
    Network.request_stop();
}
