# Vulkan renderer update

Rebuild packages using `RenderRhi` together. Vulkan 1.3 remains the baseline. The renderer selects optional capabilities at runtime.

## Physical lighting

Run `Ui3DViewDemo --lighting` to compare four views of a two-light scene. The [demo](../examples/Ui3DViewDemo/Ui3DViewDemo.cpp) shows room bounds, panel lights and materials. Add `Ui3DView` to your U++ package's `uses` list and configure an existing view.

```cpp
#include <Ui3DView/Ui3DView.h>
using namespace Upp;

bool ConfigureLighting(Ui3DView& view, String& error)
{
    auto options = view.GetOptions();
    options.ray_mode = Ui3DRayMode::Auto;
    options.room_bounce = Ui3DRoomBounceMode::ProbeGrid;
    options.static_room_lighting = true;
    options.background_room_probe = true;
    options.temporal_lighting = true;
    return view.SetOptions(options, error);
}
```

Call `view.PollRoomProbe()` from a GUI timer while `view.GetViewStats().room_probe_pending` is true. Inspect `room_probe_failed` after completion. Keep unchanged scene and texture identities stable across edits.

| Decision | Benefit and cost |
| --- | --- |
| Leave rays on Auto | Compatible devices can trace opaque equipment shadows in the material shader. Inspect `hardware_rays` and `ray_status`. Request `Ui3DRayMode::Software` to compare. Interactive budgets can reduce shadow detail. |
| Keep room lighting static during layout | Moving equipment updates direct shadows and local visibility without rebaking stationary indirect light. Its changing indirect contribution is approximated. Light colour or power edits reuse unchanged depth. Moving a light or changing room geometry costs more. |
| Enable temporal lighting | Up to eight linear HDR samples steady soft shadows. Camera reprojection uses sampled depth where available. Edits and cuts reset history. Allow about 40 MiB per 1080p view with reprojection. |
| Set `adaptive_probe_density=true` for large rooms | Scale from 24 to 84 diffuse captures by extent. Check the indirect debug view before accepting the extra bake time. |

For a repeatable comparison, inspect indirect lighting with the full solve.

```cpp
bool InspectBounce(Ui3DView& view, String& error)
{
    auto options = view.GetOptions();
    options.static_room_lighting = false;
    options.background_room_probe = false;
    options.lighting_quality = Ui3DLightingQuality::Final;
    options.lighting_debug = Ui3DLightingDebug::Indirect;
    return view.SetOptions(options, error);
}
```

Save the original options and restore them after inspection. `CaptureFinalFrame` handles bounded temporal sampling. There are no per-object motion vectors. For caster flags, skin and hair approximations, light culling and debug modes see [physical materials](VULKAN_RAY_QUERY.md).

## Compute and reusable GPU resources

Run `GpuUiGallery --require-gpu --compute`. Change exposure or toggle dithering. The [compute example](../examples/GpuUiGallery/GpuComputeScene.cpp) dispatches into a storage buffer, copies into a sampled image and draws without reading pixels back to the CPU. Reuse the pipeline and resize resources only when dimensions change. See [dispatch limits and benchmarking](VULKAN_COMPUTE.md).

Compatible presenters share immutable image allocations. Avoid recreating the device on resize. Measure cold startup separately from warmed rendering. GPU submission timing and memory counter definitions are in [the diagnostics guide](VULKAN_RAY_QUERY.md#qualification).

## Source layout

The standard build has [four programs](../examples/README.md) and [five tests](../tests/README.md). The lighting sample uses the main viewer. The gallery uses public Ui controls. No application theme package or external scene files are required.
