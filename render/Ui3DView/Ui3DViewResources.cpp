#include "Ui3DViewRenderer.h"
#include "../../shaders/Ui3DPhysicalVertexSpirv.h"
#include "../../shaders/Ui3DPhysicalFragmentSpirv.h"
#include "../../shaders/Ui3DPhysicalRaySpirv.h"
#include "../../shaders/Ui3DSurfaceVertSpirv.h"
#include "../../shaders/Ui3DSurfaceFragSpirv.h"
#include "../../shaders/Ui3DSurfaceEdgeFragSpirv.h"
#include "../../shaders/Ui3DResolveVertSpirv.h"
#include "../../shaders/Ui3DTemporalSpirv.h"
#include "../../shaders/Ui3DResolveFragSpirv.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace Upp { namespace Ui3DInternal {
bool ViewContent::Result(GpuDevice& device, GpuResult result, const char *operation, String& error)
{
	if(result == GpuResult::Ok) return true;
	error = String(operation) + ": " + DumpGpuResult(result);
	String detail = device.GetLastError();
	if(!detail.IsEmpty()) error << " (" << detail << ")";
	state->error = error;
	return false;
}

bool ViewContent::Buffer(GpuDevice& device, int usage, const void *data, int64 bytes,
                         GpuBufferId& id, String& error)
{
	GpuBufferDesc desc;
	desc.size = bytes;
	desc.usage = usage | GpuBufferUsage_TransferDst;
	desc.label = "Ui3DView retained geometry";
	if(!Result(device, device.CreateBuffer(desc, id), "create mesh buffer", error)) return false;
	if(!Result(device, device.WriteBuffer(id, 0, data, bytes), "upload mesh buffer", error)) {
		device.DestroyBuffer(id); id = GpuBufferId(); return false;
	}
	state->stats.uploaded_bytes += bytes;
	return true;
}

void ViewContent::ReleaseMesh(GpuDevice& device, MeshGpu& mesh)
{
	if(mesh.edges.IsValid()) device.DestroyBuffer(mesh.edges);
	if(mesh.indices.IsValid()) device.DestroyBuffer(mesh.indices);
	if(mesh.vertices.IsValid()) device.DestroyBuffer(mesh.vertices);
	mesh = MeshGpu();
}

static void PackVertices(const Scene3DMesh& source,Scene3DVec3 origin,MeshVertex* out)
{
    for(const auto& v:source.GetVertices()){
        const auto& p=v.position;
        *out++={float(p.x-origin.x),float(p.y-origin.y),float(p.z-origin.z),
            float(v.normal.x),float(v.normal.y),float(v.normal.z),v.u,v.v,v.r,v.g,v.b,v.a};
    }
}

bool ViewContent::UpdateSkinBuffer(GpuDevice& device,MeshGpu& mesh,const Scene3DMesh& source,String& error)
{
    mesh.local_origin=source.GetBounds().GetCenter();
    const size_t count=source.GetVertices().size();
    std::unique_ptr<MeshVertex[]> packed(new MeshVertex[count]);
    PackVertices(source,mesh.local_origin,packed.get());
    const int64 bytes=int64(count*sizeof(MeshVertex));
    if(!mesh.vertices.IsValid())return Buffer(device,GpuBufferUsage_Vertex,packed.get(),bytes,mesh.vertices,error);
    if(!Result(device,device.WriteBuffer(mesh.vertices,0,packed.get(),bytes),"update skin vertices",error))return false;
    state->stats.uploaded_bytes+=bytes;
    return true;
}

bool ViewContent::EnsureMesh(GpuDevice& device, std::shared_ptr<const Scene3DMesh> source,
                             bool need_edges, bool deforming, String& error)
{
	auto found=meshes.find(source.get());
	const auto& faces=source->GetIndices();
	auto acquire=[&](uint32 layout,int usage,int64 bytes,const GpuImmutableBufferFill& fill,GpuBufferId& id) {
		bool uploaded=false;
		const auto result=device.AcquireImmutableBuffer(source,layout,usage,bytes,fill,id,uploaded);
		if(result==GpuResult::Unsupported) {
			std::vector<byte> data(static_cast<size_t>(bytes));
			if(!fill(data.data(),bytes,error)) return false;
			return Buffer(device,usage,data.data(),bytes,id,error);
		}
		if(!Result(device,result,"acquire immutable mesh buffer",error)) return false;
		if(uploaded) state->stats.uploaded_bytes+=bytes;
		return true;
	};
	if(found==meshes.end()) {
		MeshGpu mesh;
		mesh.source=source;
		mesh.local_origin=source->GetBounds().GetCenter();
		mesh.index_count=int(faces.size());
		const auto& input=source->GetVertices();
		mesh.deforming=deforming;
		const bool ready=deforming?UpdateSkinBuffer(device,mesh,*source,error):
		    acquire(2,GpuBufferUsage_Vertex,int64(input.size()*sizeof(MeshVertex)),
		        [&](void* destination,int64,String&) {
		            PackVertices(*source,mesh.local_origin,static_cast<MeshVertex*>(destination));
		            return true;
		        },mesh.vertices);
		if(!ready || !Buffer(device,GpuBufferUsage_Index,faces.data(),int64(faces.size()*sizeof(uint32)),mesh.indices,error)) {
			ReleaseMesh(device,mesh);
			return false;
		}
		found=meshes.emplace(source.get(),std::move(mesh)).first;
		++state->stats.mesh_uploads;
		state->stats.resident_meshes=(int)meshes.size();
	}
	auto& mesh=found->second;
	if(!need_edges || mesh.edges.IsValid()) return true;

	const auto& outline=source->GetViewportOutline();
	struct Edge {uint32 a,b;};
	static_assert(sizeof(Edge)==2*sizeof(uint32),"packed edge index pair");
	std::vector<Edge> edges;
	if(outline.empty()) {
		// Solid drawing never allocates or sorts a second copy of the topology.
		edges.reserve(faces.size());
		auto edge=[&](uint32 a,uint32 b) {edges.push_back({std::min(a,b),std::max(a,b)});};
		for(size_t i=0;i<faces.size();i+=3) {
			edge(faces[i],faces[i+1]);
			edge(faces[i+1],faces[i+2]);
			edge(faces[i+2],faces[i]);
		}
		std::sort(edges.begin(),edges.end(),[](const Edge& a,const Edge& b) {
			return a.a<b.a || (a.a==b.a && a.b<b.b);
		});
		edges.erase(std::unique(edges.begin(),edges.end(),[](const Edge& a,const Edge& b) {
			return a.a==b.a && a.b==b.b;
		}),edges.end());
	}
	const void* indices=outline.empty()?static_cast<const void*>(edges.data()):outline.data();
	const int count=outline.empty()?int(2*edges.size()):int(outline.size());
	if(!Buffer(device,GpuBufferUsage_Index,indices,int64(count)*sizeof(uint32),mesh.edges,error)) return false;
	mesh.edge_count=count;
	return true;
}

