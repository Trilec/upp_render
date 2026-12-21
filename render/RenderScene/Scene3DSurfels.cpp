// Resource validation and opaque disk tessellation for the existing scene renderer.
#include "Scene3DSurfels.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace Upp {
namespace {

Scene3DVec3 VectorOf(const std::array<float,3>& value)
{
    return {value[0], value[1], value[2]};
}

bool Unit(float value)
{
    return std::isfinite(value) && value >= 0 && value <= 1;
}

constexpr int MaterialLevels = 16;

const std::shared_ptr<const Scene3DTexture>& MaterialChart()
{
    static const auto atlas = [] {
        // One linear texel per roughness/metalness pair. A disk uses the same
        // texel centre at all vertices, so interpolation cannot cross a seam.
        std::vector<byte> pixels(MaterialLevels * MaterialLevels * 4);
        for(int metal = 0; metal < MaterialLevels; ++metal) {
            for(int rough = 0; rough < MaterialLevels; ++rough) {
                const size_t at = size_t(metal * MaterialLevels + rough) * 4;
                pixels[at] = 255;
                pixels[at + 1] = byte(rough * 255 / (MaterialLevels - 1));
                pixels[at + 2] = byte(metal * 255 / (MaterialLevels - 1));
                pixels[at + 3] = 255;
            }
        }
        String error;
        return Scene3DTexture::Create(Size(MaterialLevels, MaterialLevels), pixels,
                                      Scene3DTextureColorSpace::Linear, error);
    }();
    return atlas;
}

void AppendDisk(const Scene3DSurfel& sample, std::vector<Scene3DVertex>& vertices,
                std::vector<uint32>& indices,bool clay,double radius_scale=1,
                const Scene3DBounds* bounds=nullptr)
{
    const auto centre = VectorOf(sample.position);
    const auto normal = VectorOf(sample.normal);
    const auto tangent = (std::abs(normal.y) > .95 ? Scene3DVec3{1,0,0} :
                                                     Scene3DVec3{0,1,0}).Cross(normal).Normalized();
    const auto bitangent = normal.Cross(tangent);
    constexpr double s = .7071067811865475244;
    constexpr double edges[8][2] = {{1,0},{s,s},{0,1},{-s,s},{-1,0},{-s,-s},{0,-1},{s,-s}};
    const uint32 base = uint32(vertices.size());
    Scene3DVertex vertex;
    vertex.normal = sample.shading_normal == std::array<float,3>{} ?
                       normal : VectorOf(sample.shading_normal);
    vertex.r = clay ? .48f : sample.rgb[0];
    vertex.g = clay ? .48f : sample.rgb[1];
    vertex.b = clay ? .48f : sample.rgb[2];
    vertex.u = (std::round(sample.roughness * (MaterialLevels - 1)) + .5f) / MaterialLevels;
    vertex.v = 1.f - (std::round(sample.metallic * (MaterialLevels - 1)) + .5f) / MaterialLevels;
    for(const auto& edge : edges) {
        vertex.position = centre + (tangent * edge[0] + bitangent * edge[1]) * (sample.radius*radius_scale);
        if(bounds) {
            auto& p=vertex.position;
            p.x=std::clamp(p.x,bounds->min.x,bounds->max.x);
            p.y=std::clamp(p.y,bounds->min.y,bounds->max.y);
            p.z=std::clamp(p.z,bounds->min.z,bounds->max.z);
        }
        vertices.push_back(vertex);
    }
    for(uint32 i = 1; i + 1 < 8; ++i) {
        indices.push_back(base);
        indices.push_back(base + i);
        indices.push_back(base + i + 1);
    }
}

} // namespace

