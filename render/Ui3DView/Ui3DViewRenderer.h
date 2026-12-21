// Internal retained GPU resources for Ui3DView. The host owns scene values;
// these allocations are local to one device/content lifetime.
#ifndef _Ui3DView_Renderer_h_
#define _Ui3DView_Renderer_h_
#include "Ui3DViewContent.h"
#include <RenderGpu2D/RenderGpu2D.h>
#include <future>
#include <map>
#include <tuple>

namespace Upp { namespace Ui3DInternal {
struct MeshVertex {
    float x,y,z,nx,ny,nz,u,v,r,g,b,a;
};
static_assert(sizeof(MeshVertex)==48, "sampled RHI 3D vertex stride");
struct MeshParameters {
    float mvp[16];
    // Padded normal columns. w: shading policy, independent opacity, alpha mode.
    float normal[12];
    float tint[4];
};
static_assert(sizeof(MeshParameters)==128, "portable minimum graphics push payload");
struct MeshGpu {
    std::shared_ptr<const Scene3DMesh> source;
    Scene3DVec3 local_origin;
    GpuBufferId vertices,indices,edges;
    int index_count=0,edge_count=0;
    bool deforming=false;
};
// Compose each retained geometry origin relative to the eye in double before
// narrowing to the GPU. No camera motion rewrites immutable vertex buffers.
struct GpuViewProjection {
    Scene3DMatrix from_eye;
    Scene3DVec3 eye;
    Scene3DMatrix LocalToClip(const Scene3DMatrix& world, const Scene3DVec3& local_origin = {}) const;
};
double SampleHouseVisibility(const std::vector<byte>&, double range, int lamps, int lamp,
                             Scene3DVec3 delta, Scene3DVec3 normal);
constexpr size_t SplatStorageStride = 13 * sizeof(float);
constexpr uint32 SplatStorageVersion = 1;
struct SplatVertex {
    float x,y,z,xx,xy,xz,yy,yz,zz,corner_x,corner_y,r,g,b,a;
};
static_assert(sizeof(SplatVertex)==60, "native Gaussian vertex stride");
struct SplatParameters {
    float mvp[16],tint[4],viewport_opacity[4],highlight[4];
};
static_assert(sizeof(SplatParameters)==112, "bounded Gaussian graphics parameters");
struct SplatGpu {
    std::shared_ptr<const Scene3DSplats> source;
    GpuBufferId vertices;
};
struct SplatOrderGpu {
    std::shared_ptr<const Scene3DSplats> source;
    GpuBufferId indices;
    Scene3DVec3 local_forward;
    uint32 draw_count=0;
    bool valid=false;
};
struct GaussianDraw {
    const Scene3DObject* object;
    uint32 count;
};
// Mirrors the std430 instance record shared by depth generation and pulling.
struct alignas(16) GlobalSplatInstance {
    float projection[16]{}, tint[4]{}, highlight[4]{}, depth[4]{};
    uint32 source=0, first=0, count=0, opacity=0;
};
static_assert(sizeof(GlobalSplatInstance) == 128 && offsetof(GlobalSplatInstance, source) == 112);

struct GlobalSplatAtlas;
struct GlobalSplatGpu {
    std::shared_ptr<const GlobalSplatAtlas> atlas;
    GpuBufferId source, instances, anchors, a, b, histogram, runs;
    int64 instance_bytes=0, key_bytes=0, histogram_bytes=0;
    GpuShaderId sort_shader, vertex_shader, fragment_shader;
    GpuPipelineId compute, graphics;
    GpuFormat format=GpuFormat::Unknown;
    GpuComputeCapabilities compute_caps;
    GpuVertexPullCapabilities draw_caps;
    bool checked=false, available=false;
    bool sort_pending=false, runs_pending=false;
    uint32 count=0, run_count=0;
    int64 cpu_update_us=0;
    std::vector<GlobalSplatInstance> previous_instances;
    std::vector<uint32> previous_anchors;
    Vector<String> instance_ids;
};
void FillSplatStorage(const Scene3DSplats&, void *destination);

struct TextureGpu {
    std::shared_ptr<const Scene3DTexture> source;
    GpuTextureId texture;
};
float Linear(byte value);
bool IsSrgb(GpuFormat format);
GpuClearColor ClearColor(Rgba8 color);

struct ShadowTriangle { Scene3DVec3 p[3]; };

class ViewContent final : public GpuSurfaceContent {
public:
    explicit ViewContent(std::shared_ptr<Ui3DViewState> value):state(std::move(value)) {}
    bool Render(GpuDevice&,const GpuFrameInfo&,String&) override;
    void Close(GpuDevice&) override;
    bool RenderSample(GpuDevice&,const GpuFrameInfo&,String&);
private:
    std::shared_ptr<Ui3DViewState> state;
    std::shared_ptr<const Scene3DSnapshot> cached_scene;
    std::weak_ptr<const Scene3DSnapshot> retained_mesh_base;
    std::map<const Scene3DMesh*,MeshGpu> meshes;
    std::map<const Scene3DTexture*,TextureGpu> textures;
    std::map<const Scene3DSplats*,SplatGpu> splat_resources;
    std::map<String,SplatOrderGpu> splat_orders;
    GlobalSplatGpu global_splats;
    GpuShaderId splat_vertex_shader,splat_fragment_shader;
    GpuPipelineId splat_pipeline;
    GpuFormat splat_format=GpuFormat::Unknown;
    bool splat_storage = false, splat_storage_checked = false;
    MeshGpu grid,axes,grid_origin;
    Size grid_origin_size;
    uint64 grid_origin_camera = 0,grid_origin_layout = 0;
    uint64 decoration_revision=0,selection_revision=0;
    Index<String> selected;
    GpuShaderId physical_vertex,physical_fragment,ray_fragment;
    bool ray_active=false;
    uint64 ray_revision=0,software_revision=0,failed_ray_revision=0;
    String ray_failure;
    std::vector<const Scene3DObject*> ray_objects; // retained by clearance_scene
    std::shared_ptr<const Scene3DSnapshot> shadow_scene;
    std::shared_ptr<const Scene3DTexture> shadow_map;
    String shadow_bake_file;
    uint64 shadow_bake_serial=0, shadow_bake_refresh=0;
    std::vector<uint64> shadow_key,shadow_static_key;
    std::vector<byte> stable_depths;
    std::vector<ShadowTriangle> stable_fragments;
    std::map<String,std::pair<std::shared_ptr<const Scene3DMesh>,Scene3DMatrix>> stable_casters;
    std::shared_ptr<const std::vector<byte>> shadow_static_bytes;
    double shadow_range=1.;
    bool shadow_final=false,shadow_room_only=false,probe_room_only=false;
    uint64 shadow_static_revision=0,probe_shadow_revision=0;
    double shadow_cost_ms[3]{};
    unsigned shadow_budget_frame=0;
    int interactive_shadow_tier=0,shadow_budget_lamps=-1;
    double shadow_frame_limit_ms=0.;
    Size shadow_budget_size;
    void ChooseShadowTier(Size size,int active_lamps,bool room);
    void MeasureShadowTier(double submit_ms,double render_ms);
    std::shared_ptr<const Scene3DSnapshot> clearance_scene;
    std::shared_ptr<const Scene3DTexture> clearance_map;
    std::vector<uint64> clearance_key;
    std::vector<byte> clearance_base;
    std::map<String,std::pair<std::shared_ptr<const Scene3DMesh>,Scene3DMatrix>> clearance_fixed;
    std::vector<float> equipment_tree;
    uint64 equipment_revision=1,uploaded_equipment_revision=0;
    int64 uploaded_equipment_offset=-1;
    void BuildEquipmentTriangles(const std::vector<const Scene3DObject*>& objects,Scene3DVec3 room_origin);
    float clearance_step=1.f;
    int clearance_dims[3]{};
    bool PrepareClearance(GpuDevice&,const std::shared_ptr<const Scene3DSnapshot>&,GpuTextureId&,String&);
    bool PrepareHouseShadows(GpuDevice&,const std::shared_ptr<const Scene3DSnapshot>&,GpuTextureId&,String&);
    bool probe_shadows_enabled=true, probe_grid_enabled=false;
    int probe_requested_grid=0;
    struct ProbeProgress {
        std::atomic<bool> cancel{false};
        std::atomic<int> completed{0};
    };
    struct ProbeEntry {
        std::vector<uint64> key;
        std::shared_ptr<const Scene3DTexture> atlas;
    };
    // All state below is render-thread owned. A worker owns only a snapshot,
    // immutable static depths and its atomic progress. GPU work stays here.
    std::shared_ptr<const Scene3DSnapshot> probe_scene;
    std::shared_ptr<const Scene3DTexture> probe_map;
    std::vector<uint64> probe_geometry_key, probe_key, probe_job_key;
    std::vector<ProbeEntry> probe_cache;
    std::shared_ptr<ProbeProgress> probe_progress;
    std::future<ProbeEntry> probe_job;
    bool probe_failed=false;
    void ResetRoomProbe(bool wait);
    static ProbeEntry BakeRoomProbe(const Scene3DSnapshot&, int grid, bool shadows, bool room_only,
                                   const std::vector<byte>*, double range, ProbeProgress*);