bool ViewContent::EnsureDecorations(GpuDevice& device, Size viewport, String& error)
{
	if(!state->options.show_grid && !state->options.show_axes) return true;
	Ui3DViewGridLayout next;
	if(!ComputeUi3DViewGridLayout(state->camera, state->options, viewport, next)) {
		error = state->error = "invalid camera/grid state"; return false;
	}
	if(have_grid_layout && next == grid_layout && decoration_revision == state->decoration_revision) return true;
	std::vector<MeshVertex> vertices;
	std::vector<uint32> indices;
	const auto grid_anchor=next.ToWorld(next.center_u,next.center_v);
	auto origin=grid_anchor;
	auto line = [&](Scene3DVec3 a, Scene3DVec3 b, Rgba8 color) {
		const uint32 index = (uint32)vertices.size();
		for(const Scene3DVec3& p : { a-origin, b-origin })
			vertices.push_back({float(p.x),float(p.y),float(p.z),0,1,0,0,0,
			                    Linear(color.r),Linear(color.g),Linear(color.b),1});
		indices.push_back(index); indices.push_back(index + 1);
	};
	const double step = next.spacing, span = next.extent * step;
	for(int i = -next.extent; i <= next.extent; ++i) {
		const double u = next.center_u + i * step, v = next.center_v + i * step;
		line(next.ToWorld(next.center_u - span, v), next.ToWorld(next.center_u + span, v), state->options.grid_color);
		line(next.ToWorld(u, next.center_v - span), next.ToWorld(u, next.center_v + span), state->options.grid_color);
	}
	MeshGpu new_grid, new_axes;
	new_grid.local_origin=grid_anchor;
	bool ok = Buffer(device, GpuBufferUsage_Vertex, vertices.data(),
	                 (int64)vertices.size() * sizeof(MeshVertex), new_grid.vertices, error) &&
	          Buffer(device, GpuBufferUsage_Index, indices.data(),
	                 (int64)indices.size() * sizeof(uint32), new_grid.indices, error);
	new_grid.index_count = (int)indices.size();
	vertices.clear(); indices.clear();
	origin={};
	const double length = std::min(span, 3.0 * step);
	line(Scene3DVec3(), Scene3DVec3(length, 0, 0), Rgba8(213, 91, 94));
	line(Scene3DVec3(), Scene3DVec3(0, length, 0), Rgba8(110, 186, 120));
	line(Scene3DVec3(), Scene3DVec3(0, 0, length), Rgba8(99, 153, 226));
	ok = ok &&
	     Buffer(device, GpuBufferUsage_Vertex, vertices.data(),
	            (int64)vertices.size() * sizeof(MeshVertex), new_axes.vertices, error) &&
	     Buffer(device, GpuBufferUsage_Index, indices.data(),
	            (int64)indices.size() * sizeof(uint32), new_axes.indices, error);
	new_axes.index_count = (int)indices.size();
	if(!ok) { ReleaseMesh(device, new_grid); ReleaseMesh(device, new_axes); return false; }
	ReleaseMesh(device, grid); ReleaseMesh(device, axes);
	grid = std::move(new_grid); axes = std::move(new_axes);
	grid_layout = next; have_grid_layout = true;
	decoration_revision = state->decoration_revision;
	return true;
}

