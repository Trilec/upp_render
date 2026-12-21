#version 450
#extension GL_GOOGLE_include_directive : require
#include "Ui3DHdrRadiance.glsl"
// RGBE channels are integer-valued radiance components stored in linear RGBA8.
// Filter decoded radiance across the wrap seam, not encoded RGBE bytes.
layout(set=0,binding=0) uniform sampler2D radiance_map;
layout(push_constant) uniform Panorama {
    vec4 upper_left_yaw;
    vec4 horizontal_exposure;
    vec4 vertical_tonemap;
} pano;
layout(location=0) in vec2 texcoord;
layout(location=1) in vec4 vertex_color;
layout(location=0) out vec4 fragment_color;

void main()
{
    vec3 ray=normalize(pano.upper_left_yaw.xyz+texcoord.x*pano.horizontal_exposure.xyz+
                       texcoord.y*pano.vertical_tonemap.xyz);
    float yaw=pano.upper_left_yaw.w;
    vec3 direction=panoramaDirection(ray,cos(yaw),sin(yaw));
    vec3 colour=min(samplePanorama(radiance_map,direction)*pano.horizontal_exposure.w,vec3(65504.));
    if(pano.vertical_tonemap.w>.5)colour=colour/(vec3(1)+colour);
    fragment_color=vec4(colour,1)*vertex_color;
}
