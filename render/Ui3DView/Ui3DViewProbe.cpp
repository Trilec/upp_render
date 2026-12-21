// Cache camera-independent lighting from static room surfaces. The central
// cubemap supplies reflections and optional box-projected bounce. A compact
// two-height irradiance grid can supply diffuse bounce from multiple positions.
#include "Ui3DViewRenderer.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace Upp { namespace Ui3DInternal {
namespace {
using V=Scene3DVec3;
constexpr int Side=64,Bands=4;
constexpr int GridY=2,GridCaptureSide=16;
constexpr double Pi=3.141592653589793;
struct Face {V axis,right,down;};
const Face face[6]={
    {{1,0,0},{0,0,-1},{0,-1,0}},{{-1,0,0},{0,0,1},{0,-1,0}},
    {{0,1,0},{1,0,0},{0,0,1}},{{0,-1,0},{1,0,0},{0,0,-1}},
    {{0,0,1},{1,0,0},{0,-1,0}},{{0,0,-1},{-1,0,0},{0,-1,0}}
};
// The six face pyramids are convex. A triangle whose vertices share a face
// cannot cross another face's texel centres. Keep seam triangles conservative.
int ProbeFace(V p)
{
    const double x=std::abs(p.x),y=std::abs(p.y),z=std::abs(p.z);
    return x>=y && x>=z ? (p.x>=0?0:1) : y>=z ? (p.y>=0?2:3) : (p.z>=0?4:5);
}
struct Pixel { double depth=0; V point,normal,albedo,emission; };
struct Clip {V p,bary;};
V Product(V a,V b){return {a.x*b.x,a.y*b.y,a.z*b.z};}
V Sample(const std::shared_ptr<const Scene3DTexture>& tex,double u,double v,bool repeat)
{
    if(!tex)return {1,1,1};
    const auto size=tex->GetSize();
    auto address=[&](double a,int n){return std::clamp(int(n*(repeat?a-std::floor(a):std::clamp(a,0.,1.))),0,n-1);};
    const auto* p=tex->GetPixels().data()+4*(size_t(address(1-v,size.cy))*size.cx+address(u,size.cx));
    return {Linear(p[0]),Linear(p[1]),Linear(p[2])};
}
double Area(double ax,double ay,double bx,double by,double cx,double cy){
    return (bx-ax)*(cy-ay)-(by-ay)*(cx-ax);
}
void RasterFace(const Face& f,const V* pos,const Scene3DVertex* const* vertex,const Scene3DObject& obj,
                int side,Pixel* pixels)
{
    Clip v[4];int count=0;
    for(int j=0;j<3;++j){
        const int k=(j+2)%3;
        const double z=pos[j].Dot(f.axis), prev=pos[k].Dot(f.axis);
        const V initial[3]={{1,0,0},{0,1,0},{0,0,1}};
        if((z>.015)!=(prev>.015)){
            const double t=(.015-prev)/(z-prev);
            v[count++]={pos[k]+(pos[j]-pos[k])*t,initial[k]+(initial[j]-initial[k])*t};
        }
        if(z>.015)v[count++]={pos[j],initial[j]};
    }
    for(int k=1;k+1<count;++k){
        const Clip t[3]={v[0],v[k],v[k+1]};
        double x[3],y[3],inv[3];
        for(int i=0;i<3;++i){
            inv[i]=1./t[i].p.Dot(f.axis);
            x[i]=(1+t[i].p.Dot(f.right)*inv[i])*(side*.5)-.5;
            y[i]=(1+t[i].p.Dot(f.down)*inv[i])*(side*.5)-.5;
        }
        const double a=Area(x[0],y[0],x[1],y[1],x[2],y[2]);
        if(std::abs(a)<1e-12)continue;
        // Projection can extend far outside this cube face before clipping.
        const int xmin=int(std::clamp(std::ceil(std::min({x[0],x[1],x[2]})),0.,double(side))),
                  xmax=int(std::clamp(std::floor(std::max({x[0],x[1],x[2]})),-1.,double(side-1))),
                  ymin=int(std::clamp(std::ceil(std::min({y[0],y[1],y[2]})),0.,double(side))),
                  ymax=int(std::clamp(std::floor(std::max({y[0],y[1],y[2]})),-1.,double(side-1)));
        for(int py=ymin;py<=ymax;++py)for(int px=xmin;px<=xmax;++px){
            const double a0=Area(x[1],y[1],x[2],y[2],px,py)/a,a1=Area(x[2],y[2],x[0],y[0],px,py)/a,a2=1-a0-a1;
            if(std::min({a0,a1,a2}) < -1e-9)continue;
            const double iz=a0*inv[0]+a1*inv[1]+a2*inv[2];
            auto& dst=pixels[py*side+px];
            if(iz<=dst.depth)continue;
            const V b=(t[0].bary*(a0*inv[0])+t[1].bary*(a1*inv[1])+t[2].bary*(a2*inv[2]))/iz;
            const auto& p=*vertex[0];const auto& q=*vertex[1];const auto& r=*vertex[2];
            const double u=p.u*b.x+q.u*b.y+r.u*b.z, vv=p.v*b.x+q.v*b.y+r.v*b.z;
            const V tint{(p.r*b.x+q.r*b.y+r.r*b.z)*obj.r,(p.g*b.x+q.g*b.y+r.g*b.z)*obj.g,
                         (p.b*b.x+q.b*b.y+r.b*b.z)*obj.b};
            dst.depth=iz;dst.point=pos[0]*b.x+pos[1]*b.y+pos[2]*b.z;
            // Rotation/scale comes from the already validated inverse-transpose.
            const V no=p.normal*b.x+q.normal*b.y+r.normal*b.z;
            const auto* m=obj.inverse_world.m;
            dst.normal=V{m[0]*no.x+m[1]*no.y+m[2]*no.z,m[4]*no.x+m[5]*no.y+m[6]*no.z,
                         m[8]*no.x+m[9]*no.y+m[10]*no.z}.Normalized();
            dst.albedo=Product(tint,Sample(obj.material.color_texture,u,vv,obj.material.repeat_uv));
            dst.emission=Product(obj.material.emission,Sample(obj.material.emission_texture,u,vv,obj.material.repeat_uv));
        }
    }
}
V Lookup(const std::vector<V>& cube,V d){
    const int i=ProbeFace(d);
    const auto& f=face[i];const double w=d.Dot(f.axis);
    const int x=std::clamp(int((1+d.Dot(f.right)/w)*(Side*.5)),0,Side-1),
              y=std::clamp(int((1+d.Dot(f.down)/w)*(Side*.5)),0,Side-1);
    return cube[(i*Side+y)*Side+x];
}
void Number(std::vector<uint64>& key,double v){
    uint64 bits;std::memcpy(&bits,&v,sizeof(bits));key.push_back(bits);
}
void AppendVec(std::vector<uint64>& key,V v){Number(key,v.x);Number(key,v.y);Number(key,v.z);}
}

