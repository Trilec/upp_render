#pragma once

#include "VulkanPlatform.h"
#include <cstring>

namespace Upp::VulkanPlatform {

constexpr int PipelineCacheLimit = 16 * 1024 * 1024;
constexpr int PipelineCacheHeaderSize = 32;
constexpr int PipelineCacheChecksumSize = 64;

inline bool MatchesPipelineCache(const String& data, const VkPhysicalDeviceProperties& properties)
{
	return data.GetCount() >= PipelineCacheHeaderSize &&
	       Peek32le(~data) == PipelineCacheHeaderSize &&
	       Peek32le(~data + 4) == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
	       uint32(Peek32le(~data + 8)) == properties.vendorID &&
	       uint32(Peek32le(~data + 12)) == properties.deviceID &&
	       std::memcmp(~data + 16, properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

class PipelineDiskCache {
public:
	String Load(const VkPhysicalDeviceProperties& device)
	{
		properties = device;
		String folder = GetEnv("UPP_RENDER_VULKAN_CACHE_DIR");
		if(folder == "off") return String();
		if(folder.IsEmpty()) folder = AppendFileName(GetConfigFolder(), "vulkan-cache");
		String identity = Format("%08x-%08x-%08x-", int(device.vendorID), int(device.deviceID), int(device.driverVersion));
		for(byte value : device.pipelineCacheUUID) identity << Format("%02x", int(value));
		path = AppendFileName(folder, identity + ".vkcache");
		FileIn file(path);
		if(!file || file.GetSize() < PipelineCacheChecksumSize + PipelineCacheHeaderSize ||
		   file.GetSize() > PipelineCacheChecksumSize + PipelineCacheLimit) return String();
		String checksum = file.Get(PipelineCacheChecksumSize);
		String data = file.Get(int(file.GetSize() - PipelineCacheChecksumSize));
		if(!MatchesPipelineCache(data, device) || SHA256String(data) != checksum) return String();
		loaded_checksum = checksum;
		return data;
	}

	void Save(VkDevice device, VkPipelineCache cache, PFN_vkGetPipelineCacheData read) const
	{
		if(path.IsEmpty() || !read) return;
		size_t size = 0;
		if(read(device, cache, &size, nullptr) != VK_SUCCESS ||
		   size <= PipelineCacheHeaderSize || size > PipelineCacheLimit) return;
		StringBuffer buffer{int(size)};
		if(read(device, cache, &size, buffer.Begin()) != VK_SUCCESS ||
		   size <= PipelineCacheHeaderSize || size > size_t(buffer.GetLength())) return;
		buffer.SetLength(int(size));
		String data = buffer;
		if(!MatchesPipelineCache(data, properties)) return;
		const String checksum = SHA256String(data);
		if(checksum == loaded_checksum || !RealizeDirectory(GetFileFolder(path))) return;
		const String temporary = path + "." + AsString(Uuid::Create()) + ".tmp";
		FileOut file(temporary);
		if(!file) return;
		file.Put(checksum);
		file.Put(data);
		file.Close();
		if(file.IsError() || !ReplacePipelineCacheFile(temporary, path)) FileDelete(temporary);
	}

private:
	VkPhysicalDeviceProperties properties{};
	String path, loaded_checksum;
};

}
