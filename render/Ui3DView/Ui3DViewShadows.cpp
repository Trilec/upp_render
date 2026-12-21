// Static omni shadow atlas for practical lights. Store two 16-bit face depths
// per RGBA8 texel. The packed image is read with texelFetch and compared before
// filtering; no depth or normal is inferred from the final display image.
#include "Ui3DViewRenderer.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>
#include <filesystem>

namespace Upp { namespace Ui3DInternal {
namespace {
using V=Scene3DVec3;
// Keep the packed atlas under 16,384 rows with a full studio rig and
// additional practicals. Small rigs retain more precision near the emitter.
int ShadowFaceSide(size_t emitters) {
    return emitters<=2?640:emitters<=8?384:emitters<=84?192:160;
}
constexpr double Near=.025; // Close enough to retain leaves hinged at a fixture aperture.
using Triangle=ShadowTriangle;
// Compare world positions exactly, including vertex order. No spatial tolerance
// or lossy hashes can turn a moved blocker into a cache hit.
bool Before(const Triangle& a,const Triangle& b){
    for(int i=0;i<3;++i){
        if(a.p[i].x!=b.p[i].x)return a.p[i].x<b.p[i].x;
        if(a.p[i].y!=b.p[i].y)return a.p[i].y<b.p[i].y;
        if(a.p[i].z!=b.p[i].z)return a.p[i].z<b.p[i].z;
    }
    return false;
}
int Dominant(V d){
    const double x=std::abs(d.x),y=std::abs(d.y),z=std::abs(d.z);
    return x>=y && x>=z?(d.x>=0?0:1):y>=z?(d.y>=0?2:3):(d.z>=0?4:5);
}
V Project(int face,V p){
    switch(face){
    case 0:return {-p.z,-p.y,p.x};
    case 1:return { p.z,-p.y,-p.x};
    case 2:return { p.x,p.z,p.y};
    case 3:return { p.x,-p.z,-p.y};
    case 4:return { p.x,-p.y,p.z};
    default:return {-p.x,-p.y,-p.z};
    }
}
// Depth quantization is monotone. Sparse updates can merge covered samples
// directly into the cached depth words without scanning six empty faces.
void DrawDepth(float* depth,V a,V b,V c,int side,byte* packed,double depth_range,bool inside){
    const V input[3]={a,b,c};
    V polygon[4];int count=0;
    // Triangles wholly within one cube face need no plane tests or clipping.
    if(inside && std::min({a.z,b.z,c.z})>Near){
        polygon[0]=a;polygon[1]=b;polygon[2]=c;count=3;
    }else{
        for(int plane=0;plane<5;++plane){
            bool outside=true;
            for(V p:input){
                double distance=plane==0?p.z-Near:plane==1?p.z+p.x:plane==2?p.z-p.x:plane==3?p.z+p.y:p.z-p.y;
                if(distance>=0){outside=false;break;}
            }
            if(outside)return;
        }
        for(int i=0;i<3;++i){
            const V p=input[i],prev=input[(i+2)%3];
            if((p.z>Near)!=(prev.z>Near))polygon[count++]=prev+(p-prev)*((Near-prev.z)/(p.z-prev.z));
            if(p.z>Near)polygon[count++]=p;
        }
    }
    for(int k=1;k+1<count;++k){
        V p[3]={polygon[0],polygon[k],polygon[k+1]};
        for(auto& v:p){v.z=1./v.z;v.x=(v.x*v.z+1)*(side*.5)-.5;v.y=(v.y*v.z+1)*(side*.5)-.5;}
        const double ax=p[1].x-p[0].x,ay=p[1].y-p[0].y,bx=p[2].x-p[0].x,by=p[2].y-p[0].y;
        const double det=ax*by-ay*bx;
        if(std::abs(det)<1e-9)continue;
        const int left=int(std::clamp(std::ceil(std::min({p[0].x,p[1].x,p[2].x})),0.,double(side))),
                  right=int(std::clamp(std::floor(std::max({p[0].x,p[1].x,p[2].x})),-1.,double(side-1))),
                  top=int(std::clamp(std::ceil(std::min({p[0].y,p[1].y,p[2].y})),0.,double(side))),
                  bottom=int(std::clamp(std::floor(std::max({p[0].y,p[1].y,p[2].y})),-1.,double(side-1)));
        for(int y=top;y<=bottom;++y){
            const double dy=y-p[0].y;
            for(int x=left;x<=right;++x){
                const double dx=x-p[0].x;
                const double u=(dx*by-dy*bx)/det,v=(ax*dy-ay*dx)/det;
                if(u<0 || v<0 || u+v>1)continue;
                float inv=float(p[0].z+u*(p[1].z-p[0].z)+v*(p[2].z-p[0].z));
                if(packed){
                    const auto word=uint32(std::clamp(std::lround(65534./(depth_range*inv)),0L,65534L));
                    byte* dst=packed+size_t(y)*side*12+x*2;
                    if(word<((uint32(dst[0])<<8)|dst[1])){
                        dst[0]=byte(word>>8);dst[1]=byte(word);
                    }
                }else{
                    float& nearest=depth[y*side+x];nearest=std::max(nearest,inv);
                }
            }
        }
    }
}
void RasterLight(const std::vector<Triangle>& triangles,V centre,double depth_range,byte* row,bool merge,int side){
    const int area=side*side,width=6*side/2;
    const bool sparse=merge && triangles.size()<size_t(area);
    std::vector<float> depth(sparse?0:6*area,0.f);
    for(const auto& t:triangles){
        const V a=t.p[0]-centre,b=t.p[1]-centre,c=t.p[2]-centre;
        const int face=Dominant(a),one=(face==Dominant(b) && face==Dominant(c));
        for(int i=one?face:0;i<(one?face+1:6);++i)
            DrawDepth(sparse?nullptr:depth.data()+i*area,Project(i,a),Project(i,b),Project(i,c),
                      side,sparse?row+2*i*side:nullptr,depth_range,one);
    }
    if(sparse)return;
    for(int f=0;f<6;++f)for(int y=0;y<side;++y)for(int x=0;x<side;++x){
        const float iz=depth[f*area+y*side+x];
        const auto word=iz>0?uint32(std::clamp(std::lround(65534./(depth_range*iz)),0L,65534L)):65535u;
        const size_t at=4*(size_t(y)*width+f*(side/2)+x/2)+2*(x&1);
        if(!merge || word<((uint32(row[at])<<8)|row[at+1])){row[at]=byte(word>>8);row[at+1]=byte(word);}
    }
}
std::vector<Triangle> WorldTriangles(const std::vector<const Scene3DObject*>& objects){
    size_t count=0;for(auto* obj:objects)count+=obj->mesh->GetIndices().size()/3;
    std::vector<Triangle> out;out.reserve(count);
    for(auto* obj:objects){
        std::vector<V> points;points.reserve(obj->mesh->GetVertices().size());
        for(const auto& v:obj->mesh->GetVertices())points.push_back(obj->world.TransformPoint(v.position));
        const auto& ix=obj->mesh->GetIndices();
        for(size_t j=0;j<ix.size();j+=3)out.push_back({{points[ix[j]],points[ix[j+1]],points[ix[j+2]]}});
    }
    return out;
}
void RasterBatch(const std::vector<Triangle>& tris,const std::vector<V>& centres,double range,
                 std::vector<byte>& atlas,bool merge,int side,Ui3DStaticBakeProgress* progress=nullptr){
    const size_t stride=12*side*side;
    std::atomic<size_t> next{0};
    const auto worker=[&]{
        for(;;){
            if(progress&&progress->cancel.load())return;
            const size_t i=next.fetch_add(1);
            if(i>=centres.size())return;
            RasterLight(tris,centres[i],range,atlas.data()+i*stride,merge,side);
            if(progress)++progress->emitters_done;
        }
    };
    const unsigned cores=std::max(1u,std::thread::hardware_concurrency());
    const int n=std::min<int>(int(centres.size()),std::min(12u,cores>2?cores-2:cores));
    std::vector<std::thread> workers;
    try{for(int i=1;i<n;++i)workers.emplace_back(worker);}catch(const std::system_error&){}
    worker();for(auto& thread:workers)thread.join();
}
// The file binds unclamped binary geometry and emitter inputs to the exact atlas recipe.
String BakeIdentity(const std::vector<Triangle>& triangles, const std::vector<Scene3DVec3>& emitters, double depth_range,int side) {
    Sha256Stream digest;
    constexpr char recipe[] = "Ui3DView static light depths v1";
    digest.Put(recipe, sizeof(recipe) - 1);
    digest.Put(&side,sizeof(side));
    digest.Put(&Near,sizeof(Near));
    digest.Put(&depth_range,sizeof(depth_range));
    const uint64 count=triangles.size();
    digest.Put(&count,sizeof(count));
    const auto vector=[&](V p){const double coordinates[]={p.x,p.y,p.z};digest.Put(coordinates,sizeof(coordinates));};
    for(const auto& triangle:triangles)for(auto p:triangle.p)vector(p);
    for(auto p:emitters)vector(p);
    return digest.FinishString();
}

Ui3DStaticBakeState ReadBake(const String& path, const String& identity, std::vector<byte>& atlas, String& status) {
    using State=Ui3DStaticBakeState;
    FileIn in(path);
    if(!in) {
        if(FileExists(path)){status="Cannot read bake - using live shadows";return State::Failed;}
        status="No bake saved";return State::Missing;
    }
    const String stored=in.Get(64);
    if(stored.GetCount()!=64){status="Damaged bake - using live shadows";return State::Failed;}
    if(stored!=identity){status="Out of date - using live shadows";return State::Stale;}
    if(in.GetSize()!=int64(128+atlas.size())){status="Damaged bake - using live shadows";return State::Failed;}
    const String checksum=in.Get(64);
    if(in.Get(atlas.data(),int(atlas.size()))!=int(atlas.size()) || SHA256String(atlas.data(),dword(atlas.size()))!=checksum) {
        status="Damaged bake - using live shadows";return State::Failed;
    }
    status="Loaded verified bake";return State::Current;
}

bool WriteBake(const String& path,const String& identity,const std::vector<byte>& atlas,
               const Ui3DStaticBakeProgress* progress=nullptr) {
    if(progress&&progress->cancel.load())return false;
    if(!RealizeDirectory(GetFileFolder(path)))return false;
    const String temporary=path+"."+AsString(Uuid::Create())+".tmp";
    FileOut out(temporary);
    if(!out)return false;
    out.Put(identity);out.Put(SHA256String(atlas.data(),dword(atlas.size())));
    out.Put(atlas.data(),int(atlas.size()));out.Close();
    std::error_code ec;
    if(!out.IsError() && (!progress||!progress->cancel.load()))std::filesystem::rename(std::filesystem::u8path(temporary.ToStd()),std::filesystem::u8path(path.ToStd()),ec);
    if(out.IsError() || ec || (progress&&progress->cancel.load()&&FileExists(temporary))){
        FileDelete(temporary);return false;
    }
    return true;
}

bool EligibleFixedCaster(const Scene3DObject& obj) {
    return obj.visible && obj.mesh && obj.material.environment_surface && obj.material.casts_shadow &&
           obj.material.alpha_mode==Scene3DAlphaMode::Opaque && !obj.material.practical_source &&
           obj.material.emission.Length()<=.01;
}

void AppendShadowKeyNumber(std::vector<uint64>& key,double value){
    uint64 x;std::memcpy(&x,&value,sizeof(x));key.push_back(x);
}
}

bool ViewContent::PrepareHouseShadows(GpuDevice& device,const std::shared_ptr<const Scene3DSnapshot>& scene,
                                      GpuTextureId& gpu,String& error)
{
    const auto& options=state->options;
    const bool final=options.lighting_quality==Ui3DLightingQuality::Final;
    const String path=options.use_static_shadow_bake?options.static_shadow_cache_file:String();
    const bool write=!path.IsEmpty() && options.static_shadow_bake_request &&
                     options.static_shadow_bake_request!=shadow_bake_serial;
    const bool file_changed=path!=shadow_bake_file || options.static_shadow_bake_refresh!=shadow_bake_refresh;
    if(shadow_scene!=scene || shadow_final!=final || shadow_room_only!=options.static_room_lighting || write || file_changed){
        const auto& room=scene->GetRoomBounds();const auto& lights=scene->GetPanelLights();
        std::vector<uint64> static_key,moving_key;
        std::vector<const Scene3DObject*> fixed,moving;
        if(!room.empty && !lights.empty())for(const auto& obj:scene->GetObjects()){
            if(!obj.visible || !obj.mesh || !obj.material.casts_shadow ||
               obj.material.alpha_mode!=Scene3DAlphaMode::Opaque || obj.material.practical_source ||
               obj.material.emission.Length()>.01)continue;
            const bool movable=options.static_room_lighting && obj.material.environment_surface && obj.material.contact_caster;
            const bool stationary=EligibleFixedCaster(obj) && !movable;
            if(!stationary && !movable && (obj.material.unlit ||
               (!obj.material.precise_preview_shadow && (!final || !obj.selectable))))continue;
            (stationary?fixed:moving).push_back(&obj);
            auto& key=stationary?static_key:moving_key;
            key.push_back(uint64(reinterpret_cast<uintptr_t>(obj.mesh.get())));
            for(double v:obj.world.m)AppendShadowKeyNumber(key,v);
        }
        const size_t count=std::min<size_t>(Scene3DMaxPanelLights,lights.size());
        const double range=room.empty?1.:std::max(1.,room.GetSize().Length()*2+10);
        std::vector<V> centres;
        AppendShadowKeyNumber(static_key,range);
        for(size_t i=0;i<count;++i){V p=lights[i].position;centres.push_back(p);
            AppendShadowKeyNumber(static_key,p.x);AppendShadowKeyNumber(static_key,p.y);AppendShadowKeyNumber(static_key,p.z);}
        const bool rebuild=static_key!=shadow_static_key || write || file_changed;
        const int side=ShadowFaceSide(count),w=3*side,h=int(count)*side;
        if(rebuild){
            stable_depths.clear();stable_casters.clear();stable_fragments.clear();
            shadow_static_bytes.reset();
            state->stats.static_shadow_bake_status=path.IsEmpty()?"Live shadows":"No static practicals";
            state->stats.static_shadow_bake_bytes=0;
            auto& bake_state=state->stats.static_shadow_bake_state;
            bake_state=Ui3DStaticBakeState::Unavailable;
            if(!fixed.empty()){
                auto triangles=WorldTriangles(fixed);
                auto depths=std::make_shared<std::vector<byte>>(size_t(w)*h*4);
                const String id=path.IsEmpty()?String():BakeIdentity(triangles,centres,range,side);
                if(!path.IsEmpty() && !write)
                    bake_state=ReadBake(path,id,*depths,state->stats.static_shadow_bake_status);
                if(bake_state!=Ui3DStaticBakeState::Current) {
                    RasterBatch(triangles,centres,range,*depths,false,side);
                    ++state->stats.static_shadow_builds;
                }
                if(write){
                    const bool saved=WriteBake(path,id,*depths);
                    state->stats.static_shadow_bake_status=saved?"Bake saved":"Save failed - using live shadows";
                    bake_state=saved?Ui3DStaticBakeState::Current:Ui3DStaticBakeState::Failed;
                }
                state->stats.static_shadow_bake_bytes=depths->size();
                shadow_static_bytes=std::move(depths);
            }
            shadow_static_key=std::move(static_key);
            ++shadow_static_revision;
        }
        if(rebuild || moving_key!=shadow_key){
            std::shared_ptr<const Scene3DTexture> next;
            if(shadow_static_bytes || !moving.empty()){
                std::vector<byte> atlas;
                if(shadow_static_bytes)atlas=*shadow_static_bytes;
                if(!moving.empty()){
                    if(atlas.empty())atlas.resize(size_t(w)*h*4,255);
                    // Composite final-pose triangles after loading or saving stationary depths.
                    // The live actor never enters the reusable file, nor its content hash.
                    if(options.static_room_lighting && !rebuild){
                        // Cache one stable layer for a drag sequence. Every live
                        // frame starts from that layer, never the previous pose.
                        std::vector<const Scene3DObject*> stable,changed;
                        const auto matches=[](const Scene3DObject& a,const auto& mesh,const Scene3DMatrix& world){
                            return a.mesh==mesh && std::equal(a.world.m,a.world.m+16,world.m);
                        };
                        for(auto* obj:moving){
                            auto it=stable_casters.find(obj->id);
                            if(it!=stable_casters.end() && matches(*obj,it->second.first,it->second.second))
                                stable.push_back(obj);
                            else changed.push_back(obj);
                        }
                        bool repartition=stable_depths.empty() || stable.size()!=stable_casters.size();
                        std::vector<Triangle> live;
                        if(!repartition && !stable_fragments.empty()){
                            live=WorldTriangles(changed);
                            std::sort(live.begin(),live.end(),Before);
                            repartition=!std::includes(live.begin(),live.end(),
                                stable_fragments.begin(),stable_fragments.end(),Before);
                        }
                        if(repartition){
                            stable.clear();changed.clear();stable_casters.clear();stable_fragments.clear();
                            live.clear();
                            std::map<String,const Scene3DObject*> prior;
                            if(shadow_scene)for(const auto& old:shadow_scene->GetObjects())prior[old.id]=&old;
                            for(auto* obj:moving){
                                const auto it=prior.find(obj->id);
                                if(it!=prior.end() && matches(*obj,it->second->mesh,it->second->world)){
                                    stable.push_back(obj);
                                    stable_casters[obj->id]={obj->mesh,obj->world};
                                }else changed.push_back(obj);
                            }
                            // Cable bundles and other generated geometry can change
                            // identity even when most of their triangles stay fixed.
                            // Bound temporary storage and keep small edits on the fast path.
                            size_t current_count=0,prior_count=0;
                            std::vector<const Scene3DObject*> old;
                            for(auto* obj:changed){
                                current_count+=obj->mesh->GetIndices().size()/3;
                                auto it=prior.find(obj->id);
                                if(it!=prior.end() && it->second->mesh){
                                    old.push_back(it->second);
                                    prior_count+=it->second->mesh->GetIndices().size()/3;
                                }
                            }
                            if(current_count>=4096 && current_count<=262144 && prior_count>0 && prior_count<=262144){
                                live=WorldTriangles(changed);
                                auto previous=WorldTriangles(old);
                                std::sort(live.begin(),live.end(),Before);
                                std::sort(previous.begin(),previous.end(),Before);
                                std::set_intersection(live.begin(),live.end(),previous.begin(),previous.end(),
                                    std::back_inserter(stable_fragments),Before);
                            }
                            if(!stable.empty())RasterBatch(WorldTriangles(stable),centres,range,atlas,true,side);
                            if(!stable_fragments.empty())RasterBatch(stable_fragments,centres,range,atlas,true,side);
                            stable_depths=atlas;
                        }else atlas=stable_depths;
                        if(!changed.empty()){
                            std::vector<Triangle> triangles;
                            if(stable_fragments.empty())triangles=live.empty()?WorldTriangles(changed):std::move(live);
                            else std::set_difference(live.begin(),live.end(),stable_fragments.begin(),
                                stable_fragments.end(),std::back_inserter(triangles),Before);
                            state->stats.dynamic_shadow_triangles=int(triangles.size());
                            if(!triangles.empty())RasterBatch(triangles,centres,range,atlas,true,side);
                        }
                    }else RasterBatch(WorldTriangles(moving),centres,range,atlas,true,side);
                }
                next=Scene3DTexture::Create({w,h},atlas,Scene3DTextureColorSpace::Linear,error);
                if(!next){shadow_static_key.clear();return false;}
            }
            if(!UpdateAtlas(device,shadow_map,std::move(next),error)){
                shadow_static_key.clear();return false;
            }
            shadow_key=std::move(moving_key);shadow_range=range;
        }
        shadow_bake_serial=options.static_shadow_bake_request;shadow_bake_file=path;
        shadow_bake_refresh=options.static_shadow_bake_refresh;
        shadow_scene=scene;shadow_final=final;shadow_room_only=options.static_room_lighting;
    }
    if(!EnsureTexture(device,shadow_map,gpu,error))return false;
    state->stats.static_shadow_bake_scene=scene;
    state->stats.static_shadow_bake_path=path;
    state->stats.static_shadow_bake_completed_request=shadow_bake_serial;
    return true;
}

// The static environment probe reads stationary caster depths only. Moving
// casters affect direct lighting through the composite GPU atlas.
double SampleHouseVisibility(const std::vector<byte>& depths,double range,int lamps,int light,V delta,V normal){
    if(depths.empty())return 1.;
    const int face=Dominant(delta);const V p=Project(face,delta);
    if(p.z<=Near)return 1.;
    const int side=ShadowFaceSide(lamps);
    const int x=std::clamp(int((p.x/p.z+1.)*.5*side),0,side-1),
              y=std::clamp(int((p.y/p.z+1.)*.5*side),0,side-1);
    const size_t width=3*side;
    const size_t offset=4*((size_t(light)*side+y)*width+face*(side/2)+x/2)+2*(x&1);
    if(offset+1>=depths.size())return 1.;
    const byte* px=depths.data()+offset;
    const double stored=(256*px[0]+px[1])*range/65534.;
    const double facing=std::abs(normal.Dot(delta.Normalized()));
    const double bias=.022+p.z/side*std::min(2.,(1-facing)/std::max(.2,facing));
    return p.z-bias<=stored?1.:0.;
}
} }

