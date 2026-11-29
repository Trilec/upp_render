#include "Ui3DViewRenderer.h"
#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace Upp { namespace Ui3DInternal {
Scene3DMatrix GpuViewProjection::LocalToClip(const Scene3DMatrix& world,const Scene3DVec3& origin) const
{
    auto relative=world;
    const auto offset=world.TransformVector(origin)+Scene3DVec3{
        world.m[12]-eye.x,world.m[13]-eye.y,world.m[14]-eye.z};
    relative.m[12]=offset.x;
    relative.m[13]=offset.y;
    relative.m[14]=offset.z;
    return from_eye*relative;
}

MeshParameters ViewContent::Parameters(const Scene3DMatrix& mvp,const Scene3DMatrix& inverse,
    float r,float g,float b,float a,float opacity,const Scene3DMaterial& material,bool lighting) const
{
    MeshParameters parameters{};
    for(int i=0;i<16;++i) parameters.mvp[i]=(float)mvp.m[i];
    for(int column=0;column<3;++column) for(int row=0;row<3;++row)
        parameters.normal[column*4+row]=(float)inverse.m[row*4+column];
    parameters.normal[3]=lighting && !material.unlit?1.f:0.f;
    parameters.normal[7]=opacity;
    parameters.normal[11]=material.alpha_mode==Scene3DAlphaMode::Opaque?-2.f:
        material.alpha_mode==Scene3DAlphaMode::Blend?-1.f:material.alpha_cutoff;
    parameters.tint[0]=r; parameters.tint[1]=g; parameters.tint[2]=b; parameters.tint[3]=a;
    return parameters;
}

