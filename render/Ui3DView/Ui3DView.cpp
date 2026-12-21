#include "Ui3DViewContent.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace Upp {

namespace {
bool SameViewCamera(const Scene3DCamera& a, const Scene3DCamera& b)
{
	return a.target.x==b.target.x && a.target.y==b.target.y && a.target.z==b.target.z &&
	       a.yaw==b.yaw && a.pitch==b.pitch && a.distance==b.distance &&
	       a.orthographic==b.orthographic && a.fov_y==b.fov_y && a.ortho_height==b.ortho_height &&
	       a.near_plane==b.near_plane && a.far_plane==b.far_plane;
}
}

Ui3DViewOptions Ui3DViewOptions::Dark() { return Ui3DViewOptions(); }
Ui3DViewOptions Ui3DViewOptions::Light()
{
	Ui3DViewOptions o;
	o.background = Rgba8(224, 230, 235, 255);
	o.grid_color = Rgba8(161, 174, 185, 255);
	o.selection_color = Rgba8(210, 114, 20, 255);
	o.edge_color = Rgba8(92, 105, 118, 255);
	return o;
}

Ui3DView::Ui3DView() : state(std::make_shared<Ui3DViewState>())
{
	SetInitialSurfaceColor(state->options.background);
	WantFocus();
    state->request_lighting_sample=[this]{
        if(!destroying)lighting_settle.KillSet(20,[this]{
            if(!destroying && IsVisible() && state->options.temporal_lighting)RequestGpuRefresh();
        });
    };
	SetGpuContent(CreateUi3DViewContent(state));
	SetContinuousRefresh(0);
}

Ui3DView::~Ui3DView()
{
	destroying = true;
    state->request_lighting_sample={};
    lighting_settle.Kill();
	splat_wheel_settle.Kill();
	tool_pointer_watch.Kill();
	tool_pointer_active = false;
	state->tool_preview_scene.reset();
	tool_pointer_callback.Clear();
	navigation_watch.Kill();
	navigation_notice.Kill();
	pending_navigation_notice.Clear();
	navigation = Ui3DNavigationMode::None;
	click_pending = false;
	if(HasCapture()) ReleaseCapture();
	// GpuCtrl closes its content before its device; content retains state.
}

bool Ui3DView::SetScene(std::shared_ptr<const Scene3DSnapshot> scene, String& error)
{
	error.Clear();
	if(state->scene == scene) {
		CancelToolPointer("scene rebound");
		return true;
	}
	if(scene_binding_revision == std::numeric_limits<uint64>::max()) {
		error = "scene binding revision exhausted"; return false;
	}
	++scene_binding_revision;
	++binding_generation;
	state->scene = std::move(scene);
	state->display_scene.reset();
	state->error.Clear();
	// Selection is app-owned. Keep requested IDs; missing IDs simply draw no
	// highlight until the application publishes its next selection projection.
	RequestGpuRefresh();
	CancelNavigation("scene rebound");
	return true; // No member access after a possibly destructive callback.
}

std::shared_ptr<const Scene3DSnapshot> Ui3DView::GetScene() const { return state->scene; }

void Ui3DView::SetAwaitingViewDetail(bool pending)
{
    if(state->awaiting_view_detail == pending) return;
    state->awaiting_view_detail = pending;
    RequestGpuRefresh();
}

void Ui3DView::SetDisplayScene(const std::shared_ptr<const Scene3DSnapshot>& base,
                               std::shared_ptr<const Scene3DSnapshot> display)
{
	if(state->scene != base || state->display_scene == display) return;
	state->display_scene = std::move(display);
	RequestGpuRefresh();
}

bool Ui3DView::SetCamera(const Scene3DCamera& camera, String& error)
{
	return ApplyCamera(camera, false, Ui3DGridPlane::XZ, error);
}

bool Ui3DView::ApplyCamera(const Scene3DCamera& camera, bool set_grid_plane,
                          Ui3DGridPlane grid_plane, String& error)
{
	if(!camera.Validate(error)) return false;
	Ptr<Ui3DView> alive(this);
	const uint64 binding = binding_generation, previous_gesture = gesture_id;
	CancelNavigation("camera replaced");
	if(!alive) { error = "view destroyed by navigation callback"; return false; }
	if(binding_generation != binding || gesture_id != previous_gesture || IsNavigating()) {
		error = "camera replacement superseded by a navigation callback"; return false;
	}
	Scene3DCamera next = camera;
	if(state->camera.revision == std::numeric_limits<uint64>::max()) {
		error = "camera revision exhausted"; return false;
	}
	next.revision = max(next.revision, state->camera.revision + 1);
	++binding_generation;
	state->camera = next;
	if(set_grid_plane && state->options.grid_plane != grid_plane) {
		state->options.grid_plane = grid_plane;
		++state->decoration_revision;
	}
	state->error.Clear();
	error.Clear();
	RequestGpuRefresh();
	return true;
}

Scene3DCamera Ui3DView::GetCamera() const { return state->camera; }