bool ViewContent::EnsureGridOrigin(GpuDevice& device, Size viewport, String& error)
{
	const auto& camera = state->camera;
	if(grid_origin_camera == camera.revision && grid_origin_size == viewport &&
	   grid_origin_layout == decoration_revision) return true;

	// Expand the two world-zero centerlines in screen pixels. Preserve their
	// projected depth at both endpoints so opaque geometry still occludes them.
	const auto eye = camera.GetEye();
	Scene3DVec3 right, up, forward;
	camera.GetBasis(right, up, forward);
	std::array<MeshVertex, 24> vertices{};
	int count = 0;
	auto stroke = [&](Scene3DVec3 a, Scene3DVec3 b, Rgba8 color) {
		const double za = (a - eye).Dot(forward), zb = (b - eye).Dot(forward);
		const double inset = std::min(camera.near_plane * 1e-6, (camera.far_plane - camera.near_plane) * .01);
		const double near_depth = camera.near_plane + inset;
		const double far_depth = camera.far_plane - inset;
		if(std::max(za, zb) < near_depth || std::min(za, zb) > far_depth) return;
		const auto segment = b - a;
		if(za != zb) {
			a = a + segment * ((std::clamp(za, near_depth, far_depth) - za) / (zb - za));
			b = b + segment * ((std::clamp(zb, near_depth, far_depth) - zb) / (zb - za));
		}
		Pointf start, end;
		double start_depth, end_depth;
		if(!camera.Project(a, viewport, start, start_depth) || !camera.Project(b, viewport, end, end_depth)) return;
		const Pointf delta = end - start;
		const double length = std::hypot(delta.x, delta.y);
		if(length < .5) return;
		const Pointf across(-delta.y / length, delta.x / length);
		const float r = Linear(color.r), g = Linear(color.g), b_linear = Linear(color.b);
		auto vertex = [&](Pointf pixel, double depth, double shift, float alpha) {
			pixel += across * shift;
			vertices[count++] = {(float)(2 * pixel.x / viewport.cx - 1),
			                     (float)(2 * pixel.y / viewport.cy - 1), float(1-depth),
			                     0, 1, 0, 0, 0, r, g, b_linear, alpha};
		};
		auto strip = [&](double inner, double outer, float alpha) {
			vertex(start, start_depth, inner, alpha); vertex(end, end_depth, inner, alpha);
			vertex(end, end_depth, outer, alpha); vertex(start, start_depth, outer, alpha);
		};
		strip(-1.5, -.5, .28f);
		strip(-.5, .5, .86f);
		strip(.5, 1.5, .28f);
	};
	const auto& grid = grid_layout;
	const double span = grid.extent * grid.spacing;
	if(grid.plane != Ui3DGridPlane::YZ && std::abs(grid.center_v) <= span)
		stroke({grid.center_u - span, 0, 0}, {grid.center_u + span, 0, 0}, Rgba8(161, 100, 96));
	if(grid.plane != Ui3DGridPlane::XY && std::abs(grid.center_u) <= span)
		stroke({0, 0, grid.center_v - span}, {0, 0, grid.center_v + span}, Rgba8(91, 125, 174));
	if(count && !grid_origin.vertices.IsValid()) {
		std::array<uint32, 36> indices{};
		for(uint32 i = 0; i < 6; ++i) {
			const uint32 k = i * 4;
			const std::array<uint32, 6> quad{k, k+1, k+2, k, k+2, k+3};
			std::copy(quad.begin(), quad.end(), indices.begin() + i * 6);
		}
		if(!Buffer(device, GpuBufferUsage_Vertex, vertices.data(), sizeof(vertices), grid_origin.vertices, error) ||
		   !Buffer(device, GpuBufferUsage_Index, indices.data(), sizeof(indices), grid_origin.indices, error)) {
			ReleaseMesh(device, grid_origin); return false;
		}
	} else if(count && !Result(device, device.WriteBuffer(grid_origin.vertices, 0, vertices.data(),
	                   count * sizeof(MeshVertex)), "update grid origin strokes", error)) return false;

	grid_origin.index_count = count / 4 * 6;
	grid_origin_camera = camera.revision;
	grid_origin_size = viewport;
	grid_origin_layout = decoration_revision;
	return true;
}

bool ViewContent::EnsureDepth(GpuDevice& device, Size size, String& error)
{
	const bool request=state->options.temporal_lighting;
	if(depth.IsValid() && size == depth_size && request==depth_requested) return true;
	if(size.cx <= 0 || size.cy <= 0 || (int64)size.cx * size.cy > 16 * 1024 * 1024) {
		error = state->error = "Ui3DView target must be nonempty and at most 16 million pixels";
		return false;
	}
	GpuTextureCapabilities caps;
	if(!Result(device, device.GetTextureCapabilities(GpuFormat::D32F,
	                  GpuTextureUsage_DepthAttachment, caps), "query depth support", error)) return false;
	if(!caps.depth_attachment) {
		error = state->error = "backend does not support the required D32F depth attachment"; return false;
	}
	GpuTextureDesc desc;
	desc.size = size; desc.format = GpuFormat::D32F;
	desc.usage = GpuTextureUsage_DepthAttachment;
	desc.label = "Ui3DView retained depth";
	GpuTextureId replacement;
	const int sampled=GpuTextureUsage_DepthAttachment|GpuTextureUsage_Sampled;
	if(request && device.GetTextureCapabilities(GpuFormat::D32F,sampled,caps)==GpuResult::Ok &&
	   caps.sampled && caps.depth_attachment){
		desc.usage=sampled;
		if(device.CreateTexture(desc,replacement)!=GpuResult::Ok)desc.usage=GpuTextureUsage_DepthAttachment;
	}
	if(desc.usage!=sampled && !Result(device,device.CreateTexture(desc,replacement),"create depth target",error))return false;
	depth_requested=request;
	depth_sampled=desc.usage==sampled;
	if(depth.IsValid()) device.DestroyTexture(depth);
	depth = replacement; depth_size = size;
	++state->stats.depth_rebuilds;
	return true;
}

