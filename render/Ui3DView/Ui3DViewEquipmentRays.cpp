// Immutable, room-relative acceleration structure for short fixture shadow rays.
// Threaded node offsets allow stackless Vulkan traversal without a ray-tracing extension.
#include "Ui3DViewRenderer.h"
#include <algorithm>

namespace Upp { namespace Ui3DInternal {
namespace {
using V=Scene3DVec3;
struct EquipmentTriangle {V a,b,c,centre;};
void Pack(std::vector<float>& out,V p,float w=0) {
    out.insert(out.end(),{float(p.x),float(p.y),float(p.z),w});
}
void Build(std::vector<EquipmentTriangle>& tris,size_t begin,size_t end,std::vector<float>& out) {
    Scene3DBounds bounds,centres;
    for(size_t i=begin;i<end;++i){
        const auto& t=tris[i];bounds.Add(t.a);bounds.Add(t.b);bounds.Add(t.c);centres.Add(t.centre);
    }
    const size_t start=out.size();
    Pack(out,bounds.min-V{.0002,.0002,.0002});Pack(out,bounds.max+V{.0002,.0002,.0002});
    if(end-begin<=4){
        out[start+7]=float(end-begin);
        for(size_t i=begin;i<end;++i){
            const auto& t=tris[i];Pack(out,t.a);Pack(out,t.b-t.a);Pack(out,t.c-t.a);
        }
    }else{
        const V span=centres.GetSize();
        const int axis=span.x>=span.y&&span.x>=span.z?0:span.y>=span.z?1:2;
        auto key=[&](V p){return axis==0?p.x:axis==1?p.y:p.z;};
        // Minimise expected subtree visits for clustered hardware. Keep the
        // extreme eighths out of contention to bound recursion on thin shells.
        std::sort(tris.begin()+begin,tris.begin()+end,
                  [&](const EquipmentTriangle& a,const EquipmentTriangle& b){return key(a.centre)<key(b.centre);});
        size_t mid=begin+(end-begin)/2;
        if(end-begin>=12){
            auto extend=[](Scene3DBounds& box,const EquipmentTriangle& t){
                box.Add(t.a);box.Add(t.b);box.Add(t.c);
                V s=box.GetSize();return s.x*s.y+s.y*s.z+s.z*s.x;
            };
            std::vector<double> right(end-begin);
            Scene3DBounds suffix,prefix;
            for(size_t i=end;i>begin;--i)
                right[i-1-begin]=extend(suffix,tris[i-1])*(end-i+1);
            double best=1e100;
            size_t guard=(end-begin)/8;
            for(size_t i=begin+1;i<=end-guard;++i){
                double cost=extend(prefix,tris[i-1])*(i-begin)+right[i-begin];
                if(i>=begin+guard && cost<best){best=cost;mid=i;}
            }
        }
        Build(tris,begin,mid,out);Build(tris,mid,end,out);
    }
    out[start+3]=float(out.size()/4);
}
}
void ViewContent::BuildEquipmentTriangles(const std::vector<const Scene3DObject*>& objects,V origin) {
    equipment_tree.clear();
    std::vector<EquipmentTriangle> tris;
    size_t count=0;for(auto* obj:objects)count+=obj->mesh->GetIndices().size()/3;
    // Thread offsets in the shader are exact up to 2^24 vec4 entries.
    // At least three vec4 records per input triangle before node overhead.
    // Bound CPU staging too, before allocating the temporary sort arrays.
    if(!count || count>(48u*1024*1024)/(3*16))return;
    tris.reserve(count);
    for(auto* obj:objects){
        std::vector<V> points;points.reserve(obj->mesh->GetVertices().size());
        for(const auto& v:obj->mesh->GetVertices())points.push_back(obj->world.TransformPoint(v.position)-origin);
        const auto& indices=obj->mesh->GetIndices();
        for(size_t i=0;i<indices.size();i+=3){
            V a=points[indices[i]],b=points[indices[i+1]],c=points[indices[i+2]];
            if((b-a).Cross(c-a).Dot((b-a).Cross(c-a))<1e-17)continue;
            tris.push_back({a,b,c,(a+b+c)/3.});
        }
    }
    equipment_tree.reserve(tris.size()*18);
    if(!tris.empty())Build(tris,0,tris.size(),equipment_tree);
}
} }
