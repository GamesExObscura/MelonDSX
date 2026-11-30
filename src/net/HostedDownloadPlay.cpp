// SPDX-License-Identifier: GPL-3.0-or-later
#include "HostedDownloadPlay.h"
#include "LAN.h"

#include <zstd.h>
#include <algorithm>
#include <cstring>

namespace melonDS
{
namespace
{
constexpr u8 Controls = 1, Video = 2, Sound = 3;
constexpr size_t PixelBytes = HostedDownloadPlay::Width * HostedDownloadPlay::Height * sizeof(u16);
constexpr unsigned Header = 9;
constexpr unsigned Chunk = 1024;

u16 Read16(const u8* p) { return u16(p[0]) | (u16(p[1]) << 8); }
u32 Read32(const u8* p) { return Read16(p) | (u32(Read16(p + 2)) << 16); }
void Write16(u8* p, u16 n) { p[0] = n & 255; p[1] = n >> 8; }
void Write32(u8* p, u32 n) { Write16(p, n & 65535); Write16(p + 2, n >> 16); }
}

HostedDownloadPlay::HostedDownloadPlay(LAN& transport) : Transport(transport),
    Pixels(Width * Height), SourcePixels(Width * Height), Compressed(ZSTD_compressBound(PixelBytes)) {}

HostedDownloadPlay::~HostedDownloadPlay() = default;

void HostedDownloadPlay::ResetGuestInput()
{
    LastInput = 0;
    LastInputTime = 0;
    GuestInput = {};
}

void HostedDownloadPlay::ClearOutput()
{
    Frames.clear();
    AudioBlocks.clear();
    Audio.clear();
    LastVideo = 0;
    LastAudio = 0;
}

void HostedDownloadPlay::SendInput(Input input)
{
    u8 bytes[11]{Controls};
    Write32(bytes + 1, ++InputSequence);
    Write16(bytes + 5, input.Keys);
    bytes[7] = input.X;
    bytes[8] = input.Y;
    bytes[9] = unsigned(input.Touching) | (unsigned(input.Running) << 1);
    bytes[10] = input.BootID & 3;
    Transport.SendHostedDatagram(bytes, sizeof(bytes));
    Transport.FlushHostedDatagrams();
}

HostedDownloadPlay::Input HostedDownloadPlay::ReceiveInput()
{
    for (const auto& packet : Transport.TakeHostedDatagrams())
    {
        if (packet.size() != 11 || packet[0] != Controls || packet[8] >= Height / 2 || packet[9] > 3 || packet[10] > 3)
            continue;
        const auto seq = Read32(packet.data() + 1);
        if (seq <= LastInput) continue;
        LastInput = seq;
        GuestInput = {u16(Read16(packet.data() + 5) & 0xFFF), packet[7], packet[8],
                      (packet[9] & 1) != 0, (packet[9] & 2) != 0, packet[10]};
        LastInputTime = Platform::GetMSCount();
    }
    if (Platform::GetMSCount() - LastInputTime <= 300) return GuestInput;
    Input idle;
    idle.Running = GuestInput.Running;
    idle.BootID = GuestInput.BootID;
    return idle;
}

void HostedDownloadPlay::SendParts(u8 kind, u32 seq, std::span<const u8> data)
{
    std::array<u8, Header + Chunk> packet;
    packet[0] = kind;
    Write32(packet.data() + 1, seq);
    Write16(packet.data() + 7, (data.size() + Chunk - 1) / Chunk);
    for (unsigned index = 0; !data.empty(); ++index)
    {
        const auto count = std::min<size_t>(Chunk, data.size());
        Write16(packet.data() + 5, index);
        std::memcpy(packet.data() + Header, data.data(), count);
        Transport.SendHostedDatagram(packet.data(), Header + count);
        data = data.subspan(count);
    }
}

void HostedDownloadPlay::SendAudio(std::span<const s16> samples)
{
    while (!samples.empty())
    {
        const auto count = std::min<size_t>(Chunk / 2, samples.size());
        SendParts(Sound, ++AudioSequence, {reinterpret_cast<const u8*>(samples.data()), count * sizeof(s16)});
        samples = samples.subspan(count);
    }
}

void HostedDownloadPlay::SendVideo(const u32* top, const u32* bottom)
{
    const u32* screens[]{top, bottom};
    if (!screens[0] || !screens[1]) return;
    for (unsigned screen = 0; screen < 2; ++screen)
    {
        auto* pixels = SourcePixels.data() + screen * Width * (Height / 2);
        for (unsigned i = 0; i < Width * (Height / 2); ++i)
        {
            const u32 bgra = screens[screen][i];
            pixels[i] = ((bgra >> 8) & 0xF800) | ((bgra >> 5) & 0x07E0) | ((bgra >> 3) & 0x001F);
        }
    }
    const auto size = ZSTD_compress(Compressed.data(), Compressed.size(), SourcePixels.data(), PixelBytes, 1);
    if (!ZSTD_isError(size)) SendParts(Video, ++VideoSequence, {Compressed.data(), size});
}

void HostedDownloadPlay::FlushOutput() { Transport.FlushHostedDatagrams(); }

void HostedDownloadPlay::ReceiveVideo(std::span<const u8> packet)
{
    const auto seq = Read32(packet.data() + 1);
    const auto index = Read16(packet.data() + 5);
    const auto count = Read16(packet.data() + 7);
    const auto size = packet.size() - Header;
    if (seq <= LastVideo || count == 0 || count > (Compressed.size() + Chunk - 1) / Chunk ||
        index >= count || size == 0 || size > Chunk || (index + 1 < count && size != Chunk))
        return;
    if (!Frames.empty() && seq < Frames.rbegin()->first && Frames.rbegin()->first - seq >= 3)
        return;

    auto& frame = Frames[seq];
    if (frame.Data.empty())
    {
        frame.Data.resize(count * Chunk);
        frame.Received.assign(count, false);
        frame.Pending = count;
    }
    while (Frames.size() > 3) Frames.erase(Frames.begin());
    if (frame.Received.size() != count || frame.Received[index]) return;
    frame.Received[index] = true;
    std::memcpy(frame.Data.data() + index * Chunk, packet.data() + Header, size);
    if (index + 1 == count) frame.Data.resize(index * Chunk + size);
    if (--frame.Pending) return;

    const auto decoded = ZSTD_decompress(SourcePixels.data(), PixelBytes, frame.Data.data(), frame.Data.size());
    if (!ZSTD_isError(decoded) && decoded == PixelBytes)
    {
        Pixels.swap(SourcePixels);
        LastVideo = seq;
    }
    Frames.erase(Frames.begin(), Frames.upper_bound(seq));
}

void HostedDownloadPlay::ReceiveFrames()
{
    for (const auto& packet : Transport.TakeHostedDatagrams())
    {
        if (packet.size() <= Header) continue;
        if (packet[0] == Video) ReceiveVideo(packet);
        else if (packet[0] == Sound && Read16(packet.data() + 5) == 0 && Read16(packet.data() + 7) == 1 &&
                 (packet.size() - Header) % 4 == 0)
        {
            const auto seq = Read32(packet.data() + 1);
            if (seq <= LastAudio || AudioBlocks.contains(seq)) continue;
            if (AudioBlocks.size() >= 48) AudioBlocks.erase(AudioBlocks.begin());
            const auto count = (packet.size() - Header) / 2;
            auto& block = AudioBlocks[seq];
            block.Samples.resize(count);
            block.Arrived = Platform::GetMSCount();
            std::memcpy(block.Samples.data(), packet.data() + Header, packet.size() - Header);
        }
    }
    const auto now = Platform::GetMSCount();
    while (!AudioBlocks.empty())
    {
        auto first = AudioBlocks.begin();
        if (now - first->second.Arrived < 24) break;
        auto& samples = first->second.Samples;
        if (Audio.size() + samples.size() <= SampleRate / 3)
            Audio.insert(Audio.end(), samples.begin(), samples.end());
        LastAudio = first->first;
        AudioBlocks.erase(first);
    }
}

std::vector<s16> HostedDownloadPlay::TakeAudio()
{
    std::vector<s16> output;
    output.swap(Audio);
    return output;
}

void HostedDownloadOutput::Publish(const u32* top, const u32* bottom, std::span<const s16> audio)
{
    std::lock_guard lock(Mutex);
    if (top && bottom)
    {
        Screens.resize(ScreenPixels * 2);
        std::copy_n(top, ScreenPixels, Screens.data());
        std::copy_n(bottom, ScreenPixels, Screens.data() + ScreenPixels);
    }
    if (Audio.size() + audio.size() > HostedDownloadPlay::SampleRate / 4) Audio.clear();
    Audio.insert(Audio.end(), audio.begin(), audio.end());
}

void HostedDownloadOutput::Send(HostedDownloadPlay& stream)
{
    {
        std::lock_guard lock(Mutex);
        Screens.swap(SendingScreens);
        Audio.swap(SendingAudio);
    }
    stream.SendAudio(SendingAudio);
    if (!SendingScreens.empty()) stream.SendVideo(SendingScreens.data(), SendingScreens.data() + ScreenPixels);
    if (!SendingAudio.empty() || !SendingScreens.empty()) stream.FlushOutput();
    SendingAudio.clear();
    SendingScreens.clear();
}

void HostedDownloadInput::Update(HostedDownloadPlay::Input input)
{
    Value = unsigned(input.Keys) | (unsigned(input.X) << 12) | (unsigned(input.Y) << 20) |
            (unsigned(input.Touching) << 28) | (unsigned(input.Running) << 29) | (unsigned(input.BootID) << 30);
}

HostedDownloadPlay::Input HostedDownloadInput::Latest() const
{
    const auto input = Value.load();
    return {u16(input & 0xFFF), u8(input >> 12), u8(input >> 20),
            (input & (1u << 28)) != 0, (input & (1u << 29)) != 0, u8(input >> 30)};
}
}
