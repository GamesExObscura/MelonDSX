// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "types.h"
#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace melonDS
{
class LAN;

// The two DS radios run on the host. Only the guest's presentation and input
// cross the room, so each DS wireless exchange can finish on that machine.
class HostedDownloadPlay
{
public:
    static constexpr unsigned Width = 256;
    static constexpr unsigned Height = 192 * 2;
    static constexpr unsigned SampleRate = 48000;

    struct Input
    {
        u16 Keys = 0xFFF;
        u8 X = 0;
        u8 Y = 0;
        bool Touching = false;
        bool Running = false;
        u8 BootID = 0;
    };

    explicit HostedDownloadPlay(LAN& transport);
    ~HostedDownloadPlay();
    HostedDownloadPlay(const HostedDownloadPlay&) = delete;

    void SendInput(Input input);
    Input ReceiveInput();
    void SendAudio(std::span<const s16> samples);
    void SendVideo(const u32* top, const u32* bottom);
    void FlushOutput();
    void ReceiveFrames();
    const std::vector<u16>& Screen() const { return Pixels; }
    u32 FrameNumber() const { return LastVideo; }
    void ResetGuestInput();
    void ClearOutput();
    std::vector<s16> TakeAudio();

private:
    struct Frame
    {
        std::vector<u8> Data;
        std::vector<bool> Received;
        unsigned Pending = 0;
    };

    struct SoundBlock
    {
        std::vector<s16> Samples;
        u64 Arrived;
    };

    void SendParts(u8 kind, u32 seq, std::span<const u8> bytes);
    void ReceiveVideo(std::span<const u8> packet);

    LAN& Transport;
    std::map<u32, Frame> Frames;
    std::vector<u16> Pixels;
    std::vector<s16> Audio;
    std::map<u32, SoundBlock> AudioBlocks;
    Input GuestInput;
    u32 VideoSequence = 0;
    u32 AudioSequence = 0;
    u32 InputSequence = 0;
    u32 LastVideo = 0;
    u32 LastAudio = 0;
    u32 LastInput = 0;
    u64 LastInputTime = 0;
    std::vector<u16> SourcePixels;
    std::vector<u8> Compressed;
};

// A single latest-frame mailbox. Compression and socket service have their
// own worker and cannot slow the guest radio during a command burst.
class HostedDownloadOutput
{
public:
    void Publish(const u32* top, const u32* bottom, std::span<const s16> audio);
    void Send(HostedDownloadPlay& stream);

private:
    static constexpr auto ScreenPixels = HostedDownloadPlay::Width * HostedDownloadPlay::Height / 2;
    std::mutex Mutex;
    std::vector<u32> Screens;
    std::vector<s16> Audio;
    std::vector<u32> SendingScreens;
    std::vector<s16> SendingAudio;
};

class HostedDownloadInput
{
public:
    void Update(HostedDownloadPlay::Input input);
    HostedDownloadPlay::Input Latest() const;

private:
    std::atomic<unsigned> Value{0xFFF};
};
}
