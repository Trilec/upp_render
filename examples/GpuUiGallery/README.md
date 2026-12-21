# GpuUiGallery

Build with `GUI GPUUI CFONTS` as described in [Windows setup](../../docs/BUILD_WINDOWS.md). Use a current Ui checkout including `Ui/UiFileBrowser`, `Ui/UiPropertyInspector` and the compact colour picker layout fix.

Run `GpuUiGallery.exe --controls` for control interactions or `--text-controls` for text. Use `--require-gpu --compute` to change exposure and dithering without a CPU image round trip. The [compute guide](../../docs/VULKAN_COMPUTE.md) explains the buffer limits and timing counters.

Run `--qualify-ui --validation` in a visible desktop session. Check manual input and monitor scaling separately.