bool Ui3DView::SetOptions(const Ui3DViewOptions& options, String& error)
{
	if(options.background.a != 255 || options.grid_color.a != 255 ||
	   options.selection_color.a != 255 || options.edge_color.a != 255) {
		error = "Ui3DView currently supports opaque decoration colors only"; return false;
	}
	if(options.matte_color.a != 255 || options.gate_color.a != 255 || options.safe_color.a != 255 ||
	   !std::isfinite(options.matte_opacity) || options.matte_opacity < 0 || options.matte_opacity > 1 ||
	   !std::isfinite(options.guide_opacity) || options.guide_opacity < 0 || options.guide_opacity > 1 ||
	   options.framing_guide < Ui3DFramingGuide::SafeAreas || options.framing_guide > Ui3DFramingGuide::GoldenRatio ||
	   !std::isfinite(options.action_safe) || !std::isfinite(options.title_safe) ||
	   options.title_safe <= 0 || options.title_safe > options.action_safe || options.action_safe > 1) {
		error = "Film guides require opaque palette colors, opacity 0..1 and 0<title safe<=action safe<=1";
		return false;
	}
	if(!std::isfinite(options.lens_glow) || options.lens_glow < 0 || options.lens_glow > .25f) {
		error = "Lens glow must be between 0 and 0.25"; return false;
	}
	if(options.grid_extent < 1 || options.grid_extent > 100 ||
	   !std::isfinite(options.grid_spacing) ||
	   options.grid_spacing < 0.001 || options.grid_spacing > 10000) {
		error = "grid extent must be 1..100; spacing must be finite 0.001..10000 metres";
		return false;
	}
	if(options.grid_plane != Ui3DGridPlane::XY && options.grid_plane != Ui3DGridPlane::YZ &&
	   options.grid_plane != Ui3DGridPlane::XZ) {
		error = "invalid Ui3DView grid plane"; return false;
	}
	if(!std::isfinite(options.screen_ao_strength) || options.screen_ao_strength < 0 || options.screen_ao_strength > 1) {
		error = "Screen AO strength must be from 0 to 1"; return false;
	}
	if(options.mesh_review < Ui3DMeshReview::Default || options.mesh_review > Ui3DMeshReview::Clay) {
		error = "Invalid mesh review mode"; return false;
	}
	if(!std::isfinite(options.interaction_render_scale) ||
	   options.interaction_render_scale < .25f || options.interaction_render_scale > 1.f) {
		error = "Interaction render scale must be between 0.25 and 1"; return false;
	}
	if(options.splat_interaction_budget < 0 || options.splat_interaction_budget > Scene3DMaxSplats) {
		error = "Invalid Gaussian interaction budget"; return false;
	}
	if(!std::isfinite(options.splat_footprint_scale) || options.splat_footprint_scale < 0.5f || options.splat_footprint_scale > 2.f) {
        error = "Gaussian footprint size must be between 0.5 and 2"; return false;
    }
    if(options.ray_mode<Ui3DRayMode::Auto || options.ray_mode>Ui3DRayMode::Hardware ||
       options.lighting_debug<Ui3DLightingDebug::None || options.lighting_debug>Ui3DLightingDebug::Reflection ||
       (options.lighting_quality!=Ui3DLightingQuality::Interactive && options.lighting_quality!=Ui3DLightingQuality::Final) ||
       options.room_bounce<Ui3DRoomBounceMode::Adaptive || options.room_bounce>Ui3DRoomBounceMode::ProbeGrid ||
       !std::isfinite(options.shadow_budget_ms) || options.shadow_budget_ms<0 || options.shadow_budget_ms>100 ||
       !std::isfinite(options.lens_glow) || options.lens_glow<0 || options.lens_glow>.25f) {
        error="Invalid physical lighting, room bounce, shadow budget or lens glow.";return false;
    }
    const auto& old = state->options;
    if(old.lighting_quality==options.lighting_quality && old.room_bounce==options.room_bounce &&
       old.background_room_probe==options.background_room_probe &&
       old.temporal_lighting==options.temporal_lighting && old.static_room_lighting==options.static_room_lighting &&
       old.adaptive_probe_density==options.adaptive_probe_density &&
       old.ray_mode==options.ray_mode && old.lighting_debug==options.lighting_debug &&
       old.shadow_budget_ms==options.shadow_budget_ms &&
       old.lens_glow==options.lens_glow && old.physical_cast_shadows==options.physical_cast_shadows &&
       old.physical_equipment_contact==options.physical_equipment_contact && old.physical_equipment_direct==options.physical_equipment_direct &&
       old.physical_contact_shadows==options.physical_contact_shadows && old.physical_room_reflections==options.physical_room_reflections &&
       old.physical_ground_bounce==options.physical_ground_bounce && old.use_static_shadow_bake==options.use_static_shadow_bake &&
       old.static_shadow_cache_file==options.static_shadow_cache_file && old.static_shadow_bake_request==options.static_shadow_bake_request &&
       old.static_shadow_bake_refresh==options.static_shadow_bake_refresh &&
       old.gpu_splat_sort == options.gpu_splat_sort &&
       old.monochrome_splats == options.monochrome_splats && old.splat_footprint_scale == options.splat_footprint_scale &&
	   old.view_frustum_culling == options.view_frustum_culling &&
	   old.adaptive_splat_density == options.adaptive_splat_density &&
	   old.interaction_render_scale == options.interaction_render_scale &&
	   old.splat_interaction_budget == options.splat_interaction_budget &&
	   old.background == options.background && old.grid_color == options.grid_color &&
	   old.selection_color == options.selection_color && old.edge_color == options.edge_color &&
	   old.show_grid == options.show_grid && old.show_selection == options.show_selection &&
	   old.show_axes == options.show_axes && old.show_grid_origin == options.show_grid_origin &&
	   old.wireframe == options.wireframe && old.orbit_about_eye == options.orbit_about_eye &&
	   old.translation_locked == options.translation_locked &&
	   old.solid_edges == options.solid_edges && old.adaptive_grid == options.adaptive_grid &&
	   old.grid_plane == options.grid_plane && old.orbit_leaves_axis_view == options.orbit_leaves_axis_view &&
	   old.lock_axis_orbit == options.lock_axis_orbit &&
	   old.lighting == options.lighting && old.mesh_review == options.mesh_review &&
	   old.screen_ao_strength == options.screen_ao_strength && old.grid_extent == options.grid_extent &&
	   old.grid_spacing == options.grid_spacing && old.show_gate == options.show_gate &&
	   old.show_safe == options.show_safe && old.matte_opacity == options.matte_opacity &&
	   old.framing_guide == options.framing_guide && old.guide_opacity == options.guide_opacity &&
	   old.action_safe == options.action_safe && old.title_safe == options.title_safe &&
	   old.matte_color == options.matte_color && old.gate_color == options.gate_color &&
	   old.safe_color == options.safe_color) { error.Clear(); return true; }
	if(old.grid_color != options.grid_color || old.grid_extent != options.grid_extent ||
	   old.grid_spacing != options.grid_spacing || old.adaptive_grid != options.adaptive_grid ||
	   old.grid_plane != options.grid_plane)
		++state->decoration_revision;
	state->options = options;
	SetInitialSurfaceColor(options.background);
    ++state->lighting_revision;
	state->error.Clear();
	error.Clear();
	RequestGpuRefresh();
	return true;
}

