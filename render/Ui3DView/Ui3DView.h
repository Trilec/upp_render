// Copyright (c) 2026 upp_render contributors. Apache-2.0; see repository LICENSE.
#ifndef _Ui3DView_Ui3DView_h_
#define _Ui3DView_Ui3DView_h_

#include <GpuRender/GpuCtrl.h>
#include <RenderCore/RenderCore.h>
#include <RenderScene/Scene3D.h>
#include <atomic>
#include <memory>
#include <optional>
#include <vector>

namespace Upp {

enum class Ui3DNavigationPhase { Begin, Update, Commit, Cancel };
enum class Ui3DNavigationMode { None, Orbit, Pan, Dolly };
enum class Ui3DDisplayMode { Solid, Wireframe, SolidEdges };
// Opt-in diagnostics for conventional meshes, including alpha-masked surfel previews.
enum class Ui3DMeshReview { Default, Colour, Red, Green, Blue, Normals, Gray, Flat, AmbientOcclusion, Clay };
enum class Ui3DGridPlane { XY, YZ, XZ };
enum class Ui3DFramingGuide { SafeAreas, TitleSafe, ActionSafe, Crosshair, Thirds, GoldenRatio };
enum class Ui3DNavigationTool { Select, Orbit, Pan };

struct Ui3DViewState;

// Value result bound to its originating control, scene binding and projection.
// A current miss is valid too; use IsCurrentPick before accepting queued requests.
struct Ui3DViewPick : Scene3DPick {
	uint64 scene_binding_revision = 0;
	Size viewport_size = Size(0, 0);
private:
	friend class Ui3DView;
	std::weak_ptr<const Ui3DViewState> source_view;
	std::weak_ptr<const Scene3DSnapshot> sampled_scene;
};

// Carries exactly the same scene/control/projection provenance as Pick().
// Validate sample.pick with IsCurrentPick before accepting a queued result.
struct Ui3DSplatSurfaceSample {
	Ui3DViewPick pick;
	Scene3DSplatSurfaceSupport support;
};

struct Ui3DNavigationEvent {
	Ui3DNavigationPhase phase = Ui3DNavigationPhase::Begin;
	Ui3DNavigationMode mode = Ui3DNavigationMode::None;
	uint64 gesture_id = 0;
	uint64 scene_revision = 0;
	uint64 scene_binding_revision = 0;
	uint64 starting_camera_revision = 0;
	Scene3DCamera camera;
	String reason;
};

enum class Ui3DToolPointerPhase { Begin, Update, Commit, Cancel };

// Frozen scene/camera/start_pick describe the press; point/keyflags/ray describe
// this event in that projection. Caller owns handle hit testing and document edits.
struct Ui3DToolPointerEvent {
	Ui3DToolPointerPhase phase = Ui3DToolPointerPhase::Begin;
	uint64 gesture_id = 0;
	std::shared_ptr<const Scene3DSnapshot> scene;
	Scene3DCamera camera;
	Ui3DViewPick start_pick;
	Point start_point = Point(0, 0), point = Point(0, 0);
	dword keyflags = 0;
	Scene3DRay ray;
	bool ray_valid = false;
	String reason;
};

struct Ui3DSelectionRequest {
	Ui3DViewPick pick;
	bool extend = false;
	bool toggle = false;
};

// View decoration is independent of authored linear scene/material colors.
// These palette bytes are sRGB. Explicit Light/Dark snapshots do not alter a
// global Ui theme. Hosts can map their own theme roles into the same options.
// Current means verified for these static depths. Emitted radiance and moving receivers remain live.
enum class Ui3DFinalBakeMode { Follow, Rebuild, Live };
enum class Ui3DStaticBakeState { Unavailable, Missing, Current, Stale, Failed };

// CPU-only static shadow generation can run independently of the live GPU view.
struct Ui3DStaticBakeProgress {
    std::atomic<int> emitters_done{0}, emitters_total{0};
    std::atomic<bool> cancel{false};
};
bool Ui3DCanBakeStaticShadows(const Scene3DSnapshot& scene,bool static_room_lighting=false);
bool Ui3DWriteStaticShadowBake(const Scene3DSnapshot& scene,const String& path,
                                Ui3DStaticBakeProgress& progress,String& error,bool static_room_lighting=false);
enum class Ui3DLightingQuality { Interactive, Final };
// Adaptive keeps the existing live floor approximation. Explicit probe modes
// let a host use the same diffuse lighting in its interactive and final views.
enum class Ui3DRoomBounceMode { Adaptive, SingleProbe, ProbeGrid };

// Diagnostic values are linear before the normal output transform.
enum class Ui3DLightingDebug { None, Shadow, Depth, Normal, HitDistance, Direct, Indirect, Reflection };
enum class Ui3DRayMode { Auto, Software, Hardware };
struct Ui3DViewOptions {
	Ui3DRayMode ray_mode=Ui3DRayMode::Auto;
	Ui3DLightingDebug lighting_debug=Ui3DLightingDebug::None;
    String static_shadow_cache_file;
    bool use_static_shadow_bake=false;
    uint64 static_shadow_bake_request=0;
    uint64 static_shadow_bake_refresh=0; // Revalidate disk after another viewport saves or replaces the file.
	bool gpu_splat_sort = true; // Capability-gated; the former path remains a diagnostic reference.
	Rgba8 background = Rgba8(34, 39, 47, 255);
	Rgba8 grid_color = Rgba8(79, 87, 101, 255);
	Rgba8 selection_color = Rgba8(255, 182, 67, 255);
	Rgba8 edge_color = Rgba8(125, 137, 153, 255);
	bool show_grid = true;
	bool show_axes = true;
	bool wireframe = false; // Legacy flag; takes precedence over solid_edges.
	bool solid_edges = false;
	bool show_selection = true;
	bool adaptive_grid = true;
	bool orbit_leaves_axis_view = false; // Middle-drag from an aligned orthographic view matches framing at the pivot.
	bool lock_axis_orbit = false; // Keep aligned orthographic views fixed and use middle drag to pan.
	Ui3DGridPlane grid_plane = Ui3DGridPlane::XZ;
	bool lighting = true;
	Ui3DMeshReview mesh_review = Ui3DMeshReview::Default;
	float screen_ao_strength = 0; // Display-only blend over the current material. Zero disables its depth pass.
	bool physical_contact_shadows=true, physical_room_reflections=true, physical_ground_bounce=true;
	bool physical_cast_shadows=true;
	bool physical_equipment_contact=true;
	bool physical_equipment_direct=true;
	Ui3DLightingQuality lighting_quality=Ui3DLightingQuality::Interactive;
	Ui3DRoomBounceMode room_bounce=Ui3DRoomBounceMode::Adaptive;
	// Keep movable equipment out of the stationary indirect-light solve. Its
    // direct shadows and local visibility still follow each scene revision.
    bool static_room_lighting=false;
    bool adaptive_probe_density=false; // Scale the two-height grid from 24 to 84 probes.
    bool temporal_lighting=false; // Bounded linear HDR history for settled views.
    bool background_room_probe=false; // Interactive hosts poll while a CPU rebuild is pending.
	float shadow_budget_ms=4.f; // Target extra scene work above the coarse-shadow baseline.
	float lens_glow = 0.045f; // Fraction of highlights scattered in a physically shaded viewport. Zero disables glow.
	int grid_extent = 10;     // 1..100 cells on either side of the origin.
	double grid_spacing = 1; // Metres, finite 0.001..10000.
	// Film/safe guides use the camera's physical gate, independent of viewport aspect.
	bool show_gate = false, show_safe = false;
	Ui3DFramingGuide framing_guide = Ui3DFramingGuide::SafeAreas;
	double matte_opacity = 1, guide_opacity = 1, action_safe = .90, title_safe = .80;
	Rgba8 matte_color = Rgba8(0, 0, 0, 255);
	Rgba8 gate_color = Rgba8(190, 194, 201, 255);
	Rgba8 safe_color = Rgba8(145, 151, 161, 255);
	bool show_grid_origin = false; // Subtle three-pixel X/Z lines in the active grid plane.
	bool orbit_about_eye = false;  // Authoring a camera turns its head at a fixed optical origin.
	bool translation_locked = false;
	bool view_frustum_culling = false;
	bool adaptive_splat_density = false;
    bool monochrome_splats = false;
    float splat_footprint_scale = 1.f;
	float interaction_render_scale = 1.f; // 0.25..1 per axis during interactive camera motion.
	int splat_interaction_budget = 0; // Zero keeps the settled preview while interacting.
	static Ui3DViewOptions Light();
	static Ui3DViewOptions Dark();
};

struct Ui3DViewStats {
    std::weak_ptr<const Scene3DSnapshot> static_shadow_bake_scene;
    String static_shadow_bake_path;
    Ui3DStaticBakeState static_shadow_bake_state=Ui3DStaticBakeState::Unavailable;
    uint64 static_shadow_bake_completed_request=0;
    String static_shadow_bake_status;
    uint64 static_shadow_bake_bytes=0;
    bool room_probe_pending=false, room_probe_failed=false;
    int room_probes_done=0,room_probes_total=0,room_probe_cached_states=0;
    int temporal_samples=0;
    uint64 temporal_resets=0,temporal_reprojections=0;
    uint64 room_probe_builds=0,room_probe_cache_hits=0,static_shadow_builds=0;
	uint64 rendered_frames = 0;
	uint64 mesh_uploads = 0;
	uint64 uploaded_bytes = 0;
	uint64 depth_rebuilds = 0;
	int resident_meshes = 0;
	int draws_last_frame = 0;
	Size target_size = Size(0, 0);
	Size shading_size = Size(0, 0); // Scene attachment before the display resolve.
	bool depth_active = false;
	uint64 texture_uploads = 0, working_target_rebuilds = 0;
	int resident_textures = 0;
	uint64 resident_texture_bytes = 0; // Immutable asset pixels, excluding neutral/working targets.
	int physical_contact_islands_last_frame=0;
	bool hardware_rays=false;
	String ray_status;
	int64 software_tree_bytes=0, ray_resident_bytes=0, ray_upload_bytes=0;
	int blas_builds=0, blas_reused=0, ray_instances=0;
	double ray_build_ms=0;
    double shadow_prepare_ms=0,probe_prepare_ms=0,clearance_prepare_ms=0;
    int dynamic_shadow_triangles=0;
	bool tlas_updated=false;
	int physical_shadow_tier=0,physical_shadow_samples=0;
	double physical_shadow_budget_ms=0,physical_scene_submit_ms=0;
	int blended_draws_last_frame = 0, textured_draws_last_frame = 0, gate_draws_last_frame = 0;
	uint64 splat_uploads = 0, splat_sort_updates = 0, splat_sort_us_last_frame = 0; // Actual uploads, not shared leases.
	bool global_splat_order = false; // Last render used the global GPU sequence.
	uint64 resident_splat_bytes = 0; // Retained by this view, including shared vertex bytes.
	int resident_splat_resources = 0, resident_splat_instances = 0;
	int splat_draws_last_frame = 0, splats_last_frame = 0;
	int mesh_triangles_last_frame = 0, coarse_mesh_draws_last_frame = 0;
};

// Reusable native Vulkan viewport. All methods/events run on the GUI thread.
// Immutable scene snapshots and their mesh resources are retained by shared
// ownership; the application owns document, selection, undo and playback time.
// The control has no idle animation timer. RequestGpuRefresh() follows changes.
//
// Example:
//   Ui3DView view;
//   Add(view.SizePos());
//   String error;
//   auto candidate = Scene3DSnapshot::Create(description, error);
//   if(candidate) { view.SetScene(candidate, error); view.FitAll(); }
//   // A failed factory must not be passed as null: null explicitly clears.
//   view.WhenSelectionRequest = [&](const Ui3DSelectionRequest& request) {
//       if(!view.IsCurrentPick(request.pick)) return;
//       view.SetSelection(request.pick.hit
//           ? std::vector<String>{request.pick.id} : std::vector<String>{}, error);
//   };
//
// Setters are silent; navigation emits Begin/Update/Commit/Cancel, and clicks
// issue requests only. An event may destroy/rebind this control. Escape and
// capture/focus loss restore the drag's starting camera. Destruction clears
// capture without notifying application code from a partially destroyed Ctrl.
class Ui3DView : public GpuCtrl {
public:
	typedef Ui3DView CLASSNAME;
	Ui3DView();
	~Ui3DView() override;

