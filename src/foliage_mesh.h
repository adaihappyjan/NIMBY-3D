#pragma once
// Deterministic branch cards, local Z up. UVs select four atlas quadrants.
// Included inside namespace n3d after TreeVertex. Both renderer paths use the same mesh.
inline void build_leaf_tree_mesh(std::vector<TreeVertex>& v,std::vector<uint16_t>& idx,size_t* near_count) {
    v.clear(); idx.clear();
    auto trunk=[&]() {
        const uint16_t base=uint16_t(v.size());
        for(int j=0;j<8;++j) {
            float a=6.2831853f*j/8, x=std::cos(a),y=std::sin(a);
            v.push_back({.026f*x,.026f*y,0,x,y,0,0,0,0});
            v.push_back({.012f*x,.012f*y,.70f,x,y,0,0,0,1});
        }
        for(int j=0;j<8;++j) {
            uint16_t a=base+j*2,b=base+((j+1)%8)*2;
            idx.insert(idx.end(),{a,b,uint16_t(a+1),b,uint16_t(b+1),uint16_t(a+1)});
        }
    };
    auto card=[&](float x,float y,float z,float angle,float tilt,float w,float h,int quadrant,float kind) {
        float ca=std::cos(angle),sa=std::sin(angle),ct=std::cos(tilt),st=std::sin(tilt);
        float nx=sa*ct,ny=-ca*ct,nz=st;
        uint16_t base=uint16_t(v.size());
        for(int j=0;j<4;++j) {
            float u=float(j&1),t=float(j>>1),lx=(u-.5f)*w,lz=(t-.5f)*h;
            v.push_back({x+lx*ca-lz*sa*st,y+lx*sa+lz*ca*st,z+lz*ct,
                         nx,ny,nz,kind,(quadrant%2)*.5f+.008f+u*.484f,(quadrant/2)*.5f+.008f+(1-t)*.484f});
        }
        idx.insert(idx.end(),{base,uint16_t(base+1),uint16_t(base+2),uint16_t(base+2),uint16_t(base+1),uint16_t(base+3)});
    };
    for(int lod=0;lod<2;++lod) {
        trunk();
        int count=lod==0?48:14;
        for(int j=0;j<count;++j) {
            float a=j*2.39996323f, t=(j+.5f)/count, z=.39f+.68f*t;
            float r=.22f*std::sin(3.14159265f*t);
            card(r*std::cos(a),r*std::sin(a),z,a+.4f,(j%3-1)*.45f,
                 lod==0?.43f:.60f,lod==0?.32f:.46f,j%2,1);
        }
        count=lod==0?36:12;
        for(int j=0;j<count;++j) {
            float t=(j+.5f)/count,a=j*2.39996323f,r=.20f*(1-t);
            card(r*std::cos(a),r*std::sin(a),.30f+.79f*t,a,.25f,
                 (.59f-.37f*t)*(lod==0?1.f:1.2f),.30f,2+j%2,2);
        }
        if(lod==0 && near_count) *near_count=idx.size();
    }
}
