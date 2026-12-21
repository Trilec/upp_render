# Developer tools

- `VulkanProbe --create-device --validation` reports device capabilities and creation errors.
- `VulkanSurfaceProbe --cycles 3 --validation` checks native Windows surface creation. Use `--hold` for inspection.
- `RenderShaderBake` uses the Windows SDK shaderc library to generate headers. See [shader compilation](../docs/VULKAN_COMPUTE.md). `bake_physical.py` regenerates physical shader variants. Normal builds use the checked-in headers.
- `audit_ui_drawing.py --ui <Ui-root> --output <report>` inventories drawing calls using the Ui repository's control inventory. It is optional.
- [Windows build](../docs/BUILD_WINDOWS.md) and [macOS validation](../docs/UI3DVIEW.md#first-macos-run) cover setup and expected outputs.
