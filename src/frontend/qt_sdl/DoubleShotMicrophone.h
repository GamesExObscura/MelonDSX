// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "LinkMic.h"
#include <deque>
#include <cstdlib>

namespace DoubleShot {
class MicrophoneStream {
public:
    using Clock=gamepad::link_mic::Buffer::Clock;
    struct Stats {std::uint64_t input{},output{},nonzero{},waits{},expired{};unsigned peak{};};
    int Read(gamepad::link_mic::Buffer& source,std::span<std::int16_t> out,Clock::time_point now=Clock::now()) {
        std::array<std::int16_t,gamepad::link_mic::Samples*4> input{};
        const auto count=source.ReadAvailable(input,now);
        if(count){
            if(have_&&(now<last_||now-last_>=std::chrono::milliseconds(120)))Reset();
            last_=now;have_=true;stats_.input+=count;
            for(unsigned i=0;i<count;++i){
                phase_+=47743;
                while(phase_>=gamepad::link_mic::SampleRate){
                    if(pending_.size()==4096)pending_.pop_front();
                    pending_.push_back(input[i]);phase_-=gamepad::link_mic::SampleRate;
                }
            }
        }
        if(have_&&(now<last_||now-last_>=std::chrono::milliseconds(120))){
            pending_.clear();phase_=0;std::fill(out.begin(),out.end(),std::int16_t{});
            ++stats_.expired;return int(out.size());
        }
        const auto available=std::min(out.size(),pending_.size());
        if(!available)++stats_.waits;
        for(unsigned i=0;i<available;++i){
            out[i]=pending_.front();pending_.pop_front();++stats_.output;
            if(out[i])++stats_.nonzero;
            stats_.peak=std::max(stats_.peak,unsigned(std::abs(int(out[i]))));
        }
        return int(available);
    }
    void Reset(){pending_.clear();phase_=0;have_=false;last_={};}
    Stats GetStats()const{return stats_;}
private:
    std::deque<std::int16_t> pending_;
    unsigned phase_{};bool have_{};Clock::time_point last_{};Stats stats_{};
};
}
