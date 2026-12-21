// Draw a camera-relative radiance panorama ahead of the opaque scene pass.
#include "Ui3DViewRenderer.h"
#include "../../shaders/Ui3DPanoramaFragSpirv.h"

namespace Upp { namespace Ui3DInternal {

bool ViewContent::PreparePanorama(GpuDevice& device,const Scene3DEnvironment& env,
                                  GpuFormat format,GpuTextureId& texture,String& error)
{
    if(!EnsureTexture(device,env.background?env.background:env.panorama,texture,error,false))
        return false;
    if(!panorama_shader.IsValid()) {
        GpuShaderDesc shader;
        shader.stage=GpuShaderStage::Fragment;
        shader.format=GpuShaderFormat::SpirV;
        shader.code=String(reinterpret_cast<const char*>(kUi3DPanoramaFragment),
                           sizeof(kUi3DPanoramaFragment));
        shader.label="Scene-linear RGBE panorama";
        if(!Result(device,device.CreateShader(shader,panorama_shader),"create HDR panorama shader",error))
            return false;
    }
    if(!panorama_pipeline.IsValid() || panorama_format!=format) {
        GpuPipelineDesc desc;
        desc.color_format=format;
        desc.depth_format=GpuFormat::D32F;
        desc.depth_test=false;
        desc.depth_write=false;
        desc.vertex_shader=resolve_vertex_shader;
        desc.fragment_shader=panorama_shader;
        desc.vertex_layout=GpuVertexLayout::Position2Uv2Color4F;
        desc.parameter_bytes=48;
        desc.sampled_texture_count=1;
        desc.sampler_filter=GpuSamplerFilter::Nearest;
        desc.label="HDR panorama background";
        GpuPipelineId next;
        if(!Result(device,device.CreatePipeline(desc,next),"create HDR panorama pipeline",error))
            return false;
        if(panorama_pipeline.IsValid()) device.DestroyPipeline(panorama_pipeline);
        panorama_pipeline=next;
        panorama_format=format;
    }
    // Resolve and panorama use the same top-down clip-space triangle.
    return EnsureFullscreenTriangle(device,error);
}

bool ViewContent::DrawPanorama(GpuDevice& device,GpuCommandListId command,GpuTextureId texture,
                               const Scene3DEnvironment& env,const GpuFrameInfo& target,String& error)
{
    const auto& camera=state->camera;
    Scene3DVec3 right,up,forward;
    camera.GetBasis(right,up,forward);
    Scene3DRay upper_left,upper_right,lower_left;
    if(!camera.WorldRay({0,0},target.size,upper_left)||
       !camera.WorldRay({double(target.size.cx),0},target.size,upper_right)||
       !camera.WorldRay({0,double(target.size.cy)},target.size,lower_left)) {
        error="The HDR panorama needs a valid view camera.";
        return false;
    }
    // A constant camera-forward plane recovers perspective-correct directions
    // from normalized corner rays. Orthographic rays remain parallel.
    const auto plane=[&](const Scene3DRay& ray){return ray.direction/ray.direction.Dot(forward);};
    const auto origin=plane(upper_left), across=plane(upper_right)-origin, down=plane(lower_left)-origin;
    const float parameters[12]={
        float(origin.x),float(origin.y),float(origin.z),float(env.background?env.background_yaw:env.yaw),
        float(across.x),float(across.y),float(across.z),float(env.background?env.background_exposure:env.exposure),
        float(down.x),float(down.y),float(down.z),target.color_format==GpuFormat::RGBA16F?0.f:1.f
    };
    return Result(device,device.SetPipeline(command,panorama_pipeline),"bind HDR panorama pipeline",error) &&
           Result(device,device.SetVertexBuffer(command,resolve_vertices),"bind panorama triangle",error) &&
           Result(device,device.SetSampledTexture(command,0,texture),"bind HDR radiance texture",error) &&
           Result(device,device.SetGraphicsParameters(command,parameters,sizeof(parameters)),"bind panorama view rays",error) &&
           Result(device,device.Draw(command,3),"draw HDR panorama before scene geometry",error);
}

} }
