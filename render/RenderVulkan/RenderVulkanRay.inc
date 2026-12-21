// Synchronous like the existing transfer path. No AS work on unchanged frames.
namespace Upp {
struct VulkanGpuDevice::Impl::RayScene {
	Impl& d;
	explicit RayScene(Impl& device) : d(device) {}
	PFN_vkGetBufferDeviceAddress address = nullptr;
	PFN_vkGetAccelerationStructureDeviceAddressKHR as_address = nullptr;
	PFN_vkCreateAccelerationStructureKHR create = nullptr;
	PFN_vkDestroyAccelerationStructureKHR destroy = nullptr;
	PFN_vkGetAccelerationStructureBuildSizesKHR sizes = nullptr;
	PFN_vkCmdBuildAccelerationStructuresKHR build = nullptr;
	VkPhysicalDeviceAccelerationStructurePropertiesKHR limits{};
	VkDeviceSize max_alloc = 0;
	struct Structure {
		RawBuffer storage;
		VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
		VkDeviceAddress address = 0;
		std::shared_ptr<const void> identity;
	};
	using Ref = std::shared_ptr<Structure>;
	std::map<const void*,Ref> meshes;
	Ref top;
	int previous_count = 0;
	bool Init() {
		PFN_vkGetPhysicalDeviceProperties2 props;
		PFN_vkGetPhysicalDeviceFormatProperties formats;
		if(!d.ResolveInstance(props,"vkGetPhysicalDeviceProperties2") ||
		   !d.ResolveInstance(formats,"vkGetPhysicalDeviceFormatProperties") ||
		   !d.Resolve(address,"vkGetBufferDeviceAddress") ||
		   !d.Resolve(as_address,"vkGetAccelerationStructureDeviceAddressKHR") ||
		   !d.Resolve(create,"vkCreateAccelerationStructureKHR") ||
		   !d.Resolve(destroy,"vkDestroyAccelerationStructureKHR") ||
		   !d.Resolve(sizes,"vkGetAccelerationStructureBuildSizesKHR") ||
		   !d.Resolve(build,"vkCmdBuildAccelerationStructuresKHR")) return false;
		VkFormatProperties format{};
		formats(d.physical_device,VK_FORMAT_R32G32B32_SFLOAT,&format);
		if(!(format.bufferFeatures & VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR)) return false;
		VkPhysicalDeviceProperties2 p{};
		p.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		VkPhysicalDeviceMaintenance3Properties alloc{};
		alloc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES;
		limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
		p.pNext = &alloc;
		alloc.pNext = &limits;
		props(d.physical_device,&p);
		max_alloc = min<VkDeviceSize>(alloc.maxMemoryAllocationSize,256ull<<20);
		return limits.maxPerStageDescriptorAccelerationStructures && limits.maxDescriptorSetAccelerationStructures &&
		       limits.minAccelerationStructureScratchOffsetAlignment;
	}
	VkDeviceAddress Address(const RawBuffer& raw) {
		VkBufferDeviceAddressInfo i{};
		i.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
		i.buffer = raw.buffer;
		return address(d.device,&i);
	}
	struct Job {
		VkAccelerationStructureGeometryKHR geometry{};
		VkAccelerationStructureBuildGeometryInfoKHR info{};
		VkAccelerationStructureBuildRangeInfoKHR range{};
		Ref target;
	};
	bool Plan(Job& job, uint32_t count, bool tlas, VkDeviceSize& scratch, GpuRayStats& stats) {
		auto& info = job.info;
		job.range.primitiveCount = count;
		info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
		info.type = tlas ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
		if(tlas) info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
		info.geometryCount = 1;
		info.pGeometries = &job.geometry;
		VkAccelerationStructureBuildSizesInfoKHR size{};
		size.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
		sizes(d.device,VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,&info,&count,&size);
		if(!size.accelerationStructureSize || size.accelerationStructureSize > max_alloc) return false;
		if(tlas && top && previous_count==int(count)) {
			job.target = top;
			info.srcAccelerationStructure = top->handle;
			info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
			stats.updated = true;
			scratch = max(scratch,size.updateScratchSize);
		}
		else {
			scratch = max(scratch,size.buildScratchSize);
			job.target = Ref(new Structure,[this](Structure* s){
				if(d.session && d.session->IsReady()) {
					if(s->handle) destroy(d.device,s->handle,nullptr);
					d.DestroyRawBuffer(s->storage);
				}
				delete s;
			});
			if(stats.resident_bytes + size.accelerationStructureSize > (512ull<<20) ||
			   !d.CreateRawBuffer(size.accelerationStructureSize,VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
			                      VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,job.target->storage,GpuBufferMemory::DeviceLocal)) return false;
			VkAccelerationStructureCreateInfoKHR ci{};
			ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
			ci.type = info.type;
			ci.buffer = job.target->storage.buffer;
			ci.size = size.accelerationStructureSize;
			if(create(d.device,&ci,nullptr,&job.target->handle)!=VK_SUCCESS) return false;
			if(!tlas) {
				VkAccelerationStructureDeviceAddressInfoKHR ai{};
				ai.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
				ai.accelerationStructure = job.target->handle;
				job.target->address = as_address(d.device,&ai);
				if(!job.target->address) return false;
			}
		}
		stats.resident_bytes += job.target->storage.allocation_size;
		info.dstAccelerationStructure = job.target->handle;
		return true;
	}
	bool Update(const GpuRayInstance* in,int count,GpuRayStats& stats) {
		if(!in || count<=0 || uint64(count)>limits.maxInstanceCount || count>65536) return false;
		std::map<const void*,Ref> next;
		std::vector<Job> jobs;
		jobs.reserve(count+1); // pGeometries points into Job
		std::vector<VkAccelerationStructureInstanceKHR> instances(count);
		std::vector<uint32> packed;
		VkDeviceSize scratch = 0;
		for(int i=0;i<count;i++) {
			const auto& src = in[i];
			if(!src.geometry || src.vertices<=0 || src.triangles<=0 || uint64(src.triangles)>limits.maxPrimitiveCount ||
			   !src.indices || !src.copy_positions) return false;
			auto& mesh = next[src.geometry.get()];
			auto old = meshes.find(src.geometry.get());
			if(!mesh && old!=meshes.end()) {
				mesh = old->second;
				stats.resident_bytes += mesh->storage.allocation_size;
			}
			if(!mesh) {
				if(next.size()>1024 || 4*packed.size()+12ull*(uint64(src.vertices)+src.triangles)>max_alloc) return false;
				auto& job = jobs.emplace_back();
				auto& g = job.geometry;
				g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
				g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
				g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
				auto& t = g.geometry.triangles;
				t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
				t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
				t.vertexStride = 12;
				t.maxVertex = src.vertices-1;
				t.indexType = VK_INDEX_TYPE_UINT32;
				t.vertexData.deviceAddress = packed.size()*4;
				std::vector<float> xyz(size_t(src.vertices)*3);
				src.copy_positions(xyz.data());
				packed.resize(packed.size()+xyz.size());
				memcpy(packed.data()+t.vertexData.deviceAddress/4,xyz.data(),xyz.size()*4);
				t.indexData.deviceAddress = packed.size()*4;
				for(int k=0;k<3*src.triangles;k++) if(src.indices[k]>t.maxVertex) return false;
				packed.insert(packed.end(),src.indices,src.indices+3*src.triangles);
				if(!Plan(job,src.triangles,false,scratch,stats)) return false;
				mesh = job.target;
				mesh->identity = src.geometry;
				++stats.builds;
			}
			else ++stats.reused;
			auto& inst = instances[i];
			memcpy(&inst.transform,src.transform,sizeof(src.transform));
			inst.mask = 255;
			inst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
			inst.accelerationStructureReference = mesh->address;
		}
		stats.instances = count;
		auto& last = jobs.emplace_back();
		auto& g = last.geometry;
		g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
		g.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
		g.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
		if(!Plan(last,count,true,scratch,stats)) return false;
		const auto alignment = limits.minAccelerationStructureScratchOffsetAlignment;
		const size_t offset = (packed.size()*4+15)&~size_t(15);
		stats.upload_bytes = offset+instances.size()*sizeof(instances[0]);
		if(stats.upload_bytes>max_alloc || scratch+alignment>max_alloc) return false;
		packed.resize(stats.upload_bytes/4);
		memcpy(packed.data()+offset/4,instances.data(),stats.upload_bytes-offset);
		struct Temporary {
			Impl& d;
			RawBuffer input{},work{};
			~Temporary(){ d.DestroyRawBuffer(input); d.DestroyRawBuffer(work); }
		} temp{d};
		if(!d.CreateRawBuffer(stats.upload_bytes,VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
		                      VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,temp.input) ||
		   !d.WriteRawBuffer(temp.input,0,packed.data(),stats.upload_bytes) ||
		   !d.CreateRawBuffer(scratch+alignment,VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
		                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,temp.work,GpuBufferMemory::DeviceLocal)) return false;
		const auto base = Address(temp.input), work = Address(temp.work);
		if(!base || base%16 || !work || !d.BeginTransfer(0)) return false;
		g.geometry.instances.data.deviceAddress = base+offset;
		for(auto& job:jobs) {
			if(&job!=&last) {
				job.geometry.geometry.triangles.vertexData.deviceAddress += base;
				job.geometry.geometry.triangles.indexData.deviceAddress += base;
			}
			job.info.scratchData.deviceAddress = (work+alignment-1)&~VkDeviceAddress(alignment-1);
			const auto* range = &job.range;
			build(d.transfer_commands,1,&job.info,&range);
			VkMemoryBarrier barrier{};
			barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
			barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
			barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
			const auto stage = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
			d.cmd_pipeline_barrier(d.transfer_commands,stage,stage | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			                       0,1,&barrier,0,nullptr,0,nullptr);
		}
		if(!d.FinishTransfer()) return false;
		top = last.target;
		previous_count = count;
		meshes.swap(next);
		return true;
	}
};

bool VulkanGpuDevice::SupportsRayQueries() const {
	return IsReady() && impl->ray_queries;
}

bool VulkanGpuDevice::PrepareRayScene(GpuBufferId table,const GpuRayInstance* inputs,int count,GpuRayStats& stats) {
	stats = {};
	if(!SupportsRayQueries()) { stats.reason = "Ray query features unavailable"; return false; }
	if(impl->HasOpenCommands()) { stats.reason = "Ray scene update requires completed commands"; return false; }
	int index = impl->buffers.Find(table.value);
	if(index<0) { stats.reason = "Missing scene table"; return false; }
	auto& buffer = impl->buffers[index];
	if(!(buffer.desc.usage & GpuBufferUsage_Storage)) { stats.reason = "Ray table requires storage usage"; return false; }
	if(!count) {
		buffer.tlas = VK_NULL_HANDLE;
		buffer.ray_scene.reset();
		return true;
	}
	auto scene = std::static_pointer_cast<Impl::RayScene>(buffer.ray_scene);
	TimeStop timer;
	if(!scene) {
		scene = std::make_shared<Impl::RayScene>(*impl);
		if(!scene->Init()) { stats.reason = "Missing ray procedures or vertex format"; return false; }
	}
	if(!scene->Update(inputs,count,stats)) { stats.reason = "Acceleration build failed or exceeded budget"; return false; }
	buffer.ray_scene = scene;
	buffer.tlas = scene->top->handle;
	stats.build_ms = timer.Elapsed()/1000.;
	return true;
}
}
