#include "GpuCtrl.h"
#include "GpuCtrlTestHooks.h"
#if defined(GUI_WIN)
#include <RenderPlatformWin32/Win32GpuSurface.h>
#elif defined(GUI_COCOA)
#include <RenderPlatformCocoa/CocoaGpuSurface.h>
#endif
#include "RenderPresentation.h"

namespace Upp {

namespace {
static bool BuildDefaultDisplayList(Size size, UiDisplayList& list, Rgba8& background, String& error)
{
	background = Rgba8(20, 61, 148, 255); error.Clear(); UiDisplayListBuilder builder;
	if(size.cx <= 0 || size.cy <= 0) { if(!builder.Finish(list)) { error = builder.GetError(); return false; } return true; }
	const double w=size.cx,h=size.cy,unit=max(1.0,min(w,h));
	builder.FillRect(Rectf(0.08*w,0.10*h,0.46*w,0.48*h),Rgba8(230,82,20,255));
	builder.StrokeRect(Rectf(0.12*w,0.16*h,0.62*w,0.70*h),max(1.0,unit*0.025),Rgba8(40,205,118,220));
	builder.Save(); builder.ClipRect(Rectf(0.24*w,0.18*h,0.90*w,0.88*h));
	Transform2D affine; affine.x.x=0.96; affine.x.y=0.16; affine.y.x=-0.10; affine.y.y=0.92; affine.t=Pointf(0.08*w,0.03*h); builder.ConcatTransform(affine);
	struct RoundedRect rounded(Rectf(0.30*w,0.24*h,0.76*w,0.72*h),max(1.0,unit*0.08)); builder.FillRoundedRect(rounded,Rgba8(55,118,238,188)); builder.Restore();
	builder.FillRect(Rectf(0.58*w,0.56*h,0.94*w,0.92*h),Rgba8(246,210,54,128));
	if(!builder.Finish(list)) { error=builder.GetError(); return false; } return true;
}
}

namespace GpuCtrlTestHooks {
bool BuildDefaultFrame(Size size, UiDisplayList& list, Rgba8& background, String& error) { return BuildDefaultDisplayList(size,list,background,error); }
}

struct GpuCtrl::Impl {
#if defined(GUI_WIN)
	using Host = Win32GpuSurface;
#elif defined(GUI_COCOA)
	using Host = CocoaGpuSurface;
#endif
	Impl(GpuCtrl& ctrl) : owner(&ctrl)
	{
		host.WhenState = [this](int reason) { OnHostState(reason); };
		host.WhenPaint = [this] { return OnHostPaint(); };
	}
	~Impl() { destroying = true; StopGpuSession(); }
	bool IsNativeHostReady() const { return host.IsNativeHostReady(); }
	bool IsGpuReady() const { return gpu_ready && presenter.IsReady(); }
	String GetGpuError() const
	{
		if(!host.GetSurfaceError().IsEmpty()) return host.GetSurfaceError();
		if(!api_error.IsEmpty()) return api_error;
		if(!session_error.IsEmpty()) return session_error;
		if(!presentation_error.IsEmpty()) return presentation_error;
		return presenter.GetError();
	}
	bool OnHostPaint()
	{
		host.SyncGeometry();
		if(!IsGpuReady()) return false;
		Size requested_size=host.GetDrawableSize();
		if(custom_content) {
			UiDisplayList empty; String error;
			if(presenter.Present(requested_size, empty, Rgba8(), error)) { presentation_error.Clear(); return true; }
			presentation_error = error.IsEmpty() ? presenter.GetError() : error; return false;
		}
		UiDisplayList list; Rgba8 background; String error; bool built=false;
		if(owner&&owner->WhenBuildFrame)
			built=owner->WhenBuildFrame(requested_size,list,background,error);
		else {
			GpuPainter painter(requested_size);
			if(owner) { owner->GpuPaint(painter); if(owner->WhenGpuPaint) owner->WhenGpuPaint(painter); }
			built=painter.FinishFrame(list,background,error);
		}
		if(!built){presentation_error=error.IsEmpty()?String("GpuCtrl frame builder failed"):error;return false;}
		if(!list.IsValid()){presentation_error=list.GetError().IsEmpty()?String("GpuCtrl frame builder returned an invalid display list"):list.GetError();return false;}
		if(presenter.Present(requested_size,list,background,error)){presentation_error.Clear();return true;}
		presentation_error=error.IsEmpty()?presenter.GetError():error;return false;
	}
	void RequestGpuRefresh(){host.SyncGeometry();if(IsNativeHostReady())host.RequestNativeRefresh();}
	void RetryGpuInit(){if(destroying)return;init_attempted=false;ClearError();if(host_ready&&!gpu_ready)StartGpuSession();}
	void SetBackend(GpuBackendKind kind){if(kind==backend_kind)return;if(IsGpuReady()){SetApiError("backend change while open is not supported");return;}backend_kind=kind;init_attempted=false;if(kind==GpuBackendKind::Vulkan)ClearError();else if(kind!=GpuBackendKind::Unknown)SetApiError("backend not supported");else SetApiError("backend not selected");if(host_ready&&!gpu_ready&&kind==GpuBackendKind::Vulkan)StartGpuSession();}
	void SetValidation(bool validation){if(validation_requested==validation)return;if(IsGpuReady()){SetApiError("validation change while open is not supported");return;}validation_requested=validation;init_attempted=false;ClearError();if(host_ready&&!gpu_ready)StartGpuSession();}
	void OnHostState(int reason){if(destroying)return;switch(reason){case OPEN:case SHOW:case ENABLE:case POSITION:case LAYOUTPOS:host_ready=IsNativeHostReady();if(host_ready&&!gpu_ready&&!init_attempted){ClearError();StartGpuSession();}SyncHostBounds();if(reason==SHOW&&IsGpuReady()){StartClock();presentation_error.Clear();host.RequestNativeRefresh();}break;case CLOSE:StopGpuSession();host_ready=false;break;}}
	void OnCtrlState(int reason){switch(reason){case CLOSE:StopGpuSession();host_ready=false;break;case SHOW:SyncHostBounds();if(IsGpuReady())StartClock();break;case ENABLE:case POSITION:case LAYOUTPOS:SyncHostBounds();break;}}
	void SyncHostBounds()
	{
		Size size = owner->GetSize();
		const bool resized = size != last_host_size;
		last_host_size = size;
		host.SetRect(0, 0, size.cx, size.cy);
		host.SyncGeometry();
		if(resized && IsGpuReady() && !size.IsEmpty()) {
			presentation_error.Clear();
			host.RequestNativeRefresh();
		}
	}
	void StartGpuSession()
	{
		if(destroying) return;
		init_attempted = true;
		if(backend_kind != GpuBackendKind::Vulkan) {
			SetSessionError(backend_kind == GpuBackendKind::Unknown ? "backend not selected" : "backend not supported");
			return;
		}
		GpuNativeWindowDesc window;
		String error;
		if(!host.Describe(window, error) || !presenter.Open(backend_kind, validation_requested, window, error)) {
			SetSessionError(error.IsEmpty() ? presenter.GetError() : error);
			return;
		}
		gpu_ready = presenter.IsReady();
		if(gpu_ready) {
			ClearError();
			StartClock();
			host.RequestNativeRefresh();
		}
		else SetSessionError(presenter.GetError());
	}
	void StopGpuSession()
	{
		host.SetFrameRate(0);
		presenter.Close();
		ClearError();
		host_ready = gpu_ready = init_attempted = false;
	}
	void SetApiError(const String& m){api_error=m;} void SetSessionError(const String& m){session_error=m;gpu_ready=false;} void ClearError(){api_error.Clear();session_error.Clear();presentation_error.Clear();}
	void StartClock() {
		int fps = IsGpuReady() && owner->IsVisible() ? continuous_fps : 0;
		if(!host.SetFrameRate(fps)) SetApiError("GPU continuous refresh clock could not start");
	}
	int continuous_fps = 0;
	bool custom_content = false;
	GpuCtrl *owner=nullptr; Host host; GpuDisplayPresenter presenter; GpuBackendKind backend_kind=GpuBackendKind::Vulkan; String api_error,session_error,presentation_error; Size last_host_size=Size(-1,-1); bool validation_requested=false,host_ready=false,gpu_ready=false,init_attempted=false,destroying=false;
};

GpuCtrl::GpuCtrl()
{
#ifdef GUI_WIN
	BackPaint(EXCLUDEPAINT);
#endif
	impl.Create(*this);
	Add(impl->host.SizePos());
}
GpuCtrl::~GpuCtrl(){if(impl){impl->destroying=true;impl->StopGpuSession();}}
#ifdef GUI_COCOA
void GpuCtrl::SetCocoaOverlayRects(const Vector<Rect>& rects)
{
	if(impl) impl->host.SetOverlayRects(rects);
}
#endif
GpuCtrl& GpuCtrl::SetGpuContent(std::unique_ptr<GpuSurfaceContent> content)
{
	if(!impl) return *this;
	const bool custom = content != nullptr; String error;
	if(IsOpen() || !impl->presenter.SetContent(std::move(content), error)) {
		impl->SetApiError(error.IsEmpty() ? String("GPU content must be selected before opening") : error);
		return *this;
	}
	impl->custom_content = custom; return *this;
}
GpuCtrl& GpuCtrl::SetContinuousRefresh(int fps)
{
	if(!impl) return *this;
	if(fps < 0 || fps > 240) { impl->SetApiError("GPU refresh target must be 0..240"); return *this; }
	impl->continuous_fps = fps;
	if(impl->IsGpuReady()) impl->StartClock();
	return *this;
}
bool GpuCtrl::CaptureRgba(GpuSurfaceContent& content,Size size,Vector<byte>& pixels,String& error)
{
    return impl->presenter.CaptureRgba(content,size,pixels,error);
}
GpuPresentationStats GpuCtrl::GetGpuStats() const { return impl ? impl->presenter.GetStats() : GpuPresentationStats(); }
void GpuCtrl::SetInitialSurfaceColor(Rgba8 color)
{
#ifdef GUI_WIN
	impl->host.initial_color = Color(color.r, color.g, color.b);
#endif
}

void GpuCtrl::GpuPaint(GpuPainter&) {}
bool GpuCtrl::IsNativeHostReady()const{return impl&&impl->IsNativeHostReady();}
bool GpuCtrl::IsGpuReady()const{return impl&&impl->IsGpuReady();}
String GpuCtrl::GetGpuError()const{return impl?impl->GetGpuError():String();}
void GpuCtrl::RequestGpuRefresh(){if(impl)impl->RequestGpuRefresh();}
GpuCtrl& GpuCtrl::SetBackend(GpuBackendKind kind){if(impl)impl->SetBackend(kind);return *this;}
GpuCtrl& GpuCtrl::SetValidation(bool validation){if(impl)impl->SetValidation(validation);return *this;}
GpuCtrl& GpuCtrl::RetryGpuInit(){if(impl)impl->RetryGpuInit();return *this;}
void GpuCtrl::State(int reason){if(impl)impl->OnCtrlState(reason);}
void GpuCtrl::Layout(){Ctrl::Layout();if(impl)impl->SyncHostBounds();}

}