bool Ui3DView::CaptureFinalFrame(Size size,Image& image,String& error,Ui3DFinalBakeMode bake,
                                Ui3DStaticBakeState* used_bake,std::shared_ptr<const Scene3DSnapshot> capture_scene,bool preserve_review)
{
    if(!capture_scene&&!state->scene){error="Open a scene before saving a frame.";return false;}
    auto capture=std::make_shared<Ui3DViewState>();
    capture->scene=capture_scene?std::move(capture_scene):state->scene;
    capture->final_capture=true;
    capture->camera=state->camera;
    capture->options=state->options;
    auto& o=capture->options;
    o.lighting_quality=Ui3DLightingQuality::Final;
    o.background_room_probe=false;
    o.show_grid=o.show_axes=o.show_selection=o.show_safe=o.show_gate=false;
    if(!preserve_review) { o.wireframe=o.solid_edges=false; o.lighting=true; }
    if(bake==Ui3DFinalBakeMode::Live)o.use_static_shadow_bake=false;
    if(bake==Ui3DFinalBakeMode::Rebuild)o.use_static_shadow_bake=true;
    o.static_shadow_bake_request=bake==Ui3DFinalBakeMode::Rebuild?1:0;
    auto content=CreateUi3DViewContent(capture);
    Vector<byte> pixels;
    if(!CaptureRgba(*content,size,pixels,error))return false;
    if(used_bake)*used_bake=capture->stats.static_shadow_bake_state;
    ImageBuffer buffer(size);
    for(int i=0;i<buffer.GetLength();++i) {
        RGBA& p=buffer.Begin()[i];
        p.r=pixels[4*i];p.g=pixels[4*i+1];p.b=pixels[4*i+2];p.a=255;
    }
    image=Image(buffer);
    return true;
}
Ui3DViewOptions Ui3DView::GetOptions() const { return state->options; }

bool Ui3DView::SetDisplayMode(Ui3DDisplayMode mode, String& error)
{
	if(mode != Ui3DDisplayMode::Solid && mode != Ui3DDisplayMode::Wireframe &&
	   mode != Ui3DDisplayMode::SolidEdges) {
		error = "invalid Ui3DView display mode"; return false;
	}
	auto options = state->options;
	options.wireframe = mode == Ui3DDisplayMode::Wireframe;
	options.solid_edges = mode == Ui3DDisplayMode::SolidEdges;
	return SetOptions(options, error);
}

Ui3DDisplayMode Ui3DView::GetDisplayMode() const
{
	return state->options.wireframe ? Ui3DDisplayMode::Wireframe :
	       state->options.solid_edges ? Ui3DDisplayMode::SolidEdges : Ui3DDisplayMode::Solid;
}

bool Ui3DView::SetViewDirection(Scene3DViewDirection direction, String& error)
{
	Ui3DGridPlane plane;
	switch(direction) {
	case Scene3DViewDirection::Front:
	case Scene3DViewDirection::Back: plane = Ui3DGridPlane::XY; break;
	case Scene3DViewDirection::Right:
	case Scene3DViewDirection::Left: plane = Ui3DGridPlane::YZ; break;
	case Scene3DViewDirection::Top:
	case Scene3DViewDirection::Bottom: plane = Ui3DGridPlane::XZ; break;
	default: error = "view direction must be Front, Back, Right, Left, Top or Bottom"; return false;
	}
	Scene3DCamera next = state->camera;
	if(!next.AlignTo(direction) || !next.SetOrthographic(true)) {
		error = "view direction could not preserve valid camera framing and revision"; return false;
	}
	if(SameViewCamera(next, state->camera) && plane == state->options.grid_plane) {
		error.Clear(); return true;
	}
	// Camera cancellation may call application code. Apply both pose and grid only
	// after that callback survives without rebinding; preserve unrelated option edits.
	return ApplyCamera(next, true, plane, error);
}

bool Ui3DView::SetOrthographic(bool on, String& error)
{
	Scene3DCamera next = state->camera;
	if(!next.SetOrthographic(on)) {
		error = "projection could not preserve valid target-plane framing and revision"; return false;
	}
	if(SameViewCamera(next, state->camera)) { error.Clear(); return true; }
	return SetCamera(next, error);
}

bool Ui3DView::SetNavigationTool(Ui3DNavigationTool tool, String& error)
{
	if(tool != Ui3DNavigationTool::Select && tool != Ui3DNavigationTool::Orbit &&
	   tool != Ui3DNavigationTool::Pan) {
		error = "invalid Ui3DView navigation tool"; return false;
	}
	navigation_tool = tool;
	error.Clear();
	return true;
}

Ui3DNavigationTool Ui3DView::GetNavigationTool() const
{
	return navigation_tool == Ui3DNavigationTool::Orbit && !CanOrbit()
	       ? Ui3DNavigationTool::Select : navigation_tool;
}