bool ViewContent::EnsureOcclusionDepth(GpuDevice& device, Size size, String& error)
{
    if(state->options.wireframe ||
       (state->options.mesh_review != Ui3DMeshReview::AmbientOcclusion && state->options.screen_ao_strength <= 0)) {
        if(occlusion_depth.IsValid()) device.DestroyTexture(occlusion_depth);
        occlusion_depth=GpuTextureId();
        occlusion_size=Size(0,0);
        return true;
    }
    if(occlusion_depth.IsValid() && occlusion_size==size) return true;

    GpuTextureDesc desc;
    desc.size=size;
    desc.format=GpuFormat::RGBA8;
    desc.usage=GpuTextureUsage_ColorAttachment|GpuTextureUsage_Sampled;
    desc.label="Ui3DView encoded occlusion depth";
    GpuTextureId replacement;
    if(!Result(device,device.CreateTexture(desc,replacement),"create occlusion depth",error)) return false;
    if(occlusion_depth.IsValid()) device.DestroyTexture(occlusion_depth);
    occlusion_depth=replacement;
    occlusion_size=size;
    return true;
}

float Linear(byte value)
{
    const float x=value/255.0f;
    return x<=0.04045f?x/12.92f:std::pow((x+0.055f)/1.055f,2.4f);
}
bool IsSrgb(GpuFormat format)
{
    return format==GpuFormat::RGBA8Srgb || format==GpuFormat::BGRA8Srgb;
}
GpuClearColor ClearColor(Rgba8 color)
{
    GpuClearColor result;
    result.red=Linear(color.r); result.green=Linear(color.g); result.blue=Linear(color.b);
    result.alpha=1; return result;
}

// Generated atlases belong to one view. Material images remain immutable and
// shareable. Compare non-overlapping tiles so removing a caster also restores
// every texel of its old shadow. Submit all changes in one transfer.
bool ViewContent::UpdateAtlas(GpuDevice& device,std::shared_ptr<const Scene3DTexture>& current,
                              std::shared_ptr<const Scene3DTexture> next,String& error)
{
    const auto old=textures.find(current.get());
    if(old==textures.end()){current=std::move(next);return true;}
    const auto texture=old->second.texture;
    const auto& prior=current->GetPixels();
    if(!next || next->GetSize()!=current->GetSize()){
        if(!Result(device,device.DestroyTexture(texture),"retire lighting atlas",error))return false;
        state->stats.resident_texture_bytes-=prior.size();
        textures.erase(old);current=std::move(next);return true;
    }
    const auto& pixels=next->GetPixels();
    const Size size=next->GetSize();
    const int pitch=4*size.cx;
    std::vector<GpuTextureUpload> changes;
    auto add=[&](int x,int y,int w,int h){
        auto& upload=changes.emplace_back();
        const size_t offset=size_t(y)*pitch+4*x;
        upload.texture=texture;upload.region.origin=Point(x,y);
        upload.region.size=Size(w,h);upload.region.row_pitch=pitch;
        upload.data=pixels.data()+offset;upload.bytes=pixels.size()-offset;
    };
    for(int y=0;y<size.cy && changes.size()<=256;y+=32){
        const int h=std::min(32,size.cy-y);
        const size_t row=size_t(y)*pitch;
        if(!std::memcmp(prior.data()+row,pixels.data()+row,h*pitch))continue;
        for(int x=0;x<size.cx;x+=32){
            const int w=std::min(32,size.cx-x);
            for(int j=0;j<h;j++){
                const size_t at=row+j*pitch+4*x;
                if(std::memcmp(prior.data()+at,pixels.data()+at,4*w)){
                    add(x,y,w,h);break;
                }
            }
        }
    }
    if(changes.size()>256){changes.clear();add(0,0,size.cx,size.cy);}
    if(!changes.empty()){
        if(!Result(device,device.WriteTextures(changes.data(),int(changes.size())),"update lighting atlas",error))return false;
        ++state->stats.texture_uploads;
        for(const auto& u:changes)state->stats.uploaded_bytes+=int64(u.region.size.cx)*u.region.size.cy*4;
    }
    textures.erase(old);
    current=std::move(next);
    textures.emplace(current.get(),TextureGpu{current,texture});
    return true;
}

