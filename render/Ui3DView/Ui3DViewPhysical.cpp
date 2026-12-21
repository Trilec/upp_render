// Assemble a single camera-relative std430 table for the visible material draws.
// Scene-owned meshes/maps stay immutable. Only this compact table changes on camera motion.
#include "Ui3DViewRenderer.h"
#include <algorithm>
#include <cstring>

namespace Upp { namespace Ui3DInternal {
namespace {
// Project posed skin and clothing into a small perspective depth tile per
// lamp. Store depths in the existing frame buffer after the draw records.
// Unlike a bounds proxy, gaps between limbs transmit the practical lights.
static void SkinDepthTiles(const Scene3DSnapshot& scene,const String& owner,
                           int lamps,std::vector<float>& data){
    constexpr int side=96, stride=12+side*side;
    Scene3DBounds bounds;
    Scene3DVec3 owner_origin;
    struct Point {float x,y,z;};
    std::vector<Point> points;
    for(const auto& o:scene.GetObjects()){
        if(o.viewport_selection_id!=owner || !o.visible || !o.mesh || !o.material.casts_shadow ||
           o.opacity<=0 || o.material.alpha_mode!=Scene3DAlphaMode::Opaque)continue;
        bounds.Add(o.bounds);
        const auto& v=o.mesh->GetVertices();
        if(points.empty())owner_origin=o.bounds.GetCenter();
        if(points.empty())points.reserve(v.size());
        for(const auto& vertex:v){
            auto p=o.world.TransformPoint(vertex.position)-owner_origin;
            points.push_back({float(p.x),float(p.y),float(p.z)});
        }
    }
    if(points.empty() || bounds.GetSize().Length()<1e-5)return;
    const auto centre=bounds.GetCenter();
    const double radius=bounds.GetSize().Length()*.5;
    const size_t begin=data.size();
    data.resize(begin+lamps*stride,1e20f);
    CoWork jobs;
    for(int i=0;i<lamps;++i)jobs & [&,i]{
        auto lamp=scene.GetPanelLights()[i].position;
        auto delta=centre-lamp;
        double distance=delta.Length();
        if(distance<=radius)return;
        auto z=delta/distance;
        auto x=z.Cross(std::abs(z.y)<.92?Scene3DVec3(0,1,0):Scene3DVec3(1,0,0)).Normalized();
        auto y=z.Cross(x);
        double scale=(side*.5-2)*std::sqrt(distance*distance-radius*radius)/radius;
        const auto offset=begin+i*stride;
        data[4*(15+i*4)+15]=float(offset/4);
        auto* basis=data.data()+offset;
        auto* tile=basis+12;
        int row=0;
        for(auto axis:{x*scale,y*scale,z}){
            basis[row++]=float(axis.x);basis[row++]=float(axis.y);basis[row++]=float(axis.z);++row;
        }
        basis[3]=float(1.6/scale);
        basis[11]=float(distance-radius);
        const auto rel=lamp-owner_origin;
        float lx=float(rel.x),ly=float(rel.y),lz=float(rel.z);
        // Keep the perspective divide vectorizable. Resolve collisions in
        // source order so that neighbouring vertices retain the nearest depth.
        constexpr int batch=128;
        float depth[batch];
        int u[batch],v[batch];
        for(size_t first=0;first<points.size();first+=batch){
            const int n=int(std::min<size_t>(batch,points.size()-first));
            for(int j=0;j<n;++j){
                const auto& p=points[first+j];
                float a=p.x-lx,b=p.y-ly,c=p.z-lz;
                depth[j]=a*basis[8]+b*basis[9]+c*basis[10];
                float factor=1.f/std::max(1e-8f,depth[j]);
                u[j]=int(side*.5f+factor*(a*basis[0]+b*basis[1]+c*basis[2]));
                v[j]=int(side*.5f+factor*(a*basis[4]+b*basis[5]+c*basis[6]));
            }
            for(int j=0;j<n;++j){
                if(u[j]<1||v[j]<1||u[j]>=side-1||v[j]>=side-1||depth[j]<=0)continue;
                auto& value=tile[v[j]*side+u[j]];
                value=std::min(value,depth[j]);
            }
        }
    };
    jobs.Finish();
}

// Connected islands in a 4 cm floor grid separate planted feet, wheels and table legs.
// Only vertices within 7 cm of each object's lowest point enter. Triangle edges
// connect sparse, low-poly soles without joining feet across the actor's pelvis.
std::vector<Scene3DBounds> ContactIslands(const Scene3DSnapshot& scene,const Scene3DBounds& room){
    using Cell=std::pair<int,int>;
    std::map<Cell,Scene3DBounds> cells;
    if(room.empty)return {};
    auto mark=[&](Scene3DVec3 p){
        if(p.x<room.min.x-.1 || p.x>room.max.x+.1 || p.z<room.min.z-.1 || p.z>room.max.z+.1)return;
        Cell cell{int(std::floor((p.x-room.min.x)*25)),int(std::floor((p.z-room.min.z)*25))};
        cells[cell].Add(p);
    };
    for(const auto& obj:scene.GetObjects()){
        if(!obj.visible || !obj.mesh || !obj.material.casts_shadow || obj.opacity<=0 || !obj.selectable || obj.bounds.empty ||
           obj.material.environment_surface)continue;
        const auto size=obj.bounds.GetSize();
        const double low=obj.bounds.min.y;
        if(size.x>5 || size.z>5 || size.y<.035 || low<room.min.y-.12 || low>room.min.y+.30)continue;
        const auto& mesh=*obj.mesh;
        std::vector<Scene3DVec3> points;points.reserve(mesh.GetVertices().size());
        for(const auto& v:mesh.GetVertices()){
            auto p=obj.world.TransformPoint(v.position);
            if(p.y<=low+.07)mark(p);
            points.push_back(p);
        }
        const auto& indices=mesh.GetIndices();
        for(size_t i=0;i<indices.size();i+=3)for(int e=0;e<3;++e){
            const auto a=points[indices[i+e]],b=points[indices[i+(e+1)%3]];
            if(a.y>low+.07 || b.y>low+.07)continue;
            const double length=std::max(std::abs(a.x-b.x),std::abs(a.z-b.z));
            // Short edges already share an eight-connected cell neighbourhood.
            if(length<=.04)continue;
            const int steps=int(std::ceil(length/.035));
            for(int j=1;j<steps;++j)mark(a+(b-a)*(double(j)/steps));
        }
    }
    std::vector<Scene3DBounds> result;
    while(!cells.empty()){
        std::vector<Cell> pending{cells.begin()->first};
        Scene3DBounds island=cells.begin()->second;
        cells.erase(cells.begin());
        while(!pending.empty()){
            auto c=pending.back();pending.pop_back();
            for(int dx=-1;dx<=1;++dx)for(int dz=-1;dz<=1;++dz){
                auto it=cells.find({c.first+dx,c.second+dz});
                if(it==cells.end())continue;
                pending.push_back(it->first);island.Add(it->second);cells.erase(it);
            }
        }
        const auto sz=island.GetSize();
        if(sz.x>.018 || sz.z>.018)result.push_back(island);
    }
    std::stable_sort(result.begin(),result.end(),[](const auto& a,const auto& b){
        const auto sa=a.GetSize(),sb=b.GetSize();
        return sa.x*sa.z>sb.x*sb.z;
    });
    if(result.size()>48)result.resize(48);
    return result;
}
}

// Submit is queue-complete on the native Vulkan backend. Its measured duration
// includes baseline rasterization; the extra shadow target is compared to the
// measured coarse tier, never presented as a wall-clock guarantee.
void ViewContent::ChooseShadowTier(Size size,int active_lamps,bool room){
    auto& stats=state->stats;
    const bool final=state->options.lighting_quality==Ui3DLightingQuality::Final;
    const double request=state->options.shadow_budget_ms;
    const double budget=std::isfinite(request)?std::clamp(request,0.,100.):4.;
    // Leave room for window presentation and inspector work in the Stage
    // viewport. The measured render budget includes draw recording and submit.
    shadow_frame_limit_ms=room?1000./30.-6.:0.;
    if(size!=shadow_budget_size || active_lamps!=shadow_budget_lamps){
        shadow_budget_lamps=active_lamps;
        std::fill(std::begin(shadow_cost_ms),std::end(shadow_cost_ms),0.);
        shadow_budget_frame=0;interactive_shadow_tier=0;shadow_budget_size=size;
    }
    stats.physical_shadow_tier=final?3:budget==0.?0:interactive_shadow_tier;
    stats.physical_shadow_samples=final?24:stats.physical_shadow_tier==2?8:stats.physical_shadow_tier==1?4:0;
    stats.physical_shadow_budget_ms=final?0.:budget;
}
void ViewContent::MeasureShadowTier(double submit_ms,double render_ms){
    auto& stats=state->stats;stats.physical_scene_submit_ms=submit_ms;
    const int tier=stats.physical_shadow_tier;
    const bool bounded=shadow_frame_limit_ms>0.;
    const double ms=bounded?render_ms:submit_ms;
    if(tier==3 || !std::isfinite(ms) || ms<=0.)return;
    double& estimate=shadow_cost_ms[tier];
    ++shadow_budget_frame;
    // Vulkan's first submit can include lazy pipeline work. Calibrate with two
    // warmed coarse frames. A descheduled frame must never raise the budget.
    if(shadow_budget_frame==1)return;
    if(tier==0 && estimate>0.)estimate=std::min(ms,estimate*1.01);
    else estimate=estimate>0.?estimate*.65+ms*.35:ms;
    if(shadow_budget_frame<3)return;
    const double budget=stats.physical_shadow_budget_ms;
    const double relative_limit=shadow_cost_ms[0]+budget;
    const double limit=bounded?std::min(relative_limit,shadow_frame_limit_ms):relative_limit;
    // Tier 2 adds sixteen filtered shadow taps and four blocker taps in
    // place of four. Avoid a speculative full-frame probe when even a
    // modest increase in GPU work would miss the presentation deadline.
    // Re-evaluate on every frame, including after a camera or load change.
    const bool room_for_filter=!bounded || tier!=1 ||
        ms+.5*submit_ms<shadow_frame_limit_ms;
    if(budget<=0.)interactive_shadow_tier=0;
    else if(tier>0 && ((bounded && ms>shadow_frame_limit_ms) || (ms>limit+.5 && estimate>limit)))
        interactive_shadow_tier=tier-1;
    else if(tier<2 && room_for_filter && (!bounded || (shadow_budget_frame%12==0 && ms<limit-2.)) &&
            (tier==0||estimate<limit-.5) &&
            (!shadow_cost_ms[tier+1] || shadow_cost_ms[tier+1]<limit-.5 || shadow_budget_frame%90==0))
        interactive_shadow_tier=tier+1;
}
namespace {
constexpr int lights=Scene3DMaxPanelLights, shadows=48;
constexpr int light0=15, caster0=light0+lights*4, proxy0=caster0+shadows*2, proxies=64;
constexpr int group0=proxy0+proxies*2, group_width=8;
constexpr int probe0=group0+2*(proxies/group_width), cluster0=probe0+1+Scene3DMaxHdrProbes*10;
constexpr int instance0=cluster0+8*4*8;
static_assert(lights==96,"Update the three-word light mask with the shader");

// Conservative half-space test against each cell. Infinite two-sided lamps
// cannot be culled by distance without introducing an energy cutoff.
static void LightClusters(const Scene3DSnapshot& scene,const Scene3DBounds& room,
                          std::vector<float>& data){
    const auto& lamps=scene.GetPanelLights();
    if(room.empty || lamps.size()<16)return;
    const auto span=room.GetSize();
    if(std::min({span.x,span.y,span.z})<=0)return;
    const Scene3DVec3 half(span.x/16,span.y/8,span.z/16);
    uint32 masks[256][4]{};
    int rejected=0;
    for(int k=0;k<int(lamps.size()) && k<lights;++k){
        const auto& lamp=lamps[k];
        const auto d=lamp.direction.Normalized();
        const double radius=std::abs(d.x)*half.x+std::abs(d.y)*half.y+std::abs(d.z)*half.z;
        const double eps=1.e-5*(1+span.Length()+(lamp.position-room.min).Length());
        for(int i=0;i<256;++i){
            if(!lamp.power || !lamp.spill){
                const auto centre=room.min+Scene3DVec3((2*(i%8)+1)*half.x,(2*(i/8%4)+1)*half.y,(2*(i/32)+1)*half.z);
                const double plane=(centre-lamp.position).Dot(d);
                if((!lamp.spill && plane < -radius-eps) || (!lamp.power && plane > radius+eps)){
                    ++rejected;continue;
                }
            }
            masks[i][k/32]|=uint32(1)<<(k%32);
        }
    }
    if(rejected){
        data[4*probe0+3]=1;
        std::memcpy(data.data()+4*cluster0,masks,sizeof(masks));
    }
}
}

void ViewContent::SkinProjection::Start(const Scene3DSnapshot& scene,bool refresh_contacts){
    // Floor connectivity depends only on the snapshot. The fallback room
    // computed during upload remains synchronous for unbounded scenes.
    if(refresh_contacts && !scene.GetRoomBounds().empty)
        work & [this,&scene]{contacts=ContactIslands(scene,scene.GetRoomBounds());};
    const int count=int(std::min<size_t>(scene.GetPanelLights().size(),lights));
    if(!count)return;
    for(const auto& o:scene.GetObjects()){
        if(!o.visible || !o.material.casts_shadow || o.material.shading!=Scene3DShading::Skin ||
           o.material.precise_preview_shadow || o.viewport_selection_id.IsEmpty())continue;
        owner=o.viewport_selection_id;
        work & [this,&scene,count]{
            // Each scene object can contribute at most one physical draw.
            data.resize(4*(instance0+scene.GetObjects().size()*6),0);
            SkinDepthTiles(scene,owner,count,data);
        };
        break;
    }
}
bool ViewContent::UploadPhysicalFrame(SkinProjection& projection,GpuDevice& device,const Scene3DSnapshot& scene,const Scene3DVec3& eye,
        const std::vector<std::pair<const Scene3DObject*,const MeshGpu*>>& draws,String& error)
{
    projection.work.Finish();
    auto& data=projection.data;
    if(data.empty())data.resize(4*(instance0+draws.size()*6),0);
    if(draws.size()>scene.GetObjects().size()){error="Invalid physical draw count";return false;}
    auto vec=[&](size_t slot,const Scene3DVec3& value,float w=0.f) {
        auto* dst=data.data()+slot*4;
        dst[0]=float(value.x);dst[1]=float(value.y);dst[2]=float(value.z);dst[3]=w;
    };
    Scene3DBounds room=scene.GetRoomBounds();
    if(room.empty && !scene.GetPanelLights().empty()) {
        for(const auto& obj:scene.GetObjects())if(obj.visible && obj.material.pbr && obj.mesh)room.Add(obj.bounds);
    }
    if(!room.empty){
        vec(1,room.min-eye);
        vec(2,room.max-eye,float(shadow_range));
        data[2]=probe_map?(probe_grid_enabled?3.f:2.f):1.f;
    }
    vec(3,{double(clearance_dims[0]),double(clearance_dims[1]),double(clearance_dims[2])},clearance_step);
    if(scene.GetWorldFill() || scene.GetEnvironment() || !scene.GetHdrProbes().empty()) {
        auto incident=scene.GetWorldFill().value_or(Scene3DVec3{});
        if(const auto& env=scene.GetEnvironment()) {
            if(env->diffuse_sh) {
                vec(5,{std::cos(env->yaw),std::sin(env->yaw),env->exposure},env->panorama?1.f:0.f);
                for(size_t i=0;i<env->diffuse_sh->size();++i)
                    vec(6+i,(*env->diffuse_sh)[i]);
            }
            else
                incident=incident+env->diffuse_irradiance*env->exposure;
        }
        vec(4,incident,1.f);
    }
    data[4*probe0]=float(scene.GetHdrProbes().size());
    data[4*probe0+1]=float(int(state->options.lighting_debug));
    data[4*probe0+2]=accumulating?float(history_phase):0.f;
    size_t probe_slot=probe0+1;
    for(const auto& probe:scene.GetHdrProbes()) {
        vec(probe_slot++,probe.centre-eye,float(1./probe.radius));
        for(const auto& band:probe.diffuse_sh) vec(probe_slot++,band);
    }
    int light_count=0;
    for(const auto& light:scene.GetPanelLights()) {
        if(light_count==lights)break;
        const int slot=light0+4*light_count++;
        vec(slot,light.position-eye,light.power);vec(slot+1,light.direction.Normalized(),light.spill);
        vec(slot+2,light.color);
        vec(slot+3,{light.source_radius,light.warm_core,light.beam_focus},data[(slot+3)*4+3]);
    }
    data[0]=float(light_count);
    LightClusters(scene,room,data);
    data[3]=float(int(state->options.physical_contact_shadows) + 2*int(state->options.physical_room_reflections) +
                  4*int(state->options.physical_ground_bounce) + 8*int(bool(shadow_map) && state->options.physical_cast_shadows) +
                  16*int(bool(clearance_map) && state->options.physical_equipment_contact) + 32*state->stats.physical_shadow_tier +
                  128*int(state->options.room_bounce==Ui3DRoomBounceMode::SingleProbe));
    if(contact_scene.lock()!=cached_scene){
        contact_islands=projection.contacts?std::move(*projection.contacts):ContactIslands(scene,room);
        contact_scene=cached_scene;
    }
    for(size_t i=0;i<contact_islands.size();++i){
        const auto& island=contact_islands[i];
        const auto size=island.GetSize(),centre=island.GetCenter();const int slot=caster0+int(i)*2;
        vec(slot,Scene3DVec3(centre.x,island.min.y,centre.z)-eye);
        vec(slot+1,{std::max(.035,size.x*.64+.018),std::max(.035,size.z*.64+.018),0});
    }
    data[1]=float(contact_islands.size());
    state->stats.physical_contact_islands_last_frame=int(contact_islands.size());
    // Interactive moving props use inexpensive analytic occluders. Their changing
    // transforms do not invalidate the expensive static room cubemap. Final uses triangles.
    // A selectable skin is split into material draws. A bounds proxy has
    // no interior geometry and cannot model occlusion within its own actor.
    std::map<String,int> shadow_groups;
    struct Proxy { Scene3DBounds bounds; int owner; };
    Proxy proxy[proxies];
    int proxy_count=0;
    const auto& depth_owner=projection.owner;
    if(!depth_owner.IsEmpty())shadow_groups.emplace(depth_owner,-1);
    if(state->stats.physical_shadow_tier<3 && state->options.physical_cast_shadows)
        for(const auto& object:scene.GetObjects()){
            if(proxy_count==proxies)break;
            if(!object.visible || !object.selectable || !object.mesh || object.bounds.empty ||
               object.material.environment_surface || object.material.precise_preview_shadow ||
               object.material.unlit || !object.material.casts_shadow ||
               object.material.alpha_mode!=Scene3DAlphaMode::Opaque)continue;
            if(!depth_owner.IsEmpty() && object.viewport_selection_id==depth_owner)continue;
            const auto size=object.bounds.GetSize();
            if(std::min({size.x,size.y,size.z})<.015)continue;
            ++proxy_count;
            const auto& owner=object.viewport_selection_id;
            const int group=owner.IsEmpty()?0:shadow_groups.emplace(owner,proxy_count).first->second;
            proxy[proxy_count-1]={object.bounds,group};
        }
    // Reorder only the coarse shadow tests. The minimum visibility is
    // independent of order and each proxy keeps its original owner ID.
    const auto pack=[&](auto&& self,int lo,int hi)->void {
        Scene3DBounds box;
        for(int i=lo;i<hi;i++)box.Add(proxy[i].bounds);
        if(hi-lo>group_width){
            const auto extent=box.GetSize();
            const int split=lo+group_width*((hi-lo+group_width-1)/group_width/2);
            const auto axis=[&](const Proxy& e){
                const auto c=e.bounds.GetCenter();
                return extent.x>=extent.y && extent.x>=extent.z ? c.x : extent.y>=extent.z ? c.y : c.z;
            };
            std::nth_element(proxy+lo,proxy+split,proxy+hi,
                             [&](const Proxy& a,const Proxy& b){return axis(a)<axis(b);});
            self(self,lo,split);
            self(self,split,hi);
            return;
        }
        const int slot=group0+2*(lo/group_width);
        vec(slot,box.GetCenter()-eye);
        vec(slot+1,box.GetSize()*.5);
        for(int i=lo;i<hi;i++){
            const auto size=proxy[i].bounds.GetSize();
            vec(proxy0+2*i,proxy[i].bounds.GetCenter()-eye,float(proxy[i].owner));
            vec(proxy0+2*i+1,{2./size.x,2./size.y,2./size.z});
        }
    };
    if(proxy_count)pack(pack,0,proxy_count);
    data[4*light0+11]=float(proxy_count); // Unused w component of the first light's tint.
    size_t slot=instance0;
    for(const auto& draw:draws) {
        const auto& object=*draw.first;
        auto world=object.world;
        const auto origin=world.TransformPoint(draw.second->local_origin)-eye;
        world.m[12]=origin.x;world.m[13]=origin.y;world.m[14]=origin.z;
        for(int i=0;i<16;++i)data[slot*4+i]=float(world.m[i]);
        // The affine bottom row is unused by the position.xyz transform.
        const auto group=shadow_groups.find(object.viewport_selection_id);
        data[slot*4+3]=group==shadow_groups.end()?0.f:float(group->second);
        const auto& m=object.material;
        vec(slot+4,{m.metallic,m.roughness,m.normal_texture?m.normal_scale:0.f},m.occlusion_strength);
        const bool floor=!room.empty && m.environment_surface &&
                        object.bounds.min.y>=room.min.y-.06 && object.bounds.max.y<=room.min.y+.06;
        // Match the character models in Ui3DPhysical.frag. Only room surfaces receive contact charts.
        vec(slot+5,m.emission,floor?1.f:m.environment_surface?(m.contact_caster?3.f:2.f):
            m.shading==Scene3DShading::Hair?(m.alpha_mode==Scene3DAlphaMode::Blend?23.f:11.f):m.shading==Scene3DShading::Skin?12.f:m.shading==Scene3DShading::Eye?13.f:0.f);
        slot+=6;
    }
    const int64 bytes=int64(data.size()*sizeof(float));
    auto& metrics=state->stats;
    const bool enabled=bool(clearance_map) && state->options.physical_cast_shadows &&
                       state->options.physical_equipment_direct && !ray_objects.empty();
    // The coarse interactive shader casts no rays. Retain existing caches when
    // the frame budget oscillates without building or uploading unused data.
    const bool requested=enabled && (metrics.physical_shadow_tier>0 ||
                                      state->options.lighting_debug==Ui3DLightingDebug::HitDistance);
    // A single descriptor covers the table at offset zero, including any software BVH.
    if(bytes>16*1024*1024){error="Physical scene table exceeds the 16 MiB frame budget.";return false;}
    auto reserve=[&](int64 capacity){
        if(capacity<=physical_capacity)return true;
        GpuBufferDesc desc;
        desc.size=capacity;desc.usage=GpuBufferUsage_Storage;desc.memory=GpuBufferMemory::HostVisible;
        desc.label="Ui3DView physical scene table";
        GpuBufferId replacement;
        if(!Result(device,device.CreateBuffer(desc,replacement),"allocate physical scene table",error))return false;
        if(physical_table.IsValid())device.DestroyBuffer(physical_table);
        physical_table=replacement;physical_capacity=capacity;last_physical_frame.clear();uploaded_equipment_offset=-1;
        ray_revision=0;
        return true;
    };
    ray_active=false;
    metrics.ray_status=requested?"Software selected":enabled?"Coarse tier":"Disabled or no eligible geometry";
    if(!enabled || state->options.ray_mode==Ui3DRayMode::Software)failed_ray_revision=0;
    if(requested && state->options.ray_mode!=Ui3DRayMode::Software){
        if(!device.SupportsRayQueries())metrics.ray_status="Software: ray queries unavailable";
        else if(failed_ray_revision==equipment_revision)metrics.ray_status=ray_failure;
        else {
            // Retain capacity across visibility changes to keep cached mesh BLAS.
            if(!reserve(std::min<int64>(16*1024*1024,16*(instance0+scene.GetObjects().size()*6))))return false;
            if(ray_revision!=equipment_revision){
                std::vector<GpuRayInstance> instances;
                for(const auto* obj:ray_objects){
                    auto& inst=instances.emplace_back();
                    const auto& mesh=*obj->mesh;
                    inst.geometry=obj->mesh;
                    inst.vertices=int(mesh.GetVertices().size());
                    inst.triangles=int(mesh.GetIndices().size()/3);
                    inst.indices=mesh.GetIndices().data();
                    inst.copy_positions=[ptr=obj->mesh.get()](float* dst){
                        for(const auto& v:ptr->GetVertices()){
                            *dst++=float(v.position.x);*dst++=float(v.position.y);*dst++=float(v.position.z);
                        }
                    };
                    const double origin[]={room.min.x,room.min.y,room.min.z};
                    for(int r=0;r<3;r++)for(int c=0;c<4;c++)
                        inst.transform[4*r+c]=float(obj->world.m[4*c+r]-(c==3?origin[r]:0.));
                }
                GpuRayStats result;
                if(device.PrepareRayScene(physical_table,instances.data(),int(instances.size()),result)){
                    ray_revision=equipment_revision;
                    metrics.ray_resident_bytes=result.resident_bytes;
                    metrics.ray_instances=result.instances;
                    metrics.blas_builds=result.builds;metrics.blas_reused=result.reused;
                    metrics.ray_build_ms=result.build_ms;metrics.ray_upload_bytes=result.upload_bytes;
                    metrics.tlas_updated=result.updated;
                }else {
                    failed_ray_revision=equipment_revision;
                    metrics.ray_status=ray_failure="Software: "+result.reason;
                }
            }
            ray_active=ray_revision==equipment_revision;
            if(ray_active)metrics.ray_status="Hardware inline ray query";
        }
    }
    metrics.hardware_rays=ray_active;
    if(!ray_active && (requested || !enabled) && ray_revision && physical_table.IsValid()){
        GpuRayStats released;
        if(device.PrepareRayScene(physical_table,nullptr,0,released)){
            ray_revision=0;
            metrics.ray_resident_bytes=metrics.ray_instances=0;
        }
    }
    if(requested && !ray_active && software_revision!=equipment_revision){
        BuildEquipmentTriangles(ray_objects,room.min);
        software_revision=equipment_revision;
    }
    metrics.software_tree_bytes=requested && !ray_active?int64(equipment_tree.size()*sizeof(float)):0;
    bool use_tree=metrics.software_tree_bytes>0 && metrics.software_tree_bytes<=48*1024*1024;
    if(requested && !ray_active && !use_tree)metrics.ray_status="Raster fallback: empty or oversized equipment tree";
    if(use_tree && !reserve(bytes+metrics.software_tree_bytes)){
        use_tree=false;
        metrics.ray_status="Raster fallback: tree allocation failed";
        error.Clear();
    }
    if(!reserve(bytes))return false;
    data[7]=ray_active?1.f:use_tree?float(bytes/16):0.f;
    const int64 tree_bytes=use_tree?metrics.software_tree_bytes:0;
    // Write compact immutable world geometry once per revision, even while orbiting.
    if(use_tree && (uploaded_equipment_revision!=equipment_revision || uploaded_equipment_offset!=bytes)){
        if(!Result(device,device.WriteBuffer(physical_table,bytes,equipment_tree.data(),tree_bytes),
                   "upload equipment triangle acceleration",error))return false;
        uploaded_equipment_revision=equipment_revision;uploaded_equipment_offset=bytes;
    }
    // A coarse frame can overwrite the previous tree only if its table grew.
    if(!use_tree && bytes>uploaded_equipment_offset)uploaded_equipment_offset=-1;
    if(data==last_physical_frame)return true;
    if(!Result(device,device.WriteBuffer(physical_table,0,data.data(),bytes),"upload physical scene table",error))return false;
    last_physical_frame=std::move(data);
    return true;
}
} }
