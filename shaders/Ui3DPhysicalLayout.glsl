// Per-frame data uses camera-relative positions to retain precision far from origin.
// Four vec4 per light/instance; dimensions, distances and offsets are in metres.
struct Light {vec4 centrePower;vec4 axisSpill;vec4 tint;vec4 shape;};
struct Caster {vec4 floorRadius;vec4 radiusHeight;};
struct Instance {mat4 relativeWorld;vec4 factors;vec4 emission;};
struct HdrProbe {vec4 centreInvRadius;vec4 bands[9];};
layout(std430,set=0,binding=8) readonly buffer Frame {
    vec4 counts;  // lights, contact bounds, room present
    vec4 low;
    vec4 high;
    vec4 clearance; // nx,ny,nz and stable metres per texel
    vec4 ambient; // RGB linear world irradiance, w selects authored stage policy (including black).
    vec4 dome; // Inverse-yaw cosine and sine, exposure, panorama present.
    vec4 domeDiffuse[9]; // Cosine-convolved SH normalized by pi.
    Light lights[96]; // Scene3DMaxPanelLights
    Caster casters[48];
    vec4 propBounds[128]; // Centre/inverse radius pairs for interactive moving casters.
    vec4 propGroups[16]; // Centre/half extent pairs, eight proxies per group.
    vec4 probeCounts;
    HdrProbe probes[8];
    uvec4 clusters[256]; // 8 x 4 x 8 world cells, three 32-bit light masks
    Instance objects[];
} frame;
layout(push_constant) uniform Params {mat4 mvp;vec4 n0;vec4 n1;vec4 n2;vec4 tint;} pc;
float fixtureLobe(float c,float focus){
    // Normalize the front lobe against the Lambertian fixture at an equal flux.
    return focus>0.&&c>0. ? (.5*focus+1.)*pow(c,focus)*c : abs(c);
}

vec3 fibreResponse(vec3 base,float rough,vec3 strand,vec3 v,vec3 l,vec3 energy){
    float tl=clamp(dot(strand,l),-1.,1.);
    float tv=clamp(dot(strand,v),-1.,1.);
    float angle=asin(tl)+asin(tv);
    // Separate the azimuthal reflection from tinted forward transmission.
    float phi=clamp((dot(v,l)-tv*tl)*inversesqrt(max(.0001,(1.-tv*tv)*(1.-tl*tl))),-1.,1.);
    float azimuth=sqrt(.5+.5*phi);
    float width=max(.13,rough*.53);
    vec2 x=(angle+vec2(.12,-.23))/vec2(width,width*1.8);
    vec2 lobes=exp(-.5*x*x);
    vec3 fibre=base+.055*lobes.x*azimuth+sqrt(base)*(.12+.17*(1.-azimuth))*lobes.y;
    return energy*sqrt(max(0.,1.-tl*tl))*fibre/3.14159265;
}