	Function<void(const Ui3DNavigationEvent&)> WhenNavigation;
	// Optionally constrain a native motion preview before publication. The host
	// may adjust the value or reject the gesture without changing the model.
	Function<bool(Scene3DCamera&, Ui3DNavigationMode)> WhenNavigationPreview;
	Event<Point> WhenContextMenu;
	Function<void(const Ui3DSelectionRequest&)> WhenSelectionRequest;
	// Offered before left navigation/selection, including double press.
	// False at Begin falls through; false at Update cancels. Terminal returns
	// are ignored. Accepted gestures retain the original callback and scene.
	// SetScene/SetCamera/selection change cancels; publish edits at Commit.
	// Destruction releases capture and suppresses pending notifications.
	Function<bool(const Ui3DToolPointerEvent&)> WhenToolPointer;
	bool IsToolPointerActive() const { return tool_pointer_active; }
	void CancelToolPointer(const String& reason = "cancelled");
	// Token is an event from this active gesture. Null clears its preview.
	// Does not change GetScene(), authoritative binding or frozen gesture context.
	// Picking/rendering use the preview; termination clears it before callbacks.
	bool SetToolPointerPreviewScene(const Ui3DToolPointerEvent& gesture,
	                               std::shared_ptr<const Scene3DSnapshot> scene,
	                               String& error);