// Build only CPU data. The snapshot and its static depths live until the
// worker exits, including when an editor supersedes or closes the viewport.
ViewContent::ProbeEntry ViewContent::BakeRoomProbe(const Scene3DSnapshot& scene,int grid,bool shadows,bool room_only,
    const std::vector<byte>* depths,double range,ProbeProgress* progress)
{
    const auto& bounds=scene.GetRoomBounds();
    const auto& fill=scene.GetWorldFill();
    const auto cancelled=[&] { return progress && progress->cancel.load(); };
    std::vector<const Scene3DObject*> surfaces;
    for(const auto& object:scene.GetObjects())
        if(object.visible && object.mesh && object.material.environment_surface && !(room_only && object.material.contact_caster))
            surfaces.push_back(&object);
    // The low-resolution grid only stores diffuse integrals. Glossy
    // reflections still use the full-resolution central cube.
    auto capture=[&](V centre,int side,bool include_apertures) -> std::vector<V> {
        std::vector<Pixel> pixels(6*side*side);
        std::vector<V> transformed;
        std::vector<byte> faces;
        for(const auto* obj:surfaces){
            if(cancelled())return {};
            const auto& vertices=obj->mesh->GetVertices();
            const auto& indices=obj->mesh->GetIndices();
            transformed.clear();
            faces.clear();
            transformed.reserve(vertices.size());
            faces.reserve(vertices.size());
            for(const auto& v:vertices) {
                transformed.push_back(obj->world.TransformPoint(v.position)-centre);
                faces.push_back(byte(ProbeFace(transformed.back())));
            }
            for(size_t k=0;k<indices.size();k+=3){
                if((k%12288)==0 && cancelled())return {};
                V p[3];
                const Scene3DVertex* v[3];
                for(int j=0;j<3;++j){
                    p[j]=transformed[indices[k+j]];
                    v[j]=&vertices[indices[k+j]];
                }
                const int f=faces[indices[k]];
                const bool single=f==faces[indices[k+1]] && f==faces[indices[k+2]];
                for(int i=single?f:0;i<(single?f+1:6);++i)
                    RasterFace(face[i],p,v,*obj,side,pixels.data()+i*side*side);
            }
        }
        std::vector<V> cube(pixels.size());
        for(size_t i=0;i<pixels.size();++i){
            if((i&127)==0 && cancelled())return {};
            const auto& px=pixels[i];
            if(px.depth==0){
                cube[i]=fill?*fill*(1./Pi):V{.04,.04,.04};
                continue;
            }
            V incident=fill?*fill:V{.3,.3,.3};
            int index=0;
            for(const auto& light:scene.GetPanelLights()){
                const int light_index=index++;
                const V delta=light.position-centre-px.point;
                const double r2=delta.Dot(delta);
                if(r2<=1.e-12)continue;
                const V ray=delta/std::sqrt(r2);
                const double ang=light.direction.Dot(-ray);
                const double flux=ang>=0?light.power:light.spill;
                const double ndotl=px.normal.Dot(ray);
                if(flux<=0. || ndotl<=0.)continue;
                const double core=light.warm_core*std::pow(std::max(0.,ang),8.);
                const double focus=light.beam_focus>0.&&ang>0.?
                    (.5*light.beam_focus+1.)*std::pow(ang,light.beam_focus):1.;
                const auto tint=Product(light.color,{1.+.12*core,1.+.02*core,1.-.23*core});
                const double visibility=shadows && depths ?
                    SampleHouseVisibility(*depths,range,int(scene.GetPanelLights().size()),light_index,-delta,px.normal) : 1.;
                incident=incident+tint*(visibility*flux*
                    (1.+.45*core)*focus*std::abs(ang)*ndotl/(Pi*std::max(.64,r2)));
            }
            // The same fixtures already contribute direct light. Keep
            // their emissive images in reflections, not diffuse bounce.
            cube[i]=(include_apertures?px.emission:V{})+Product(px.albedo,incident)*(1./Pi);
        }
        return cube;
    };
    const auto cube=capture(bounds.GetCenter(),Side,true);
    if(cube.empty())return {};
    if(progress && !grid)progress->completed=1;
    // RGBM keeps fixture radiance in an immutable linear RGBA8 image.
    // Roughness bands filter across cube-face seams before packing.
    const int GridX=grid,GridZ=grid-1;
    const int width=Side*6,height=Side*Bands+(grid?GridY*GridZ:0);
    std::vector<byte> atlas(size_t(width)*height*4);
    for(int band=0;band<Bands;++band)for(int i=0;i<6;++i)for(int y=0;y<Side;++y)for(int x=0;x<Side;++x){
        if(x==0 && (y&7)==0 && cancelled())return {};
        const auto& f=face[i];const V d=(f.axis+f.right*(2.*(x+.5)/Side-1)+f.down*(2.*(y+.5)/Side-1)).Normalized();
        const V u=d.Cross(std::abs(d.y)<.85?V{0,1,0}:V{1,0,0}).Normalized(),v=d.Cross(u);
        const double rough=double(band)/(Bands-1);
        V c=Lookup(cube,d);
        if(band){
            for(int k=0;k<32;++k){
                const double radius=rough*rough*std::sqrt((k+.5)/(32-k-.5)),phi=2.3999632297*k;
                c=c+Lookup(cube,d+(u*std::cos(phi)+v*std::sin(phi))*radius);
            }
            c=c/33.;
        }
        const double m=std::clamp(std::ceil(std::max({c.x,c.y,c.z})*255./16.),1.,255.);
        const size_t off=4*(size_t(band*Side+y)*width+i*Side+x);
        auto encode=[&](double value){return byte(std::clamp(std::lround(value*255.*255./(16*m)),0L,255L));};
        atlas[off]=encode(c.x);atlas[off+1]=encode(c.y);atlas[off+2]=encode(c.z);atlas[off+3]=byte(m);
    }
    if(grid){
        // Six cosine-weighted irradiance lobes. Each axis has a
        // contiguous X/Z tile at each height for GPU bilinear lookup.
        const auto room=bounds.GetSize();
        const int side=GridCaptureSide;
        // A grid position owns distinct atlas texels in every lobe. Keep the
        // order of triangle and light accumulation inside each capture fixed.
        const auto sample=[&](int index) {
            const int x=index%GridX,z=index/GridX%GridZ,y=index/(GridX*GridZ);
            const V u{.1+.8*x/(GridX-1),.16+.62*y/(GridY-1),.12+.76*z/(GridZ-1)};
            const auto field=capture(bounds.min+Product(room,u),side,false);
            if(field.empty())return;
            V energy[6]{};
            double weights[6]{};
            for(int i=0;i<6;++i)for(int row=0;row<side;++row)for(int col=0;col<side;++col){
                const auto& f=face[i];
                const V ray=f.axis+f.right*(2.*(col+.5)/side-1)+f.down*(2.*(row+.5)/side-1);
                const double length=ray.Length();
                const double solid=1./(length*length*length);
                const V dir=ray/length;
                const auto value=field[(i*side+row)*side+col];
                for(int axis=0;axis<6;++axis){
                    const double weight=std::max(0.,dir.Dot(face[axis].axis))*solid;
                    energy[axis]=energy[axis]+value*weight;
                    weights[axis]+=weight;
                }
            }
            for(int axis=0;axis<6;++axis){
                const V c=energy[axis]/std::max(1.e-8,weights[axis]);
                const size_t at=4*(size_t(Side*Bands+y*GridZ+z)*width+axis*GridX+x);
                auto encode=[](double v){return byte(std::lround(255.*std::sqrt(std::clamp(v/4.,0.,1.))));};
                atlas[at]=encode(c.x);atlas[at+1]=encode(c.y);atlas[at+2]=encode(c.z);atlas[at+3]=255;
            }
            if(progress)++progress->completed;
        };
        // Limit worker memory to four sets of transformed vertices. Leave
        // cores available to draw the previous atlas during background updates.
        std::atomic<int> next{0};
        auto run=[&] {
            while(!cancelled()) {
                const int i=next.fetch_add(1);
                if(i>=GridX*GridY*GridZ)break;
                sample(i);
            }
        };
        std::vector<std::future<void>> jobs;
        const unsigned workers=std::clamp(std::thread::hardware_concurrency()/2,1u,4u);
        try {
            for(unsigned i=1;i<workers;++i) jobs.push_back(std::async(std::launch::async,run));
        }
        catch(const std::system_error&) {} // The caller can finish the remaining positions.
        run();
        for(auto& job:jobs) job.get();
        if(cancelled())return {};
    }
    String error;
    return {{},Scene3DTexture::Create({width,height},atlas,Scene3DTextureColorSpace::Linear,error)};
}