bool Ui3DView::CanOrbit() const
{
	const auto& camera = state->camera;
	return !state->options.lock_axis_orbit || !camera.orthographic ||
	       camera.GetViewDirection() == Scene3DViewDirection::User;
}

bool Ui3DView::SetSelection(const std::vector<String>& ids, String& error)
{
	if(ids.size() > 100000) { error = "selection exceeds 100000 IDs"; return false; }
	Index<String> unique;
	for(const String& id : ids) {
		if(!state->scene || !state->scene->FindObject(id)) {
			error = "selection ID is not in the bound scene: " + id; return false;
		}
		if(unique.Find(id) >= 0) { error = "duplicate selection ID: " + id; return false; }
		unique.Add(id);
	}
	if(state->selection == ids) { error.Clear(); return true; }
	state->selection = ids;
	++state->selection_revision;
	error.Clear();
	RequestGpuRefresh();
	CancelToolPointer("selection changed");
	return true; // Cancellation may destroy this control.
}

std::vector<String> Ui3DView::GetSelection() const { return state->selection; }

bool Ui3DView::FitAll()
{
	if(!state->scene) return false;
	return FitBounds(state->scene->GetBounds());
}

bool Ui3DView::FitSelection()
{
	if(!state->scene) return false;
	Scene3DBounds bounds;
	for(const String& id : state->selection) {
		const Scene3DObject *object = state->scene->FindObject(id);
		if(object && object->visible) bounds.Add(object->bounds);
	}
	if(bounds.empty) return FitAll();
	return FitBounds(bounds);
}

bool Ui3DView::FitBounds(const Scene3DBounds& bounds)
{
	Scene3DCamera camera = state->camera;
	if(!camera.Fit(bounds, GetSize())) return false;
	String error;
	return SetCamera(camera, error);
}

Ui3DViewPick Ui3DView::Pick(Pointf point) const
{
	Ui3DViewPick result;
	result.source_view = state;
	const auto scene = state->GetRenderScene();
	result.sampled_scene = scene;
	result.scene_binding_revision = scene_binding_revision;
	result.viewport_size = GetSize();
	result.camera_revision = state->camera.revision;
	result.scene_revision = scene ? scene->GetRevision() : 0;
	// A fully opaque film matte hides the same pixels from selection that it
	// hides in the composed GPU view. Translucent overscan remains selectable.
	const Rect gate=state->camera.GetGateRect(result.viewport_size);
	const bool hidden_by_matte=state->options.show_gate && state->options.matte_opacity>=1 &&
	    (point.x<gate.left || point.y<gate.top || point.x>=gate.right || point.y>=gate.bottom);
	if(scene && !hidden_by_matte)
		static_cast<Scene3DPick&>(result) = scene->PickScreen(point,result.viewport_size,state->camera);
	return result;
}

Scene3DPick Ui3DView::PickDisplayedMesh(Pointf point) const
{
	const bool derived=!state->tool_preview_scene && bool(state->display_scene);
	const auto scene=derived ? state->display_scene : state->GetRenderScene();
	Scene3DPick miss;
	miss.camera_revision=state->camera.revision;
	if(!scene) return miss;
	miss.scene_revision=scene->GetRevision();
	const Size size=GetSize();
	const Rect gate=state->camera.GetGateRect(size);
	if(state->options.show_gate && state->options.matte_opacity>=1 &&
	   (point.x<gate.left || point.y<gate.top || point.x>=gate.right || point.y>=gate.bottom)) return miss;
	Scene3DRay ray;
	if(!state->camera.WorldRay(point,size,ray)) return miss;
	return derived ? scene->PickViewportMesh(ray,state->camera.revision) : scene->Pick(ray,state->camera.revision);
}

Ui3DSplatSurfaceSample Ui3DView::SampleSplatSurface(Pointf point, double radius_pixels,
                                                 const String& object_id) const
{
	Ui3DSplatSurfaceSample result;
	auto& pick=result.pick;
	pick.source_view=state;
	const auto scene=state->GetRenderScene();
	pick.sampled_scene=scene;
	pick.scene_binding_revision=scene_binding_revision;
	pick.viewport_size=GetSize();
	pick.camera_revision=state->camera.revision;
	pick.scene_revision=scene ? scene->GetRevision() : 0;
	const Rect gate=state->camera.GetGateRect(pick.viewport_size);
	if(state->options.show_gate && state->options.matte_opacity>=1) {
		if(point.x<gate.left || point.y<gate.top || point.x>=gate.right || point.y>=gate.bottom)
			return result;
		// Keep every probe inside the visible film gate, not just its centre.
		if(std::isfinite(radius_pixels) && radius_pixels>=0) {
			const double inset=std::min(std::min(point.x-gate.left,gate.right-point.x),
			                            std::min(point.y-gate.top,gate.bottom-point.y));
			radius_pixels=std::min(radius_pixels,std::max(0.0,inset-1e-6));
		}
	}
	if(scene) {
		const auto sample=scene->SampleSplatSurface(point,radius_pixels,pick.viewport_size,
		                                         state->camera,object_id);
		static_cast<Scene3DPick&>(pick)=sample.pick;
		result.support=sample.support;
	}
	return result;
}

bool Ui3DView::IsCurrentPick(const Ui3DViewPick& pick) const
{
	const auto scene = state->GetRenderScene();
	return pick.source_view.lock().get() == state.get() &&
	       pick.sampled_scene.lock() == scene &&
	       pick.scene_binding_revision == scene_binding_revision &&
	       pick.scene_revision == (scene ? scene->GetRevision() : 0) &&
	       pick.camera_revision == state->camera.revision &&
	       pick.viewport_size == GetSize();
}