bool ViewContent::EnsureTexture(GpuDevice& device,std::shared_ptr<const Scene3DTexture> source,
                               GpuTextureId& out,String& error,bool mipmaps)
{
    if(source) {
        const auto found=textures.find(source.get());
        if(found!=textures.end()) { out=found->second.texture; return true; }
    }
    else if(white_texture.IsValid()) { out=white_texture; return true; }
    static const byte white[]={255,255,255,255};
    const Size size=source?source->GetSize():Size(1,1);
    const GpuFormat format=source && source->GetColorSpace()==Scene3DTextureColorSpace::Srgb?
        GpuFormat::RGBA8Srgb:GpuFormat::RGBA8;
    GpuTextureCapabilities caps;
    if(!Result(device,device.GetTextureCapabilities(format,
        GpuTextureUsage_Sampled|GpuTextureUsage_TransferDst,caps),"query material texture support",error))
        return false;
    if(!caps.sampled || !caps.linear_filter || !caps.transfer_dst) {
        error=state->error="The backend cannot linearly sample the declared material texture."; return false;
    }
    GpuTextureDesc desc;
    desc.size=size; desc.format=format; desc.usage=GpuTextureUsage_Sampled|GpuTextureUsage_TransferDst;
    if(mipmaps && source && source!=probe_map && source!=shadow_map && source!=clearance_map && caps.mip_blit && max(size.cx,size.cy)>=16){
        desc.usage|=GpuTextureUsage_TransferSrc;
        for(int side=max(size.cx,size.cy);side>1;side/=2)++desc.mip_levels;
    }
    desc.label=source?"Ui3DView immutable material pixels":"Ui3DView neutral white material";
    GpuTextureId texture;
    const void* data=source?static_cast<const void*>(source->GetPixels().data()):white;
    const int64 bytes=source?(int64)source->GetPixels().size():4;
    // The retained source pins the identity for the lifetime of this lease.
    const auto identity=source?reinterpret_cast<uintptr_t>(source.get()):reinterpret_cast<uintptr_t>(white);
    bool uploaded=false;
    if(source && (source==shadow_map || source==clearance_map)){
        desc.label="Ui3DView mutable lighting atlas";
        if(!Result(device,device.CreateTexture(desc,texture),"allocate lighting atlas",error))return false;
        GpuTextureWriteDesc write;write.size=size;write.row_pitch=size.cx*4;
        if(!Result(device,device.WriteTexture(texture,write,data,bytes),"initialize lighting atlas",error)){
            device.DestroyTexture(texture);return false;
        }
        uploaded=true;
    }
    else if(!Result(device,device.AcquireImmutableTexture(identity,desc,data,bytes,texture,uploaded),
               "acquire immutable material texture",error))return false;
    if(source) {
        TextureGpu entry; entry.source=source; entry.texture=texture;
        textures.emplace(source.get(),std::move(entry));
        state->stats.resident_texture_bytes+=bytes;
        state->stats.resident_textures=(int)textures.size();
    }
    else white_texture=texture;
    if(uploaded) {
        ++state->stats.texture_uploads;
        state->stats.uploaded_bytes+=bytes;
    }
    out=texture; return true;
}

bool ViewContent::EnsureShaders(GpuDevice& device,String& error)
{
    struct ShaderSource {
        GpuShaderStage stage; const uint32_t* words; int bytes; const char* name; GpuShaderId* id;
    };
    const ShaderSource sources[]={
        {GpuShaderStage::Vertex,kUi3DPhysicalVertex,sizeof(kUi3DPhysicalVertex),"Physical material vertex",&physical_vertex},
        {GpuShaderStage::Fragment,kUi3DPhysicalFragment,sizeof(kUi3DPhysicalFragment),"Physical material fragment",&physical_fragment},
        {GpuShaderStage::Vertex,kUi3DSurfaceVertex,sizeof(kUi3DSurfaceVertex),"Ui3DView surface vertex",&vertex_shader},
        {GpuShaderStage::Fragment,kUi3DSurfaceFragment,sizeof(kUi3DSurfaceFragment),"Ui3DView material coverage",&surface_shader},
        {GpuShaderStage::Fragment,kUi3DSurfaceEdgeFragment,sizeof(kUi3DSurfaceEdgeFragment),"Ui3DView material edges",&edge_shader},
        {GpuShaderStage::Vertex,kUi3DResolveVertex,sizeof(kUi3DResolveVertex),"Ui3DView resolve vertex",&resolve_vertex_shader},
        {GpuShaderStage::Fragment,kUi3DResolveFragment,sizeof(kUi3DResolveFragment),"Ui3DView linear to sRGB resolve",&resolve_fragment_shader}
    };
    for(const auto& source:sources) if(!source.id->IsValid()) {
        GpuShaderDesc desc; desc.stage=source.stage; desc.format=GpuShaderFormat::SpirV;
        desc.code=String(reinterpret_cast<const char*>(source.words),source.bytes); desc.label=source.name;
        if(!Result(device,device.CreateShader(desc,*source.id),"create scene shader",error)) return false;
    }
    return true;
}

