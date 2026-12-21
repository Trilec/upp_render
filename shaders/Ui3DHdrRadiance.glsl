// RGBE must be decoded before interpolation. Longitude wraps; latitude clamps.
vec3 unpackRgbe(sampler2D radianceMap,ivec2 p,ivec2 size)
{
    p.x=(p.x%size.x+size.x)%size.x;
    p.y=clamp(p.y,0,size.y-1);
    vec4 q=round(texelFetch(radianceMap,p,0)*255.);
    if(q.a<=0.)return vec3(0);
    // Keep extreme malformed RGBE data finite through interpolation and the
    // float working attachment. The power-of-two decode is lossless otherwise.
    return min((q.rgb+vec3(.5))*exp2(q.a-136.),vec3(65504.));
}

vec3 panoramaDirection(vec3 d,float c,float s)
{
    return vec3(c*d.x+s*d.z,d.y,-s*d.x+c*d.z);
}

vec3 samplePanorama(sampler2D radianceMap,vec3 direction)
{
    const float pi=3.141592653589793;
    float longitude=abs(direction.x)+abs(direction.z)>1e-6 ? atan(direction.x,-direction.z) : 0.;
    vec2 uv=vec2(.5+longitude/(2.*pi),
                 .5-asin(clamp(direction.y,-1.,1.))/pi);
    ivec2 size=textureSize(radianceMap,0);
    vec2 at=uv*vec2(size)-.5;
    ivec2 p=ivec2(floor(at));
    vec2 f=fract(at);
    vec3 a=mix(unpackRgbe(radianceMap,p,size),unpackRgbe(radianceMap,p+ivec2(1,0),size),f.x);
    vec3 b=mix(unpackRgbe(radianceMap,p+ivec2(0,1),size),unpackRgbe(radianceMap,p+ivec2(1,1),size),f.x);
    return mix(a,b,f.y);
}