    std::weak_ptr<const Scene3DSnapshot> contact_scene;
    std::vector<Scene3DBounds> contact_islands;
    bool PrepareRoomProbe(GpuDevice&,const std::shared_ptr<const Scene3DSnapshot>&,GpuTextureId&,String&);
    GpuBufferId physical_table;
    int64 physical_capacity=0;
    std::vector<float> last_physical_frame;
    // The CPU projection only reads the pinned scene. Finish before uploading the frame.
    struct SkinProjection {
        String owner;
        std::vector<float> data;
        std::optional<std::vector<Scene3DBounds>> contacts;
        CoWork work;
        void Start(const Scene3DSnapshot& scene,bool refresh_contacts);
    };
    bool UploadPhysicalFrame(SkinProjection&,GpuDevice&,const Scene3DSnapshot&,const Scene3DVec3&,
                             const std::vector<std::pair<const Scene3DObject*,const MeshGpu*>>&,String&);
    GpuShaderId vertex_shader,surface_shader,edge_shader,resolve_vertex_shader,resolve_fragment_shader;
    // kind: 0 filled surface, 1 primary wire, 2 overlay; followed by blend/cull/repeat.
    std::map<std::tuple<GpuFormat,int,bool,bool,bool>,GpuPipelineId> pipelines;
    GpuPipelineId resolve_pipeline,panorama_pipeline;
    GpuShaderId panorama_shader;
    GpuFormat panorama_format=GpuFormat::Unknown;
    GpuBufferId resolve_vertices;
    bool EnsureFullscreenTriangle(GpuDevice&,String&);
    bool PreparePanorama(GpuDevice&,const Scene3DEnvironment&,GpuFormat,GpuTextureId&,String&);
    bool DrawPanorama(GpuDevice&,GpuCommandListId,GpuTextureId,const Scene3DEnvironment&,const GpuFrameInfo&,String&);
    bool has_lit_surfaces=false, has_hdr_radiance=false, tone_map=false;
    float exposure_stops=0;
    GpuFormat working_format=GpuFormat::Unknown;
    GpuTextureId depth,working_color,white_texture,occlusion_depth;
    Size depth_size=Size(0,0),working_size=Size(0,0),occlusion_size=Size(0,0);
    GpuFormat resolve_format=GpuFormat::Unknown;
    Ui3DViewGridLayout grid_layout;
    bool have_grid_layout=false;
    std::unique_ptr<UiRenderer2D> gate_renderer;

