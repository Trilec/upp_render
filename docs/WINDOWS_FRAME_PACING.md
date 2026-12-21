# Windows frame pacing

`GpuTopWindow::WhenGpuFrame(double steady_ms)` runs on the UI thread. The optional 240 Hz clock coalesces notifications, skips hidden and minimized windows and joins at shutdown. The callback can destroy the window. The host guards it with `Ptr`.

GpuUiGallery calls `Animation::State::Step(now)` using steady time. It tracks deadlines at the requested rate and skips missed updates. Avoid scheduling the same animation through the global timer. Mixing the two clocks can cause uneven progress.

Measure animation changes, recorded scenes and actual presentations separately. Presenting an unchanged frame twice raises the presentation count without advancing the animation. The benchmark requires distinct updates at 90% or more of the requested animation rate.
