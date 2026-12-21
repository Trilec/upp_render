#version 450
#ifdef HARDWARE_RAYS
#extension GL_EXT_ray_query : require
layout(set=0,binding=9) uniform accelerationStructureEXT equipmentAS;
#endif
#extension GL_GOOGLE_include_directive : require
#include "PhysicalSurface.glsl"
#include "Ui3DPhysicalLayout.glsl"
#include "Ui3DHdrRadiance.glsl"
layout(set=0,binding=0) uniform sampler2D albedo;
layout(set=0,binding=1) uniform sampler2D orm;
layout(set=0,binding=2) uniform sampler2D normalMap;
layout(set=0,binding=3) uniform sampler2D emissionMap;
layout(set=0,binding=4) uniform sampler2D roomProbe;
layout(set=0,binding=5) uniform sampler2D shadowFaces;
layout(set=0,binding=6) uniform sampler2D clearanceMap;
layout(set=0,binding=7) uniform sampler2D domeMap;
layout(location=0) in vec3 positionEye;
layout(location=1) in vec3 normalWorld;
layout(location=2) in vec2 st;
layout(location=3) in vec4 vertexColor;
layout(location=0) out vec4 result;

// A derivative tangent basis follows authored UV rotations, repeats and mirrored islands.
vec3 surfaceNormal(vec3 n,float strength){
    if(strength<=0.0)return n;
    vec3 dx=dFdx(positionEye),dy=dFdy(positionEye);
    vec2 a=dFdx(st),b=dFdy(st);
    float det=a.x*b.y-a.y*b.x;
    if(abs(det)<1e-10)return n;
    vec3 t=(dx*b.y-dy*a.y)/det, v=(dy*a.x-dx*b.x)/det;
    t-=n*dot(n,t);
    if(dot(t,t)<1e-10)return n;
    t=normalize(t);
    vec3 bt=cross(n,t)*sign(dot(cross(n,t),v));
    vec3 m=texture(normalMap,st).xyz*2.0-1.0;
    return normalize(t*m.x*strength+bt*m.y*strength+n*m.z);
}

float groundVisibility(vec3 p,vec3 n){
    if((int(frame.counts.w)&1)==0 || n.y<0.45 || abs(p.y-frame.low.y)>0.15)return 1.0;
    float visibility=1.0;
    for(int i=0;i<int(frame.counts.y);++i){
        Caster c=frame.casters[i];
        vec2 d=(p.xz-c.floorRadius.xz)/max(c.radiusHeight.xy,vec2(.025));
        float h=max(c.floorRadius.y-p.y,0.0);
        visibility=min(visibility,1.0-.67*exp(-dot(d,d)*1.65-h*3.0));
    }
    return visibility;
}