    bool Result(GpuDevice&,GpuResult,const char*,String&);
    bool Buffer(GpuDevice&,int,const void*,int64,GpuBufferId&,String&);
    void ReleaseMesh(GpuDevice&,MeshGpu&);
    bool EnsureMesh(GpuDevice&,std::shared_ptr<const Scene3DMesh>,bool need_edges,bool deforming,String&);
    bool UpdateSkinBuffer(GpuDevice&,MeshGpu&,const Scene3DMesh&,String&);
    bool UpdateAtlas(GpuDevice&,std::shared_ptr<const Scene3DTexture>&,
                     std::shared_ptr<const Scene3DTexture>,String&);
    bool EnsureTexture(GpuDevice&,std::shared_ptr<const Scene3DTexture>,GpuTextureId&,String&,bool mipmaps=true);
    bool EnsureDecorations(GpuDevice&,Size,String&);
    bool EnsureGridOrigin(GpuDevice&,Size,String&);
    bool EnsureShaders(GpuDevice&,String&);
    bool EnsureSplats(GpuDevice&,const Scene3DObject&,uint32 count,const Scene3DVec3&,String&);
    bool EnsureSplatPipeline(GpuDevice&,GpuFormat,GpuPipelineId&,String&);
    void PruneSplats(GpuDevice&,const std::shared_ptr<const Scene3DSnapshot>&);
    void CloseSplats(GpuDevice&);
    bool PrepareGlobalSplats(GpuDevice&, std::vector<GaussianDraw>&,
                            const std::vector<const Scene3DObject*>& resident,
                            const std::vector<const Scene3DObject*>& anchors,
                            const Scene3DVec3& forward, const GpuViewProjection& projection,
                            GpuFormat, bool& active, String&);
    bool RecordGlobalSplatOrder(GpuDevice&, GpuCommandListId, String&);
    bool DrawGlobalSplats(GpuDevice&, GpuCommandListId, GpuPipelineId&,
                          uint32 run, Size, String&);
    void CommitGlobalSplatOrder();
    void ReleaseGlobalSplatBuffers(GpuDevice&);
    void CloseGlobalSplats(GpuDevice&);
    bool EnsurePipeline(GpuDevice&,GpuFormat,int,bool,bool,bool,GpuPipelineId&,String&);
    bool EnsureDepth(GpuDevice&,Size,String&);
    bool EnsureOcclusionDepth(GpuDevice&,Size,String&);
    bool EnsureTarget(GpuDevice&,const GpuFrameInfo&,Size,GpuFrameInfo&,String&);
    static constexpr int HistoryLimit=8;
    GpuShaderId history_shader;
    GpuPipelineId history_pipeline;
    GpuTextureId history[2],previous_depth;
    Scene3DCamera history_camera;
    bool reproject=false,depth_sampled=false,depth_requested=false;
    int history_phase=0;
    float history_params[20]{};
    Size history_size=Size(0,0);
    int history_count=0,history_front=0;
    bool accumulating=false;
    std::weak_ptr<const Scene3DSnapshot> history_scene;
    std::vector<double> history_key;
    bool PrepareHistory(GpuDevice&,const std::shared_ptr<const Scene3DSnapshot>&,Size,String&);
    void ReleaseHistory(GpuDevice&);
    bool PrepareResolve(GpuDevice&,const GpuFrameInfo&,String&);
    bool RecordResolve(GpuDevice&,GpuCommandListId,const GpuFrameInfo&,String&);
    bool DrawGate(GpuDevice&,const GpuFrameInfo&,String&);
    MeshParameters Parameters(const Scene3DMatrix& mvp,const Scene3DMatrix& inverse,
                              float,float,float,float,float,const Scene3DMaterial&,bool) const;
};
} }
#endif