Ui3DViewStats Ui3DView::GetViewStats() const { return state->stats; }

void Ui3DView::PollRoomProbe()
{
    if((state->stats.room_probe_pending || (state->options.temporal_lighting &&
        state->stats.temporal_samples>0 && state->stats.temporal_samples<8)) && IsVisible())
        RequestGpuRefresh();
}
String Ui3DView::GetViewError() const
{
	return state->error.IsEmpty() ? GetGpuError() : state->error;
}

void Ui3DView::EmitNavigation(Ui3DNavigationPhase phase, Ui3DNavigationMode mode,
                             uint64 start_revision, const String& reason)
{
	Ui3DNavigationEvent event;
	event.phase = phase;
	event.mode = mode;
	event.gesture_id = gesture_id;
	event.scene_revision = gesture_scene_revision;
	event.scene_binding_revision = gesture_scene_binding_revision;
	event.starting_camera_revision = start_revision;
	event.camera = state->camera;
	event.reason = reason;
	auto callback = WhenNavigation;
	if(callback) callback(event);
}

void Ui3DView::FlushNavigationNotice()
{
	navigation_notice.Kill();
	auto callback = pending_navigation_notice;
	pending_navigation_notice.Clear();
	if(callback) callback();
}

bool Ui3DView::ToolPointerContextCurrent() const
{
	const auto& pick = tool_pointer_event.start_pick;
	return tool_pointer_event.scene == state->scene &&
	       pick.scene_binding_revision == scene_binding_revision &&
	       pick.camera_revision == state->camera.revision && pick.viewport_size == GetSize() &&
	       IsEnabled() && IsVisible() && IsOpen() && HasCapture();
}

void Ui3DView::ClearToolPointerPreview()
{
	if(!state->tool_preview_scene) return;
	state->tool_preview_scene.reset();
	RequestGpuRefresh();
}

bool Ui3DView::SetToolPointerPreviewScene(const Ui3DToolPointerEvent& gesture,
                                        std::shared_ptr<const Scene3DSnapshot> scene,
                                        String& error)
{
	if(!tool_pointer_active || gesture.gesture_id != tool_pointer_event.gesture_id ||
	   gesture.start_pick.source_view.lock().get() != state.get() ||
	   gesture.scene != tool_pointer_event.scene ||
	   gesture.start_pick.scene_binding_revision != scene_binding_revision ||
	   gesture.camera.revision != tool_pointer_event.camera.revision ||
	   gesture.start_pick.viewport_size != tool_pointer_event.start_pick.viewport_size ||
	   !ToolPointerContextCurrent()) {
		error = "preview token is not from this current tool gesture";
		return false;
	}
	error.Clear();
	if(state->tool_preview_scene == scene) return true;
	state->tool_preview_scene = std::move(scene);
	RequestGpuRefresh();
	return true;
}

bool Ui3DView::BeginToolPointer(Point p, dword flags)
{
	if(tool_pointer_active) return true;
	if(!WhenToolPointer || IsNavigating() || click_pending) return false;
	Ptr<Ui3DView> alive(this);
	const uint64 binding = binding_generation, previous_gesture = gesture_id;
	auto callback = WhenToolPointer;
	SetFocus();
	if(!alive) return true;
	if(binding != binding_generation || previous_gesture != gesture_id ||
	   !IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating()) return true;
	if(!SetCapture()) return true;
	if(!alive) return true;
	if(binding != binding_generation || previous_gesture != gesture_id ||
	   !IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating() ||
	   gesture_id == std::numeric_limits<uint64>::max()) {
		if(HasCapture()) ReleaseCapture();
		return true;
	}
	tool_pointer_event = Ui3DToolPointerEvent();
	tool_pointer_event.gesture_id = ++gesture_id;
	tool_pointer_event.scene = state->scene;
	tool_pointer_event.camera = state->camera;
	tool_pointer_event.start_pick = Pick(Pointf(p));
	tool_pointer_event.start_point = tool_pointer_event.point = p;
	tool_pointer_event.keyflags = flags;
	tool_pointer_event.ray_valid = tool_pointer_event.camera.WorldRay(
		Pointf(p), tool_pointer_event.start_pick.viewport_size, tool_pointer_event.ray);
	tool_pointer_callback = callback;
	tool_pointer_active = true; // Reentrant rebind/cancel during Begin is terminal.
	const uint64 id = gesture_id;
	const auto event = tool_pointer_event;
	const bool accepted = callback(event);
	if(!alive) return true;
	if(!tool_pointer_active || tool_pointer_event.gesture_id != id) return true;
	if(!accepted) {
		ClearToolPointerPreview();
		tool_pointer_active = false;
		tool_pointer_callback.Clear();
		tool_pointer_event = Ui3DToolPointerEvent();
		if(HasCapture()) ReleaseCapture();
		return false;
	}
	if(!ToolPointerContextCurrent()) { CancelToolPointer("pointer context changed"); return true; }
	tool_pointer_watch.Set(-50, [this] {
		if(tool_pointer_active && !GetViewError().IsEmpty())
			CancelToolPointer("renderer failure");
	});
	return true;
}

void Ui3DView::UpdateToolPointer(Point p, dword flags)
{
	if(!ToolPointerContextCurrent()) { CancelToolPointer("pointer context changed"); return; }
	if(!GetViewError().IsEmpty()) { CancelToolPointer("renderer failure"); return; }
	tool_pointer_event.phase = Ui3DToolPointerPhase::Update;
	tool_pointer_event.point = p;
	tool_pointer_event.keyflags = flags;
	tool_pointer_event.ray_valid = tool_pointer_event.camera.WorldRay(
		Pointf(p), tool_pointer_event.start_pick.viewport_size, tool_pointer_event.ray);
	auto callback = tool_pointer_callback;
	const auto event = tool_pointer_event;
	Ptr<Ui3DView> alive(this);
	const bool accepted = callback(event);
	if(alive && tool_pointer_active && tool_pointer_event.gesture_id == event.gesture_id && !accepted)
		CancelToolPointer("update rejected");
}

