#version 450
#extension GL_GOOGLE_include_directive : require
#include "Ui3DPhysicalLayout.glsl"
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 uv;
layout(location=3) in vec4 color;
layout(location=0) out vec3 positionEye;
layout(location=1) out vec3 normalWorld;
layout(location=2) out vec2 st;
layout(location=3) out vec4 vertexColor;
void main(){
    gl_Position=pc.mvp*vec4(position,1.0);
    positionEye=(frame.objects[int(pc.n0.w)].relativeWorld*vec4(position,1)).xyz;
    normalWorld=mat3(pc.n0.xyz,pc.n1.xyz,pc.n2.xyz)*normal;
    st=vec2(uv.x,1.0-uv.y);
    vertexColor=color*pc.tint;
    Instance item=frame.objects[int(pc.n0.w)];
    if(item.emission.w==23.) {
        vec3 t=normalize(normalWorld),v=normalize(-positionEye);
        vec3 side=cross(t,v);
        side/=max(length(side),1e-6);
        vec3 row=vec3(pc.mvp[0].y,pc.mvp[1].y,pc.mvp[2].y);
        float pixel=2.*abs(gl_Position.w)/max(1.,length(row)*pc.tint.a);
        float width=color.a*.01;
        vec3 offset=side*((uv.x-.5)*(width+pixel));
        gl_Position+=pc.mvp*vec4(transpose(mat3(pc.n0.xyz,pc.n1.xyz,pc.n2.xyz))*offset,0.);
        vertexColor.a=width/(width+pixel);
        // Evaluate lights per curve sample to keep cost independent of overdraw.
        // The exporter integrates the groom and skull into three optical depth
        // volumes. Interpolate their transmittance in the moving head frame.
        float fill=floor(.5*uv.y);
        float s=uv.y-2.*fill;
        float mel=color.r*32.*(1.15-.35*s);
        vec3 base=exp(-mel*vec3(.396,.667,1.338))*mix(.44,.86,s);
        base=mix(base,vec3(.002,.00175,.0016)+base*.055,smoothstep(5.,10.,mel));
        vec3 trans=vec3(color.g,color.b,fill/255.);
        vec3 light=base*frame.ambient.rgb;
        mat3 local=transpose(mat3(pc.n0.xyz,pc.n1.xyz,pc.n2.xyz));
        for(int i=0;i<int(frame.counts.x);++i) {
            Light lamp=frame.lights[i];
            vec3 d=lamp.centrePower.xyz-positionEye;
            vec3 l=d*inversesqrt(max(.0001,dot(d,d)));
            float c=dot(-l,lamp.axisSpill.xyz);
            float flux=c>=0.?lamp.centrePower.w:lamp.axisSpill.w;
            vec3 energy=lamp.tint.rgb*(flux*fixtureLobe(c,lamp.shape.z)/(3.14159265*max(.64,dot(d,d))));
            vec3 dir=normalize(local*l);
            vec3 weight=max(vec3(0.),vec3(dot(dir,vec3(-.48642,.529919,.69468)),
                dot(dir,vec3(.24321,.34202,-.907673)),dot(dir,vec3(.641222,-.069756,.764178))));
            weight*=weight;
            float visibility=dot(weight,trans)/max(.001,weight.x+weight.y+weight.z);
            // Grazing light passes through the short chord of perimeter hairs.
            float back=max(0.,-dot(v,l));
            float cone=dot(t,l)+dot(t,v);
            vec3 through=exp(-mel*vec3(.123,.207,.415))*back*back*back*exp(-4.*cone*cone);
            // Approximate diffuse return from neighbouring fibres. Limit
            // the series by the intercepted energy and attenuate each bounce
            // by the melanin-dependent strand reflectance.
            float blocked=1.-clamp(visibility,0.,1.);
            vec3 albedo=clamp(base,vec3(0.),vec3(.9));
            vec3 retention=.5*albedo*blocked;
            vec3 diffuse=albedo*retention*(1.+retention);
            float projected=sqrt(max(0.,1.-dot(t,l)*dot(t,l)));
            light+=fibreResponse(base,item.factors.y,t,v,l,energy)*mix(.06,1.,visibility)
                  +energy*(through*(.17*visibility)+diffuse*(projected/3.14159265));
        }
        if(frame.counts.x==0. && frame.ambient.w==0.)
            light+=fibreResponse(base,item.factors.y,t,v,normalize(vec3(-.45,.8,.35)),vec3(2.2));
        vertexColor.rgb=light;
    }
}
