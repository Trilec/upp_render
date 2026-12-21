#include "Ui3DViewRenderer.h"
#include <algorithm>
#include <cmath>
#include <chrono>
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
    const int limit=state->final_capture && state->options.temporal_lighting?HistoryLimit:1;
    for(int pass=0;pass<limit;pass++){
        if(!RenderSample(device,frame,error))return false;
        if(!accumulating || history_count>=HistoryLimit)break;
    }
    if(accumulating && history_count<HistoryLimit && state->request_lighting_sample)
        state->request_lighting_sample();
    return true;
}

bool ViewContent::RenderSample(GpuDevice& device,const GpuFrameInfo& frame,String& error)
{
    const auto render_start=std::chrono::steady_clock::now();
    state->stats.splat_sort_us_last_frame=0;
    state->stats.physical_contact_islands_last_frame=0;
    state->stats.hardware_rays=false;
    state->stats.ray_status="No physical draws";
    state->stats.software_tree_bytes=state->stats.ray_upload_bytes=0;
    state->stats.blas_builds=state->stats.blas_reused=0;
    state->stats.tlas_updated=false;
    state->stats.ray_build_ms=0;
    state->stats.global_splat_order=false;
    state->stats.splat_draws_last_frame=state->stats.splats_last_frame=0;
    // Preserve the native camera, culling, picking and presentation coordinates.
    // The resolve samples the smaller colour target with its existing linear sampler.
    // Screen AO indexes depth by display pixel and requires matching dimensions.
    Size shading_size=frame.size;
    const auto& policy=state->options;
    const bool moving=state->camera_dragging || state->wheel_scrolling || state->awaiting_view_detail;
    if(moving && !state->final_capture && policy.lighting_quality==Ui3DLightingQuality::Interactive &&
       policy.interaction_render_scale<1.f && policy.interaction_render_scale>=.25f &&
       policy.screen_ao_strength<=0 && policy.mesh_review==Ui3DMeshReview::Default &&
       policy.lighting_debug==Ui3DLightingDebug::None && !policy.wireframe) {
        const auto scaled=[&](int n){return std::max(1,int(std::lround(n*double(policy.interaction_render_scale))));};
        shading_size=Size(scaled(frame.size.cx),scaled(frame.size.cy));
    }
    if(!EnsureDepth(device,shading_size,error) || !EnsureOcclusionDepth(device,shading_size,error) ||
       !EnsureShaders(device,error)) return false;
    const auto base_scene=state->GetRenderScene();
    const bool derived_display=!state->tool_preview_scene && bool(state->display_scene);
    const auto scene=derived_display ? state->display_scene : base_scene;
    const bool room=scene && !scene->GetRoomBounds().empty &&
                    state->options.room_bounce==Ui3DRoomBounceMode::ProbeGrid;
    const auto active_practicals=room?int(std::count_if(scene->GetPanelLights().begin(),scene->GetPanelLights().end(),
        [](const Scene3DPanelLight& light){return light.power>0 || light.spill>0;})):-1;
    ChooseShadowTier(shading_size,active_practicals,room);
    const auto* environment=scene && scene->GetEnvironment()? &*scene->GetEnvironment():nullptr;
    const bool hdr_background=environment && environment->show_background && environment->exposure>0 &&
                              (environment->background || environment->panorama);
    exposure_stops=scene ? float(scene->GetExposureStops()) : 0.f;
    if(scene!=cached_scene) {
        has_lit_surfaces=false;
        has_hdr_radiance=hdr_background;
        if(scene) for(const auto& object:scene->GetObjects()) {
            if(!object.visible) continue;
            has_lit_surfaces|=object.material.pbr && !object.material.unlit;
            has_hdr_radiance|=object.mesh && object.mesh->HasHdrVertexColour();
        }
    }
    GpuFrameInfo target;
    if(!EnsureTarget(device,frame,shading_size,target,error) || !EnsureDecorations(device,frame.size,error)) return false;
    const bool show_origin = state->options.show_grid && state->options.show_grid_origin;
    if(show_origin && !EnsureGridOrigin(device, frame.size, error)) return false;

    GpuTextureId room_probe,house_shadows,equipment;
    const auto& options=state->options;
    const bool physical_lighting=has_lit_surfaces && options.lighting && !options.wireframe &&
                                 options.mesh_review==Ui3DMeshReview::Default;
    const bool bake_requested=options.use_static_shadow_bake && !options.static_shadow_cache_file.IsEmpty() &&
        options.static_shadow_bake_request && options.static_shadow_bake_request!=shadow_bake_serial;
    SkinProjection projection;
    if(scene && physical_lighting && options.physical_cast_shadows && state->stats.physical_shadow_tier<3)
        projection.Start(*scene,contact_scene.lock()!=scene);
    state->stats.dynamic_shadow_triangles=0;
    state->stats.probe_prepare_ms=state->stats.shadow_prepare_ms=state->stats.clearance_prepare_ms=0;
    if(scene && has_lit_surfaces) {
        TimeStop preparation;
        if((physical_lighting || bake_requested) && !PrepareHouseShadows(device,scene,house_shadows,error))return false;
        state->stats.shadow_prepare_ms=preparation.Elapsed()/1000.;
        if(physical_lighting){
            preparation.Reset();
            if(!PrepareRoomProbe(device,scene,room_probe,error))return false;
            state->stats.probe_prepare_ms=preparation.Elapsed()/1000.;
            preparation.Reset();
            if(!PrepareClearance(device,scene,equipment,error))return false;
            state->stats.clearance_prepare_ms=preparation.Elapsed()/1000.;
        }else{
            // Wireframe or unlit review has no pending lighting to present.
            if(probe_progress)probe_progress->cancel=true;
            state->stats.room_probe_pending=false;
        }
    }else {
        state->stats.static_shadow_bake_scene=scene;
        state->stats.static_shadow_bake_path=state->options.use_static_shadow_bake ? state->options.static_shadow_cache_file : String();
        state->stats.static_shadow_bake_state=Ui3DStaticBakeState::Unavailable;
        state->stats.static_shadow_bake_status="No static practicals";
        state->stats.static_shadow_bake_bytes=0;
        state->stats.static_shadow_bake_completed_request=state->options.static_shadow_bake_request;
        shadow_bake_serial=state->options.static_shadow_bake_request;
        ResetRoomProbe(false);
        if(physical_table.IsValid()){
            if(!Result(device,device.DestroyBuffer(physical_table),"release inactive lighting table",error))return false;
            physical_table=GpuBufferId();physical_capacity=0;
            last_physical_frame.clear();uploaded_equipment_offset=-1;
        }
        state->stats.ray_resident_bytes=state->stats.ray_instances=0;
        equipment_tree.clear();failed_ray_revision=0;
        stable_depths.clear();stable_casters.clear();stable_fragments.clear();
        shadow_scene.reset();shadow_map.reset();shadow_key.clear();shadow_static_key.clear();shadow_static_bytes.reset();
        ray_objects.clear();ray_revision=software_revision=0;ray_active=false;clearance_scene.reset();clearance_map.reset();clearance_key.clear();clearance_base.clear();clearance_fixed.clear();
    }
    // A camera move can briefly restore the base before new pages arrive.
    // Keep uploaded meshes from that base and the latest derived display only.
    // A weak owner token distinguishes an expired base from an empty scene
    // without retaining old display snapshots, textures or splat data.
    const bool mesh_base_changed=retained_mesh_base.owner_before(base_scene) ||
                                  base_scene.owner_before(retained_mesh_base);
    if(mesh_base_changed || (derived_display && cached_scene!=scene)) {
        std::set<const Scene3DMesh*> used_meshes;
        const auto collect_meshes=[&](const Scene3DSnapshot& snapshot) {
            for(const auto& object:snapshot.GetObjects()) if(object.visible && object.mesh && object.opacity>0) {
                used_meshes.insert(object.mesh.get());
                if(object.viewport_coarse_mesh) used_meshes.insert(object.viewport_coarse_mesh.get());
            }
        };
        if(base_scene) collect_meshes(*base_scene);
        if(scene && scene!=base_scene) collect_meshes(*scene);
        // Reuse private buffers only across completed submissions and only
        // when the previous mesh is absent from BOTH retained snapshots.
        if(scene)for(const auto& object:scene->GetObjects()){
            const auto& next=object.mesh;
            if(!next || !object.visible || object.material.shading!=Scene3DShading::Skin ||
               meshes.count(next.get()))continue;
            for(auto it=meshes.begin();it!=meshes.end();++it){
                if(!it->second.deforming || used_meshes.count(it->first))continue;
                const auto& old=*it->first;
                if(old.GetVertices().size()!=next->GetVertices().size() ||
                   old.GetIndices()!=next->GetIndices() || old.GetViewportOutline()!=next->GetViewportOutline())continue;
                if(!UpdateSkinBuffer(device,it->second,*next,error)){
                    ReleaseMesh(device,it->second);meshes.erase(it);return false;
                }
                auto node=meshes.extract(it);
                node.key()=next.get();node.mapped().source=next;
                meshes.insert(std::move(node));
                ++state->stats.mesh_uploads;
                break;
            }
        }
        for(auto it=meshes.begin();it!=meshes.end();) {
            if(used_meshes.find(it->first)==used_meshes.end()) {
                ReleaseMesh(device,it->second); it=meshes.erase(it);
            }
            else ++it;
        }
        retained_mesh_base=base_scene;
        state->stats.resident_meshes=(int)meshes.size();
    }
    if(cached_scene!=scene) {
        PruneSplats(device,scene);
        std::set<const Scene3DTexture*> used_textures;
        for(const auto& entry:probe_cache)used_textures.insert(entry.atlas.get());
        if(shadow_map)used_textures.insert(shadow_map.get());
        if(clearance_map)used_textures.insert(clearance_map.get());
        if(scene && scene->GetEnvironment()) {
            const auto& env=*scene->GetEnvironment();
            if(env.panorama) used_textures.insert(env.panorama.get());
            if(env.show_background&&env.background) used_textures.insert(env.background.get());
        }
        if(scene) for(const auto& object:scene->GetObjects()) if(object.visible && object.mesh && object.opacity>0) {
            for(const auto* map:{object.material.color_texture.get(),object.material.orm_texture.get(),
                                 object.material.normal_texture.get(),object.material.emission_texture.get()})
                if(map) used_textures.insert(map);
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
        state->stats.resident_textures=(int)textures.size();
    }
    GpuTextureId neutral;
    if(!EnsureTexture(device,{},neutral,error)) return false;
    GpuTextureId panorama, background;
    if(environment && environment->panorama && environment->exposure>0 &&
       !EnsureTexture(device,environment->panorama,panorama,error,false)) return false;
    if(hdr_background && !PreparePanorama(device,*environment,target.color_format,background,error)) return false;
    struct Entry {
        const Scene3DObject* object;
        const Scene3DMesh* mesh;
        GpuTextureId texture;
        GpuPipelineId pipeline;
        double depth;
        int physical_index=-1;
        GpuTextureId maps[8]{};
    };
    std::vector<std::pair<const Scene3DObject*,const MeshGpu*>> physical_objects;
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
    const bool interacting=state->camera_dragging || state->wheel_scrolling ||
        state->awaiting_view_detail || state->tool_preview_scene;
    if(scene) for(const auto& object:scene->GetObjects()) {
        if(!object.visible || object.opacity<=0) continue;
        if(!object.mesh && !object.splats) continue;
        if(object.splats) resident_splats.push_back(&object);
        double pixels=double(frame.size.cx)*frame.size.cy;
        const bool adaptive=object.splats && state->options.adaptive_splat_density && !derived_display;
        const bool use_mesh_lod=object.viewport_coarse_mesh && !kind && !state->options.solid_edges && !state->final_capture;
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
        const bool coarse=use_mesh_lod && (extent<=object.viewport_coarse_max_extent ||
            (interacting && object.viewport_coarse_on_interaction));
        const auto& mesh=coarse ? object.viewport_coarse_mesh : object.mesh;
        meshes_in_view.emplace_back(&object,mesh.get());
        const bool need_edges=kind || !mesh->GetViewportOutline().empty() ||
            state->options.solid_edges ||
            (state->options.show_selection && selected_mesh(object));
        if(!EnsureMesh(device,mesh,need_edges,object.material.shading==Scene3DShading::Skin,error)) return false;
        GpuTextureId texture; GpuPipelineId pipeline;
        const bool blend=object.material.alpha_mode==Scene3DAlphaMode::Blend || object.opacity<1;
        const int mesh_kind=mesh->GetViewportOutline().empty() ? kind : 2;
        if(mesh_kind==0) mesh_triangles+=int(mesh->GetIndices().size()/3);
        if(coarse) ++coarse_mesh_draws;
        const bool physical=mesh_kind==0 && object.material.pbr && physical_lighting && !object.material.unlit;
        if(!EnsureTexture(device,object.material.color_texture,texture,error) ||
           (!physical && !EnsurePipeline(device,target.color_format,mesh_kind,blend,!object.material.double_sided,
                           object.material.repeat_uv,pipeline,error))) return false;
        Entry entry{&object,mesh.get(),texture,pipeline,(object.bounds.GetCenter()-eye).Dot(forward)};
        if(physical) {
            entry.physical_index=int(physical_objects.size());
            physical_objects.emplace_back(&object,&meshes.find(mesh.get())->second);
            entry.maps[0]=texture;entry.maps[4]=room_probe;entry.maps[5]=house_shadows;entry.maps[6]=equipment;
            entry.maps[7]=panorama.IsValid()?panorama:neutral;
            if(!EnsureTexture(device,object.material.orm_texture,entry.maps[1],error) ||
               !EnsureTexture(device,object.material.normal_texture,entry.maps[2],error) ||
               !EnsureTexture(device,object.material.emission_texture,entry.maps[3],error)) return false;
        }
        (blend?blended:opaque).push_back(entry);
    }
    if(!PrepareHistory(device,physical_objects.empty()?nullptr:scene,shading_size,error))return false;
    if(!physical_objects.empty() && !UploadPhysicalFrame(projection,device,*scene,eye,physical_objects,error))return false;
    for(auto* group:{&opaque,&blended})
        for(auto& entry:*group)if(entry.physical_index>=0 &&
           !EnsurePipeline(device,target.color_format,3,group==&blended,!entry.object->material.double_sided,
                           entry.object->material.repeat_uv,entry.pipeline,error))return false;
    // Draw opaque foreground meshes before the studio shell. Early depth
    // rejection saves a full lighting loop behind the actor. Keep the
    // authored order within each group, including coplanar material layers.
    if(scene->GetPanelLights().size()>0)
        std::stable_partition(opaque.begin(),opaque.end(),[](const Entry& entry){
            return !entry.object->material.environment_surface;
        });
    // Conventional mesh blends keep their existing bounds-depth anchors.
    const auto farther=[](const Entry& a,const Entry& b) {
        return a.depth!=b.depth ? a.depth>b.depth : a.object<b.object;
    };
    std::sort(blended.begin(),blended.end(),farther);
    if(interacting && state->options.splat_interaction_budget > 0) {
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
    if(!PrepareResolve(device,frame,error))return false;
    const bool separate_gate=options.show_gate || (options.show_safe && options.guide_opacity>0);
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
    int draws=0,textured_draws=0;
    GpuPipelineId current;
    auto draw=[&](const MeshGpu& mesh,GpuPipelineId pipeline,GpuTextureId texture,
                  bool edges,const MeshParameters& parameters,const GpuTextureId* maps=nullptr) {
        if(pipeline!=current) {
            if(!Result(device,device.SetPipeline(command,pipeline),"bind scene pipeline",error)) return false;
            current=pipeline;
        }
        const auto index=edges && mesh.edges.IsValid()?mesh.edges:mesh.indices;
        const int count=edges && mesh.edges.IsValid()?mesh.edge_count:mesh.index_count;
        if(!Result(device,device.SetVertexBuffer(command,mesh.vertices),"bind scene vertices",error) ||
           !Result(device,device.SetIndexBuffer(command,index,GpuIndexType::UInt32),"bind scene indices",error) ||
           !Result(device,maps?device.SetGraphicsResources(command,maps,8,physical_table):device.SetSampledTexture(command,0,texture),
                   "bind material resources",error) ||
           !Result(device,device.SetGraphicsParameters(command,&parameters,sizeof(parameters)),"bind scene parameters",error) ||
           !Result(device,device.DrawIndexed(command,count),"draw material geometry",error)) return false;
        ++draws; return true;
    };
    const bool retain_depth=accumulating && previous_depth.IsValid() && history_count==0;
    if(retain_depth)pass.depth_store=GpuStoreOp::Store;
    if(occlusion_depth.IsValid()) {
        GpuRenderPassDesc depth_pass=pass;
        depth_pass.depth_store=GpuStoreOp::DontCare;
        depth_pass.color_target=occlusion_depth;
        depth_pass.color_format=GpuFormat::RGBA8;
        depth_pass.clear_color=GpuClearColor();
        depth_pass.label="Ui3DView occlusion depth prepass";
        if(!Result(device,device.BeginRenderPass(command,depth_pass),"begin occlusion prepass",error)) return fail();
        const auto record_depth=[&](const Entry& entry) {
            if(!entry.mesh) return true;
            const auto& object=*entry.object;
            const auto& mesh=meshes.find(entry.mesh)->second;
            GpuPipelineId pipeline;
            if(!EnsurePipeline(device,GpuFormat::RGBA8,0,false,!object.material.double_sided,
                               object.material.repeat_uv,pipeline,error)) return false;
            auto parameters=Parameters(gpu_projection.LocalToClip(object.world,mesh.local_origin),object.inverse_world,
                object.r,object.g,object.b,object.a,object.opacity,object.material,false);
            parameters.normal[3]=-3.f;
            return draw(mesh,pipeline,entry.texture,false,parameters);
        };
        for(const auto& entry:opaque) if(!record_depth(entry)) return fail();
        for(const auto& entry:blended) if(!record_depth(entry)) return fail();
        if(!Result(device,device.EndRenderPass(command),"end occlusion prepass",error)) return fail();
        current=GpuPipelineId();
    }
    if(!Result(device,device.BeginRenderPass(command,pass),"begin scene pass",error)) return fail();
    if(background.IsValid() && !DrawPanorama(device,command,background,*environment,target,error)) return fail();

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
            parameters.viewport_opacity[0]=float(shading_size.cx);
            parameters.viewport_opacity[1]=float(shading_size.cy);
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
        if(entry.physical_index>=0) {
            parameters.normal[3]=float(entry.physical_index);
            if(object.material.shading==Scene3DShading::Hair && object.material.alpha_mode==Scene3DAlphaMode::Blend)
                parameters.tint[3]=float(shading_size.cy);
        }
        else if(!kind && options.mesh_review!=Ui3DMeshReview::Default)
            parameters.normal[3]=float(int(options.mesh_review)+2);
        if(has_outline) parameters.normal[3]=-1.f;
        if(object.material.color_texture) ++textured_draws;
        return draw(mesh,entry.pipeline,entry.texture,kind==1 || has_outline,parameters,entry.physical_index>=0?entry.maps:nullptr);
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
        if(!DrawGlobalSplats(device,command,current,segment++,shading_size,error)) return false;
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
       (!separate_gate && !RecordResolve(device,command,frame,error)) ||
       !Result(device,device.EndCommands(command),"end scene commands",error)) return fail();
    const auto submit_start=std::chrono::steady_clock::now();
    if(!Result(device,device.Submit(command),"submit scene commands",error))return fail();
    const auto scene_submitted=std::chrono::steady_clock::now();
    if(global_order) CommitGlobalSplatOrder();
    if(separate_gate) {
        // The 2D guide renderer blends into the linear scene attachment.
        if(!DrawGate(device,target,error))return false;
        if(working_color.IsValid()) {
            if(!Result(device,device.BeginCommands(command),"begin color resolve",error))return false;
            if(!RecordResolve(device,command,frame,error) ||
               !Result(device,device.EndCommands(command),"end resolve commands",error) ||
               !Result(device,device.Submit(command),"submit color resolve",error))return fail();
        }
    }
    else state->stats.gate_draws_last_frame=0;
    if(has_lit_surfaces){
        using Milliseconds=std::chrono::duration<double,std::milli>;
        MeasureShadowTier(Milliseconds(scene_submitted-submit_start).count(),
                          Milliseconds(std::chrono::steady_clock::now()-render_start).count());
    }
    if(accumulating && history_count<HistoryLimit){
        history_front=1-history_front;
        if(reproject)++state->stats.temporal_reprojections;
        history_camera=state->camera;
        history_phase=(history_phase+1)%HistoryLimit;
        if(retain_depth)std::swap(previous_depth,depth);
        ++history_count;
    }
    state->stats.temporal_samples=history_count;
    ++state->stats.rendered_frames;
    state->stats.shading_size=shading_size;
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
    ReleaseHistory(device);
    CloseGlobalSplats(device);
    CloseSplats(device);
    if(physical_table.IsValid())device.DestroyBuffer(physical_table);
    physical_table=GpuBufferId();physical_capacity=0;last_physical_frame.clear();
    ResetRoomProbe(true);
    stable_depths.clear();stable_casters.clear();stable_fragments.clear();
        shadow_scene.reset();shadow_map.reset();shadow_key.clear();shadow_static_key.clear();shadow_static_bytes.reset();
    ray_objects.clear();ray_revision=software_revision=0;ray_active=false;clearance_scene.reset();clearance_map.reset();clearance_key.clear();clearance_base.clear();clearance_fixed.clear();
    for(auto& entry:meshes) ReleaseMesh(device,entry.second);
    meshes.clear(); cached_scene.reset(); retained_mesh_base.reset(); has_lit_surfaces=false;
    for(auto& entry:textures) device.DestroyTexture(entry.second.texture);
    textures.clear();
    ReleaseMesh(device,grid); ReleaseMesh(device,axes); ReleaseMesh(device,grid_origin);
    grid_origin_camera = grid_origin_layout = 0;
    for(const auto& entry:pipelines) device.DestroyPipeline(entry.second);
    pipelines.clear();
    for(auto* texture:{&depth,&working_color,&white_texture,&occlusion_depth}) {
        if(texture->IsValid()) device.DestroyTexture(*texture);
        *texture=GpuTextureId();
    }
    if(resolve_pipeline.IsValid()) device.DestroyPipeline(resolve_pipeline);
    if(panorama_pipeline.IsValid()) device.DestroyPipeline(panorama_pipeline);
    if(panorama_shader.IsValid()) device.DestroyShader(panorama_shader);
    panorama_pipeline=GpuPipelineId(); panorama_shader=GpuShaderId(); panorama_format=GpuFormat::Unknown;
    if(resolve_vertices.IsValid()) device.DestroyBuffer(resolve_vertices);
    for(auto* shader:{&physical_vertex,&physical_fragment,&ray_fragment,&vertex_shader,&surface_shader,&edge_shader,&resolve_vertex_shader,&resolve_fragment_shader}) {
        if(shader->IsValid()) device.DestroyShader(*shader);
        *shader=GpuShaderId();
    }
    resolve_pipeline=GpuPipelineId(); resolve_vertices=GpuBufferId();
    depth_size=working_size=occlusion_size=Size(0,0); resolve_format=GpuFormat::Unknown;
    decoration_revision=selection_revision=0; selected.Clear(); have_grid_layout=false;
    state->stats.resident_meshes=state->stats.resident_textures=0;
    state->stats.resident_texture_bytes=0; state->stats.depth_active=false;
    state->stats.hardware_rays=false;state->stats.ray_instances=0;
    state->stats.ray_resident_bytes=state->stats.software_tree_bytes=0;
}

} // namespace Ui3DInternal

std::unique_ptr<GpuSurfaceContent> CreateUi3DViewContent(const std::shared_ptr<Ui3DViewState>& state)
{
    return std::unique_ptr<GpuSurfaceContent>(new Ui3DInternal::ViewContent(state));
}
}