void Ui3DView::FinishToolPointer(bool commit, const String& reason)
{
	if(!tool_pointer_active) return;
	auto event = tool_pointer_event;
	auto callback = tool_pointer_callback;
	event.phase = commit ? Ui3DToolPointerPhase::Commit : Ui3DToolPointerPhase::Cancel;
	event.reason = reason;
	ClearToolPointerPreview();
	tool_pointer_active = false;
	tool_pointer_watch.Kill();
	tool_pointer_callback.Clear();
	tool_pointer_event = Ui3DToolPointerEvent();
	click_pending = false;
	// Idle before ReleaseCapture: CancelMode must not send a second terminal.
	if(HasCapture()) ReleaseCapture();
	if(!destroying && callback) callback(event); // No member access afterwards.
}

void Ui3DView::CancelToolPointer(const String& reason)
{
	FinishToolPointer(false, reason);
}

void Ui3DView::BeginNavigation(Ui3DNavigationMode mode, int button, Point p)
{
	if(tool_pointer_active || (mode == Ui3DNavigationMode::Orbit && !CanOrbit())) return;
	Ptr<Ui3DView> alive(this);
	FlushNavigationNotice();
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating() || tool_pointer_active) return;
	const uint64 binding = binding_generation, previous_gesture = gesture_id;
	SetFocus();
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating() || tool_pointer_active ||
	   binding != binding_generation || previous_gesture != gesture_id) return;
	click_pending = false;
	if(!SetCapture() || !alive) return;
	if(!IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating() || tool_pointer_active ||
	   binding != binding_generation || previous_gesture != gesture_id) {
		if(!IsNavigating() && !tool_pointer_active && HasCapture()) ReleaseCapture();
		return;
	}
	navigation_start = state->camera;
	gesture_scene_revision = state->scene ? state->scene->GetRevision() : 0;
	gesture_scene_binding_revision = scene_binding_revision;
	navigation = mode;
	navigation_button = button;
	press_point = p;
	++gesture_id;
	// This clock exists only during a drag, so renderer failure can cancel even
	// when the pointer stops. It never draws or drives animation.
	navigation_watch.Set(-50, [this] {
		if(IsNavigating() && !GetViewError().IsEmpty()) CancelNavigation("renderer failure");
	});
	EmitNavigation(Ui3DNavigationPhase::Begin, mode, navigation_start.revision, "");
}

void Ui3DView::FinishNavigation(bool commit, const String& reason)
{
	if(!IsNavigating()) return;
	const Ui3DNavigationMode mode = navigation;
	const uint64 start_revision = navigation_start.revision;
	if(!commit) {
		uint64 revision = state->camera.revision;
		state->camera = navigation_start;
		state->camera.revision = revision == std::numeric_limits<uint64>::max()
		                       ? revision : revision + 1;
	}
	// ReleaseCapture synchronously calls CancelMode in U++. Set idle first.
	navigation_watch.Kill();
	navigation = Ui3DNavigationMode::None;
	state->camera_dragging = false;
	navigation_button = 0;
	click_pending = false;
	if(HasCapture()) ReleaseCapture();
	RequestGpuRefresh();
	if(!destroying)
		EmitNavigation(commit ? Ui3DNavigationPhase::Commit : Ui3DNavigationPhase::Cancel,
		               mode, start_revision, reason);
}

void Ui3DView::CancelNavigation(const String& reason)
{
	if(tool_pointer_active) { CancelToolPointer(reason); return; }
	if(IsNavigating()) { FinishNavigation(false, reason); return; }
	click_pending = false;
	if(HasCapture()) ReleaseCapture();
}

void Ui3DView::LeftDown(Point p, dword flags)
{
	Ptr<Ui3DView> alive(this);
	FlushNavigationNotice();
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen()) return;
	// Alt-left is reserved for camera orbit. Avoid the scene pick needed to start an editing tool.
	if(flags & K_ALT) {
		BeginNavigation(Ui3DNavigationMode::Orbit, 1, p); return;
	}
	if(BeginToolPointer(p, flags) || !alive) return;
	// Select this press's mode before focus/capture callbacks can change the toolbar.
	const Ui3DNavigationTool tool = GetNavigationTool();
	if(tool == Ui3DNavigationTool::Orbit) {
		BeginNavigation(Ui3DNavigationMode::Orbit, 1, p); return;
	}
	if(tool == Ui3DNavigationTool::Pan) { BeginNavigation(Ui3DNavigationMode::Pan, 1, p); return; }
	if(IsNavigating()) return;
	const uint64 binding = binding_generation, previous_gesture = gesture_id;
	SetFocus();
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating() ||
	   binding != binding_generation || previous_gesture != gesture_id) return;
	if(!SetCapture() || !alive) return;
	if(!IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating() ||
	   binding != binding_generation || previous_gesture != gesture_id) {
		if(!IsNavigating() && HasCapture()) ReleaseCapture();
		return;
	}
	press_point = p;
	click_pending = true;
}