// Packed nearest face depths are compared before filtering; hardware linear
// interpolation of packed bytes would produce false penumbrae.
int shadowTier(){return (int(frame.counts.w)>>5)&3;}
float propVisibility(vec3 p,vec3 ray,float limit,float owner){
    float visible=1.;
    int count=int(frame.lights[0].tint.w);
    // A separating axis between the finite light segment and a group box
    // rules out all eight ellipsoids. Parallel rays need no reciprocal.
    vec3 halfRay=ray*(limit*.5), span=abs(halfRay);
    for(int base=0;base<count;base+=8){
        if(count>8){
            int slot=base/4;
            vec3 offset=(p-frame.propGroups[slot].xyz)+halfRay;
            vec3 radius=frame.propGroups[slot+1].xyz+vec3(.0001)+
                        2.e-6*(abs(p)+abs(frame.propGroups[slot].xyz)+span);
            if(any(greaterThan(abs(offset),radius+span)))continue;
            if(any(greaterThan(abs(cross(offset,halfRay)),
                               radius.yzx*span.zxy+radius.zxy*span.yzx)))continue;
        }
        for(int i=base;i<min(base+8,count);++i){
            if(owner>0. && frame.propBounds[2*i].w==owner)continue;
            vec3 scale=frame.propBounds[2*i+1].xyz,o=(p-frame.propBounds[2*i].xyz)*scale,d=ray*scale;
            float a=dot(d,d),b=dot(o,d),c=dot(o,o)-1.;
            if(c<.001 || b>=0. || a<1e-8)continue;
            float tangent=b*b-a*c;
            if(tangent>0. && (-b-sqrt(tangent))/a<limit)
                visible=min(visible,1.-smoothstep(0.,.09,tangent/a));
        }
        if(visible==0.)break;
    }
    return visible;
}
// Inverse of the CPU cubemap projection. Adjacent texels see a sloped floor at
// different depths, especially with a nearby practical at a grazing angle.
vec3 fixtureFaceRay(int face,vec2 p){
    if(face==0)return vec3(1,-p.y,-p.x);
    if(face==1)return vec3(-1,-p.y,p.x);
    if(face==2)return vec3(p.x,1,p.y);
    if(face==3)return vec3(p.x,-1,-p.y);
    if(face==4)return vec3(p.x,-p.y,1);
    return vec3(-p.x,-p.y,-1);
}
float fixtureDepth(int lamp,int face,int sidePx,ivec2 xy){
    vec4 raw=texelFetch(shadowFaces,ivec2(face*(sidePx/2)+xy.x/2,lamp*sidePx+xy.y),0);
    vec2 bytes=(xy.x&1)==0?raw.rg:raw.ba;
    return dot(round(bytes*255.),vec2(256,1))*frame.high.w/65534.;
}
float fixtureVisibility(int lamp,vec3 fromLight,vec3 n,float sourceRadius){
    if((int(frame.counts.w)&8)==0)return 1.0;
    vec3 a=abs(fromLight);int side;vec2 uv;float z;
    if(a.x>=a.y && a.x>=a.z){side=fromLight.x>=0?0:1;uv=vec2(fromLight.x>=0?-fromLight.z:fromLight.z,-fromLight.y);z=a.x;}
    else if(a.y>=a.z){side=fromLight.y>=0?2:3;uv=vec2(fromLight.x,fromLight.y>=0?fromLight.z:-fromLight.z);z=a.y;}
    else{side=fromLight.z>=0?4:5;uv=vec2(fromLight.z>=0?fromLight.x:-fromLight.x,-fromLight.y);z=a.z;}
    if(z<.025)return 1.0;
    const int sidePx=textureSize(shadowFaces,0).x/3;
    vec2 at=(uv/z*.5+.5)*float(sidePx)-.5;
    float plane=dot(n,fromLight),bias=max(.003,frame.high.w/65534.*2.);
    ivec2 cell=ivec2(floor(at));
    vec2 f=fract(at);
    // Interactive bilinear PCF. Evaluate the four receiver planes together,
    // avoiding the dynamic penumbra loop and four cube-face conversions.
    if(shadowTier()<2){
        ivec2 a0=clamp(cell,ivec2(0),ivec2(sidePx-1));
        ivec2 a1=clamp(cell+1,ivec2(0),ivec2(sidePx-1));
        vec4 depth=vec4(fixtureDepth(lamp,side,sidePx,a0),fixtureDepth(lamp,side,sidePx,ivec2(a1.x,a0.y)),
                        fixtureDepth(lamp,side,sidePx,ivec2(a0.x,a1.y)),fixtureDepth(lamp,side,sidePx,a1));
        vec2 lo=(vec2(a0)+.5)*2./float(sidePx)-1.;
        vec2 hi=(vec2(a1)+.5)*2./float(sidePx)-1.;
        float d0=dot(n,fixtureFaceRay(side,lo)),d1=dot(n,fixtureFaceRay(side,hi));
        float dx=dot(n,fixtureFaceRay(side,vec2(hi.x,lo.y)));
        vec4 den=vec4(d0,dx,d0+d1-dx,d1);
        // Compare with the plane before division, falling back to axial
        // depth where a tap would intersect behind the emitter.
        vec4 facing=den*sign(plane);
        vec4 lit=mix(step(vec4(z-bias),depth),step(vec4(abs(plane)),(depth+bias)*facing),
                     greaterThan(facing,vec4(1e-5)));
        return mix(mix(lit.x,lit.y,f.x),mix(lit.z,lit.w,f.x),f.y);
    }
    float visible=0.,weights=0.;
    const int radius=shadowTier()>=2?1:0;
    float stride=1.;
    if(sourceRadius>0. && radius>0){
        float blocker=0.,hits=0.;
        for(int i=0;i<4;++i){
            ivec2 offset=ivec2((i&1)==0?-2:2,(i&2)==0?-2:2);
            ivec2 tap=clamp(cell+offset,ivec2(0),ivec2(sidePx-1));
            float depth=fixtureDepth(lamp,side,sidePx,tap);
            vec3 ray=fixtureFaceRay(side,(vec2(tap)+.5)*2./float(sidePx)-1.);
            float cosine=dot(n,ray);
            float receiver=abs(cosine)>1e-5?plane/cosine:z;
            if(depth+bias<receiver){blocker+=depth;hits+=1.;}
        }
        if(hits>0.){
            blocker/=hits;
            stride=clamp(1.+sourceRadius*max(0.,z-blocker)*sidePx/(4.*max(.06,blocker)*z),1.,7.);
        }
    }
    for(int y=-radius;y<=radius+1;++y)for(int x=-radius;x<=radius+1;++x){
        ivec2 xy=clamp(ivec2(round(at+(vec2(x,y)-f)*stride)),ivec2(0),ivec2(sidePx-1));
        float depth=fixtureDepth(lamp,side,sidePx,xy);
        vec2 tent=max(vec2(0.),vec2(float(radius+1))-abs(vec2(x,y)-f));
        float weight=tent.x*tent.y;
        weights+=weight;
        vec3 ray=fixtureFaceRay(side,(vec2(xy)+.5)*2./float(sidePx)-1.);
        float denominator=dot(n,ray);
        float receiver=abs(denominator)>1e-5?plane/denominator:z;
        if(receiver<=0.)receiver=z;
        visible+=(receiver-bias<=depth?weight:0.);
    }
    return visible/max(weights,1e-6);
}

// Four prefiltered roughness levels, six faces per row. Sampling stays inside
// half a texel of each face, independent of the ordinary material's wrap mode.
vec3 probeRadiance(vec3 d,float rough){
    vec3 a=abs(d);int face;vec2 uv;float z;
    if(a.x>=a.y && a.x>=a.z){face=d.x>=0?0:1;uv=vec2(d.x>=0?-d.z:d.z,-d.y);z=a.x;}
    else if(a.y>=a.z){face=d.y>=0?2:3;uv=vec2(d.x,d.y>=0?d.z:-d.z);z=a.y;}
    else{face=d.z>=0?4:5;uv=vec2(d.z>=0?d.x:-d.x,-d.y);z=a.z;}
    vec2 tile=(clamp(uv/max(z,1e-5)*.5+.5,0,1)*63.+.5)/64.;
    float level=3.*rough;
    vec2 atlas=vec2(textureSize(roomProbe,0))/64.;
    vec4 p=texture(roomProbe,(vec2(face,floor(level))+tile)/atlas);
    vec4 q=texture(roomProbe,(vec2(face,ceil(level))+tile)/atlas);
    return 16.*mix(p.rgb*p.a,q.rgb*q.a,fract(level));
}
// Sample the lit surfaces seen from this position over the receiving hemisphere.


vec3 roomDiffuseSample(vec3 p,vec3 ray){
    vec3 safe=mix(ray,vec3(.00001),lessThan(abs(ray),vec3(.00001)));
    vec3 farT=max((frame.low.xyz-p)/safe,(frame.high.xyz-p)/safe);
    float hit=min(farT.x,min(farT.y,farT.z));
    return probeRadiance(p+ray*max(0.,hit)-.5*(frame.low.xyz+frame.high.xyz),.74);
}
vec3 roomDiffuse(vec3 p,vec3 n){
    vec3 t=normalize(cross(n,abs(n.y)<.85?vec3(0,1,0):vec3(1,0,0)));
    vec3 b=cross(n,t);
    return roomDiffuseSample(p,n)*.28+
        (roomDiffuseSample(p,normalize(n+t))+roomDiffuseSample(p,normalize(n-t))+
         roomDiffuseSample(p,normalize(n+b))+roomDiffuseSample(p,normalize(n-b)))*.18;
}

