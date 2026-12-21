#version 450
// Attachment is sRGB: hardware blends in linear space and encodes once.
layout(push_constant) uniform MeshParameters {
    mat4 mvp;
    vec4 normal0; // w: 0 unlit / 1 lit; edge shader also -1 helper / 2 overlay.
    vec4 normal1; // w: independent object opacity.
    vec4 normal2; // w: -2 opaque / -1 blend / otherwise mask cutoff.
    vec4 tint;    // linear base-color factor, including material alpha.
} parameters;
layout(set=0,binding=0) uniform sampler2D color_texture;
layout(location=0) in vec4 vertex_color;
layout(location=1) in vec3 world_normal;
layout(location=2) in vec2 texcoord;
layout(location=3) in vec3 local_position;
layout(location=0) out vec4 fragment_color;

float coverage(float material_alpha)
{
    float mode=parameters.normal2.w;
    if(mode>=0.0 && material_alpha<mode) discard;
    float resolved=mode>-1.5 && mode<0.0?material_alpha:1.0;
    float result=clamp(resolved*parameters.normal1.w,0.0,1.0);
    if(result<=0.0) discard;
    return result;
}
vec3 lit_color(vec3 rgb, vec3 n)
{
    float key=max(dot(n,normalize(vec3(-0.45,0.8,0.35))),0.0);
    float fill=max(dot(n,normalize(vec3(0.8,0.2,-0.2))),0.0);
    return rgb*(0.24+0.66*key+0.10*fill);
}

void main()
{
    vec4 sampled=texture(color_texture,vec2(texcoord.x,1.0-texcoord.y));
    vec4 base=sampled*vertex_color;
    float alpha=coverage(base.a);
    int mode=int(parameters.normal0.w);
    if(mode==-3) {
        // The RHI exposes attachment-only depth. Store 24 bits of reverse-Z
        // in a sampled linear colour attachment, with zero reserved for background.
        if(alpha<0.35) discard;
        uint d=max(1u,uint(round(clamp(gl_FragCoord.z,0.0,1.0)*16777215.0)));
        fragment_color=vec4(float(d&255u),float((d>>8)&255u),float(d>>16),255.0)/255.0;
        return;
    }
    vec3 n=world_normal*inversesqrt(max(dot(world_normal,world_normal),1e-20));
    if(mode==9) {
        vec3 geometric=cross(dFdx(local_position),dFdy(local_position));
        geometric=mat3(parameters.normal0.xyz,parameters.normal1.xyz,parameters.normal2.xyz)*geometric;
        if(dot(geometric,n)<0.0) geometric=-geometric;
        if(dot(geometric,geometric)>1e-20) n=normalize(geometric);
    }
    if(!gl_FrontFacing) n=-n;
    vec3 rgb=base.rgb;
    if(mode==1) rgb=lit_color(rgb,n);
    else if(mode>=4 && mode<=6) rgb=vec3(rgb[mode-4]);
    else if(mode==7) rgb=0.5+0.5*n;
    else if(mode==11) {
        // Linear equivalent of the warm sRGB clay used in the inspection palette.
        vec3 studio=normalize(vec3(-0.30,0.56,0.77));
        float highlight=0.10*pow(max(dot(n,studio),0.0),32.0);
        rgb=lit_color(vec3(.392,.296,.198),n)+vec3(highlight);
    }
    else if(mode>=8) rgb=lit_color(vec3(.58,.60,.63),n);
    fragment_color=vec4(rgb,alpha);
}
