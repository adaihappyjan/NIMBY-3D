#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <string>
#include "../src/scene_hlsl.h"
#include "../src/pack_hlsl.h"
int main() {
    auto dll=LoadLibraryW(L"d3dcompiler_47.dll");
    if(!dll) return 2;
    auto compile=reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll,"D3DCompile"));
    int errors=0;
    for(auto entry:{"vs_tree","vs_tree_list","ps_tree","ps_tree_shadow","ps_tree_capture_depth","vs_track","ps_track","gs_cap_tree","gs_cap_track","gs_cap_ground","gs_cap_terrain","gs_cap_around","gs_cap_water","gs_cap_far","gs_cap_building","gs_cap_road","gs_cap_car","gs_cap_glass","gs_cap_vehicle","gs_cap_tlight","gs_cap_boat"}) {
        bool gs=entry[0]=='g';bool vs=entry[0]=='v';bool list=std::string(entry)=="vs_tree_list";
        std::string src=n3d::kSceneShader;
        if(gs) src+=n3d::kPackShader;
        D3D_SHADER_MACRO defs[]={{"TREES_SM5","1"},{nullptr,nullptr}};
        ID3DBlob *code=nullptr,*error=nullptr;
        HRESULT hr=compile(src.data(),src.size(),"candidate",list?defs:nullptr,nullptr,entry,gs?"gs_5_0":vs?(list?"vs_5_0":"vs_4_0"):"ps_4_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&code,&error);
        if(FAILED(hr)) {++errors;printf("FAIL %s: %s\n",entry,error?static_cast<char*>(error->GetBufferPointer()):"no error blob");}
        else printf("PASS %s (%zu bytes)\n",entry,code->GetBufferSize());
        if(code)code->Release();if(error)error->Release();
    }
    // the rest of the shader-pack capture (the add-on's own since the candidate: the track beds, the street
    // lamps, their light, the buffers cleared), with the pack's source and the profiles the add-on uses: the
    // capture's output per vertex (CapRasterVertex) times a shader's vertices must stay within 1024 scalars
    const char *const extras[][2]={{"gs_cap_trackbed","gs_5_0"},{"gs_cap_lamp","gs_5_0"},{"vs_cap_lamp","vs_5_0"},{"vs_pack_zero","vs_5_0"},
        {"vs_pack_lamp_light","vs_5_0"},{"ps_pack_lamp_light","ps_5_0"},{"ps_pack_land","ps_5_0"}};
    for(const auto &x:extras) {
        const std::string src=std::string(n3d::kSceneShader)+n3d::kPackShader;
        ID3DBlob *code=nullptr,*error=nullptr;
        HRESULT hr=compile(src.data(),src.size(),"pack",nullptr,nullptr,x[0],x[1],0,0,&code,&error);
        if(FAILED(hr)) {++errors;printf("FAIL %s: %s\n",x[0],error?static_cast<char*>(error->GetBufferPointer()):"no error blob");}
        else printf("PASS %s (%zu bytes)\n",x[0],code->GetBufferSize());
        if(code)code->Release();if(error)error->Release();
    }
    FreeLibrary(dll);return errors?1:0;
}