	// Null explicitly clears the view. Same pointer only cancels an active pointer
	// tool. Rebinding to a
	// different snapshot cancels navigation, retaining immutable CPU resources.
	bool SetScene(std::shared_ptr<const Scene3DSnapshot> scene, String& error);
	// Optional render-only scene for the current base. Hit testing, framing and
	// editing continue to use the authoritative scene. Tool previews take priority.
	void SetDisplayScene(const std::shared_ptr<const Scene3DSnapshot>& base,
	                     std::shared_ptr<const Scene3DSnapshot> display);
	std::shared_ptr<const Scene3DSnapshot> GetScene() const;
	bool SetCamera(const Scene3DCamera& camera, String& error);
	Scene3DCamera GetCamera() const;
	bool SetOptions(const Ui3DViewOptions& options, String& error);
	Ui3DViewOptions GetOptions() const;
	bool CaptureFinalFrame(Size size, Image& image, String& error, Ui3DFinalBakeMode bake=Ui3DFinalBakeMode::Follow,
	                       Ui3DStaticBakeState* used_bake=nullptr,
	                       std::shared_ptr<const Scene3DSnapshot> capture_scene={}, bool preserve_review=false);
	bool SetDisplayMode(Ui3DDisplayMode mode, String& error);
	Ui3DDisplayMode GetDisplayMode() const;
	// Named view applies the exact axis pose, matched orthographic projection and
	// its XY/YZ/XZ grid together. User/invalid direction rejects without mutation.
	bool SetViewDirection(Scene3DViewDirection direction, String& error);
	bool SetOrthographic(bool on, String& error);
	// Left-button tool changes affect future presses only. An active gesture or
	// pending selection click retains the mode captured at its original press.
	bool SetNavigationTool(Ui3DNavigationTool tool, String& error);
	Ui3DNavigationTool GetNavigationTool() const;
	bool SetSelection(const std::vector<String>& ids, String& error);
	std::vector<String> GetSelection() const;
	bool FitAll();
	bool FitSelection();
	bool FitBounds(const Scene3DBounds& bounds);
	Ui3DViewPick Pick(Pointf point) const;
	// Synchronous, read-only mesh hit for view tools such as ground focus.
	// Uses the retained display geometry and resolves streamed chunks to base IDs.
	Scene3DPick PickDisplayedMesh(Pointf point) const;
	// Target-only on-demand Gaussian patch sample; see Scene3DSnapshot. The
	// opaque film matte clips the circle; the reported radius is the one used.
	// No scene, camera, selection or GPU state is changed.
	Ui3DSplatSurfaceSample SampleSplatSurface(Pointf point, double radius_pixels,
	                                         const String& object_id) const;
	bool IsCurrentPick(const Ui3DViewPick& pick) const;
	uint64 GetSceneBindingRevision() const { return scene_binding_revision; }