bool ViewContent::EnsurePipeline(GpuDevice& device,GpuFormat format,int kind,bool blend,
                                bool cull,bool repeat,GpuPipelineId& out,String& error)
{
    // The encoded depth and HDR passes can coexist in the same command
    // list. Keep both pipelines alive until the view releases them.
    const bool ray=kind==3 && ray_active;
    if(ray && !ray_fragment.IsValid()){
        GpuShaderDesc shader;
        shader.stage=GpuShaderStage::Fragment;shader.format=GpuShaderFormat::SpirV;
        shader.code=String(reinterpret_cast<const char*>(kUi3DPhysicalRay),sizeof(kUi3DPhysicalRay));
        shader.label="Physical inline ray queries";
        if(!Result(device,device.CreateShader(shader,ray_fragment),"create ray shader",error))return false;
    }
    const auto key=std::make_tuple(format,ray?4:kind,blend,cull,repeat);
    const auto found=pipelines.find(key);
    if(found!=pipelines.end()) { out=found->second; return true; }
    GpuPipelineDesc desc;
    const bool physical=kind==3;
    desc.color_format=format; desc.vertex_shader=physical?physical_vertex:vertex_shader;
    desc.fragment_shader=ray?ray_fragment:physical?physical_fragment:kind?edge_shader:surface_shader;
    desc.vertex_layout=GpuVertexLayout::Position3Normal3Uv2Color4F;
    desc.parameter_bytes=sizeof(MeshParameters);
    desc.sampled_texture_count=physical?8:1;
    desc.graphics_storage=physical;
    desc.ray_query=ray;
    desc.sampler_filter=GpuSamplerFilter::Linear;
    desc.sampler_address=repeat?GpuSamplerAddressMode::Repeat:GpuSamplerAddressMode::ClampToEdge;
    desc.blend_mode=blend?GpuBlendMode::SourceOver:GpuBlendMode::Opaque;
    desc.depth_format=GpuFormat::D32F; desc.depth_test=true; desc.depth_write=kind!=2 && !blend;
    desc.depth_compare=GpuCompareOp::GreaterEqual;
    desc.cull_mode=(kind==0 || physical) && cull?GpuCullMode::Back:GpuCullMode::None;
    desc.front_face=GpuFrontFace::CounterClockwise;
    desc.topology=kind && !physical?GpuPrimitiveTopology::LineList:GpuPrimitiveTopology::TriangleList;
    desc.label=physical?"Ui3DView physical material":kind?"Ui3DView depth-tested material edges":"Ui3DView sampled material surface";
    GpuPipelineId pipeline;
    if(!Result(device,device.CreatePipeline(desc,pipeline),"create scene pipeline",error)) return false;
    pipelines.emplace(key,pipeline); out=pipeline; return true;
}

bool ViewContent::EnsureTarget(GpuDevice& device,const GpuFrameInfo& frame,Size shading_size,
                              GpuFrameInfo& target,String& error)
{
    target=frame;
    if(frame.color_format!=GpuFormat::RGBA8 && frame.color_format!=GpuFormat::BGRA8 &&
       !IsSrgb(frame.color_format)) {
        error=state->error="Ui3DView requires an explicit RGBA/BGRA UNORM or sRGB target."; return false;
    }
    tone_map=state->options.mesh_review==Ui3DMeshReview::Default &&
             (has_hdr_radiance || (has_lit_surfaces && state->options.lighting && !state->options.wireframe));
    const bool hdr=tone_map || exposure_stops!=0.f;
    const GpuFormat format=hdr ? GpuFormat::RGBA16F : GpuFormat::RGBA8Srgb;
    if(shading_size==frame.size && !hdr && !occlusion_depth.IsValid() && IsSrgb(frame.color_format)) {
        if(working_color.IsValid()) device.DestroyTexture(working_color);
        working_color=GpuTextureId(); working_size=Size(0,0); return true;
    }
    // Blend in a genuine sRGB attachment's linear working space, then encode
    // exactly once into an UNORM display target. Gamma-space blending is avoided.
    if(!working_color.IsValid() || working_size!=shading_size || working_format!=format) {
        GpuTextureDesc desc; desc.size=shading_size; desc.format=format;
        desc.usage=GpuTextureUsage_ColorAttachment|GpuTextureUsage_Sampled;
        desc.label="Ui3DView retained linear-blending attachment";
        GpuTextureId replacement;
        if(!Result(device,device.CreateTexture(desc,replacement),"create linear-blending target",error)) return false;
        if(working_color.IsValid()) device.DestroyTexture(working_color);
        working_color=replacement; working_size=shading_size; working_format=format; ++state->stats.working_target_rebuilds;
    }
    target.size=shading_size; target.color_target=working_color; target.color_format=format;
    return true;
}

bool ViewContent::EnsureFullscreenTriangle(GpuDevice& device,String& error)
{
    if(resolve_vertices.IsValid()) return true;
    const float vertices[]={
        -1,-1,0,0,1,1,1,1,
         3,-1,2,0,1,1,1,1,
        -1, 3,0,2,1,1,1,1
    };
    return Buffer(device,GpuBufferUsage_Vertex,vertices,sizeof(vertices),resolve_vertices,error);
}

void ViewContent::ReleaseHistory(GpuDevice& device)
{
    if(previous_depth.IsValid())device.DestroyTexture(previous_depth);
    previous_depth=GpuTextureId();
    for(auto& texture:history){
        if(texture.IsValid())device.DestroyTexture(texture);
        texture=GpuTextureId();
    }
    if(history_pipeline.IsValid())device.DestroyPipeline(history_pipeline);
    if(history_shader.IsValid())device.DestroyShader(history_shader);
    history_shader=GpuShaderId();history_pipeline=GpuPipelineId();
    history_size=Size(0,0);history_count=history_front=0;
    history_scene.reset();history_key.clear();accumulating=false;
    state->stats.temporal_samples=0;
}

