#pragma once

// Included after TrackMesh: the old mesh and its replacement are committed together.
namespace continuous {
struct Sample { double c, x, y, ground, off; };
struct Claim {
    int32_t station=-1; uint32_t run=0; int side=0; uint8_t kind=0;
    double c0=0,c1=0,reach0=0,reach1=0;
    std::vector<Sample> samples;
    std::vector<std::pair<size_t,size_t>> ranges;
    std::vector<std::pair<double,double>> coverage;
};
inline bool replace(const Claim& c,const MeshOptions& o,TrackMesh& dst,
                    std::vector<std::pair<size_t,size_t>>& removed) {
    if(c.samples.size()<2 || c.ranges.empty() || c.kind==1 ||
       std::abs(c.reach0-c.reach1)>1e-5 || c.reach0<=1.05) return false;
    auto spans=c.coverage; std::sort(spans.begin(),spans.end());
    double covered=c.c0;
    for(auto [a,b]:spans) { if(a>covered+0.01) return false; covered=std::max(covered,b); }
    if(covered<c.c1-0.01) return false; // culled/missing pieces must not acquire the whole platform
    auto samples=c.samples;
    std::sort(samples.begin(),samples.end(),[](auto a,auto b){return a.c<b.c;});
    for(size_t i=1;i<samples.size();++i)
        if(std::abs(samples[i].c-samples[i-1].c)<1e-4 &&
           (std::hypot(samples[i].x-samples[i-1].x,samples[i].y-samples[i-1].y)>0.03 ||
            std::abs(samples[i].off-samples[i-1].off)>0.03)) return false;
    samples.erase(std::unique(samples.begin(),samples.end(),[](auto a,auto b){return std::abs(a.c-b.c)<1e-4;}),samples.end());
    const double mpm=o.unit/2.6, zscale=o.vunit/2.6;
    if(!(mpm>0 && zscale>0)) return false;
    std::vector<platform_v1::V3> path;
    std::vector<double> distances;
    double d=0;
    for(auto s:samples) {
        platform_v1::V3 p{s.x/mpm,s.y/mpm,(s.ground+s.off)/zscale};
        if(!path.empty()) d+=platform_v1::length(p-path.back());
        path.push_back(p); distances.push_back(d);
    }
    platform_v1::Options opt;
    opt.width=(c.reach0-1.05)*2.6;
    opt.center_offset=(c.side==0?1:-1)*(c.reach0+1.05)*1.3;
    // Native platform/furniture top is .52 vertical units, rail top .24 units.
    // The reference here is the track profile datum, not the rendered rail head.
    opt.top_above_rail=.52*2.6;
    opt.thickness=(.52-(c.kind==0?-.06:.13-.14))*2.6;
    opt.left_safety=c.side==1; opt.right_safety=c.side==0;
    opt.max_step=std::max(2.0,d/1500.0); opt.max_sections=4096;
    platform_v1::Mesh mesh;
    if(!platform_v1::try_build(path,opt,mesh)) return false;
    std::vector<double> offsets;
    for(const auto& section:mesh.sections) {
        auto it=std::lower_bound(distances.begin(),distances.end(),section.distance);
        size_t j=std::min(samples.size()-1,std::max(size_t(1),size_t(it-distances.begin())));
        double t=std::clamp((section.distance-distances[j-1])/std::max(1e-9,distances[j]-distances[j-1]),0.0,1.0);
        offsets.push_back(samples[j-1].off+(samples[j].off-samples[j-1].off)*t);
    }
    std::vector<TrackVertex> verts;
    std::vector<uint32_t> indices;
    std::unordered_map<uint64_t,uint32_t> shared;
    for(const auto& tri:mesh.triangles) for(auto index:tri.i) {
        uint64_t key=(uint64_t(index)<<8)|tri.material;
        auto [it,inserted]=shared.emplace(key,uint32_t(verts.size()));
        if(inserted) {
            const auto& v=mesh.vertices[index]; const auto& s=mesh.sections[v.section];
            // Preserve shader DEM sampling at the rail centre: do not apply terrain twice,
            // or sample it under the outer edge on a hillside. Lateral units match furniture.
            verts.push_back({float(s.rail.x*mpm),float(s.rail.y*mpm),
                float((v.p.x-s.rail.x)/2.6),float((v.p.y-s.rail.y)/2.6),
                float(offsets[v.section]),float((v.p.z-s.rail.z)/2.6),
                float(v.n.x),float(v.n.y),float(v.n.z),float(24+tri.material),float(v.u),float(v.v)});
        }
        indices.push_back(it->second);
    }
    // Reserve everything before mutation. OOM leaves the legacy geometry untouched.
    const auto reserve_more=[](auto& v,size_t n) {
        if(v.capacity()<n) v.reserve(std::max(n,v.capacity()+v.capacity()/2+16));
    };
    reserve_more(dst.verts,dst.verts.size()+verts.size()); reserve_more(dst.idx,dst.idx.size()+indices.size());
    reserve_more(removed,removed.size()+c.ranges.size()); reserve_more(dst.continuous_claims,dst.continuous_claims.size()+1);
    const uint32_t base=uint32_t(dst.verts.size());
    dst.verts.insert(dst.verts.end(),verts.begin(),verts.end());
    for(auto i:indices) dst.idx.push_back(base+i);
    removed.insert(removed.end(),c.ranges.begin(),c.ranges.end());
    dst.continuous_claims.push_back({c.station,c.run,uint8_t(c.side),c.c0,c.c1,dst.profile_stamp});
    return true;
}
inline void commit(const std::vector<Claim>& claims,const MeshOptions& o,TrackMesh& dst) {
    std::vector<std::pair<size_t,size_t>> removed;
    for(const auto& c:claims) if(!c.ranges.empty()) {
        try { if(!replace(c,o,dst,removed)) ++dst.continuous_fallbacks; }
        catch(...) { ++dst.continuous_fallbacks; }
    }
    std::sort(removed.begin(),removed.end());
    size_t out=0,range=0;
    for(size_t i=0;i<dst.idx.size();++i) {
        while(range<removed.size() && i>=removed[range].second) ++range;
        if(range<removed.size() && i>=removed[range].first) continue;
        dst.idx[out++]=dst.idx[i];
    }
    dst.idx.resize(out);
    // Retire unreferenced legacy vertices too, retaining sharing across material seams.
    // This step is performed later, after planned and tunnel geometry is appended.
}
}