namespace Upp {
bool Ui3DCanBakeStaticShadows(const Scene3DSnapshot& scene,bool static_room_lighting) {
    if(scene.GetRoomBounds().empty||scene.GetPanelLights().empty())return false;
    return std::any_of(scene.GetObjects().begin(),scene.GetObjects().end(),[=](const Scene3DObject& obj){
        return Ui3DInternal::EligibleFixedCaster(obj) && !(static_room_lighting && obj.material.contact_caster);
    });
}

bool Ui3DWriteStaticShadowBake(const Scene3DSnapshot& scene,const String& path,
                               Ui3DStaticBakeProgress& progress,String& error,bool static_room_lighting) {
    using namespace Ui3DInternal;
    if(path.IsEmpty()||!Ui3DCanBakeStaticShadows(scene,static_room_lighting)){
        error="This scene has no static room lighting to bake.";return false;
    }
    std::vector<const Scene3DObject*> fixed;
    for(const auto& object:scene.GetObjects())
        if(EligibleFixedCaster(object) && !(static_room_lighting && object.material.contact_caster))
            fixed.push_back(&object);
    std::vector<V> centres;
    for(const auto& lamp:scene.GetPanelLights()){
        if(centres.size()==Scene3DMaxPanelLights)break;
        centres.push_back(lamp.position);
    }
    progress.emitters_total=int(centres.size());
    auto triangles=WorldTriangles(fixed);
    const auto range=std::max(1.,scene.GetRoomBounds().GetSize().Length()*2+10);
    const int side=ShadowFaceSide(centres.size());
    const auto identity=BakeIdentity(triangles,centres,range,side);
    std::vector<byte> atlas(size_t(6*side/2)*side*4*centres.size());
    RasterBatch(triangles,centres,range,atlas,false,side,&progress);
    if(WriteBake(path,identity,atlas,&progress))return true;
    error=progress.cancel.load()?"Light bake cancelled.":"Unable to save the light bake.";
    return false;
}
}