bool ViewContent::PrepareHistory(GpuDevice& device,const std::shared_ptr<const Scene3DSnapshot>& scene,
                                 Size size,String& error)
{
    const auto& o=state->options;
    reproject=false;
    accumulating=scene && o.temporal_lighting && o.lighting_debug==Ui3DLightingDebug::None &&
        working_format==GpuFormat::RGBA16F && working_color.IsValid() && !state->stats.room_probe_pending && state->stats.physical_shadow_tier>0 &&
        o.physical_cast_shadows && o.physical_equipment_direct && !ray_objects.empty();
    if(!accumulating){
        history_count=0;
        if(!o.temporal_lighting || !scene)ReleaseHistory(device);
        return true;
    }
    if(size!=history_size){
        ReleaseHistory(device);
        // A history pair costs 24 bytes per pixel. Never make the scene depend
        // on this optional allocation when the viewport exceeds its budget.
        if(int64(size.cx)*size.cy>16*1024*1024)return true;
        GpuTextureDesc t;t.size=size;t.format=GpuFormat::RGBA16F;
        t.usage=GpuTextureUsage_ColorAttachment|GpuTextureUsage_Sampled;
        t.label="Ui3DView temporal HDR mean";
        for(auto& image:history)if(device.CreateTexture(t,image)!=GpuResult::Ok){
            ReleaseHistory(device);return true;
        }
        t.format=GpuFormat::D32F;t.label="Previous temporal depth";
        t.usage=GpuTextureUsage_DepthAttachment|GpuTextureUsage_Sampled;
        if(depth_sampled && device.CreateTexture(t,previous_depth)!=GpuResult::Ok)
            previous_depth=GpuTextureId(); // Stationary accumulation remains available.
        t.format=GpuFormat::RGBA16F;
        GpuShaderDesc shader;shader.stage=GpuShaderStage::Fragment;shader.format=GpuShaderFormat::SpirV;
        shader.code=String(reinterpret_cast<const char*>(kUi3DTemporal),sizeof(kUi3DTemporal));
        shader.label="Temporal HDR accumulation";
        GpuPipelineDesc p;p.color_format=t.format;p.vertex_shader=resolve_vertex_shader;
        p.vertex_layout=GpuVertexLayout::Position2Uv2Color4F;p.parameter_bytes=sizeof(history_params);
        p.sampled_texture_count=4;p.sampler_filter=GpuSamplerFilter::Nearest;p.label=shader.label;
        if(!Result(device,device.CreateShader(shader,history_shader),"create temporal shader",error)){
            ReleaseHistory(device);return false;
        }
        p.fragment_shader=history_shader;
        if(!Result(device,device.CreatePipeline(p,history_pipeline),"create temporal pipeline",error)){
            ReleaseHistory(device);return false;
        }
        history_size=size;accumulating=true;
    }
    const auto& camera=state->camera;
    const auto eye=camera.GetEye();
    const auto matrix=camera.GetEyeRelativeViewProjection(size,true);
    std::vector<double> key={double(state->lighting_revision),
        double(state->decoration_revision),double(state->selection_revision),double(state->stats.room_probe_builds),
        double(state->stats.room_probe_cache_hits),double(state->stats.physical_shadow_tier),
        double(shadow_static_revision),double(equipment_revision),double(int(o.ray_mode)),double(int(o.room_bounce)),
        double(o.static_room_lighting),double(o.physical_room_reflections),double(o.physical_contact_shadows),
        double(o.physical_ground_bounce),double(o.physical_equipment_contact),double(state->final_capture)};
    const auto old=history_camera.GetEyeRelativeViewProjection(size,true);
    const auto delta=eye-history_camera.GetEye();
    const bool changed=delta.Length()>0 || !std::equal(matrix.m,matrix.m+16,old.m);
    const bool compatible=history_count && history_scene.lock()==scene && key==history_key;
    if(!compatible || changed){
        if(compatible && previous_depth.IsValid() && !state->final_capture && camera.orthographic==history_camera.orthographic &&
           camera.near_plane==history_camera.near_plane && camera.far_plane==history_camera.far_plane){
            Scene3DVec3 r,u,f,pr,pu,pf;
            camera.GetBasis(r,u,f);history_camera.GetBasis(pr,pu,pf);
            // Invert the eye-relative projection in double precision. The
            // previous eye offset stays small even for large world origins.
            const double sx=Scene3DVec3(matrix.m[0],matrix.m[4],matrix.m[8]).Dot(r);
            const double sy=Scene3DVec3(matrix.m[1],matrix.m[5],matrix.m[9]).Dot(u);
            const double n=camera.near_plane,z=camera.far_plane;
            Scene3DMatrix inv;
            auto column=[&](int k,Scene3DVec3 v,double w){
                inv.m[k]=v.x;inv.m[k+1]=v.y;inv.m[k+2]=v.z;inv.m[k+3]=w;
            };
            column(0,r*(1/sx),0);column(4,u*(1/sy),0);
            if(camera.orthographic){
                column(8,f*(n-z),0);column(12,f*z,1);
            }else{
                column(8,{},1/n-1/z);column(12,f,1/z);
            }
            const auto transform=old*Scene3DMatrix::Translation(delta)*inv;
            reproject=f.Dot(pf)>.995 && u.Dot(pu)>.995 && delta.Length()<.5;
            for(int i=0;i<16;++i)history_params[i]=float(transform.m[i]);
            history_params[18]=camera.orthographic?float(1/(z-n)):0.f;
        }
        history_scene=scene;history_key=std::move(key);
        history_count=0;
        if(!reproject){history_phase=0;++state->stats.temporal_resets;}
    }
    return true;
}