std::shared_ptr<const Scene3DSurfels> Scene3DSurfels::Create(std::vector<Scene3DSurfel> values,
                                                            Scene3DSurfelAppearance mode, String& error)
{
    error.Clear();
    if(values.empty() || values.size() > size_t(Scene3DMaxSurfels)) {
        error = Format("A surfel resource requires 1 to %d samples.", Scene3DMaxSurfels);
        return {};
    }
    if(mode != Scene3DSurfelAppearance::CapturedRadiance && mode != Scene3DSurfelAppearance::ApproximateDiffuse &&
       mode != Scene3DSurfelAppearance::MaterialPbr) {
        error = "The surfel colour provenance is unrecognized.";
        return {};
    }
    const float colour_limit = mode == Scene3DSurfelAppearance::CapturedRadiance ? Scene3DMaxRadiance : 1.f;
    Scene3DBounds bounds;
    for(auto& value : values) {
        const auto position = VectorOf(value.position);
        const auto normal = VectorOf(value.normal);
        const double length = normal.Length();
        if(!position.IsFinite() || std::max({std::abs(position.x),std::abs(position.y),std::abs(position.z)}) >
                                   Scene3DSurfelCoordinateLimit ||
           !normal.IsFinite() || !std::isfinite(length) || length < 1e-8 ||
           !std::isfinite(value.radius) || value.radius <= 0 || value.radius > Scene3DSurfelRadiusLimit ||
           !std::all_of(value.rgb.begin(),value.rgb.end(),[colour_limit](float c) {
               return std::isfinite(c) && c >= 0 && c <= colour_limit;
           }) || !Unit(value.metallic) || !Unit(value.roughness)) {
            error = "Surfels require bounded geometry and finite linear colour within the declared appearance range.";
            return {};
        }
        value.normal = {float(normal.x/length),float(normal.y/length),float(normal.z/length)};
        if(value.shading_normal != std::array<float,3>{}) {
            const auto shading = VectorOf(value.shading_normal);
            const double shading_length = shading.Length();
            if(!shading.IsFinite() || !std::isfinite(shading_length) || shading_length < 1e-8) {
                error = "The surfel shading normal must be finite and nonzero.";
                return {};
            }
            value.shading_normal = {float(shading.x/shading_length),float(shading.y/shading_length),
                                    float(shading.z/shading_length)};
        }
        // An oriented circle's per-axis extent is the projection of its radius
        // onto that axis. Keep full-source bounds even for a decimated preview.
        const auto extent = [&] (float n) { return value.radius * std::sqrt(std::max(0.,1. - double(n)*n)); };
        const Scene3DVec3 radii{extent(value.normal[0]),extent(value.normal[1]),extent(value.normal[2])};
        bounds.Add(position - radii);
        bounds.Add(position + radii);
    }
    auto cloud = std::shared_ptr<Scene3DSurfels>(new Scene3DSurfels);
    cloud->samples = std::move(values);
    cloud->appearance = mode;
    cloud->bounds = bounds;
    return cloud;
}

bool BuildScene3DSurfelView(const Scene3DSurfels& cloud, Scene3DSurfelView& out, String& error,bool clay)
{
    const auto& samples = cloud.Samples();
    const size_t count = std::min(samples.size(),size_t(Scene3DMaxPreviewSurfels));
    std::vector<Scene3DVertex> vertices;
    std::vector<uint32> indices;
    vertices.reserve(count * 8);
    indices.reserve(count * 18);
    std::vector<size_t> selected;
    selected.reserve(count);
    for(size_t i = 0; i < count; ++i) {
        size_t source = i;
        if(count < samples.size()) {
            // Jitter within each source stratum to avoid repeatedly taking the
            // same phase in alternating material/scan patterns. Keep radii.
            const size_t first = i * uint64(samples.size()) / count;
            const size_t span = (i + 1) * uint64(samples.size()) / count - first;
            uint32 hash = uint32(i) * 0x9e3779b9u + 0x85ebca6bu;
            hash = (hash ^ (hash >> 16)) * 0xc2b2ae35u;
            source = first + (hash ^ (hash >> 13)) % span;
        }
        selected.push_back(source);
        AppendDisk(samples[source],vertices,indices,clay);
    }

    Scene3DSurfelView candidate;
    candidate.mesh = Scene3DMesh::Create(vertices,indices,error);
    if(!candidate.mesh) return false;
    const size_t moving=std::min<size_t>(20000,count/4);
    if(moving>=256) {
        vertices.clear();indices.clear();
        const auto& bounds=candidate.mesh->GetBounds();
        // Preserve coverage when skipping samples. The coarser disks remain
        // inside the settled geometry's culling and picking bounds.
        const double radius_scale=std::min(3.,std::sqrt(double(count)/moving));
        for(size_t i=0;i<moving;++i) {
            const size_t first=i*count/moving,span=(i+1)*count/moving-first;
            const uint32 hash=uint32(i)*0x9e3779b9u;
            AppendDisk(samples[selected[first+(hash^(hash>>16))%span]],vertices,indices,clay,radius_scale,&bounds);
        }
        candidate.interaction_mesh=Scene3DMesh::Create(vertices,indices,error);
        if(!candidate.interaction_mesh) return false;
        candidate.interaction_count=int(moving);
    }
    const auto mode = cloud.Appearance();
    candidate.material.unlit = !clay && mode == Scene3DSurfelAppearance::CapturedRadiance;
    candidate.material.pbr = !candidate.material.unlit;
    candidate.material.casts_shadow = false; // Use a separately authored low-poly shadow proxy.
    if(!clay && mode == Scene3DSurfelAppearance::MaterialPbr) {
        candidate.material.metallic = candidate.material.roughness = 1;
        candidate.material.orm_texture = MaterialChart();
        if(!candidate.material.orm_texture) {
            error = "Could not create the surfel material lookup texture.";
            return false;
        }
    }
    candidate.sample_count = int(count);
    out = std::move(candidate);
    return true;
}

} // namespace Upp