// Both height layers have GridZ rows. GridX is GridZ+1. Infer dimensions
// from the bound atlas, including while a replacement is still baking.
vec3 irradianceAxis(vec3 cell,int axis){
    vec2 size=vec2(textureSize(roomProbe,0));
    float rows=(size.y-256.)*.5;
    vec2 uv=(vec2(float(axis)*(rows+1.),256.)+cell.xz+vec2(.5))/size;
    vec3 a=textureLod(roomProbe,uv,0.).rgb;
    vec3 b=textureLod(roomProbe,uv+vec2(0.,rows/size.y),0.).rgb;
    return 4.*mix(a*a,b*b,cell.y);
}
vec3 roomGridDiffuse(vec3 p,vec3 n){
    vec3 room=(p-frame.low.xyz)/max(vec3(.001),frame.high.xyz-frame.low.xyz);
    float rows=(float(textureSize(roomProbe,0).y)-256.)*.5;
    vec3 cell=clamp((room-vec3(.10,.16,.12))/vec3(.80,.62,.76),vec3(0.),vec3(1.))*vec3(rows,1.,rows-1.);
    vec3 weights=n*n;
    return irradianceAxis(cell,n.x>=0.?0:1)*weights.x+
           irradianceAxis(cell,n.y>=0.?2:3)*weights.y+
           irradianceAxis(cell,n.z>=0.?4:5)*weights.z;
}

// Signed local coordinates (u,v,height) for a receiver on the floor or one wall.
struct ContactChart {int chart;int row;ivec2 size;vec3 pos;float ambient;};
vec3 contactBasis(int chart,vec3 d){
    if(chart==0)return d.xzy;
    if(chart==1)return d.xyz;
    if(chart==2)return vec3(d.xy,-d.z);
    if(chart==3)return d.zyx;
    return vec3(d.zy,-d.x);
}
ContactChart chartAt(int plane,vec3 lo,vec3 hi){
    ContactChart c=ContactChart(-1,0,ivec2(0),vec3(0),1.);
    ivec3 dims=ivec3(frame.clearance.xyz);
    c.size=plane==0?dims.xz:plane<=2?dims.xy:dims.zy;
    c.row=plane==0?0:dims.z+(plane-1)*dims.y;
    c.pos=contactBasis(plane,lo);
    if(plane==2)c.pos.z=hi.z;
    if(plane==4)c.pos.z=hi.x;
    vec2 uv=c.pos.xy/frame.clearance.w;
    if(any(lessThan(uv,vec2(0))) || any(greaterThanEqual(uv,vec2(c.size))))return c;
    vec2 atlasUv=(clamp(uv,vec2(.5),vec2(c.size)-.5)+vec2(0,c.row))/vec2(textureSize(clearanceMap,0));
    vec4 map=textureLod(clearanceMap,atlasUv,0);
    if(map.a<.01)return c;
    c.chart=plane;c.ambient=mix(.16,1.,map.b);
    return c;
}

