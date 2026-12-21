#version 450
layout(set=0,binding=0) uniform sampler2D currentFrame;
layout(set=0,binding=1) uniform sampler2D previousMean;
layout(set=0,binding=2) uniform sampler2D currentDepth;
layout(set=0,binding=3) uniform sampler2D previousDepth;
layout(push_constant) uniform Accumulation {
    mat4 previousClip;
    vec4 policy;
} history;
layout(location=0) out vec4 color;

float depthAt(sampler2D image, ivec2 p) {
    return texelFetch(image,p,0).r;
}
void main(){
    ivec2 p=ivec2(gl_FragCoord.xy);
    vec4 current=texelFetch(currentFrame,p,0);
    if(history.policy.y==0.){
        color=mix(texelFetch(previousMean,p,0),current,history.policy.x);
        return;
    }
    color=current;
    float z=depthAt(currentDepth,p);
    if(z<=0.)return;
    ivec2 size=textureSize(currentFrame,0);
    vec4 clip=history.previousClip*vec4(2.*gl_FragCoord.xy/vec2(size)-1.,z,1.);
    if(clip.w<=0.)return;
    vec3 ndc=clip.xyz/clip.w;
    vec2 uv=(ndc.xy*.5+.5)*vec2(size);
    if(any(lessThan(uv,vec2(0)))||any(greaterThanEqual(uv,vec2(size)))||ndc.z<=0.||ndc.z>1.)return;
    ivec2 q=ivec2(uv);
    float prior=depthAt(previousDepth,q);
    float tolerance=history.policy.z>0.?.003*history.policy.z:.003*ndc.z;
    if(prior<=0.||abs(prior-ndc.z)>max(2./16777215.,tolerance))return;
    // Bound the previous radiance by the visible surface neighbourhood.
    vec3 lo=current.rgb,hi=lo;
    for(int j=-1;j<=1;j++)for(int i=-1;i<=1;i++){
        ivec2 at=clamp(p+ivec2(i,j),ivec2(0),size-1);
        if(abs(depthAt(currentDepth,at)-z)>max(2./16777215.,tolerance*2.))continue;
        vec3 c=texelFetch(currentFrame,at,0).rgb;
        lo=min(lo,c);hi=max(hi,c);
    }
    float confidence=.75/(1.+.12*length(uv-gl_FragCoord.xy));
    color.rgb=mix(current.rgb,clamp(texelFetch(previousMean,q,0).rgb,lo,hi),confidence);
}
