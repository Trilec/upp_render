// Five receiver-plane height fields retain actual underside clearances for tagged
// equipment. The map is immutable across camera, light-colour and actor updates.
#include "Ui3DViewRenderer.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Upp { namespace Ui3DInternal {
namespace {
using V=Scene3DVec3;
constexpr double Reach=.72;
struct Chart {
    int width,height,row;
    V origin,u,v,normal;
    double step;
    V Project(V p) const {p=p-origin;return {p.Dot(u)/step,p.Dot(v)/step,p.Dot(normal)};}
};
void DrawHeight(const Chart& c,V a,V b,V d,int stride,std::vector<byte>& map)
{
    a=c.Project(a);b=c.Project(b);d=c.Project(d);
    if(std::min({a.z,b.z,d.z})>Reach || std::max({a.z,b.z,d.z})<.002)return;
    const double ax=b.x-a.x,ay=b.y-a.y,bx=d.x-a.x,by=d.y-a.y,det=ax*by-ay*bx;
    if(std::abs(det)<1e-10)return;
    const int x0=int(std::clamp(std::ceil(std::min({a.x,b.x,d.x})-.5),0.,double(c.width))),
              x1=int(std::clamp(std::floor(std::max({a.x,b.x,d.x})-.5),-1.,double(c.width-1))),
              y0=int(std::clamp(std::ceil(std::min({a.y,b.y,d.y})-.5),0.,double(c.height))),
              y1=int(std::clamp(std::floor(std::max({a.y,b.y,d.y})-.5),-1.,double(c.height-1)));
    for(int y=y0;y<=y1;++y)for(int x=x0;x<=x1;++x){
        const double dx=x+.5-a.x,dy=y+.5-a.y,u=(dx*by-dy*bx)/det,v=(ax*dy-ay*dx)/det;
        if(u<0 || v<0 || u+v>1)continue;
        const double h=a.z+u*(b.z-a.z)+v*(d.z-a.z);
        if(h<.002 || h>Reach)continue;
        byte* pixel=map.data()+4*(size_t(c.row+y)*stride+x);
        const byte level=byte(std::clamp(std::lround(h*254/Reach),0L,254L));
        pixel[0]=std::min(pixel[0],level);pixel[1]=std::max(pixel[1],level);
    }
}
void Ambient(const Chart& c,int stride,std::vector<byte>& map,const byte* previous)
{
    // Restrict angular visibility estimation to occupied and immediately adjacent
    // patches. Dilation here selects work; it never supplies shadow coverage.
    constexpr int tile=8;
    const int nx=(c.width+tile-1)/tile,ny=(c.height+tile-1)/tile;
    std::vector<byte> active(size_t(nx)*ny,0);
    const int radius=1+int(std::ceil(Reach/(tile*c.step)));
    for(int ty=0;ty<ny;++ty)for(int tx=0;tx<nx;++tx){
        // A removed interval invalidates neighbouring visibility just as a new
        // one does. Dilate changes by the full reach of the longest tap.
        byte flags=0;
        for(int y=ty*tile;y<std::min((ty+1)*tile,c.height);++y)
            for(int x=tx*tile;x<std::min((tx+1)*tile,c.width);++x){
                const size_t at=4*(size_t(c.row+y)*stride+x);
                if(map[at]!=255)flags|=1;
                if(previous && (map[at]!=previous[at] || map[at+1]!=previous[at+1]))flags|=2;
            }
        if(flags)for(int j=std::max(0,ty-radius);j<=std::min(ny-1,ty+radius);++j)
            for(int i=std::max(0,tx-radius);i<=std::min(nx-1,tx+radius);++i)active[j*nx+i]|=flags;
    }
    // Equal-weight cosine-distributed directions estimate diffuse hemisphere visibility.
    // Six slices in each direction catch wheel treads and raised box undersides.
    struct Tap {int x,y,lo,hi;};
    Tap taps[24][9];
    for(int k=0;k<24;++k){
        const double rad=std::sqrt((k+.5)/24.),z=std::sqrt(1-rad*rad),
                     angle=k*2.39996322973,dx=rad*std::cos(angle),dy=rad*std::sin(angle);
        for(int j=0;j<9;++j){
            const double t0=Reach*j*j/81.,t1=Reach*(j+1)*(j+1)/81.,t=.5*(t0+t1);
            // Express the same inclusive tests in quantized height units.
            // Keep the original floating point arithmetic at the thresholds.
            int lo=0,hi=254;
            while(lo<=254 && lo*Reach/254.<t0*z-.004)++lo;
            while(hi>=0 && hi*Reach/254.>t1*z+.004)--hi;
            taps[k][j]={int(std::lround(dx*t/c.step)),int(std::lround(dy*t/c.step)),lo,hi};
        }
    }
    // The first two channels are immutable. Each worker exclusively owns
    // the ambient and coverage bytes for its stripe.
    CoWork jobs;
    for(int start=0;start<c.height;start+=32)jobs & [&,start]{
      for(int y=start;y<std::min(start+32,c.height);++y)for(int x=0;x<c.width;++x){
        const byte flags=active[(y/tile)*nx+x/tile];
        if(!(flags&1))continue;
        const size_t at=4*(size_t(c.row+y)*stride+x);
        byte* p=map.data()+at;p[3]=255;
        if(previous && !(flags&2) && previous[at+3]){
            p[2]=previous[at+2];continue;
        }
        int blocked=0;
        for(const auto& ray:taps)for(const auto& tap:ray){
            const int u=x+tap.x,v=y+tap.y;
            if(u<0||v<0||u>=c.width||v>=c.height)break;
            const byte* interval=map.data()+4*(size_t(c.row+v)*stride+u);
            if(tap.hi>=interval[0] && tap.lo<=interval[1]){
                ++blocked;break;
            }
        }
        p[2]=byte(std::lround(255*(1.-blocked/24.)));
      }
    };
    jobs.Finish();
}
// Compact 32-slice occupancy volume for near-field exchange between equipment
// surfaces. Dominant-axis rasterization also captures vertical reels and thin decks.
void DrawEquipment(V a,V b,V c,V origin,double pitch,int nx,int nz,int row,int stride,std::vector<byte>& map)
{
    auto grid=[&](V p){p=p-origin;return V{p.x/pitch,p.y/.08,p.z/pitch};};
    a=grid(a);b=grid(b);c=grid(c);
    if(std::min({a.y,b.y,c.y})>=32 || std::max({a.y,b.y,c.y})<0)return;
    const V normal=(b-a).Cross(c-a);
    const int axis=std::abs(normal.y)>std::abs(normal.x)?
                   (std::abs(normal.y)>std::abs(normal.z)?1:2):(std::abs(normal.x)>std::abs(normal.z)?0:2);
    auto project=[&](V p){return axis==1?V{p.x,p.z,p.y}:axis==0?V{p.z,p.y,p.x}:p;};
    const V p=project(a),q=project(b),r=project(c),u=q-p,v=r-p;
    const double det=u.x*v.y-u.y*v.x;
    if(std::abs(det)<1e-12)return;
    const int w=axis==0?nz:nx,h=axis==1?nz:32;
    auto write=[&](V pt){
        if(!(pt.x>=0&&pt.x<nx&&pt.y>=0&&pt.y<32&&pt.z>=0&&pt.z<nz))return;
        const int x=int(pt.x),y=int(pt.y),z=int(pt.z);
        map[4*(size_t(row+z)*stride+x)+y/8]|=byte(1<<(y%8));
    };
    write(a);write(b);write(c);
    const int first_y=int(std::clamp(std::floor(std::min({p.y,q.y,r.y})),0.,double(h)));
    const int end_y=int(std::clamp(std::ceil(std::max({p.y,q.y,r.y})),0.,double(h)));
    const int first_x=int(std::clamp(std::floor(std::min({p.x,q.x,r.x})),0.,double(w)));
    const int end_x=int(std::clamp(std::ceil(std::max({p.x,q.x,r.x})),0.,double(w)));
    for(int j=first_y;j<end_y;++j)
        for(int i=first_x;i<end_x;++i){
            const double x=i+.5-p.x,y=j+.5-p.y,s=(x*v.y-y*v.x)/det,t=(u.x*y-u.y*x)/det;
            if(s>=0&&t>=0&&s+t<=1)write(a+(b-a)*s+(c-a)*t);
        }
}
void AppendClearanceKeyNumber(std::vector<uint64>& key,double value){
    uint64 bits;std::memcpy(&bits,&value,sizeof(bits));key.push_back(bits);
}
}