	Ui3DViewStats GetViewStats() const;
    // Interactive GUI heartbeat. Schedules one redraw only while a bake is pending.
    void PollRoomProbe();
    // Keep the interaction budget until the owner has supplied camera-dependent detail.
    void SetAwaitingViewDetail(bool pending);
	String GetViewError() const;
	bool CanOrbit() const;
	void SetOrbitPivot(std::optional<Scene3DVec3> point) { orbit_pivot=point; }
	const std::optional<Scene3DVec3>& GetOrbitPivot() const { return orbit_pivot; }
	bool IsNavigating() const { return navigation != Ui3DNavigationMode::None; }
	void CancelNavigation(const String& reason = "cancelled");

	void LeftDown(Point p, dword keyflags) override;
	// Select double-click requests selection, then frames the hit bounds if the
	// originating pick remains current after the callback. Other tools only drag.
	void LeftDouble(Point p, dword keyflags) override;
	void LeftUp(Point p, dword keyflags) override;
	void MiddleDown(Point p, dword keyflags) override;
	// U++ has separate middle double/triple virtuals; each press can navigate.
	void MiddleDouble(Point p, dword flags) override { MiddleDown(p, flags); }
	void MiddleTriple(Point p, dword flags) override { MiddleDown(p, flags); }
	void MiddleUp(Point p, dword keyflags) override;
	void RightDown(Point p, dword keyflags) override;
	void RightUp(Point p, dword keyflags) override;
	void MouseMove(Point p, dword keyflags) override;
	void MouseWheel(Point p, int zdelta, dword keyflags) override;
	bool Key(dword key, int count) override;
	void CancelMode() override;
	void LostFocus() override;

protected:
	void State(int reason) override;
	void Layout() override;

private:
	std::shared_ptr<Ui3DViewState> state;
	Scene3DCamera navigation_start;
	std::optional<Scene3DVec3> orbit_pivot;
	Ui3DNavigationMode navigation = Ui3DNavigationMode::None;
	Ui3DNavigationTool navigation_tool = Ui3DNavigationTool::Select;
	Point press_point = Point(0, 0);
	int navigation_button = 0;
	bool click_pending = false;
	uint64 gesture_id = 0;
	uint64 gesture_scene_revision = 0;
	uint64 scene_binding_revision = 0;
	uint64 gesture_scene_binding_revision = 0;
	uint64 binding_generation = 0;
	TimeCallback navigation_watch, navigation_notice, splat_wheel_settle, lighting_settle;
	Function<void()> pending_navigation_notice;
	bool destroying = false;
	bool tool_pointer_active = false;
	Ui3DToolPointerEvent tool_pointer_event;
	Function<bool(const Ui3DToolPointerEvent&)> tool_pointer_callback;
	TimeCallback tool_pointer_watch;

	bool BeginToolPointer(Point p, dword flags);
	void UpdateToolPointer(Point p, dword flags);
	void FinishToolPointer(bool commit, const String& reason);
	bool ToolPointerContextCurrent() const;
	void ClearToolPointerPreview();

	void FlushNavigationNotice();
	bool ApplyCamera(const Scene3DCamera& camera, bool set_grid_plane,
	                 Ui3DGridPlane grid_plane, String& error);
	void BeginNavigation(Ui3DNavigationMode mode, int button, Point p);
	void FinishNavigation(bool commit, const String& reason);
	void EmitNavigation(Ui3DNavigationPhase phase, Ui3DNavigationMode mode,
	                    uint64 start_revision, const String& reason);
	void FitFromInput(bool selection);
	void SelectFromInput(Point p, dword flags);
};

}
#endif
