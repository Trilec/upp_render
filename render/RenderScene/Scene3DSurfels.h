// Immutable metric surface samples and their existing-viewer presentation path.
#ifndef _RenderScene_Scene3DSurfels_h_
#define _RenderScene_Scene3DSurfels_h_

#include "Scene3D.h"
#include <array>

namespace Upp {

enum class Scene3DSurfelAppearance { CapturedRadiance, ApproximateDiffuse, MaterialPbr };

constexpr int Scene3DMaxSurfels = 4000000;
constexpr int Scene3DMaxPreviewSurfels = 100000;
constexpr float Scene3DSurfelCoordinateLimit = 1e8f;
constexpr float Scene3DSurfelRadiusLimit = 1e5f;

struct Scene3DSurfel {
    std::array<float,3> position{}, normal{0,1,0}, rgb{1,1,1};
    float radius = 1, roughness = 1, metallic = 0;
    uint32 source_ordinal = 0;
    std::array<float,3> shading_normal{}; // Zero means use the geometric normal.
};

class Scene3DSurfels {
public:
    // Takes ownership of the candidate, validates and normalizes before publication.
    static std::shared_ptr<const Scene3DSurfels> Create(std::vector<Scene3DSurfel> samples,
                                                       Scene3DSurfelAppearance appearance, String& error);
    const std::vector<Scene3DSurfel>& Samples() const { return samples; }
    Scene3DSurfelAppearance Appearance() const { return appearance; }
    const Scene3DBounds& Bounds() const { return bounds; }

private:
    Scene3DSurfels() = default;
    std::vector<Scene3DSurfel> samples;
    Scene3DSurfelAppearance appearance = Scene3DSurfelAppearance::CapturedRadiance;
    Scene3DBounds bounds;
};

// Asset-space draw data for the normal raster path. Build off the UI thread,
// retain per immutable owner, and reuse the mesh for every placement.
struct Scene3DSurfelView {
    std::shared_ptr<const Scene3DMesh> mesh;
    Scene3DMaterial material;
    int sample_count = 0, interaction_count = 0;
    std::shared_ptr<const Scene3DMesh> interaction_mesh;
};
bool BuildScene3DSurfelView(const Scene3DSurfels& cloud, Scene3DSurfelView& out, String& error, bool clay=false);

} // namespace Upp

#endif