// Nearby equipment receives indirect light from the *shaded* floor and walls.
// The projected cosine hemisphere weights the receiving face, keeping upward-
// facing and exposed metal bright. No additional direct-light shadow is applied.
// Trace cosine-weighted short rays against actual tagged triangles. This catches
// inward-facing cable layers, recessed cases and the trolley deck under a reel.
float equipmentHemisphere(vec3 lo,vec3 n){
    if(lo.y>3.35 || lo.y<-.1)return 1.;
    ivec3 dims=ivec3(frame.clearance.xyz);
    ivec2 volumeSize=(dims.xz+1)/2;
    int row=dims.z+4*dims.y;
    float pitch=2.*frame.clearance.w;
    vec3 tangent=normalize(cross(n,abs(n.y)<.9?vec3(0,1,0):vec3(1,0,0)));
    vec3 side=cross(n,tangent);
    float blocked=0.;
    for(int k=0;k<12;++k){
        float r=sqrt((float(k)+.5)/12.),a=float(k)*2.39996323;
        vec3 ray=n*sqrt(1.-r*r)+r*(tangent*cos(a)+side*sin(a));
        for(int j=0;j<11;++j){
            float t=.066+float(j)*(.039+.003*float(j));
            vec3 probe=lo+n*.045+ray*t;
            ivec2 uv=ivec2(floor(probe.xz/pitch));
            int layer=int(floor(probe.y/.08));
            if(layer<0||layer>=32||any(lessThan(uv,ivec2(0)))||any(greaterThanEqual(uv,volumeSize)))continue;
            int channel=int(round(texelFetch(clearanceMap,uv+ivec2(0,row),0)[layer/8]*255.));
            if((channel&(1<<(layer%8)))!=0){blocked+=1.-smoothstep(.27,.83,t);break;}
        }
    }
    return 1.-.94*blocked/12.;
}
float equipmentFill(vec3 p,vec3 n){
    vec3 lo=p-frame.low.xyz,hi=frame.high.xyz-p;
    float visibility=shadowTier()==3?equipmentHemisphere(lo,n):1.;
    for(int plane=0;plane<5;++plane){
        vec3 normal=contactBasis(plane,n);
        float d=plane==0?lo.y:plane==1?lo.z:plane==2?hi.z:plane==3?lo.x:hi.x;
        if(d<-.04 || d>=1.1 || normal.z>.99)continue;
        ContactChart c=chartAt(plane,lo,hi);
        if(c.chart<0)continue;
        float blocked=(1.-c.ambient)*(1.-smoothstep(.03,1.1,d));
        visibility=min(visibility,1.-blocked*(.5-.5*normal.z));
    }
    return visibility;
}
ContactChart receiver(vec3 p,vec3 n,float kind){
    ContactChart c=ContactChart(-1,0,ivec2(0),vec3(0),1.);
    if((int(frame.counts.w)&16)==0 || kind<.5)return c;
    vec3 lo=p-frame.low.xyz,hi=frame.high.xyz-p;
    int plane=-1;
    if(kind==1. && n.y>.6 && abs(lo.y)<.065)plane=0;
    else if(kind==2.){
        if(n.z>.6 && abs(lo.z)<.11)plane=1;
        else if(n.z<-.6 && abs(hi.z)<.11)plane=2;
        else if(n.x>.6 && abs(lo.x)<.11)plane=3;
        else if(n.x<-.6 && abs(hi.x)<.11)plane=4;
    }
    if(plane<0)return c;
    return chartAt(plane,lo,hi);
}
float nearVisibility(ContactChart c,vec3 towardLight){
    if(c.chart<0)return 1.;
    vec3 dir=contactBasis(c.chart,towardLight);
    if(dir.z<=0.)return 1.;
    float visible=1.;
    for(int j=0;j<9;++j){
        float t0=.72*float(j*j)/81.,t1=.72*float((j+1)*(j+1))/81.;
        vec2 uv=(c.pos.xy+dir.xy*(.5*(t0+t1)))/frame.clearance.w;
        if(any(lessThan(uv,vec2(0))) || any(greaterThanEqual(uv,vec2(c.size))))break;
        vec2 depths=texelFetch(clearanceMap,ivec2(uv)+ivec2(0,c.row),0).rg;
        if(depths.r>.998)continue;
        vec2 mm=depths*(.72*255./254.);
        float ingress=min(c.pos.z+t1*dir.z-mm.x,mm.y-c.pos.z-t0*dir.z);
        visible=min(visible,1.-smoothstep(-.006,.006,ingress));
    }
    return visible;
}
// Raw view of the same buffer as Frame. The static BVH starts after the
// variable-length instances; offsets are vec4 records relative to its root.
layout(std430,set=0,binding=8) readonly buffer Geometry {vec4 records[];} geometry;
// Fractional visibility from a posed depth tile. Allow for one texel of
// slope on the receiver so a surface does not shadow itself at grazing angles.
float skinVisibility(int root,vec3 d,bool self){
    vec4 axis=geometry.records[root+2];
    float depth=dot(d,axis.xyz);
    if(depth<=axis.w)return 1.;
    vec4 u=geometry.records[root],v=geometry.records[root+1];
    vec2 p=vec2(dot(d,u.xyz),dot(d,v.xyz))/depth+47.5;
    if(any(lessThan(p,vec2(0)))||any(greaterThanEqual(p,vec2(95))))return 1.;
    ivec2 q=ivec2(p);vec2 f=fract(p);
    int k=q.y*96+q.x;
    vec4 h=vec4(geometry.records[root+3+k/4][k%4],geometry.records[root+3+(k+1)/4][(k+1)%4],
                geometry.records[root+27+k/4][k%4],geometry.records[root+27+(k+1)/4][(k+1)%4]);
    // Silhouette samples cover a range of depths. Fade self-occlusion
    // across a few projected texels instead of casting hard steps on skin.
    float span=max(.012,depth*u.w);
    vec4 lit=self?1.-smoothstep(vec4(span),vec4(3.*span),depth-h):step(vec4(depth-.003),h);
    return mix(mix(lit.x,lit.y,f.x),mix(lit.z,lit.w,f.x),f.y);
}
// Normal shadow tests stop on any blocker. Only the distance diagnostic
// needs closest-hit traversal, so callers pass a compile-time constant.
float equipmentHit(vec3 origin,vec3 ray,float limit,bool closest){
#ifdef HARDWARE_RAYS
    rayQueryEXT q;
    uint flags=gl_RayFlagsOpaqueEXT|(closest?0u:gl_RayFlagsTerminateOnFirstHitEXT);
    rayQueryInitializeEXT(q,equipmentAS,flags,
                          255u,origin,.0001,ray,max(.0001,limit-.0001));
    while(rayQueryProceedEXT(q)){}
    if(rayQueryGetIntersectionTypeEXT(q,true)==gl_RayQueryCommittedIntersectionNoneEXT)return limit;
    return closest?rayQueryGetIntersectionTEXT(q,true):0.;
#else
    float hit=limit;
    int root=int(frame.low.w),end=int(geometry.records[root].w);
    vec3 inv=vec3(1.)/mix(ray,vec3(1e-8),lessThan(abs(ray),vec3(1e-8)));
    for(int i=0;i<end;){
        vec4 low=geometry.records[root+i],high=geometry.records[root+i+1];
        vec3 t0=(low.xyz-origin)*inv,t1=(high.xyz-origin)*inv;
        vec3 lowT=min(t0,t1),highT=max(t0,t1);
        float enter=max(max(lowT.x,lowT.y),max(lowT.z,0.));
        float leave=min(min(highT.x,highT.y),min(highT.z,limit));
        if(enter>leave){i=int(low.w);continue;}
        if(high.w==0.){i+=2;continue;}
        for(int tri=0;tri<int(high.w);++tri){
            int j=root+i+2+tri*3;
            vec3 a=geometry.records[j].xyz,e1=geometry.records[j+1].xyz,e2=geometry.records[j+2].xyz;
            vec3 h=cross(ray,e2);
            float det=dot(e1,h);
            if(abs(det)<1e-10)continue;
            vec3 s=origin-a,q=cross(s,e1);
            float u=dot(s,h)/det,v=dot(ray,q)/det,t=dot(e2,q)/det;
            if(u>=0. && v>=0. && u+v<=1. && t>.001 && t<hit){
                if(!closest)return 0.;
                hit=t;
            }
        }
        i=int(low.w);
    }
    return hit;
#endif
}
bool equipmentBlocks(vec3 origin,vec3 ray,float limit){
    return equipmentHit(origin,ray,limit,false)<limit;
}
// Near equipment replaces part of the distant environment visible to the BRDF.
// Evaluate both lobes: a chrome peg can reflect a black lead even when its
// normal and direct illumination point away from the lead. The coarse room
// radiance probe has no spatial resolution for this local occlusion.
vec3 nearbyRoomRadiance(vec3 lo,vec3 ray,float rough){
    vec3 span=frame.high.xyz-frame.low.xyz;
    vec3 inv=vec3(1.)/mix(ray,vec3(1e-8),lessThan(abs(ray),vec3(1e-8)));
    vec3 planes=max(-lo*inv,(span-lo)*inv);
    float t=max(0.,min(planes.x,min(planes.y,planes.z)));
    vec3 hit=clamp(lo+t*ray,vec3(0),span);
    vec3 radiance=probeRadiance(hit-.5*span,.3*rough);
    // Room centre texels cannot distinguish an open floor patch from the shaded
    // floor directly underneath the cart. Transfer local visibility at the hit.
    if(t<2.5){
        int plane=planes.y<planes.x&&planes.y<planes.z?(ray.y<0.?0:-1):
                  planes.x<planes.z?(ray.x<0.?3:4):(ray.z<0.?1:2);
        if(plane>=0)radiance*=chartAt(plane,hit,span-hit).ambient;
    }
    return radiance;
}
vec4 equipmentEnvironment(vec3 origin,vec3 n,vec3 view,float rough,vec3 f0){
    vec3 t=normalize(cross(n,abs(n.y)<.9?vec3(0,1,0):vec3(1,0,0))),b=cross(n,t);
    float sky=0.,nv=max(.001,dot(n,view));
    vec3 spec=vec3(0.);
    float alpha=max(.02,rough*rough);
    bool specular=frame.counts.z>1.5 && (int(frame.counts.w)&2)!=0;
    int samples=shadowTier()==3?24:shadowTier()==2?8:4;
    for(int i=0;i<samples;++i){
        float u=(float(i)+.5)/float(samples),phi=(float(i)+frame.probeCounts.z)*2.39996323;
        vec3 radial=t*cos(phi)+b*sin(phi);
        vec3 diffuse=radial*sqrt(u)+n*sqrt(1.-u);
        sky+=equipmentBlocks(origin,diffuse,2.5)?0.:1.;
        if(!specular)continue; // No reflected-room contribution on this tier.
        float cosH=sqrt((1.-u)/(1.+(alpha*alpha-1.)*u));
        vec3 h=n*cosH+radial*sqrt(max(0.,1.-cosH*cosH));
        vec3 reflected=reflect(-view,h);
        float nl=dot(n,reflected),vh=dot(view,h);
        if(nl>0. && vh>0. && !equipmentBlocks(origin,reflected,2.5)){
            float a2=alpha*alpha;
            // GGX half-vector importance sampling. The Smith visibility term
            // attenuates grazing rough metal rather than keeping mirror energy.
            float smith=.5/max(nl*sqrt(a2+(1.-a2)*nv*nv)+nv*sqrt(a2+(1.-a2)*nl*nl),1e-6);
            float weight=4.*nl*smith*vh/max(cosH,1e-5);
            spec+=nearbyRoomRadiance(origin,reflected,rough)*stageFresnel(f0,vh)*weight;
        }
    }
    return vec4(spec,sky)/float(samples);
}
// Two deterministic points on each practical diffuser give a stable penumbra.
// All practicals still illuminate independently. Millimetre-scale triangle
// tests resolve thin cable loops that share texels in a room-scale shadow map.
float equipmentDirect(vec3 origin,vec3 delta,vec3 axis,int lamp){
    vec3 tangent=normalize(cross(axis,abs(axis.y)>.9?vec3(1,0,0):vec3(0,1,0)));
    float phi=float(lamp)*2.39996323+frame.probeCounts.z*1.199981615;
    #ifdef HARDWARE_RAYS
    float radius=frame.lights[lamp].shape.x;
    if(radius<=0.)return equipmentBlocks(origin,normalize(delta),length(delta))?0.:1.;
    vec3 offset=(.707107*radius)*(cos(phi)*tangent+sin(phi)*cross(axis,tangent));
    if(shadowTier()<3)return equipmentBlocks(origin,normalize(delta),length(delta))?0.:1.;
    float visible=1.;
    if(equipmentBlocks(origin,normalize(delta+offset),length(delta+offset)))visible-=.5;
    if(equipmentBlocks(origin,normalize(delta-offset),length(delta-offset)))visible-=.5;
#else
    vec3 offset=.16*(cos(phi)*tangent+sin(phi)*cross(axis,tangent));
    float limit=min(length(delta),2.5),visible=1.;
    if(shadowTier()<3)return equipmentBlocks(origin,normalize(delta),limit)?0.:1.;
    if(equipmentBlocks(origin,normalize(delta+offset),limit))visible-=.5;
    if(equipmentBlocks(origin,normalize(delta-offset),limit))visible-=.5;
#endif
    return visible;
}