bool ViewContent::PrepareClearance(GpuDevice& device,const std::shared_ptr<const Scene3DSnapshot>& scene,
                                   GpuTextureId& gpu,String& error)
{
    if(clearance_scene!=scene){
        const auto& room=scene->GetRoomBounds();std::vector<uint64> key;
        std::vector<const Scene3DObject*> objects;
        if(!room.empty)for(const auto& obj:scene->GetObjects()){
            if(!obj.visible || obj.opacity<1 || !obj.mesh || !obj.material.casts_shadow || !obj.material.environment_surface || !obj.material.contact_caster ||
               obj.material.alpha_mode!=Scene3DAlphaMode::Opaque)continue;
            objects.push_back(&obj);key.push_back(uint64(reinterpret_cast<uintptr_t>(obj.mesh.get())));
            for(double v:obj.world.m)AppendClearanceKeyNumber(key,v);
        }
        if(!objects.empty())for(double v:{room.min.x,room.min.y,room.min.z,room.max.x,room.max.y,room.max.z})AppendClearanceKeyNumber(key,v);

        if(key!=clearance_key){
            ++equipment_revision;
            equipment_tree.clear();
            std::shared_ptr<const Scene3DTexture> next;
            if(objects.empty()){clearance_fixed.clear();clearance_base.clear();}
            if(!objects.empty()){
                const V size=room.GetSize(),lo=room.min,hi=room.max;
                // Bounded independent of room scale: at most ~8.4 million RGBA texels.
                const float old_step=clearance_step;
                clearance_step=float(std::max({.008,std::max(size.x,size.z)/2040.,(1.5*size.z+4*size.y)/4060.}));
                const int nx=int(std::ceil(size.x/clearance_step))+1,ny=int(std::ceil(size.y/clearance_step))+1,
                          nz=int(std::ceil(size.z/clearance_step))+1,w=std::max(nx,nz),volume_row=nz+4*ny,volume_w=(nx+1)/2,volume_h=(nz+1)/2,h=volume_row+volume_h;
                const bool same_grid=clearance_map && clearance_map->GetSize()==Size(w,h) &&
                    old_step==clearance_step && clearance_dims[0]==nx && clearance_dims[1]==ny && clearance_dims[2]==nz;
                clearance_dims[0]=nx;clearance_dims[1]=ny;clearance_dims[2]=nz;
                const Chart charts[5]={
                    {nx,nz,0,lo,{1,0,0},{0,0,1},{0,1,0},clearance_step},
                    {nx,ny,nz,lo,{1,0,0},{0,1,0},{0,0,1},clearance_step},
                    {nx,ny,nz+ny,{lo.x,lo.y,hi.z},{1,0,0},{0,1,0},{0,0,-1},clearance_step},
                    {nz,ny,nz+2*ny,lo,{0,0,1},{0,1,0},{1,0,0},clearance_step},
                    {nz,ny,nz+3*ny,{hi.x,lo.y,lo.z},{0,0,1},{0,1,0},{-1,0,0},clearance_step}
                };
                // Min/max heights and occupancy bits merge independently of draw order.
                // Restore the stable layer before drawing a pose, so removed geometry
                // never remains in the height fields or the volume.
                const size_t bytes=size_t(w)*h*4;
                auto reset=[&](std::vector<byte>& map){
                    map.assign(bytes,0);
                    for(size_t i=0;i<size_t(volume_row)*w*4;i+=4){map[i]=255;map[i+2]=255;}
                };
                auto raster=[&](const auto& batch,std::vector<byte>& map){
                    if(batch.empty())return;
                    // Each receiver chart and the occupancy volume own disjoint rows.
                    CoWork jobs;
                    for(int layer=0;layer<6;++layer)jobs & [&,layer]{
                        std::vector<V> points;
                        for(auto* obj:batch){
                            points.clear();points.reserve(obj->mesh->GetVertices().size());
                            for(const auto& v:obj->mesh->GetVertices())points.push_back(obj->world.TransformPoint(v.position));
                            const auto& ix=obj->mesh->GetIndices();
                            for(size_t i=0;i<ix.size();i+=3){
                                const V a=points[ix[i]],b=points[ix[i+1]],c=points[ix[i+2]];
                                if(layer==5)DrawEquipment(a,b,c,lo,clearance_step*2,volume_w,volume_h,volume_row,w,map);
                                else DrawHeight(charts[layer],a,b,c,w,map);
                            }
                        }
                    };
                    jobs.Finish();
                };
                std::vector<byte> map;
                const bool stable_grid=same_grid && clearance_key.size()>=6 &&
                    std::equal(key.end()-6,key.end(),clearance_key.end()-6);
                if(stable_grid && state->options.static_room_lighting){
                    std::vector<const Scene3DObject*> live,fixed;
                    auto partition=[&]{
                        fixed.clear();live.clear();
                        for(auto* obj:objects){
                            auto it=clearance_fixed.find(obj->id);
                            if(it!=clearance_fixed.end() && it->second.first==obj->mesh &&
                               std::equal(obj->world.m,obj->world.m+16,it->second.second.m))
                                fixed.push_back(obj);
                            else live.push_back(obj);
                        }
                    };
                    partition();
                    if(clearance_base.empty() || fixed.size()!=clearance_fixed.size()){
                        clearance_fixed.clear();
                        for(auto* obj:ray_objects)clearance_fixed[obj->id]={obj->mesh,obj->world};
                        partition();
                        clearance_fixed.clear();
                        for(auto* obj:fixed)clearance_fixed[obj->id]={obj->mesh,obj->world};
                        reset(clearance_base);raster(fixed,clearance_base);
                    }
                    map=clearance_base;raster(live,map);
                }else{
                    clearance_base.clear();clearance_fixed.clear();
                    reset(map);raster(objects,map);
                }
                for(const auto& c:charts)Ambient(c,w,map,same_grid?clearance_map->GetPixels().data():nullptr);
                next=Scene3DTexture::Create({w,h},map,Scene3DTextureColorSpace::Linear,error);
                if(!next)return false;
            }
            if(!UpdateAtlas(device,clearance_map,std::move(next),error))return false;
            clearance_key=std::move(key);
        }
        ray_objects=std::move(objects);
        clearance_scene=scene;
    }
    return EnsureTexture(device,clearance_map,gpu,error);
}
} }
