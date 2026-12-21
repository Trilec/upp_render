// Atomically bind the colour/data maps and the read-only per-frame scene table.
// Sampled views follow the texture lifetime. Each command owns its descriptors.
GpuResult VulkanGpuDevice::SetGraphicsResources(GpuCommandListId list, const GpuTextureId *textures,
                                               int count, GpuBufferId table)
{
    if(!impl->CheckReady())return GpuResult::InvalidState;
    const int ci=impl->commands.Find(list.value);
    if(ci<0 || !textures || count<1 || count>SampledImpl::MaxMaterialTextures)return GpuResult::InvalidArgument;
    auto& cmd=impl->commands[ci];
    auto* pipe=sampled_impl?sampled_impl->FindPipeline(cmd.pipeline):nullptr;
    auto* state=sampled_impl?sampled_impl->FindCommand(list):nullptr;
    if(!cmd.pass_active || cmd.ended || !pipe || !state || state->pipeline!=cmd.pipeline ||
       pipe->desc.sampled_texture_count!=count)
        return GpuResult::InvalidState;
    const bool with_table=pipe->desc.graphics_storage;
    VkDescriptorBufferInfo storage{};
    if(with_table) {
        const int bi=impl->buffers.Find(table.value);
        if(bi<0)return GpuResult::InvalidHandle;
        const auto& buffer=impl->buffers[bi];
        if(!(buffer.desc.usage & GpuBufferUsage_Storage) || buffer.desc.size>64*1024*1024 || uint64(buffer.desc.size)>impl->max_storage_range)
            return GpuResult::InvalidArgument;
        storage={buffer.raw.buffer,0,VkDeviceSize(buffer.desc.size)};
    }
    else if(table.IsValid() || (count!=2 && count!=4) || pipe->desc.vertex_layout!=GpuVertexLayout::Position2Uv2Color4F)
        return GpuResult::InvalidArgument;
    bool same_material=state->material_set && state->material_pipeline==cmd.pipeline &&
        state->material_table==table && state->material_count==count;
    VkDescriptorImageInfo images[SampledImpl::MaxMaterialTextures]{};
    VkWriteDescriptorSet writes[SampledImpl::MaxMaterialTextures+2]{};
    for(int i=0;i<count;++i) {
        const auto texture=textures[i];
        const int ti=impl->textures.Find(texture.value);
        if(ti<0)return GpuResult::InvalidHandle;
        auto& image=impl->textures[ti];
        if(image.borrowed_swapchain || !(image.desc.usage & GpuTextureUsage_Sampled) || cmd.target==texture || cmd.depth_target==texture)
            return GpuResult::InvalidArgument;
        GpuTextureCapabilities caps;
        auto result=GetTextureCapabilities(image.desc.format,image.desc.usage,caps);
        if(result!=GpuResult::Ok)return result;
        if(!caps.sampled || (pipe->desc.sampler_filter==GpuSamplerFilter::Linear && !caps.linear_filter))
            return GpuResult::Unsupported;
        const int li=cmd.texture_layouts.Find(texture.value),ii=cmd.texture_initialized.Find(texture.value);
        if(!(ii>=0?cmd.texture_initialized[ii]:image.initialized) ||
           (li>=0?cmd.texture_layouts[li]:image.layout)!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
            return GpuResult::InvalidState;
        same_material=same_material && state->material_textures[i]==texture;
        images[i].imageView=impl->SampledView(image,with_table);
        if(!images[i].imageView)return GpuResult::InvalidState;
        images[i].sampler=pipe->sampler;images[i].imageLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        writes[i].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo=&images[i];
    }
    if(same_material) {
        sampled_impl->cmd_bind_descriptor_sets(cmd.buffer,VK_PIPELINE_BIND_POINT_GRAPHICS,pipe->layout,0,1,
                                                &state->material_set,0,nullptr);
        state->bound_texture=textures[0];
        return GpuResult::Ok;
    }
    VkDescriptorSet set=VK_NULL_HANDLE;
    if(!sampled_impl->AllocateDescriptorSet(*state,pipe->descriptor_layout,set))return GpuResult::InvalidState;
    if(with_table) { writes[count].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;writes[count].pBufferInfo=&storage; }
    int binding_count=count+int(with_table);
    VkWriteDescriptorSetAccelerationStructureKHR ray{};
    if(pipe->desc.ray_query) {
        auto& tlas=impl->buffers[impl->buffers.Find(table.value)].tlas;
        if(!tlas)return GpuResult::InvalidState;
        ray.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
        ray.accelerationStructureCount=1;
        ray.pAccelerationStructures=&tlas;
        writes[binding_count].pNext=&ray;
        writes[binding_count++].descriptorType=VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    }
    for(int i=0;i<binding_count;++i){
        writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;writes[i].dstSet=set;
        writes[i].dstBinding=uint32(i);writes[i].descriptorCount=1;
    }
    sampled_impl->update_descriptor_sets(impl->device,binding_count,writes,0,nullptr);
    sampled_impl->cmd_bind_descriptor_sets(cmd.buffer,VK_PIPELINE_BIND_POINT_GRAPHICS,pipe->layout,0,1,&set,0,nullptr);
    state->material_pipeline=cmd.pipeline;
    state->material_table=table;
    state->material_count=count;
    state->material_set=set;
    for(int i=0;i<count;++i) state->material_textures[i]=textures[i];
    state->bound_texture=textures[0];
    return GpuResult::Ok;
}