bool ViewContent::Render(GpuDevice& device,const GpuFrameInfo& frame,String& error)
{
    state->stats.splat_sort_us_last_frame=0;
    state->stats.global_splat_order=false;
    state->stats.splat_draws_last_frame=state->stats.splats_last_frame=0;
    if(!EnsureDepth(device,frame.size,error) || !EnsureShaders(device,error)) return false;
    GpuFrameInfo target;
    if(!EnsureTarget(device,frame,target,error) || !EnsureDecorations(device,frame.size,error)) return false;
    const bool show_origin = state->options.show_grid && state->options.show_grid_origin;
    if(show_origin && !EnsureGridOrigin(device, frame.size, error)) return false;
    const bool derived_display=!state->tool_preview_scene && bool(state->display_scene);
    const auto scene=derived_display ? state->display_scene : state->GetRenderScene();
    if(cached_scene!=scene) {
        PruneSplats(device,scene);
        std::set<const Scene3DMesh*> used_meshes;
        std::set<const Scene3DTexture*> used_textures;
        if(scene) for(const auto& object:scene->GetObjects()) if(object.visible && object.mesh && object.opacity>0) {
            used_meshes.insert(object.mesh.get());
            if(object.viewport_coarse_mesh) used_meshes.insert(object.viewport_coarse_mesh.get());
            if(object.material.color_texture) used_textures.insert(object.material.color_texture.get());
        }
        for(auto it=meshes.begin();it!=meshes.end();) {
            if(used_meshes.find(it->first)==used_meshes.end()) {
                ReleaseMesh(device,it->second); it=meshes.erase(it);
            }
            else ++it;
        }
        for(auto it=textures.begin();it!=textures.end();) {
            if(used_textures.find(it->first)==used_textures.end()) {
                device.DestroyTexture(it->second.texture);
                state->stats.resident_texture_bytes-=it->second.source->GetPixels().size();
                it=textures.erase(it);
            }
            else ++it;
        }
        cached_scene=scene;
        state->stats.resident_meshes=(int)meshes.size();
        state->stats.resident_textures=(int)textures.size();
    }
    GpuTextureId neutral;
    if(!EnsureTexture(device,{},neutral,error)) return false;
    struct Entry {
        const Scene3DObject* object;
        const Scene3DMesh* mesh;
        GpuTextureId texture;
        GpuPipelineId pipeline;
        double depth;
    };
    std::vector<Entry> opaque,blended;
    std::vector<GaussianDraw> gaussians;
    std::vector<const Scene3DObject*> resident_splats;
    std::vector<std::pair<const Scene3DObject*,const Scene3DMesh*>> meshes_in_view;
    int mesh_triangles=0, coarse_mesh_draws=0;
    const auto view_projection=state->camera.GetViewProjection(frame.size);
    uint64 demanded=0;
    Scene3DVec3 right,up,forward;
    state->camera.GetBasis(right,up,forward);
    const auto eye=state->camera.GetEye();
    const GpuViewProjection gpu_projection{state->camera.GetEyeRelativeViewProjection(frame.size,true),eye};
    const int kind=state->options.wireframe?1:0;
    if(selection_revision!=state->selection_revision) {
        selected.Clear(); for(const String& id:state->selection) selected.FindAdd(id);
        selection_revision=state->selection_revision;
    }
    const auto selected_mesh = [&](const Scene3DObject& object) {
        const String& id = derived_display && !object.viewport_selection_id.IsEmpty()
                         ? object.viewport_selection_id : object.id;
        return object.selection_outline && selected.Find(id)>=0;
    };
    if(scene) for(const auto& object:scene->GetObjects()) {
        if(!object.visible || object.opacity<=0) continue;
        if(!object.mesh && !object.splats) continue;
        if(object.splats) resident_splats.push_back(&object);
        double pixels=double(frame.size.cx)*frame.size.cy;
        const bool adaptive=object.splats && state->options.adaptive_splat_density && !derived_display;
        const bool use_mesh_lod=object.viewport_coarse_mesh && !kind && !state->options.solid_edges;
        double extent=0;
        if((state->options.view_frustum_culling || adaptive || use_mesh_lod) &&
           !Scene3DProjectBounds(object.bounds,view_projection,frame.size,pixels,
                                 use_mesh_lod ? &extent : nullptr)) continue;
        if(object.splats) {
            uint32 count=uint32(object.splats->GetSplats().size());
            if(adaptive) {
                // Keep a minimum coverage floor to avoid sparse silhouettes on
                // small objects. Ordinary near clipping does not lower detail.
                const auto visible_budget=uint32(std::clamp(4*pixels,20000.0,double(Scene3DMaxSplats)));
                count=std::min(count,visible_budget);
            }
            demanded+=count;
            gaussians.push_back({&object,count});
            continue;
        }
        const bool coarse=use_mesh_lod && extent<=object.viewport_coarse_max_extent;
        const auto& mesh=coarse ? object.viewport_coarse_mesh : object.mesh;
        meshes_in_view.emplace_back(&object,mesh.get());
        const bool need_edges=kind || !mesh->GetViewportOutline().empty() ||
            state->options.solid_edges ||
            (state->options.show_selection && selected_mesh(object));
        if(!EnsureMesh(device,mesh,need_edges,error)) return false;
        GpuTextureId texture; GpuPipelineId pipeline;
        const bool blend=object.material.alpha_mode==Scene3DAlphaMode::Blend || object.opacity<1;
        const int mesh_kind=mesh->GetViewportOutline().empty() ? kind : 2;
        if(mesh_kind==0) mesh_triangles+=int(mesh->GetIndices().size()/3);
        if(coarse) ++coarse_mesh_draws;
        if(!EnsureTexture(device,object.material.color_texture,texture,error) ||
           !EnsurePipeline(device,target.color_format,mesh_kind,blend,!object.material.double_sided,
                           object.material.repeat_uv,pipeline,error)) return false;
        Entry entry{&object,mesh.get(),texture,pipeline,(object.bounds.GetCenter()-eye).Dot(forward)};
        (blend?blended:opaque).push_back(entry);
    }
    // Conventional mesh blends keep their existing bounds-depth anchors.
    const auto farther=[](const Entry& a,const Entry& b) {
        return a.depth!=b.depth ? a.depth>b.depth : a.object<b.object;
    };
    std::sort(blended.begin(),blended.end(),farther);
    if((state->camera_dragging || state->wheel_scrolling || state->awaiting_view_detail || state->tool_preview_scene) &&
       state->options.splat_interaction_budget > 0) {
        const uint64 minimum=gaussians.size();
        const uint64 budget=std::max(minimum,uint64(state->options.splat_interaction_budget));
        if(demanded>budget) {
            uint64 accumulated=0, issued=0;
            for(auto& draw : gaussians) {
                accumulated+=draw.count-1;
                const uint64 share=accumulated*(budget-minimum)/(demanded-minimum);
                draw.count=uint32(1+share-issued);
                issued=share;
            }
        }
    }
    std::vector<const Scene3DObject*> anchors;
    anchors.reserve(blended.size());
    for(const auto& entry:blended) anchors.push_back(entry.object);
    bool global_order=false;
    if(!PrepareGlobalSplats(device,gaussians,resident_splats,anchors,forward,gpu_projection,
                            target.color_format,global_order,error))
        return false;
    if(!global_order && !gaussians.empty()) {
        for(const auto& draw:gaussians) {
            GpuPipelineId pipeline;
            const auto* object=draw.object;
            if(!EnsureSplats(device,*object,draw.count,forward,error) ||
               !EnsureSplatPipeline(device,target.color_format,pipeline,error)) return false;
            blended.push_back({object,nullptr,{},pipeline,(object->bounds.GetCenter()-eye).Dot(forward)});
        }
        std::sort(blended.begin(),blended.end(),farther);
    }
    GpuCommandListId command;
    if(!Result(device,device.BeginCommands(command),"begin scene commands",error)) return false;
    auto fail=[&] { device.DiscardCommands(command); return false; };
    if(global_order && !RecordGlobalSplatOrder(device,command,error)) return fail();
    GpuRenderPassDesc pass;
    pass.flip_viewport_y=false; // Projection already applies Vulkan Y orientation.
    pass.color_target=target.color_target; pass.color_format=target.color_format;
    pass.color_load=GpuLoadOp::Clear; pass.color_store=GpuStoreOp::Store;
    pass.clear_color=ClearColor(state->options.background);
    pass.depth_target=depth; pass.depth_format=GpuFormat::D32F;
    pass.depth_load=GpuLoadOp::Clear; pass.depth_store=GpuStoreOp::DontCare;
    // Reverse-Z leaves enough D32 precision to separate distant terrain layers.
    pass.clear_depth=0; pass.label="Ui3DView linear material composition";
    if(!Result(device,device.BeginRenderPass(command,pass),"begin scene pass",error)) return fail();
    int draws=0,textured_draws=0;
    GpuPipelineId current;
    auto draw=[&](const MeshGpu& mesh,GpuPipelineId pipeline,GpuTextureId texture,
                  bool edges,const MeshParameters& parameters) {
        if(pipeline!=current) {
            if(!Result(device,device.SetPipeline(command,pipeline),"bind scene pipeline",error)) return false;
            current=pipeline;
        }
        const auto index=edges && mesh.edges.IsValid()?mesh.edges:mesh.indices;
        const int count=edges && mesh.edges.IsValid()?mesh.edge_count:mesh.index_count;
        if(!Result(device,device.SetVertexBuffer(command,mesh.vertices),"bind scene vertices",error) ||
           !Result(device,device.SetIndexBuffer(command,index,GpuIndexType::UInt32),"bind scene indices",error) ||
           !Result(device,device.SetSampledTexture(command,0,texture),"bind material texture",error) ||
           !Result(device,device.SetGraphicsParameters(command,&parameters,sizeof(parameters)),"bind scene parameters",error) ||
           !Result(device,device.DrawIndexed(command,count),"draw material geometry",error)) return false;
        ++draws; return true;
    };
    auto surface=[&](const Entry& entry) {
        const auto& object=*entry.object;
        if(object.splats) {
            if(entry.pipeline!=current) {
                if(!Result(device,device.SetPipeline(command,entry.pipeline),"bind Gaussian pipeline",error)) return false;
                current=entry.pipeline;
            }
            SplatParameters parameters{};
            const auto mvp=gpu_projection.LocalToClip(object.world);
            for(int i=0;i<16;++i) parameters.mvp[i]=float(mvp.m[i]);
            parameters.tint[0]=object.r;parameters.tint[1]=object.g;
            parameters.tint[2]=object.b;parameters.tint[3]=object.a;
            parameters.viewport_opacity[0]=float(frame.size.cx);
            parameters.viewport_opacity[1]=float(frame.size.cy);
            parameters.viewport_opacity[2]=object.opacity;
            parameters.viewport_opacity[3]=state->options.splat_footprint_scale * (state->options.monochrome_splats ? -1.f : 1.f);
            if(state->options.show_selection && object.selection_outline && selected.Find(object.id)>=0) {
                parameters.highlight[0]=Linear(state->options.selection_color.r);
                parameters.highlight[1]=Linear(state->options.selection_color.g);
                parameters.highlight[2]=Linear(state->options.selection_color.b);
                parameters.highlight[3]=1;
            }
            const auto& resource=splat_resources.find(object.splats.get())->second;
            const auto& order=splat_orders.find(object.id)->second;
            const int points=int(order.draw_count);
            if(!Result(device,device.SetGraphicsParameters(command,&parameters,sizeof(parameters)),
                       "bind Gaussian parameters",error)) return false;
            if(splat_storage) {
                if(!Result(device,device.SetVertexStorageBuffer(command,0,resource.vertices),"bind Gaussian source",error) ||
                   !Result(device,device.SetVertexStorageBuffer(command,1,order.indices),"bind Gaussian order",error) ||
                   !Result(device,device.DrawInstanced(command,4,points),"draw Gaussian instances",error)) return false;
            }
            else if(!Result(device,device.SetVertexBuffer(command,resource.vertices),"bind Gaussian vertices",error) ||
                    !Result(device,device.SetIndexBuffer(command,order.indices,GpuIndexType::UInt32),"bind Gaussian order",error) ||
                    !Result(device,device.DrawIndexed(command,points*6),"draw Gaussian densities",error)) return false;
            ++draws;++state->stats.splat_draws_last_frame;
            state->stats.splats_last_frame+=points;
            return true;
        }
        const auto& mesh=meshes.find(entry.mesh)->second;
        auto parameters=Parameters(gpu_projection.LocalToClip(object.world,mesh.local_origin),object.inverse_world,
            object.r,object.g,object.b,object.a,object.opacity,object.material,state->options.lighting);
        const bool has_outline=!entry.mesh->GetViewportOutline().empty();
        if(has_outline) parameters.normal[3]=-1.f;
        if(object.material.color_texture) ++textured_draws;
        return draw(mesh,entry.pipeline,entry.texture,kind==1 || has_outline,parameters);
    };
    for(const auto& entry:opaque) if(!surface(entry)) return fail();

    // Helpers test opaque depth but never modify it; transparent surfaces then
    // composite over the helpers and the complete opaque/masked scene.
    if(state->options.show_grid || state->options.show_axes) {
        GpuPipelineId helper;
        if(!EnsurePipeline(device,target.color_format,2,false,false,false,helper,error)) return fail();
        const auto identity=Scene3DMatrix::Identity();
        const auto helper_parameters=[&](const MeshGpu& mesh) {
            auto flat=Parameters(gpu_projection.LocalToClip(identity,mesh.local_origin),identity,
                                 1,1,1,1,1,Scene3DMaterial(),false);
            flat.normal[3]=-1; // The edge shader uses authored helper vertex colors.
            return flat;
        };
        if(state->options.show_grid && !draw(grid,helper,neutral,false,helper_parameters(grid))) return fail();
        if(state->options.show_axes && !draw(axes,helper,neutral,false,helper_parameters(axes))) return fail();
    }
    if(show_origin && grid_origin.index_count) {
        GpuPipelineId guide;
        if(!EnsurePipeline(device, target.color_format, 0, true, false, false, guide, error)) return fail();
        const auto identity = Scene3DMatrix::Identity();
        Scene3DMaterial material;
        material.alpha_mode = Scene3DAlphaMode::Blend;
        const auto flat = Parameters(identity, identity, 1, 1, 1, 1, 1, material, false);
        if(!draw(grid_origin, guide, neutral, false, flat)) return fail();
    }
    uint32 segment=0;
    auto draw_gaussians=[&] {
        if(!DrawGlobalSplats(device,command,current,segment++,frame.size,error)) return false;
        ++draws; ++state->stats.splat_draws_last_frame;
        return true;
    };
    for(const auto& entry:blended) {
        if(global_order && !draw_gaussians()) return fail();
        if(!surface(entry)) return fail();
    }
    if(global_order) {
        if(!draw_gaussians()) return fail();
        state->stats.splats_last_frame=int(global_splats.count);
    }

    auto outline=[&](const Scene3DObject& object,const Scene3DMesh* mesh,Rgba8 color) {
        GpuPipelineId pipeline;
        if(!EnsurePipeline(device,target.color_format,2,true,false,object.material.repeat_uv,pipeline,error)) return false;
        const auto& resource=meshes.find(mesh)->second;
        auto parameters=Parameters(gpu_projection.LocalToClip(object.world,resource.local_origin),object.inverse_world,
            Linear(color.r),Linear(color.g),Linear(color.b),object.a,object.opacity,object.material,false);
        parameters.normal[3]=2; // Uniform overlay with bounded fragment-depth bias.
        const auto texture=object.material.color_texture?
            textures.find(object.material.color_texture.get())->second.texture:neutral;
        return draw(resource,pipeline,texture,true,parameters);
    };
    if(!state->options.wireframe && state->options.solid_edges)
        for(const auto& [object,mesh]:meshes_in_view)
            if(mesh->GetViewportOutline().empty() &&
               !outline(*object,mesh,state->options.edge_color)) return fail();
    if(state->options.show_selection)
        for(const auto& [object,mesh]:meshes_in_view)
            if(selected_mesh(*object) && !outline(*object,mesh,state->options.selection_color)) return fail();
    if(!Result(device,device.EndRenderPass(command),"end scene pass",error) ||
       !Result(device,device.EndCommands(command),"end scene commands",error) ||
       !Result(device,device.Submit(command),"submit scene commands",error)) return fail();
    if(global_order) CommitGlobalSplatOrder();
    if(!DrawGate(device,target,error) || !Resolve(device,frame,error)) return false;
    ++state->stats.rendered_frames;
    state->stats.target_size=frame.size; state->stats.draws_last_frame=draws;
    state->stats.blended_draws_last_frame=(int)blended.size();
    state->stats.textured_draws_last_frame=textured_draws;
    state->stats.mesh_triangles_last_frame=mesh_triangles;
    state->stats.coarse_mesh_draws_last_frame=coarse_mesh_draws;
    state->stats.depth_active=true; state->error.Clear(); error.Clear(); return true;
}