void ViewContent::ResetRoomProbe(bool wait)
{
    if(probe_progress)probe_progress->cancel=true;
    if(probe_job.valid() && wait){
        probe_job.wait();
        probe_job={};
        probe_progress.reset();
        probe_job_key.clear();
    }
    probe_scene.reset();
    probe_map.reset();
    probe_key.clear();
    probe_geometry_key.clear();
    probe_cache.clear();
    probe_shadow_revision=0;
    probe_failed=false;
    state->stats.room_probe_pending=false;
    state->stats.room_probe_failed=false;
    state->stats.room_probe_cached_states=0;
    state->stats.room_probes_done=state->stats.room_probes_total=0;
}

bool ViewContent::PrepareRoomProbe(GpuDevice& device,const std::shared_ptr<const Scene3DSnapshot>& scene,
                                  GpuTextureId& texture,String& error)
{
    constexpr size_t CacheStates=4;
    // Keep the default 24 captures and bound the optional denser grid.
    // Grid width is part of the cache key and travels with the asynchronous job.
    const V extent=scene->GetRoomBounds().GetSize();
    const int width=state->options.adaptive_probe_density ?
        int(std::clamp(std::ceil(std::max(extent.x*.8,extent.z*.76)/2.)+1.,4.,7.)):4;
    const int grid=state->options.room_bounce==Ui3DRoomBounceMode::ProbeGrid?width:0;
    const bool shadows=state->options.physical_cast_shadows;
    const bool room_only=state->options.static_room_lighting;
    auto& stats=state->stats;
    const auto release_atlas=[&](const std::shared_ptr<const Scene3DTexture>& atlas) {
        const auto retired=textures.find(atlas.get());
        if(retired==textures.end())return;
        device.DestroyTexture(retired->second.texture);
        stats.resident_texture_bytes-=retired->second.source->GetPixels().size();
        textures.erase(retired);
    };
    const auto use_atlas=[&](const std::shared_ptr<const Scene3DTexture>& next) {
        probe_map=next;
        probe_grid_enabled=grid;
    };
    if(probe_scene!=scene || probe_shadow_revision!=shadow_static_revision ||
       probe_shadows_enabled!=shadows || probe_requested_grid!=grid || probe_room_only!=room_only){
        const auto& bounds=scene->GetRoomBounds();
        std::vector<uint64> geometry,key,emission;
        if(!bounds.empty)for(const auto& obj:scene->GetObjects()){
            if(!obj.visible || !obj.mesh || !obj.material.environment_surface || (room_only && obj.material.contact_caster))continue;
            for(const auto* p:{static_cast<const void*>(obj.mesh.get()),static_cast<const void*>(obj.material.color_texture.get()),
                               static_cast<const void*>(obj.material.emission_texture.get())})
                geometry.push_back(uint64(reinterpret_cast<uintptr_t>(p)));
            for(double value:obj.world.m)Number(geometry,value);
            AppendVec(geometry,{obj.r,obj.g,obj.b});
            AppendVec(emission,obj.material.emission);
            geometry.push_back(obj.material.repeat_uv);
        }
        if(!geometry.empty()){
            AppendVec(geometry,bounds.min);
            AppendVec(geometry,bounds.max);
            geometry.push_back(shadows);
            if(shadows)geometry.push_back(shadow_static_revision);
            key.push_back(grid);
            key.insert(key.end(),emission.begin(),emission.end());
            if(const auto& fill=scene->GetWorldFill()){
                key.push_back(1);
                AppendVec(key,*fill);
            }else key.push_back(0);
            for(const auto& light:scene->GetPanelLights()){
                AppendVec(key,light.position);
                AppendVec(key,light.direction);
                AppendVec(key,light.color);
                Number(key,light.power);
                Number(key,light.spill);
                Number(key,light.warm_core);
                Number(key,light.beam_focus);
            }
        }
        const bool layout_changed=geometry!=probe_geometry_key;
        if(layout_changed){
            for(const auto& entry:probe_cache)release_atlas(entry.atlas);
            use_atlas({});
            probe_cache.clear();
            probe_geometry_key=std::move(geometry);
        }
        if(layout_changed || key!=probe_key){
            if(probe_progress)probe_progress->cancel=true;
            probe_key=std::move(key);
            probe_failed=false;
        }
        // Retain identity for the resources referenced by the geometry key.
        probe_scene=scene;
        probe_shadow_revision=shadow_static_revision;
        probe_shadows_enabled=shadows;
        probe_requested_grid=grid;
        probe_room_only=room_only;
    }
    const auto remember=[&](ProbeEntry entry) {
        if(!entry.atlas){
            probe_failed=true;
            return;
        }
        entry.key=probe_key;
        use_atlas(entry.atlas);
        if(probe_cache.size()==CacheStates){
            release_atlas(probe_cache.front().atlas);
            probe_cache.erase(probe_cache.begin());
        }
        probe_cache.push_back(std::move(entry));
        ++stats.room_probe_builds;
    };
    if(probe_job.valid() && probe_job.wait_for(std::chrono::seconds(0))==std::future_status::ready){
        const bool current=!probe_progress->cancel.load() && probe_job_key==probe_key;
        auto result=probe_job.get();
        probe_progress.reset();
        if(current)remember(std::move(result));
    }
    if(!probe_key.empty()){
        const auto cached=std::find_if(probe_cache.begin(),probe_cache.end(),[&](const ProbeEntry& entry){
            return entry.key==probe_key;
        });
        const bool have_cached=cached!=probe_cache.end();
        if(have_cached){
            if(cached->atlas!=probe_map){
                use_atlas(cached->atlas);
                ++stats.room_probe_cache_hits;
            }
            std::rotate(cached,cached+1,probe_cache.end());
        }else if(!state->options.background_room_probe){
            // Final capture is deterministic even if the interactive mode was
            // disabled while a background result was still being prepared.
            if(probe_progress){
                probe_progress->cancel=true;
                probe_job.wait();
                probe_job.get();
                probe_progress.reset();
            }
            remember(BakeRoomProbe(*scene,grid,shadows,room_only,shadow_static_bytes.get(),shadow_range,nullptr));
            if(probe_failed){
                error="Unable to bake room lighting.";
                return false;
            }
        }else if(!probe_job.valid() && !probe_failed){
            auto progress=std::make_shared<ProbeProgress>();
            try {
                probe_job_key=probe_key;
                probe_job=std::async(std::launch::async,[scene,grid,shadows,room_only,depths=shadow_static_bytes,range=shadow_range,progress] {
                    try {
                        return BakeRoomProbe(*scene,grid,shadows,room_only,depths.get(),range,progress.get());
                    }catch(...){
                        return ProbeEntry{};
                    }
                });
                probe_progress=std::move(progress);
            }catch(const std::exception&){
                probe_failed=true;
            }
        }
        stats.room_probe_pending=!have_cached && bool(probe_progress);
    }else stats.room_probe_pending=false;
    stats.room_probe_failed=probe_failed;
    stats.room_probes_total=probe_key.empty()?0:grid?grid*GridY*(grid-1):1;
    stats.room_probes_done=stats.room_probe_pending?
        (probe_progress->cancel.load()?0:probe_progress->completed.load()):
        (probe_failed?0:stats.room_probes_total);
    stats.room_probe_cached_states=int(probe_cache.size());
    return EnsureTexture(device,probe_map,texture,error);
}
} }