vec3 domeBands(vec3 d,float first,float second)
{
    vec3 l0=.282094792*frame.domeDiffuse[0].rgb;
    vec3 l1=.488602512*(d.y*frame.domeDiffuse[1].rgb+d.z*frame.domeDiffuse[2].rgb+
                       d.x*frame.domeDiffuse[3].rgb);
    vec3 l2=1.092548431*(d.x*d.y*frame.domeDiffuse[4].rgb+d.y*d.z*frame.domeDiffuse[5].rgb+
                         d.x*d.z*frame.domeDiffuse[7].rgb)+
             .315391565*(3.*d.z*d.z-1.)*frame.domeDiffuse[6].rgb+
             .546274215*(d.x*d.x-d.y*d.y)*frame.domeDiffuse[8].rgb;
    return max(vec3(0),l0+first*l1+second*l2);
}

vec3 probeBands(vec3 d,vec3 c[9],float first,float second)
{
    vec3 l0=.282094792*c[0];
    vec3 l1=.488602512*(d.y*c[1]+d.z*c[2]+d.x*c[3]);
    vec3 l2=1.092548431*(d.x*d.y*c[4]+d.y*d.z*c[5]+d.x*d.z*c[7])+
        .315391565*(3.*d.z*d.z-1.)*c[6]+.546274215*(d.x*d.x-d.y*d.y)*c[8];
    return max(l0+l1*first+l2*second,vec3(0.));
}

// Weight the field at the receiver. At the volume edge it fades to zero.
// Where several probes overlap, normalize the weights to retain exposure.
void localHdr(vec3 n,vec3 reflection,float roughness,out vec3 diffuse,out vec3 specular)
{
    float sum=0.;
    vec3 c[9];
    for(int j=0;j<9;++j)c[j]=vec3(0.);
    for(int i=0;i<int(frame.probeCounts.x);++i){
        vec4 shape=frame.probes[i].centreInvRadius;
        float x=clamp(1.-length(positionEye-shape.xyz)*shape.w,0.,1.);
        float weight=x*x*(3.-2.*x);
        if(weight<=0.) continue;
        sum+=weight;
        for(int j=0;j<9;++j)c[j]+=frame.probes[i].bands[j].rgb*weight;
    }
    float norm=1./max(sum,1.);
    diffuse=probeBands(n,c,1.,1.)*norm;
    specular=probeBands(reflection,c,mix(1.5,.75,roughness),mix(3.,.125,roughness))*norm;
}

// A prefiltered probe represents many microfacet orientations. Using the
// smooth-surface Fresnel limit here paints a mirror rim on rough silhouettes.
vec3 probeFresnel(vec3 f0,float nv,float roughness)
{
    vec3 grazing=max(f0,vec3(1.-roughness));
    return f0+(grazing-f0)*pow(1.-clamp(nv,0.,1.),5.);
}

