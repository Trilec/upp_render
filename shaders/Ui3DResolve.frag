#version 450
// The material viewport retains linear highlight energy until this final pass.
layout(set=0,binding=0) uniform sampler2D color_texture;
layout(set=0,binding=1) uniform sampler2D encoded_depth;
layout(push_constant) uniform Resolve {
    float tone_map;
    float encode_srgb;
    float glow;
    float final_quality;
    float exposure_gain;
    float ambient_occlusion;
    float near_clip;
    float far_clip;
    float view_half_width;
    float view_half_height;
    float orthographic;
} policy;
layout(location=0) in vec2 texcoord;
layout(location=1) in vec4 vertex_color;
layout(location=0) out vec4 fragment_color;

vec3 encode_srgb(vec3 value)
{
    vec3 low=value*12.92;
    vec3 high=1.055*pow(max(value,vec3(0.0)),vec3(1.0/2.4))-0.055;
    return mix(high,low,lessThanEqual(value,vec3(0.0031308)));
}

vec3 bright(vec2 uv)
{
    vec3 c=max(texture(color_texture,uv).rgb,vec3(0));
    float luminance=dot(c,vec3(.2126,.7152,.0722));
    return c*(max(luminance-1.5,0.0)/max(luminance,.0001));
}

vec3 cross_highlights(vec2 step_uv)
{
    vec2 x = vec2(step_uv.x, 0), y = vec2(0, step_uv.y);
    return bright(texcoord+x)+bright(texcoord-x)+bright(texcoord+y)+bright(texcoord-y);
}

vec3 corner_highlights(vec2 step_uv)
{
    vec2 opposite = vec2(step_uv.x,-step_uv.y);
    return bright(texcoord+step_uv)+bright(texcoord-step_uv)+
           bright(texcoord+opposite)+bright(texcoord-opposite);
}

vec3 lens_glow(bool final_quality)
{
    // A small, normalized binomial kernel. Angular size stays proportional
    // to the image height, so changing the review resolution preserves the look.
    ivec2 size=textureSize(color_texture,0);
    vec2 step_uv=max(1.0,float(size.y)/300.0)/vec2(size);
    if(!final_quality) {
        // Redistribute the eight off-axis taps while preserving all five
        // binomial weights along horizontal and vertical highlight edges.
        return (20.0*bright(texcoord)+24.0*cross_highlights(step_uv)+
                20.0*corner_highlights(step_uv)+14.0*cross_highlights(2.0*step_uv)+
                corner_highlights(2.0*step_uv))/256.0;
    }
    const float weights[5]=float[5](1.,4.,6.,4.,1.);
    vec3 sum=vec3(0);
    for(int y=-2;y<=2;++y)
        for(int x=-2;x<=2;++x)
            sum+=weights[x+2]*weights[y+2]*bright(texcoord+vec2(x,y)*step_uv);
    return sum/256.;
}

// Positions are reconstructed in view space so planar regions stay bright
// while nearby geometry screens off the visible hemisphere.
vec3 view_position(ivec2 pixel, ivec2 size)
{
    if(any(lessThan(pixel,ivec2(0))) || any(greaterThanEqual(pixel,size))) return vec3(0);
    uvec3 bytes=uvec3(round(texelFetch(encoded_depth,pixel,0).rgb*255.0));
    uint packed=bytes.x|(bytes.y<<8)|(bytes.z<<16);
    if(packed==0u) return vec3(0);
    float reverse_z=float(packed)/16777215.0;
    bool ortho=policy.orthographic>0.5;
    float z=ortho?mix(policy.far_clip,policy.near_clip,reverse_z):
        policy.near_clip/(reverse_z+(1.0-reverse_z)*policy.near_clip/policy.far_clip);
    vec2 screen=2.0*(vec2(pixel)+0.5)/vec2(size)-1.0;
    return vec3(screen*vec2(policy.view_half_width,policy.view_half_height)*(ortho?1.0:z),z);
}

vec3 near_tangent(vec3 centre, vec3 positive, vec3 negative)
{
    if(negative.z<=0.0 || (positive.z>0.0 && abs(positive.z-centre.z)<abs(negative.z-centre.z)))
        return positive.z>0.0?positive-centre:vec3(0);
    return centre-negative;
}

float screen_visibility(ivec2 pixel, ivec2 size, vec3 centre)
{
    vec3 dx=near_tangent(centre,view_position(pixel+ivec2(1,0),size),view_position(pixel-ivec2(1,0),size));
    vec3 dy=near_tangent(centre,view_position(pixel+ivec2(0,1),size),view_position(pixel-ivec2(0,1),size));
    vec3 direction=cross(dx,dy);
    vec3 normal=dot(direction,direction)>1e-22?normalize(direction):vec3(0,0,-1);
    if(normal.z>0.0) normal=-normal;
    const ivec2 ring[8]=ivec2[8](ivec2(1,0),ivec2(1,1),ivec2(0,1),ivec2(-1,1),
        ivec2(-1,0),ivec2(-1,-1),ivec2(0,-1),ivec2(1,-1));
    int radius_px=clamp(int(float(size.y)*0.013),4,28);
    float radius=3.6*float(radius_px)*policy.view_half_height/float(size.y)*
                 (policy.orthographic>0.5?1.0:centre.z);
    float sum=0.0;
    for(int i=0;i<8;++i) for(int scale=1;scale<=2;++scale) {
        vec3 sample_position=view_position(pixel+ring[i]*max(2,radius_px*scale/2),size);
        vec3 delta=sample_position-centre;
        float distance=length(delta);
        if(sample_position.z>0.0 && distance>1e-8) {
            float angle=dot(normal,delta)/distance;
            sum+=smoothstep(0.09,0.58,angle)*(1.0-smoothstep(radius*0.18,radius,distance));
        }
    }
    return clamp(1.0-2.25*sum/16.0,0.12,1.0);
}

void main()
{
    vec4 color=texture(color_texture,texcoord)*vertex_color;
    vec3 radiance=max(color.rgb,vec3(0));
    if(policy.tone_map>0.5 && policy.glow>0.0)
        radiance+=policy.glow*lens_glow(policy.final_quality>0.5);
    // Exposure acts on the assembled scene, including optical glow.
    radiance*=policy.exposure_gain;
    color.rgb=policy.tone_map>0.5?radiance/(vec3(1)+radiance):radiance;
    if(policy.ambient_occlusion>0.5) {
        ivec2 size=textureSize(encoded_depth,0);
        ivec2 pixel=ivec2(gl_FragCoord.xy);
        vec3 centre=view_position(pixel,size);
        if(centre.z>0.0) {
            float visibility=screen_visibility(pixel,size,centre);
            if(policy.ambient_occlusion<1.5) color.rgb=vec3(visibility);
            else color.rgb*=mix(1.0,visibility,clamp(policy.ambient_occlusion-2.0,0.0,1.0));
        }
    }
    if(policy.encode_srgb>0.5) color.rgb=encode_srgb(color.rgb);
    fragment_color=color;
}
