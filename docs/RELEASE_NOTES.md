# Vulkan renderer update

Rebuild packages using `RenderRhi` together. Vulkan 1.3 remains the baseline. The renderer selects optional capabilities at runtime.

## What changed

- Physical materials can now trace direct shadows from opaque props to panel lights with `VK_KHR_ray_query`. Compatible devices reuse acceleration structures for unchanged meshes and update instance transforms when props move. The software path traverses a bounding volume hierarchy (BVH). Raster lighting remains available when detailed traversal is unavailable.
- Room probes approximate bounced light. Static lighting, cached shadow depth and partial texture updates reduce repeat work during edits. Scenes support up to 96 panel lights. From 16 lights, spatial masks let the shader skip irrelevant one-sided emitters.
- Optional temporal filtering reprojects earlier HDR samples as the camera moves. It rejects samples that fail the depth check and clears history on cuts and scene edits.
- New skin, eye and hair shading modes approximate tissue transmission and directional hair highlights. See [material inputs and limitations](VULKAN_RAY_QUERY.md#selecting-a-path).

## Upgrade checklist

1. Use a Vulkan 1.3 driver and rebuild all packages that include `RenderRhi`. Use a fresh output directory after switching dependency revisions. The supplied shaders are precompiled. No new ray tracing pipeline or shader compiler is required in your app.
2. Add `Ui3DView` to your package's `uses` list. The `Ui3DViewUi` toolbar and navigation wrapper is optional. Existing scenes can keep their current shading.
3. Run `Ui3DViewDemo --lighting --smoke --validation` with the SDK validation layers installed. For interactive viewing, omit `--smoke --validation`. Compare the active path and sample counts below.

## First ray shadow

The following helper creates an opaque box and a floor in metres. The box casts local ray shadows. The floor receives them and stays out of the prop acceleration structure. Pass an existing view, then frame the scene with your camera. Keep lighting enabled in solid view with the default mesh review mode.

```cpp
#include <Ui3DView/Ui3DView.h>
using namespace Upp;

bool LoadShadowExample(Ui3DView& view, String& error)
{
    Scene3DSceneDesc scene;
    scene.room_bounds.Add(Scene3DVec3(-5, 0, -5));
    scene.room_bounds.Add(Scene3DVec3(5, 6, 5));

    Scene3DObjectDesc floor;
    floor.id = "floor";
    floor.mesh = Scene3DMesh::MakeBox({10, .04, 10}, error);
    if(!floor.mesh) return false;
    floor.local = Scene3DMatrix::Translation({0, -.02, 0});
    floor.material.pbr = floor.material.environment_surface = true;
    scene.objects.push_back(floor);

    Scene3DObjectDesc box;
    box.id = "box";
    box.mesh = Scene3DMesh::MakeBox({1, 1, 1}, error);
    if(!box.mesh) return false;
    box.local = Scene3DMatrix::Translation({0, .5, 0});
    box.material.pbr = box.material.environment_surface = true;
    box.material.casts_shadow = box.material.contact_caster = true;
    scene.objects.push_back(box);

    Scene3DPanelLight light;
    light.position = {-2, 5, 2};
    light.power = 85;
    light.spill = 0;
    light.source_radius = .55f;
    scene.panel_lights.push_back(light);

    auto snapshot = Scene3DSnapshot::Create(scene, error);
    if(!snapshot || !view.SetScene(snapshot, error)) return false;
    auto options = view.GetOptions();
    options.ray_mode = Ui3DRayMode::Auto;
    options.lighting_quality = Ui3DLightingQuality::Final;
    return view.SetOptions(options, error);
}
```

`Auto` is the default. Leave `physical_cast_shadows` and `physical_equipment_direct` enabled. Use `Final` for a controlled comparison, then restore `Interactive` for editing. After a rendered frame inspect `view.GetViewStats()`. Read `hardware_rays`, `ray_status` and `physical_shadow_samples` together. A device can support hardware queries while the interactive budget skips detailed rays. To test fallback, select `Ui3DRayMode::Software` or start a new process with `UPP_RENDER_VULKAN_RAY_QUERY=off`.

## Physical lighting

Run `Ui3DViewDemo --lighting` to compare four views of a two-light scene. The [demo](../examples/Ui3DViewDemo/Ui3DViewDemo.cpp) shows room bounds, panel lights and materials. To opt into cached indirect light and temporal filtering, configure an existing view as shown below.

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

## Platform checks

Windows passed the hardware and forced software material tests. On an Apple M1, the [macOS validation script](../tools/test-macos.sh) and lighting smoke test passed using KosmicKrisp with software ray traversal. [KosmicKrisp](https://docs.mesa3d.org/drivers/kosmickrisp.html) implements Vulkan over Metal 4. The Mac run covered the source immediately before the Windows startup fix.

The Mac lighting view briefly showed its dark background before the first scene appeared. During scripted resize tests the scene stayed visible, but parts of the axis widget, buttons and labels remained clipped after restoring the window size. Physical drag testing is still pending.
