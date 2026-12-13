// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../ScreenLayout.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

namespace DoubleShot {
class BottomScreenLayout {
public:
    explicit BottomScreenLayout(int rotation,bool fill=false) : rotation(std::clamp(rotation,0,3)),fill(fill) {
        ScreenLayout layout;
        layout.Setup(320,240,screenLayout_Natural,static_cast<ScreenRotation>(this->rotation),
            screenSizing_BotOnly,0,false,false,1,1);
        float matrices[6*kMaxScreenTransforms]{}; int kinds[kMaxScreenTransforms]{};
        const auto count=layout.GetScreenTransforms(matrices,kinds);
        for(int i=0;i<count;++i) if(kinds[i]==1) std::copy_n(matrices+6*i,6,matrix.begin());
        if(fill){
            // Normalize the complete rotated screen into the wire canvas.
            // This removes geometry bars, without examining/cropping game pixels.
            double left=1e9,top=1e9,right=-1e9,bottom=-1e9;
            for(const auto p:std::array<std::array<double,2>,4>{{{0,0},{256,0},{0,192},{256,192}}}){
                const auto x=matrix[0]*p[0]+matrix[2]*p[1]+matrix[4];
                const auto y=matrix[1]*p[0]+matrix[3]*p[1]+matrix[5];
                left=std::min(left,x);right=std::max(right,x);top=std::min(top,y);bottom=std::max(bottom,y);
            }
            const auto sx=320/(right-left),sy=240/(bottom-top);
            matrix[0]*=sx;matrix[2]*=sx;matrix[4]=(matrix[4]-left)*sx;
            matrix[1]*=sy;matrix[3]*=sy;matrix[5]=(matrix[5]-top)*sy;
        }
    }
    std::optional<std::array<int,2>> Source(double x,double y,int width=256,int height=192) const {
        const double det=matrix[0]*matrix[3]-matrix[1]*matrix[2];
        if(det==0 || width<=0 || height<=0)return {};
        x-=matrix[4]; y-=matrix[5];
        const double sx=(matrix[3]*x-matrix[2]*y)/det;
        const double sy=(matrix[0]*y-matrix[1]*x)/det;
        if(sx<0 || sy<0 || sx>=256 || sy>=192)return {};
        return std::array{std::clamp(int(sx*width/256),0,width-1),std::clamp(int(sy*height/192),0,height-1)};
    }
    std::optional<std::array<int,2>> Touch(unsigned rawX,unsigned rawY) const {
        const double x=std::clamp((int(rawX)-92)*320.0/3883,0.0,319.999);
        const double y=std::clamp((3841-int(rawY))*240.0/3440,0.0,239.999);
        return fill ? Source(std::clamp(x,0.5,319.5),std::clamp(y,0.5,239.5)) : Source(x,y);
    }
    void Render(const std::uint32_t* pixels,int width,int height,int stride,bool rgba,
        std::array<std::uint32_t,320*240>& output) const {
        for(int y=0;y<240;++y)for(int x=0;x<320;++x){
            // Preserve the accepted unrotated sampling path exactly. Rotated
            // pixels share the selected mode's transform.
            const auto source=rotation ? Source(x+0.5,y+0.5,width,height) :
                std::optional(std::array{x*width/320,y*height/240});
            auto p=source ? pixels[(*source)[1]*stride+(*source)[0]] : 0;
            if(rgba)p=(p&0xff00)|((p&0xff)<<16)|((p>>16)&0xff);
            output[y*320+x]=p&0xffffff;
        }
    }
private:
    int rotation;
    bool fill;
    std::array<double,6> matrix{};
};
}