void Ui3DView::LeftDouble(Point p, dword flags)
{
	Ptr<Ui3DView> alive(this);
	FlushNavigationNotice();
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating()) return;
	if((flags & K_ALT) && !click_pending) {
		BeginNavigation(Ui3DNavigationMode::Orbit, 1, p); return;
	}
	if(BeginToolPointer(p, flags) || !alive) return;
	// A pending click was begun in Select. A later tool change cannot reinterpret
	// that already captured press; otherwise this double-press uses the current tool.
	if(!click_pending && GetNavigationTool() != Ui3DNavigationTool::Select) {
		LeftDown(p, flags); return;
	}
	const uint64 binding = binding_generation, previous_gesture = gesture_id;
	SetFocus();
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating() ||
	   binding != binding_generation || previous_gesture != gesture_id) return;
	click_pending = false;
	if(HasCapture()) ReleaseCapture();
	Ui3DSelectionRequest request;
	request.pick = Pick(Pointf(p));
	request.extend = (flags & K_SHIFT) != 0;
	request.toggle = (flags & K_CTRL) != 0;
	Scene3DBounds hit_bounds;
	if(request.pick.hit && state->scene) {
		const Scene3DObject *object = state->scene->FindObject(request.pick.id);
		if(object) hit_bounds = object->bounds;
	}
	auto callback = WhenSelectionRequest;
	if(callback) callback(request);
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating() ||
	   previous_gesture != gesture_id || !request.pick.hit || hit_bounds.empty ||
	   !IsCurrentPick(request.pick)) return;
	const uint64 start_revision = state->camera.revision;
	if(!FitBounds(hit_bounds) || !alive) return;
	++gesture_id;
	gesture_scene_revision = request.pick.scene_revision;
	gesture_scene_binding_revision = request.pick.scene_binding_revision;
	EmitNavigation(Ui3DNavigationPhase::Commit, Ui3DNavigationMode::Dolly,
	               start_revision, "double-click frame");
}

void Ui3DView::LeftUp(Point p, dword flags)
{
	if(tool_pointer_active) {
		if(!ToolPointerContextCurrent()) { CancelToolPointer("pointer context changed"); return; }
		tool_pointer_event.point = p;
		tool_pointer_event.keyflags = flags;
		tool_pointer_event.ray_valid = tool_pointer_event.camera.WorldRay(
			Pointf(p), tool_pointer_event.start_pick.viewport_size, tool_pointer_event.ray);
		const bool healthy = GetViewError().IsEmpty();
		FinishToolPointer(healthy, healthy ? "released" : "renderer failure");
		return;
	}
	if(navigation_button == 1) { FinishNavigation(true, "released"); return; }
	if(!click_pending) return;
	const bool click = abs(p.x - press_point.x) <= DPI(4) &&
	                   abs(p.y - press_point.y) <= DPI(4);
	click_pending = false;
	if(HasCapture()) ReleaseCapture();
	if(click && IsEnabled()) SelectFromInput(p, flags);
}

void Ui3DView::MiddleDown(Point p, dword flags)
{
	BeginNavigation(!CanOrbit() || (flags & (K_SHIFT | K_ALT)) ? Ui3DNavigationMode::Pan
	                                                         : Ui3DNavigationMode::Orbit, 2, p);
}
void Ui3DView::MiddleUp(Point, dword)
{
	if(navigation_button == 2) FinishNavigation(true, "released");
}
void Ui3DView::RightDown(Point p, dword flags)
{
	if(flags & K_ALT) BeginNavigation(Ui3DNavigationMode::Dolly, 3, p);
	else WhenContextMenu(p);
}
void Ui3DView::RightUp(Point, dword)
{
	if(navigation_button == 3) FinishNavigation(true, "released");
}

void Ui3DView::MouseMove(Point p, dword flags)
{
	if(tool_pointer_active) { UpdateToolPointer(p, flags); return; }
	if(!IsNavigating()) return;
	if(!GetViewError().IsEmpty()) { CancelNavigation("renderer failure"); return; }
	if(!HasCapture()) { CancelNavigation("capture lost"); return; }
	Scene3DCamera next = navigation_start;
	const double dx = p.x - press_point.x, dy = p.y - press_point.y;
	bool changed = false;
	switch(navigation) {
	case Ui3DNavigationMode::Orbit:
		if(navigation_button == 2 && (dx || dy) && state->options.orbit_leaves_axis_view &&
		   next.orthographic && next.GetViewDirection() != Scene3DViewDirection::User)
			if(!next.SetOrthographic(false)) return;
		changed = next.Orbit(-dx * 0.007, dy * 0.007);
		if(changed && state->options.orbit_about_eye)
			next.target = next.target + navigation_start.GetEye() - next.GetEye();
		else if(changed && orbit_pivot) {
			// Rotate the eye and the gaze around the pinned world point while
			// preserving the pivot's position on screen.
			Scene3DVec3 right,up,forward,new_right,new_up,new_forward;
			navigation_start.GetBasis(right,up,forward);
			next.GetBasis(new_right,new_up,new_forward);
			const auto offset=navigation_start.GetEye()-*orbit_pivot;
			const auto eye=*orbit_pivot+new_right*right.Dot(offset)+new_up*up.Dot(offset)+
			                            new_forward*forward.Dot(offset);
			next.target=next.target+eye-next.GetEye();
		}
		break;
	case Ui3DNavigationMode::Pan: changed = !state->options.translation_locked && next.Pan(dx, dy, GetSize()); break;
	case Ui3DNavigationMode::Dolly: changed = !state->options.translation_locked && next.Dolly(-dy * 0.015); break;
	default: break;
	}
	if(!changed || state->camera.revision == std::numeric_limits<uint64>::max()) return;
	if(WhenNavigationPreview && !WhenNavigationPreview(next, navigation)) return;
	const auto& current = state->camera;
	if(next.orthographic == current.orthographic && next.yaw == current.yaw && next.pitch == current.pitch &&
	   next.distance == current.distance && next.ortho_height == current.ortho_height &&
	   next.target.x == current.target.x && next.target.y == current.target.y &&
	   next.target.z == current.target.z) return;
	next.revision = state->camera.revision + 1;
	state->camera = next;
	state->camera_dragging = true;
	RequestGpuRefresh();
	EmitNavigation(Ui3DNavigationPhase::Update, navigation, navigation_start.revision, "");
}

