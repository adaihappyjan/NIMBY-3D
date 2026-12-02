#pragma once
// Independent, renderer-neutral platform sweep. Metres, local X/Y, Z up.
// No game memory, save writes, global state, or renderer dependencies.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <new>
#include <unordered_map>
#include <stdexcept>
#include <vector>

namespace platform_v1 {
struct V3 { double x=0, y=0, z=0; };
inline V3 operator+(V3 a,V3 b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
inline V3 operator-(V3 a,V3 b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
inline V3 operator*(V3 a,double b){return {a.x*b,a.y*b,a.z*b};}
inline double dot(V3 a,V3 b){return a.x*b.x+a.y*b.y+a.z*b.z;}
inline V3 cross(V3 a,V3 b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
inline double length(V3 a){return std::sqrt(dot(a,a));}
inline V3 unit(V3 a){double n=length(a); if(n<1e-10)throw std::invalid_argument("Degenerate direction");return a*(1/n);}
inline bool finite(V3 p){return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z);}
enum Material : uint8_t { Paving, Coping, Safety, Tactile, Concrete, Roof };
struct Vertex { V3 p,n; double u,v; uint32_t section=0; };
struct Triangle { std::array<uint32_t,3> i; Material material; };
struct Section { V3 rail, lateral; double distance; };
struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<Triangle> triangles;
    std::vector<Section> sections;
    double length_m=0;
    size_t boundary_node_visits=0, boundary_exact_tests=0;
};
struct Options {
    double width=5.0, top_above_rail=0.76, thickness=0.95;
    double center_offset=0, max_step=2.0, uv_repeat=2.0;
    double bevel=0.06, miter_limit=2.0;
    bool left_safety=true, right_safety=true;
    size_t max_sections=2048;
    bool roof=false;
    size_t boundary_work_budget=2000000;
};
struct Anchor { V3 p,tangent; double distance; };
namespace detail {
inline double orient(V3 a,V3 b,V3 c){return (b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x);}
inline bool intersects(V3 a,V3 b,V3 c,V3 d){
    const double e=1e-8;
    if(std::max(a.x,b.x)+e<std::min(c.x,d.x)||std::max(c.x,d.x)+e<std::min(a.x,b.x)||
       std::max(a.y,b.y)+e<std::min(c.y,d.y)||std::max(c.y,d.y)+e<std::min(a.y,b.y))return false;
    double x=orient(a,b,c),y=orient(a,b,d),z=orient(c,d,a),w=orient(c,d,b);
    return ((x<=e&&y>=-e)||(y<=e&&x>=-e))&&((z<=e&&w>=-e)||(w<=e&&z>=-e));
}
// Full attribute sharing: keep hard normals and UV seams. No positional snapping.
struct VertexHash {
    template<size_t N> size_t operator()(const std::array<double,N>& a)const noexcept {
        size_t h=0;for(double v:a)h^=std::hash<double>{}(v)+size_t(0x9e3779b9)+(h<<6)+(h>>2);return h;
    }
};
struct Writer {
    Mesh& m;
    std::unordered_map<std::array<double,9>,uint32_t,VertexHash> index;
    explicit Writer(Mesh& mesh):m(mesh){}
    uint32_t vertex(V3 p,V3 n,std::array<double,2> uv,uint32_t section){
        std::array<double,9> key{p.x,p.y,p.z,n.x,n.y,n.z,uv[0],uv[1],double(section)};
        auto [it,inserted]=index.emplace(key,uint32_t(m.vertices.size()));
        if(inserted)m.vertices.push_back({p,n,uv[0],uv[1],section});return it->second;
    }
    void tri(V3 a,V3 b,V3 c,std::array<double,2> ua,std::array<double,2> ub,std::array<double,2> uc,Material mat,const std::array<V3,3>* normals=nullptr,std::array<uint32_t,3> sections={}){
    V3 n=cross(b-a,c-a); if(length(n)<1e-10)throw std::invalid_argument("Collapsed platform face"); n=unit(n);
    m.triangles.push_back({{vertex(a,normals?(*normals)[0]:n,ua,sections[0]),vertex(b,normals?(*normals)[1]:n,ub,sections[1]),vertex(c,normals?(*normals)[2]:n,uc,sections[2])},mat});
    }
};
struct Box {double x0,y0,x1,y1;};
inline bool overlaps(Box a,Box b){constexpr double e=1e-8;return a.x0<=b.x1+e&&b.x0<=a.x1+e&&a.y0<=b.y1+e&&b.y0<=a.y1+e;}
// Median AABB hierarchy. Pathological overlapping input is bounded explicitly,
// not advertised as worst-case O(n log n). An exhausted check fails closed.
struct BoundaryIndex {
    struct Node {Box box;size_t begin,end,left=0,right=0;};
    const std::vector<V3>& p;
    std::vector<size_t> order;
    std::vector<Box> boxes;
    std::vector<Node> nodes;
    size_t visits=0,tests=0,budget;
    BoundaryIndex(const std::vector<V3>& points,size_t work):p(points),budget(work){
        order.resize(p.size());std::iota(order.begin(),order.end(),0);
        for(size_t i=0;i<p.size();++i){auto a=p[i],b=p[(i+1)%p.size()];boxes.push_back({std::min(a.x,b.x),std::min(a.y,b.y),std::max(a.x,b.x),std::max(a.y,b.y)});}
        nodes.reserve(p.size()*2);if(!p.empty())make(0,p.size());
    }
    size_t make(size_t begin,size_t end){
        Box box=boxes[order[begin]];
        for(size_t i=begin+1;i<end;++i){auto b=boxes[order[i]];box={std::min(box.x0,b.x0),std::min(box.y0,b.y0),std::max(box.x1,b.x1),std::max(box.y1,b.y1)};}
        size_t id=nodes.size();nodes.push_back({box,begin,end});
        if(end-begin>8){
            bool x=box.x1-box.x0>=box.y1-box.y0;size_t mid=(begin+end)/2;
            std::nth_element(order.begin()+begin,order.begin()+mid,order.begin()+end,[&](size_t a,size_t b){
                double ca=x?boxes[a].x0+boxes[a].x1:boxes[a].y0+boxes[a].y1;
                double cb=x?boxes[b].x0+boxes[b].x1:boxes[b].y0+boxes[b].y1;
                return ca==cb?a<b:ca<cb;
            });
            size_t l=make(begin,mid),r=make(mid,end);nodes[id].left=l;nodes[id].right=r;
        }
        return id;
    }
    bool query(size_t a,size_t id){
        if(++visits>budget)throw std::invalid_argument("Footprint check work budget exceeded; split the platform");
        const auto& n=nodes[id];if(!overlaps(boxes[a],n.box))return false;
        if(n.left)return query(a,n.left)||query(a,n.right);
        for(size_t i=n.begin;i<n.end;++i){
            size_t b=order[i],an=(a+1)%p.size(),bn=(b+1)%p.size();
            if(b<=a||an==b||bn==a||!overlaps(boxes[a],boxes[b]))continue;
            ++tests;if(intersects(p[a],p[an],p[b],p[bn]))return true;
        }
        return false;
    }
    bool intersects_any(){for(size_t a=0;a<p.size();++a)if(query(a,0))return true;return false;}
};
}
// Input samples follow ONE platform reference curve in order. rail.z is absolute
// rail-top height in the caller's LOCAL metric frame, never a terrain multiplier.
// Multiple pieces of one platform must be joined before calling build().
inline Mesh build(const std::vector<V3>& input,const Options& o={}){
    for(double v:{o.width,o.top_above_rail,o.thickness,o.center_offset,o.max_step,o.uv_repeat,o.bevel,o.miter_limit})
        if(!std::isfinite(v))throw std::invalid_argument("Non-finite option");
    if(o.width<1.4||o.thickness<=0||o.max_step<0.1||o.uv_repeat<=0||o.bevel<0||
       o.bevel>=std::min(o.thickness,o.width/2)||o.miter_limit<1||o.max_sections<2||o.max_sections>8192||o.boundary_work_budget==0)
        throw std::invalid_argument("Invalid platform dimensions or resource budget");
    std::vector<V3> clean;
    for(V3 p:input){
        if(!finite(p))throw std::invalid_argument("Non-finite rail sample");
        if(clean.empty()){clean.push_back(p);continue;}
        double d=std::hypot(p.x-clean.back().x,p.y-clean.back().y);
        if(d<1e-7){if(std::abs(p.z-clean.back().z)>1e-7)throw std::invalid_argument("Vertical rail segment");continue;}
        clean.push_back(p);
    }
    if(clean.size()<2)throw std::invalid_argument("At least two distinct samples required");
    std::vector<V3> pts{clean[0]};
    for(size_t i=1;i<clean.size();++i){
        V3 d=clean[i]-clean[i-1]; double count=std::ceil(length(d)/o.max_step);
        if(count>double(o.max_sections-pts.size()))throw std::invalid_argument("Section budget exceeded; use a larger sampling step");
        size_t n=std::max(size_t(1),size_t(count));
        for(size_t j=1;j<=n;++j)pts.push_back(clean[i-1]+d*(double(j)/n));
    }
    Mesh m; double chain=0;
    for(size_t i=0;i<pts.size();++i){
        if(i)chain+=length(pts[i]-pts[i-1]);
        V3 before=pts[i?i:1]-pts[i?i-1:0],after=pts[i+1<pts.size()?i+1:i]-pts[i+1<pts.size()?i:i-1];
        before.z=after.z=0;before=unit(before);after=unit(after);
        V3 n0{-before.y,before.x,0},n1{-after.y,after.x,0};
        if(dot(before,after)<-0.95)throw std::invalid_argument("Hairpin: split or soften the reference curve");
        V3 mit=unit(n0+n1);double denom=dot(mit,n1);
        if(denom<=0||1/denom>o.miter_limit)throw std::invalid_argument("Corner exceeds miter limit");
        m.sections.push_back({pts[i],mit*(1/denom),chain});
    }
    m.length_m=chain;
    auto edge=[&](size_t i,double w){return m.sections[i].rail+m.sections[i].lateral*(o.center_offset+w);};
    // Reject folded offset strips and all self-intersections of the footprint.
    std::vector<V3> boundary;
    for(size_t i=0;i<pts.size();++i)boundary.push_back(edge(i,-o.width/2));
    for(size_t i=pts.size();i-->0;)boundary.push_back(edge(i,o.width/2));
    for(size_t i=1;i<pts.size();++i){
        V3 d=pts[i]-pts[i-1];d.z=0;
        for(double w:{-o.width/2,o.width/2})if(dot(edge(i,w)-edge(i-1,w),d)<=1e-9)
            throw std::invalid_argument("Inside platform edge folds at this bend; narrow it or increase radius");
    }
    detail::BoundaryIndex boundary_index(boundary,o.boundary_work_budget);
    if(boundary_index.intersects_any())throw std::invalid_argument("Platform footprint self-intersects");
    m.boundary_node_visits=boundary_index.visits;m.boundary_exact_tests=boundary_index.tests;
    detail::Writer writer(m);
    // A single cross-section: bands are part of the surface, NOT overlapping decals.
    std::vector<double> cuts{0,o.bevel,o.width-o.bevel,o.width};
    for(bool left:{false,true})if(left?o.left_safety:o.right_safety)
        for(double d:{0.18,0.28,0.38,0.68})cuts.push_back(left?o.width-d:d);
    std::sort(cuts.begin(),cuts.end());
    cuts.erase(std::unique(cuts.begin(),cuts.end(),[](double a,double b){return std::abs(a-b)<1e-9;}),cuts.end());
    struct Profile {double y,z;};std::vector<Profile> profile;
    for(double d:cuts)profile.push_back({d-o.width/2,o.top_above_rail-((d==0||d==o.width)?o.bevel:0)});
    profile.push_back({o.width/2,o.top_above_rail-o.thickness});
    profile.push_back({-o.width/2,o.top_above_rail-o.thickness});
    auto point=[&](size_t i,size_t j){V3 p=edge(i,profile[j].y);p.z+=profile[j].z;return p;};
    auto material=[&](size_t j){
        if(o.roof)return Roof;
        if(j>=cuts.size()-1)return Concrete;
        double d=(cuts[j]+cuts[j+1])/2;
        if(d<0.18||d>o.width-0.18)return Coping;
        double e=1e9;
        if(o.right_safety)e=std::min(e,d);
        if(o.left_safety)e=std::min(e,o.width-d);
        if(e<0.28)return Safety;
        if(e>=0.38&&e<0.68)return Tactile;
        return Paving;
    };
    // Smooth along each longitudinal strip, never across profile corners or caps.
    // Adjacent triangles now use the same endpoint attributes even on graded curves.
    std::vector<V3> strip_normals(pts.size()*profile.size()*2);
    auto normal=[&](size_t i,size_t j,size_t side)->V3& {return strip_normals[(j*pts.size()+i)*2+side];};
    for(size_t i=1;i<pts.size();++i)for(size_t j=0;j<profile.size();++j){
        size_t k=(j+1)%profile.size();
        V3 a=point(i-1,j),b=point(i,j),c=point(i,k),d=point(i-1,k);
        V3 n0=cross(b-a,c-a),n1=cross(c-a,d-a);
        normal(i-1,j,0)=normal(i-1,j,0)+n0+n1;
        normal(i,j,0)=normal(i,j,0)+n0;
        normal(i,j,1)=normal(i,j,1)+n0+n1;
        normal(i-1,j,1)=normal(i-1,j,1)+n1;
    }
    for(auto& n:strip_normals)n=unit(n);
    for(size_t i=1;i<pts.size();++i)for(size_t j=0;j<profile.size();++j){
        size_t k=(j+1)%profile.size();
        V3 a=point(i-1,j),b=point(i,j),c=point(i,k),d=point(i-1,k);
        double u0=m.sections[i-1].distance/o.uv_repeat,u1=m.sections[i].distance/o.uv_repeat;
        double v0=profile[j].y/o.uv_repeat,v1=(profile[j].y+std::hypot(profile[k].y-profile[j].y,profile[k].z-profile[j].z))/o.uv_repeat;
        std::array<V3,3> n0{normal(i-1,j,0),normal(i,j,0),normal(i,j,1)};
        std::array<V3,3> n1{normal(i-1,j,0),normal(i,j,1),normal(i-1,j,1)};
        writer.tri(a,b,c,{u0,v0},{u1,v0},{u1,v1},material(j),&n0,{uint32_t(i-1),uint32_t(i),uint32_t(i)});
        writer.tri(a,c,d,{u0,v0},{u1,v1},{u0,v1},material(j),&n1,{uint32_t(i-1),uint32_t(i),uint32_t(i-1)});
    }
    // End caps only at the actual ends. Interior section boundaries have no walls.
    for(size_t i:{size_t(0),pts.size()-1}){
        V3 center{};for(size_t j=0;j<profile.size();++j)center=center+point(i,j);
        center=center*(1.0/profile.size());
        for(size_t j=0;j<profile.size();++j){
            V3 a=point(i,j),b=point(i,(j+1)%profile.size());if(i)std::swap(a,b);
            writer.tri(center,a,b,{0,0},{a.x-center.x,a.z-center.z},{b.x-center.x,b.z-center.z},o.roof?Roof:Concrete,nullptr,{uint32_t(i),uint32_t(i),uint32_t(i)});
        }
    }
    return m;
}
enum class BuildStatus { Ok, InvalidInput, OutOfMemory, InternalError };
struct BuildResult {
    BuildStatus status=BuildStatus::Ok;
    std::array<char,192> message{};
    explicit operator bool()const noexcept{return status==BuildStatus::Ok;}
};
// Worker entry point: failure never replaces the caller's last good CPU mesh.
// Diagnostic storage does not allocate, including the bad_alloc path.
inline BuildResult try_build(const std::vector<V3>& input,const Options& o,Mesh& destination)noexcept{
    BuildResult result;
    try {Mesh next=build(input,o);destination=std::move(next);return result;}
    catch(const std::bad_alloc&){result.status=BuildStatus::OutOfMemory;std::snprintf(result.message.data(),result.message.size(),"Platform allocation failed");}
    catch(const std::invalid_argument& e){result.status=BuildStatus::InvalidInput;std::snprintf(result.message.data(),result.message.size(),"%s",e.what());}
    catch(const std::exception& e){result.status=BuildStatus::InternalError;std::snprintf(result.message.data(),result.message.size(),"%s",e.what());}
    catch(...){result.status=BuildStatus::InternalError;std::snprintf(result.message.data(),result.message.size(),"Unknown platform build failure");}
    return result;
}
// Stable world-distance anchors; no spacing restart at each source track segment.
inline std::vector<Anchor> anchors(const Mesh& m,double spacing,double margin,double lateral=0,double up=0){
    if(!std::isfinite(spacing)||spacing<=0||!std::isfinite(margin)||margin<0||!std::isfinite(lateral)||!std::isfinite(up))
        throw std::invalid_argument("Invalid anchor spacing");
    if(m.length_m/spacing>100000)throw std::invalid_argument("Anchor budget exceeded");
    std::vector<Anchor> out;size_t i=1;
    for(double d=margin;d<=m.length_m-margin;d+=spacing){
        while(i<m.sections.size()&&m.sections[i].distance<d)++i;
        if(i>=m.sections.size())break;
        auto a=m.sections[i-1],b=m.sections[i];double t=(d-a.distance)/(b.distance-a.distance);
        V3 p=a.rail*(1-t)+b.rail*t+(a.lateral*(1-t)+b.lateral*t)*lateral;p.z+=up;
        out.push_back({p,unit(b.rail-a.rail),d});
    }
    return out;
}
}