vec3 domeReflection(StageSurface s,vec3 n,vec3 v)
{
    vec3 reflection=panoramaDirection(reflect(-v,n),frame.dome.x,frame.dome.y);
    // One sharp HDR lookup for glossy surfaces and the same low-frequency
    // lighting basis for broad lobes. No second panorama or per-frame filtering.
    float width=s.rough*s.rough;
    vec3 radiance=domeBands(reflection,mix(1.5,.75,width),mix(4.,.125,width));
    if(s.rough<.45)
        radiance=mix(samplePanorama(domeMap,reflection),radiance,smoothstep(.10,.45,s.rough));
    float nv=max(dot(n,v),0.);
    vec3 f0=mix(vec3(.04),s.base,s.metal);
    return radiance*probeFresnel(f0,nv,s.rough)*(1.-.45*width)*frame.dome.z*s.occlusion;
}

// Skin and longitudinal fibre response under actual stage lights.
// Fibre UVs run across the ribbon in U and along its length in V.
vec3 characterDirect(StageSurface s, vec3 n, vec3 v, vec3 l, vec3 energy, float model, vec3 strand, float diffusion) {
    if(model==12.) {
        // Diffuse transport follows the low-frequency tissue normal. Use
        // wider scattering in red and reserve fine pores for the surface film.
        float nl=dot(strand,l);
        // Smooth the terminator over a wider angular range in red.
        // The quadratic matches the value and slope of Lambert at each end.
        vec3 width=vec3(.50,.29,.19)*diffusion;
        vec3 x=clamp(vec3(nl)+width,vec3(0.),2.*width);
        vec3 scatter=x*x/(4.*width)+max(vec3(nl)-width,vec3(0.));
        // The 16 mm sentinel retains the legacy response. Use wavelength-
        // dependent extinction for the additional transmission of thin tissue.
        float path=16.*clamp(vertexColor.a,0.,1.);
        vec3 extinction=vec3(.42,.86,1.38);
        vec3 thin=max(vec3(0.),exp(-path*extinction)-exp(-16.*extinction));
        vec3 through=diffusion*(vec3(.14,.032,.014)+thin*vec3(.26,.18,.12))*
            pow(max(0.,dot(-l,v)),4.)*max(0.,-nl);
        StageSurface film=StageSurface(vec3(.027),1.,s.rough,1.,vec3(0.));
        return s.base*energy*(.90*scatter+through)/stagePi+.46*stageDirect(film,n,v,l,energy);
    }
    if(model==11. && dot(strand,strand)>.5) {
        return fibreResponse(s.base,s.rough,strand,v,l,energy);
    }
    return stageDirect(s,n,v,l,energy);
}