bool ViewContent::PrepareResolve(GpuDevice& device,const GpuFrameInfo& frame,String& error)
{
    if(!working_color.IsValid()) return true;
    if(resolve_format!=frame.color_format) {
        if(resolve_pipeline.IsValid()) device.DestroyPipeline(resolve_pipeline);
        resolve_pipeline=GpuPipelineId(); resolve_format=frame.color_format;
    }
    if(!resolve_pipeline.IsValid()) {
        GpuPipelineDesc desc; desc.color_format=frame.color_format;
        desc.vertex_shader=resolve_vertex_shader; desc.fragment_shader=resolve_fragment_shader;
        desc.vertex_layout=GpuVertexLayout::Position2Uv2Color4F;
        desc.parameter_bytes=11*sizeof(float);
        desc.sampled_texture_count=2; desc.sampler_filter=GpuSamplerFilter::Linear;
        desc.blend_mode=GpuBlendMode::Opaque; desc.label="Ui3DView final sRGB encoding";
        if(!Result(device,device.CreatePipeline(desc,resolve_pipeline),"create color resolve",error)) return false;
    }
    return EnsureFullscreenTriangle(device,error);
}

bool ViewContent::RecordResolve(GpuDevice& device,GpuCommandListId command,const GpuFrameInfo& frame,String& error)
{
    if(!working_color.IsValid())return true;
    GpuRenderPassDesc pass; pass.color_target=frame.color_target; pass.color_format=frame.color_format;
    pass.color_load=GpuLoadOp::Clear; pass.color_store=GpuStoreOp::Store; pass.flip_viewport_y=false;
    pass.label="Ui3DView display resolve";
    const auto& camera=state->camera;
    const auto projection=camera.GetEyeRelativeViewProjection(frame.size,true);
    Scene3DVec3 right,up,forward;
    camera.GetBasis(right,up,forward);
    const Scene3DVec3 x(projection.m[0],projection.m[4],projection.m[8]);
    const Scene3DVec3 y(projection.m[1],projection.m[5],projection.m[9]);
    const bool ao=occlusion_depth.IsValid();
    // 0 disables AO, 1 displays the diagnostic, and 2..3 blends it over shading.
    const float ao_policy = !ao ? 0.f : state->options.mesh_review == Ui3DMeshReview::AmbientOcclusion
        ? 1.f : 2.f + state->options.screen_ao_strength;
    GpuTextureId source=working_color;
    if(accumulating){
        source=history[history_front];
        if(history_count<HistoryLimit){
            GpuRenderPassDesc average=pass;
            average.color_target=history[1-history_front];average.color_format=GpuFormat::RGBA16F;
            average.label="Temporal mean before display transform";
            history_params[16]=1.f/(history_count+1);
            history_params[17]=reproject?1.f:0.f;
            const GpuTextureId inputs[]={working_color,(history_count||reproject)?source:working_color,
                                         reproject?depth:working_color,reproject?previous_depth:working_color};
            if(!Result(device,device.BeginRenderPass(command,average),"begin history",error) ||
               !Result(device,device.SetPipeline(command,history_pipeline),"bind history",error) ||
               !Result(device,device.SetVertexBuffer(command,resolve_vertices),"bind history triangle",error) ||
               !Result(device,device.SetGraphicsResources(command,inputs,4,GpuBufferId()),"bind history inputs",error) ||
               !Result(device,device.SetGraphicsParameters(command,history_params,sizeof(history_params)),"set history weight",error) ||
               !Result(device,device.Draw(command,3),"draw history",error) ||
               !Result(device,device.EndRenderPass(command),"end history",error))return false;
            source=average.color_target;
        }
    }
    const GpuTextureId resolve_textures[]={source,ao?occlusion_depth:source};
    const float settings[]={tone_map ? 1.f : 0.f,
                            IsSrgb(frame.color_format) ? 0.f : 1.f,
                            std::clamp(state->options.lens_glow,0.f,.25f),
                            state->options.lighting_quality==Ui3DLightingQuality::Final ? 1.f : 0.f,
                            std::exp2(exposure_stops), ao_policy,
                            float(camera.near_plane), float(camera.far_plane),
                            float(1.0/std::abs(x.Dot(right))), float(1.0/std::abs(y.Dot(up))),
                            camera.orthographic ? 1.f : 0.f};
    if(!Result(device,device.BeginRenderPass(command,pass),"begin resolve pass",error) ||
       !Result(device,device.SetPipeline(command,resolve_pipeline),"bind resolve pipeline",error) ||
       !Result(device,device.SetVertexBuffer(command,resolve_vertices),"bind resolve triangle",error) ||
       !Result(device,device.SetGraphicsResources(command,resolve_textures,2,GpuBufferId()),"bind resolve colour and depth textures",error) ||
       !Result(device,device.SetGraphicsParameters(command,settings,sizeof(settings)),"set display resolve",error) ||
       !Result(device,device.Draw(command,3),"draw color resolve",error) ||
       !Result(device,device.EndRenderPass(command),"end color resolve",error)) return false;
    return true;
}

} }
