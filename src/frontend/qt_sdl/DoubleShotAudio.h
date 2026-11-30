// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include <span>

namespace DoubleShot {
class AudioQueue {
public:
    using Frame=std::array<std::int16_t,2>;
    struct Stats {
        std::uint64_t source{},playback{},generated{},removed{},dropped{},retimed{};
        std::size_t peak{};
    };
    void Clear(){std::lock_guard lock(mutex);head=count=0;rate=0;havePrevious=false;inputIndex=nextOutput=0;}
    void Push(const std::int16_t* samples,int frames,int sampleRate,int playbackFrames=0){
        if(frames<0 || sampleRate<=0 || (frames && !samples))return;
        if(playbackFrames<=0)playbackFrames=frames;
        if(playbackFrames<=0 || playbackFrames>65536)return;
        std::lock_guard lock(mutex);
        if(rate!=sampleRate){rate=sampleRate;havePrevious=false;inputIndex=nextOutput=0;}
        stats.source+=frames;stats.playback+=playbackFrames;stats.retimed+=frames!=playbackFrames;
        for(int i=0;i<playbackFrames;++i){
            Frame frame{};
            if(frames==playbackFrames)frame={samples[2*i],samples[2*i+1]};
            else if(frames){
                const auto den=std::max(1,playbackFrames-1);
                const auto pos=std::int64_t(i)*(frames-1),offset=pos/den,remainder=pos%den;
                for(unsigned c=0;c<2;++c){
                    const auto a=samples[2*offset+c],b=samples[2*std::min<std::int64_t>(offset+1,frames-1)+c];
                    frame[c]=static_cast<std::int16_t>((std::int64_t(a)*(den-remainder)+std::int64_t(b)*remainder)/den);
                }
            }
            if(rate==48000){Append(frame);continue;}
            // Keep interpolation phase across callbacks. Restarting it per SDL
            // block loses fractional samples and periodically drains the peer.
            if(!havePrevious){previous=frame;havePrevious=true;inputIndex=0;nextOutput=rate;Append(frame);continue;}
            ++inputIndex;
            while(nextOutput<=inputIndex*48000){
                const auto f=static_cast<std::int64_t>(nextOutput-(inputIndex-1)*48000);
                Frame output{};
                for(unsigned c=0;c<2;++c)output[c]=static_cast<std::int16_t>((std::int64_t(previous[c])*(48000-f)+std::int64_t(frame[c])*f)/48000);
                Append(output);nextOutput+=rate;
            }
            previous=frame;
        }
    }
    bool Pop(std::span<Frame> output){
        std::lock_guard lock(mutex);
        if(count<output.size())return false;
        for(auto& frame:output){frame=ring[head];head=(head+1)%ring.size();}
        count-=output.size();stats.removed+=output.size();return true;
    }
    Stats GetStats(){std::lock_guard lock(mutex);return stats;}
private:
    void Append(const Frame& frame){
        ++stats.generated;
        if(count==ring.size()){++stats.dropped;return;}
        ring[(head+count)%ring.size()]=frame;++count;stats.peak=std::max(stats.peak,count);
    }
    std::mutex mutex;
    std::array<Frame,4096> ring{};
    std::size_t head{},count{};
    Stats stats;
    int rate{};
    bool havePrevious{};
    Frame previous{};
    std::uint64_t inputIndex{},nextOutput{};
};
}
