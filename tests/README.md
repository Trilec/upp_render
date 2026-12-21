# Five renderer tests

Build using [the Windows instructions](../docs/BUILD_WINDOWS.md). Each target runs independently. The first four also run in [the macOS smoke script](../tools/test-macos.sh).

| Package | Coverage |
| --- | --- |
| RenderRhiTest | Device-independent resource and command contracts |
| RenderSceneTest | Scene data, geometry and validation |
| Ui3DViewCameraTest | View transforms, navigation and picking |
| GpuCtrlPresentationTest | Native surface, swapchain resize and retirement |
| Ui3DMaterialTest | Windows Vulkan material output, lighting, ray fallback and temporal history |

Run the material test in separate processes with default settings and `UPP_RENDER_VULKAN_RAY_QUERY=off`. Keep separate output directories. Check the actual selected path before claiming hardware coverage. A successful presentation test still requires a visual check for blank frames and flicker.