void main(){
    Instance item=frame.objects[int(pc.n0.w)];
    if(item.emission.w==23.) {
        // Box-filter a strand against one screen pixel, preserving subpixel opacity.
        float coverage=min(min(st.x,1.-st.x),min(vertexColor.a,1.-vertexColor.a));
        result=vec4(vertexColor.rgb,coverage/max(1.-vertexColor.a,.0001)*pc.n1.w);
        return;
    }
    vec4 texel=texture(albedo,st);
    vec4 base=texel*vertexColor;
    if(item.emission.w==13.) {
        // Preserve the atlas vessels and iris fibres. The vertex tint carries
        // the recipe iris colour, independent of the sclera and corneal film.
        float radius=length(st-.5);
        float iris=1.-smoothstep(.133,.144,radius);
        float rim=1.-smoothstep(.003,.017,abs(radius-.139));
        float value=dot(texel.rgb,vec3(.38,.52,.10));
        vec2 xy=st-.5;
        float phase=93.*atan(xy.y,xy.x+1e-7)+5.*sin(41.*radius);
        float fibres=1.+.14*sin(phase)*(1.-smoothstep(.6,3.,fwidth(phase)));
        vec3 pigment=mix(vec3(.86),vertexColor.rgb*4.3,.58)*value*fibres;
        pigment+=vec3(.044,.026,.005)*smoothstep(.04,.055,radius)*(1.-smoothstep(.06,.095,radius));
        pigment*=mix(.60,1.48,smoothstep(-.08,.09,xy.y));
        pigment=mix(vec3(.003),pigment,smoothstep(.037,.048,radius));
        base.rgb=mix(texel.rgb*vec3(1.12,1.09,1.08),pigment,iris)*(1.-.55*rim);
    }
    if(pc.n2.w>=0.0 && base.a<pc.n2.w)discard;
    float alpha=(pc.n2.w>-1.5 && pc.n2.w<0.0?base.a:1.0)*pc.n1.w;
    if(alpha<=0.0)discard;
    vec3 n=normalize(normalWorld);
    if(!gl_FrontFacing)n=-n;
    int debugView=int(frame.probeCounts.y);
    if(debugView==2){result=vec4(vec3(gl_FragCoord.z),alpha);return;}
    if(debugView==3){result=vec4(.5+.5*n,alpha);return;}
    if(debugView==4){
        float fraction=1.;
        if(frame.counts.x>0. && frame.low.w>0.){
            vec3 p=positionEye+.0004*n,d=frame.lights[0].centrePower.xyz-p;
            float limit=max(length(d),.001);
            fraction=equipmentHit(p-frame.low.xyz,d/limit,limit,true)/limit;
        }
        result=vec4(vec3(fraction),alpha);return;
    }
    vec3 tissue=n;
    // Estimate normal change per metre rather than per screen pixel. A
    // narrow feature (ear, nose, lid) admits more wrap than a broad cheek.
    // Bound the response near silhouettes and across UV discontinuities.
    float diffusion=1.;
    if(item.emission.w==12.){
        vec3 dx=dFdx(positionEye),dy=dFdy(positionEye);
        vec3 nx=dFdx(tissue),ny=dFdy(tissue);
        float curvature2=(dot(nx,nx)+dot(ny,ny))/max(1e-12,dot(dx,dx)+dot(dy,dy));
        // Opaque skin carries median inward path length in
        // vertex alpha, normalized to 16 mm. Older meshes default to one.
        float thin=1.-smoothstep(.08,.85,vertexColor.a);
        diffusion=.63+.45*smoothstep(4.,75.,sqrt(curvature2))+.32*thin;
    }
    bool skin=item.emission.w==12.;
    n=surfaceNormal(n,item.factors.z*(skin?.38*texel.a:1.));
    vec3 v=normalize(-positionEye), channels=texture(orm,st).rgb;
    StageSurface s=StageSurface(base.rgb,clamp(item.factors.x*channels.b,0,1),
        clamp(item.factors.y*channels.g,.07,1),mix(1.0,channels.r,item.factors.w),
        item.emission.rgb*texture(emissionMap,st).rgb);
    if(skin)s.rough=clamp(s.rough+.14,.56,.8);
    if(item.emission.w==13.)s.rough=.16;
    vec3 strand=skin?tissue:vec3(0.);
    if(item.emission.w==11.) {
        vec3 along=dFdy(positionEye)*dFdx(st.x)-dFdx(positionEye)*dFdy(st.x);
        if(dot(along,along)>1e-20) strand=normalize(along)*sign(dFdx(st.x)*dFdy(st.y)-dFdy(st.x)*dFdx(st.y));
    }
    ContactChart contact=receiver(positionEye,normalize(normalWorld),item.emission.w>=11.?0.:item.emission.w);
    float wallVisibility=1.0;
    if(item.emission.w==2. && frame.counts.z>0.) {
        // The two perpendicular wall planes and the ceiling close off the
        // hemisphere at a junction. Keep this term out of the direct lamps.
        vec3 fromLow=positionEye-frame.low.xyz, fromHigh=frame.high.xyz-positionEye;
        vec2 nearest=abs(min(fromLow.xz,fromHigh.xz));
        vec2 facing=abs(normalize(normalWorld).xz);
        bool side=facing.x>facing.y;
        float face=side ? facing.x : facing.y;
        float wall=side ? nearest.x : nearest.y;
        float corner=side ? nearest.y : nearest.x;
        float mask=smoothstep(.65,.94,face)*(1.-smoothstep(.18,.60,wall));
        float ceilingShade=1.-smoothstep(.10,1.50,abs(fromHigh.y));
        float cornerShade=1.-smoothstep(.05,.95,corner);
        wallVisibility=1.-mask*min(.75,.46*ceilingShade+.48*cornerShade);
        // Cool the enclosing acoustic surfaces without shifting fixture colour.
        s.base*=mix(vec3(1.),vec3(.77,.82,.87),mask);
    }
    vec3 geometric=cross(dFdx(positionEye),dFdy(positionEye));
    geometric=dot(geometric,geometric)>1e-16?normalize(geometric):normalize(normalWorld);
    vec3 direct=vec3(0), reflectedRoom=vec3(0);
    float floorE=0.0, unblocked=0.0, potential=0.0;
    int tier=shadowTier();
    int flags=int(frame.counts.w);
    bool grid=frame.counts.z>2.5;
    bool bounce=(flags&4)!=0;
    bool reflection=(flags&2)!=0;
    bool sampledBounce=bounce && frame.counts.z>1.5 && (tier==3 || grid || (flags&128)!=0) &&
        all(greaterThanEqual(positionEye,frame.low.xyz-vec3(.06))) &&
        all(lessThanEqual(positionEye,frame.high.xyz+vec3(.06)));
    float floorFacing=clamp(.5-.5*n.y,0.,1.);
    bool estimateFloor=(bounce && !sampledBounce && floorFacing>0.) ||
        (reflection && frame.counts.z>0. && frame.counts.z<1.5);
    // On interactive tiers spend exact samples on the most influential practicals.
    // Every fixture still contributes its diffuse/specular energy and coarse shadow.
    uvec3 visible=uvec3(~0u);
    if(frame.probeCounts.w>0. && !estimateFloor){
        vec3 unit=(positionEye-frame.low.xyz)/(frame.high.xyz-frame.low.xyz);
        if(all(greaterThanEqual(unit,vec3(0.))) && all(lessThan(unit,vec3(1.)))){
            ivec3 cell=min(ivec3(unit*vec3(8,4,8)),ivec3(7,3,7));
            visible=frame.clusters[cell.x+8*cell.y+32*cell.z].xyz;
        }
    }
    ivec3 important=ivec3(-1);
    if(tier>0 && tier<3 && item.emission.w==3.){
        vec3 best=vec3(0.);
        for(int k=0;k<int(frame.counts.x);++k){
            if((visible[k>>5]&(1u<<(k&31)))==0u)continue;
            vec3 d=frame.lights[k].centrePower.xyz-positionEye;
            float d2=max(dot(d,d),.01);
            vec3 l=d*inversesqrt(d2);
            float flux=dot(-l,frame.lights[k].axisSpill.xyz);
            float score=max(dot(n,l),0.)*fixtureLobe(flux,frame.lights[k].shape.z)*(flux>=0.?frame.lights[k].centrePower.w:frame.lights[k].axisSpill.w)/d2;
            if(score>best.x){important=ivec3(k,important.xy);best=vec3(score,best.xy);}
            else if(score>best.y){important.yz=ivec2(k,important.y);best.yz=vec2(score,best.y);}
            else if(score>best.z){important.z=k;best.z=score;}
        }
    }
    for(int i=0;i<int(frame.counts.x);++i){
        if((visible[i>>5]&(1u<<(i&31)))==0u)continue;
        Light light=frame.lights[i];
        vec3 delta=light.centrePower.xyz-positionEye;
        float d2=max(dot(delta,delta),.0001);
        vec3 l=delta*inversesqrt(d2);
        float c=dot(-l,light.axisSpill.xyz);
        float flux=c>=0.0?light.centrePower.w:light.axisSpill.w;
        if(flux>0.){
            float core=light.shape.y>0.?light.shape.y*pow(max(c,0.),8.):0.;
            vec3 tint=light.tint.rgb*mix(vec3(1.),vec3(1.12,1.02,.77),core);
            vec3 energy=tint*(flux*(1.+.45*core)*fixtureLobe(c,light.shape.z)/(stagePi*max(.64,d2)));
            float ndotl=max(dot(n,l),0.);
            float weight=dot(energy,vec3(.21,.72,.07))*(.12+.88*ndotl);
            float open=fixtureVisibility(i,-delta,skin?tissue:geometric,light.shape.x);
            if(tier>=2)open=min(open,nearVisibility(contact,l));
            if(light.shape.w>0. && open>0.)
                open=min(open,skinVisibility(int(light.shape.w),-delta,item.relativeWorld[0].w<0.));
            if(tier<3 && open>0.)open=min(open,propVisibility(positionEye,l,sqrt(d2),item.relativeWorld[0].w));
            bool detailed=tier==3 || (tier==2&&any(equal(ivec3(i),important))) || (tier==1&&i==important.x);
            if(detailed && item.emission.w==3. && frame.low.w>0. && open>0. && ndotl>0.){
#ifdef HARDWARE_RAYS
                vec3 local=positionEye-frame.low.xyz;
                float bias=clamp(length(local)*1.0e-6,.00008,.0004)*(2.-ndotl);
                vec3 shift=geometric*(dot(geometric,l)>=0.?bias:-bias);
                open=min(open,equipmentDirect(local+shift,delta-shift,light.axisSpill.xyz,i));
#else
                open=min(open,equipmentDirect(positionEye-frame.low.xyz+normalize(normalWorld)*.0015,
                                              delta,light.axisSpill.xyz,i));
#endif
            }
            if(open>0. && (ndotl>0. || item.emission.w>=11.))direct+=open*characterDirect(s,n,v,l,energy,item.emission.w,strand,diffusion);
            unblocked+=weight*open;
            potential+=weight;
        }
        if(estimateFloor){
            vec3 d=light.centrePower.xyz-vec3(positionEye.x,frame.low.y,positionEye.z);
            float r2=max(dot(d,d),.64);
            vec3 lf=d*inversesqrt(r2);
            float angle=dot(-lf,light.axisSpill.xyz);
            if(angle>0.)floorE+=light.centrePower.w*fixtureLobe(angle,light.shape.z)*max(lf.y,0.)/(stagePi*r2);
        }
    }
    // The default live view keeps the floor estimate. Explicit probe modes
    // use the same cached diffuse lighting across viewport quality tiers.
    vec3 incident=frame.ambient.w>0.?frame.ambient.rgb:vec3(.30);
    if(frame.dome.z>0.) {
        vec3 normal=panoramaDirection(n,frame.dome.x,frame.dome.y);
        incident+=domeBands(normal,1.,1.)*(stagePi*frame.dome.z);
    }
    if(sampledBounce){
        vec3 receiver=clamp(positionEye,frame.low.xyz+vec3(.01),frame.high.xyz-vec3(.01));
        incident+=(grid?roomGridDiffuse(receiver,n):roomDiffuse(receiver,n))*(.30*stagePi);
    }else if(bounce){
        incident+=vec3(.28,.255,.22)*floorE*floorFacing;
    }
    if(frame.counts.x==0.0 && frame.ambient.w==0.){
        direct=characterDirect(s,n,v,normalize(vec3(-.45,.8,.35)),vec3(2.2),item.emission.w,strand,diffusion);
    }else if(frame.counts.z>0.0 && (int(frame.counts.w)&2)!=0){
        // A box-projected room probe approximates diffuse floor, dark walls and ceiling.
        // Fixture highlights themselves are already included in the direct GGX term.
        vec3 ray=reflect(-v,n);
        vec3 safe=vec3(abs(ray.x)<1e-5?1e-5:ray.x,abs(ray.y)<1e-5?1e-5:ray.y,abs(ray.z)<1e-5?1e-5:ray.z);
        vec3 farT=max((frame.low.xyz-positionEye)/safe,(frame.high.xyz-positionEye)/safe);
        float hit=min(farT.x,min(farT.y,farT.z));
        vec3 at=positionEye+ray*max(hit,0.0);
        float blur=max(.04,s.rough*s.rough*(frame.high.y-frame.low.y));
        float floorWeight=1.0-smoothstep(0.0,blur,abs(at.y-frame.low.y));
        vec3 room=frame.counts.z>1.5?probeRadiance(at-.5*(frame.low.xyz+frame.high.xyz),s.rough):
                  mix(frame.ambient.w>0.?frame.ambient.rgb/stagePi:vec3(.12,.13,.14),vec3(.28,.255,.22)*floorE/stagePi,floorWeight);
        reflectedRoom=room*probeFresnel(mix(vec3(.04),s.base,s.metal),dot(n,v),s.rough)*(1.0-.45*s.rough);
    }
    float openness=potential>1e-5?clamp(unblocked/potential,0.,1.):1.;
    float roomAmbient=(int(frame.counts.w)&8)!=0?mix(.23,1.,openness):1.;
    float localAmbient=contact.ambient;
    if(item.emission.w==3. && (int(frame.counts.w)&16)!=0)
        localAmbient=equipmentFill(positionEye,n);
    float specAmbient=mix(1.,localAmbient,s.rough);
    if(tier>0 && item.emission.w==3. && frame.low.w>0.){
        vec4 environment=equipmentEnvironment(positionEye-frame.low.xyz+n*.003,n,v,s.rough,mix(vec3(.04),s.base,s.metal));
        localAmbient=min(localAmbient,environment.a);
        if(frame.counts.z>1.5 && (int(frame.counts.w)&2)!=0){
            reflectedRoom=environment.rgb;
            specAmbient=1.;
        }
    }
    if(frame.probeCounts.x>0.) {
        vec3 diffuseProbe,specProbe;
        float roughness=s.rough*s.rough;
        localHdr(n,reflect(-v,n),roughness,diffuseProbe,specProbe);
        incident+=diffuseProbe*stagePi;
        vec3 f0=mix(vec3(.04),s.base,s.metal);
        reflectedRoom+=specProbe*probeFresnel(f0,dot(n,v),s.rough)*(1.-.45*roughness)*s.occlusion;
    }
    incident*=min(roomAmbient,localAmbient)*wallVisibility;
    reflectedRoom*=specAmbient*mix(wallVisibility,1.,.25);
    if(frame.dome.z>0. && frame.dome.w>0.)
        reflectedRoom+=domeReflection(s,n,v)*min(roomAmbient,specAmbient)*mix(wallVisibility,1.,.25);
    float visibility=item.emission.w==1.?groundVisibility(positionEye,n):1.0;
    if(skin)reflectedRoom*=.36;
    vec3 indirect=stageIndirect(s,incident);
    vec3 color=(direct+indirect+reflectedRoom)*visibility+s.emission;
    if(debugView==1)color=vec3(openness*visibility);
    if(debugView==5)color=direct*visibility;
    if(debugView==6)color=indirect*visibility;
    if(debugView==7)color=reflectedRoom*visibility;
    result=vec4(color,alpha);
}
