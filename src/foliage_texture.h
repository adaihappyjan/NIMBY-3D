#pragma once
#include "foliage_asset.h"
#include "iris/source.h"
namespace n3d {
// Decodes the embedded PNG without external files. Immutable source remains unchanged.
inline bool leaf_image(iris::Image8& out,std::string& err) {
    return iris::decode_png(kLeafAtlasPng,sizeof(kLeafAtlasPng),out,err);
}
// Alpha-weighted mip colour avoids dark fringes; per-quadrant coverage prevents thin
// needles disappearing early. Stop before a mip can blend neighbouring species.
inline std::vector<iris::Image8> leaf_mips(const iris::Image8& source) {
    std::vector<iris::Image8> m{source};
    double target[4]={};
    for(int q=0;q<4;++q) {
        size_t count=0,covered=0;
        for(int y=q/2*(source.h/2);y<(q/2+1)*(source.h/2);++y)
            for(int x=q%2*(source.w/2);x<(q%2+1)*(source.w/2);++x) {
                ++count; covered+=source.rgba[(size_t(y)*source.w+x)*4+3]>=115;
            }
        target[q]=double(covered)/std::max(size_t(1),count);
    }
    while(m.back().w>=16 && m.back().h>=16) {
        const auto& prev=m.back(); iris::Image8 next;
        next.w=prev.w/2; next.h=prev.h/2; next.rgba.resize(size_t(next.w)*next.h*4);
        for(int y=0;y<next.h;++y) for(int x=0;x<next.w;++x) {
            unsigned a=0,c[3]={};
            for(int j=0;j<2;++j) for(int i=0;i<2;++i) {
                size_t p=(size_t(y*2+j)*prev.w+x*2+i)*4; unsigned alpha=prev.rgba[p+3];a+=alpha;
                for(int k=0;k<3;++k)c[k]+=unsigned(prev.rgba[p+k])*alpha;
            }
            size_t p=(size_t(y)*next.w+x)*4;
            for(int k=0;k<3;++k)next.rgba[p+k]=a?uint8_t(c[k]/a):0;
            next.rgba[p+3]=uint8_t((a+2)/4);
        }
        for(int q=0;q<4;++q) {
            double lo=0,hi=8;
            for(int iter=0;iter<16;++iter) {
                double scale=(lo+hi)*.5; size_t count=0,covered=0;
                for(int y=q/2*(next.h/2);y<(q/2+1)*(next.h/2);++y)
                    for(int x=q%2*(next.w/2);x<(q%2+1)*(next.w/2);++x) {
                        ++count;covered+=next.rgba[(size_t(y)*next.w+x)*4+3]*scale>=115;
                    }
                if(double(covered)/std::max(size_t(1),count)<target[q])lo=scale;else hi=scale;
            }
            for(int y=q/2*(next.h/2);y<(q/2+1)*(next.h/2);++y)
                for(int x=q%2*(next.w/2);x<(q%2+1)*(next.w/2);++x) {
                    auto& a=next.rgba[(size_t(y)*next.w+x)*4+3];a=uint8_t(std::min(255.,a*hi));
                }
        }
        m.push_back(std::move(next));
    }
    return m;
}
}