void ViewContent::Close(GpuDevice& device)
{
    gate_renderer.reset();
    CloseGlobalSplats(device);
    CloseSplats(device);
    for(auto& entry:meshes) ReleaseMesh(device,entry.second);
    meshes.clear(); cached_scene.reset();
    for(auto& entry:textures) device.DestroyTexture(entry.second.texture);
    textures.clear();
    ReleaseMesh(device,grid); ReleaseMesh(device,axes); ReleaseMesh(device,grid_origin);
    grid_origin_camera = grid_origin_layout = 0;
    for(const auto& entry:pipelines) device.DestroyPipeline(entry.second);
    pipelines.clear();
    for(auto* texture:{&depth,&working_color,&white_texture}) {
        if(texture->IsValid()) device.DestroyTexture(*texture);
        *texture=GpuTextureId();
    }
    if(resolve_pipeline.IsValid()) device.DestroyPipeline(resolve_pipeline);
    if(resolve_vertices.IsValid()) device.DestroyBuffer(resolve_vertices);
    for(auto* shader:{&vertex_shader,&surface_shader,&edge_shader,&resolve_vertex_shader,&resolve_fragment_shader}) {
        if(shader->IsValid()) device.DestroyShader(*shader);
        *shader=GpuShaderId();
    }
    resolve_pipeline=GpuPipelineId(); resolve_vertices=GpuBufferId();
    depth_size=working_size=Size(0,0); target_format=resolve_format=GpuFormat::Unknown;
    decoration_revision=selection_revision=0; selected.Clear(); have_grid_layout=false;
    state->stats.resident_meshes=state->stats.resident_textures=0;
    state->stats.resident_texture_bytes=0; state->stats.depth_active=false;
}

} // namespace Ui3DInternal

std::unique_ptr<GpuSurfaceContent> CreateUi3DViewContent(const std::shared_ptr<Ui3DViewState>& state)
{
    return std::unique_ptr<GpuSurfaceContent>(new Ui3DInternal::ViewContent(state));
}
}