void Ui3DView::MouseWheel(Point, int zdelta, dword keyflags)
{
	Ptr<Ui3DView> alive(this);
	FlushNavigationNotice();
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen() || IsNavigating() || tool_pointer_active || !zdelta) return;
	Scene3DCamera next = state->camera;
	if(state->options.translation_locked || !next.Dolly(zdelta / 120.0 * ((keyflags & K_SHIFT) ? 0.48 : 0.16)) ||
	   next.revision == state->camera.revision) return;
	if(WhenNavigationPreview && !WhenNavigationPreview(next, Ui3DNavigationMode::Dolly)) return;
	const uint64 start = state->camera.revision;
	state->camera = next;
	++gesture_id;
	gesture_scene_revision = state->scene ? state->scene->GetRevision() : 0;
	gesture_scene_binding_revision = scene_binding_revision;
	if((state->options.splat_interaction_budget > 0 || state->options.interaction_render_scale < 1.f) && state->scene) {
		state->wheel_scrolling = true;
		splat_wheel_settle.KillSet(160, [this] {
			state->wheel_scrolling = false;
			RequestGpuRefresh();
		});
	}
	RequestGpuRefresh();
	EmitNavigation(Ui3DNavigationPhase::Commit, Ui3DNavigationMode::Dolly, start, "wheel");
}

void Ui3DView::FitFromInput(bool selection)
{
	Ptr<Ui3DView> alive(this);
	FlushNavigationNotice();
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen()) return;
	const uint64 start = state->camera.revision;
	bool fitted = selection ? FitSelection() : FitAll();
	if(!alive || !fitted) return;
	++gesture_id;
	gesture_scene_revision = state->scene ? state->scene->GetRevision() : 0;
	gesture_scene_binding_revision = scene_binding_revision;
	EmitNavigation(Ui3DNavigationPhase::Commit, Ui3DNavigationMode::Dolly, start, "fit");
}

void Ui3DView::SelectFromInput(Point p, dword flags)
{
	Ptr<Ui3DView> alive(this);
	FlushNavigationNotice();
	if(!alive || !IsEnabled() || !IsVisible() || !IsOpen()) return;
	Ui3DSelectionRequest request;
	request.pick = Pick(Pointf(p));
	request.extend = (flags & K_SHIFT) != 0;
	request.toggle = (flags & K_CTRL) != 0;
	auto callback = WhenSelectionRequest;
	if(callback) callback(request);
}

bool Ui3DView::Key(dword key, int)
{
	if(!IsEnabled()) return false;
	if(tool_pointer_active) {
		if(key == K_ESCAPE) CancelToolPointer("escape");
		return true;
	}
	if(key == K_ESCAPE && (IsNavigating() || click_pending)) {
		CancelNavigation("escape"); return true;
	}
	if(key == 'F' || key == 'f') { FitFromInput(true); return true; }
	if(key == K_HOME) { FitFromInput(false); return true; }
	return false;
}

void Ui3DView::CancelMode()
{
	// U++ ReleaseCtrlCapture still dereferences its captured control after this
	// returns. Do not release recursively or call destructive application code.
	click_pending = false;
	if(destroying) return;
	if(tool_pointer_active) {
		auto event = tool_pointer_event;
		auto callback = tool_pointer_callback;
		event.phase = Ui3DToolPointerPhase::Cancel;
		event.reason = "capture lost";
		ClearToolPointerPreview();
		tool_pointer_active = false;
		tool_pointer_watch.Kill();
		tool_pointer_callback.Clear();
		tool_pointer_event = Ui3DToolPointerEvent();
		// U++ still owns this capture-release stack; notify after it unwinds.
		pending_navigation_notice = [callback, event] { if(callback) callback(event); };
		navigation_notice.Set(0, [this] { FlushNavigationNotice(); });
		return;
	}
	if(!IsNavigating()) return;
	Ui3DNavigationEvent event;
	event.phase = Ui3DNavigationPhase::Cancel;
	event.mode = navigation;
	event.gesture_id = gesture_id;
	event.scene_revision = gesture_scene_revision;
	event.scene_binding_revision = gesture_scene_binding_revision;
	event.starting_camera_revision = navigation_start.revision;
	const uint64 revision = state->camera.revision;
	state->camera = navigation_start;
	state->camera.revision = revision == std::numeric_limits<uint64>::max()
	                       ? revision : revision + 1;
	event.camera = state->camera;
	event.reason = "capture lost";
	navigation = Ui3DNavigationMode::None;
	state->camera_dragging = false;
	navigation_button = 0;
	navigation_watch.Kill();
	RequestGpuRefresh();
	auto callback = WhenNavigation;
	pending_navigation_notice = [callback, event] { if(callback) callback(event); };
	navigation_notice.Set(0, [this] { FlushNavigationNotice(); });
}
void Ui3DView::LostFocus()
{
	CancelNavigation("focus lost");
}
void Ui3DView::Layout()
{
	Ptr<Ui3DView> alive(this);
	if(tool_pointer_active && tool_pointer_event.start_pick.viewport_size != GetSize())
		CancelToolPointer("viewport resized");
	if(alive) GpuCtrl::Layout();
}

void Ui3DView::State(int reason)
{
	Ptr<Ui3DView> alive(this);
	if(reason == CLOSE || (reason == SHOW && !IsVisible()) ||
	   (reason == ENABLE && !IsEnabled()))
		CancelNavigation(reason == CLOSE ? "closed" : "hidden or disabled");
	if(alive) GpuCtrl::State(reason);
}

}
