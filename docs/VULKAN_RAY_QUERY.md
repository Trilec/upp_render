# Inline ray queries for physical materials

The public renderer still requires Vulkan 1.3. Inline traversal is optional. It uses
the existing graphics submission and fragment shader. It needs no ray tracing
pipeline, shader binding table or separate compute submission.

## Selecting a path

Set `Ui3DViewOptions::ray_mode` to `Ui3DRayMode::Auto` (default), `Software` or
`Hardware`. Hardware requests fall back safely. Check `hardware_rays` and
`ray_status` in the view statistics when qualifying a particular path. To
simulate an unsupported device, set `UPP_RENDER_VULKAN_RAY_QUERY=off` before the
first Vulkan session opens. Sessions can share an already created logical device.

The physical shader supports a wavelength-dependent wrapped diffuse and thin
transmission approximation for skin, an eye material, anisotropic opaque hair
and blended strand ribbons. Ribbons expect tangents in the normal field,
width in vertex alpha, melanin and transmittance in vertex RGB, and packed
fibre coordinates. Ordinary alpha-blended cards do not encode these attributes.
These tests cover material response, not a full animated groom or a measured
subsurface scattering profile.

Use physical lighting, authored room bounds and visible, fully opaque mesh
objects with `casts_shadow`, `environment_surface` and `contact_caster` set.
Enable `physical_cast_shadows` and `physical_equipment_direct`. Final quality
uses detailed rays. The interactive budget can select a tier without detailed
rays even if a TLAS is bound. The current equipment path treats triangles as
two-sided. Masked and blended coverage is excluded. Static room surfaces keep
their existing shadow maps and probe lighting. Avoid tagging receiver-only
floors or rugs as equipment.

The conventional contact-island counter excludes environment surfaces. It does
not count instances in the equipment acceleration structure. Compare an
otherwise identical frame with `physical_equipment_direct` disabled to isolate
the combined contribution of equipment rays to lighting and local reflection.

## Resource lifetime

The device checks buffer device address, acceleration structures, ray queries,
deferred host operations and the graphics queue's compute capability. The
optional shader uses binding 9 after eight material textures and the independent
storage descriptor at binding 8. Rebuild both SPIR-V headers with
`python tools/bake_physical.py` using the Vulkan SDK on PATH.

Each frame table owns a traversal cache. Keep immutable mesh objects alive
across snapshots to reuse their BLAS. The backend uploads float3 positions
and 32-bit indices only for new geometry. Object transforms use row-major
3 by 4 matrices relative to the room origin. A changed instance count
rebuilds the TLAS. A transform-only change updates it. Matching scene keys
skip uploads and builds. All current submissions complete synchronously.
Finish command lists before changing the scene or destroying the table.

The software path packs the BVH after the frame records in a single storage
descriptor starting at byte zero. Its root index counts vec4 records. The
frame and tree budgets are 16 MiB and 48 MiB. A tree that does not fit falls
back to raster lighting with a diagnostic. Hardware build limits include
1,024 unique mesh allocations per table, 65,536 instances, 256 MiB per buffer
and a 512 MiB structure budget. Allocation failures can still occur below
these limits.

## Incremental room lighting

For an editable room with movable equipment, enable the two independent options
below. Both default to false so existing captures keep the original lighting policy.

```cpp
auto options = view.GetOptions();
options.ray_mode = Ui3DRayMode::Auto;
options.room_bounce = Ui3DRoomBounceMode::ProbeGrid;
options.static_room_lighting = true;
options.temporal_lighting = true;
String error;
if(!view.SetOptions(options, error))
    PromptOK(error);
```

The static room solve excludes objects tagged as contact casters. Their direct
shadow depth, local occlusion and ray geometry remain live. The cost of this
policy is that movable equipment no longer contributes to the room's baked
indirect bounce. Leave this option off for a reference render that includes
those contributions. Pass the same policy as the final argument to
`Ui3DCanBakeStaticShadows` and `Ui3DWriteStaticShadowBake` when baking externally.

The renderer retains one stable depth layer and a separate contact and occupancy layer during a drag. Changes to the
stable caster set invalidate it. The contact chart recalculates visibility in
changed intervals plus the sampling radius, including the object's previous
location. View-owned shadow and clearance images upload changed 32 by 32 tiles
in one batch, with a full upload above 256 regions. Material maps remain
immutable. Keep mesh and texture identities stable across snapshots.

The 4 by 2 by 3 diffuse grid has 24 samples. The central reflection capture
is separate. Light power or colour changes invalidate radiance but keep
unchanged depth. A change to emitter positions or room geometry still
invalidates the static solve. For asynchronous baking set
`background_room_probe` and poll `PollRoomProbe()` while work is pending.

## Temporal lighting

The temporal pass averages eight deterministic angular samples in linear
RGBA16F before exposure, glow and tone mapping. Two history images use
16 bytes per pixel. Reprojection adds a previous D32F depth image for 4 more
bytes per pixel, about 40 MiB total at 1920 by 1080 per active viewport.
The main pass stores its existing depth when a new camera pose needs it.
The Vulkan backend transitions stored sampled depth for nearest texture reads.
Devices without sampled D32F can still accumulate a stationary view.

The renderer maps the current pixel into the previous camera using reverse-Z
and eye-relative coordinates. It rejects invalid or occluded samples and
clamps previous radiance to nearby surface colours. Large turns, translations
of 0.5 metres or more, projection type changes, scene edits, lighting changes,
resize and final capture reset history. Pending probe jobs skip accumulation.
Moving objects and deformed meshes do not have per-object velocity buffers.
The reprojected frame counter measures attempted passes, not accepted pixels.

Interactive controls schedule follow-up samples. Offscreen callers should
repeat Render with the same scene and target until temporal_samples reaches
eight or stays zero. CaptureFinalFrame performs the bounded loop internally.
For a controlled comparison use Final quality.

## Density, light culling and characters

With ProbeGrid, set `adaptive_probe_density=true` to scale the two-height
grid by horizontal room extent from 24 to 84 captures. The default remains
24. This policy does not detect local lighting gradients or doorways.
It increases the initial bake and the cost of edits that invalidate lighting.

For 16 or more panel lights, the renderer tests one-sided emitters against
8 by 4 by 8 world-space cells. Each cell holds a mask for up to 96 fixtures.
Two-sided emitters with spill remain active. Outside the bounded volume
and during floor estimation, the shader evaluates the full list.

Opaque skin uses normalized vertex alpha for a 0 to 16 mm tissue path.
A value of one preserves the legacy transmission. The ribbon hair shader
uses the existing packed directional transmittance and melanin to estimate
two additional diffuse scattering terms. Both remain approximations.

## Qualification

Launch `build/windows/Ui3DViewDemo.exe --lighting` for a two-light scene. Add
`--smoke --validation` to exercise the four-pane convergence check. A visible
desktop is required. The default demo keeps the existing three-object fixture.

Run the Windows `Ui3DMaterialTest` package with validation enabled, then repeat
with the device override above. The native test exercises shared geometry,
static reuse, transform refit, removal, nearest hit distance and shadow visibility.
Run `Ui3DViewDemo --smoke --validation` on an interactive desktop. Rebuild all
packages that include RenderRhi when changing the device interface.

`Ui3DLightingDebug` selects Shadow, Depth, Normal, HitDistance, Direct, Indirect
or Reflection through `lighting_debug`. Depth uses device depth. Normal shows
the oriented interpolated world normal. HitDistance shows the closest equipment
hit as a fraction of the segment to the first panel light, white on miss.
The usual output transform still applies. These views affect the physical
material pass only.

Enable `SetGpuSubmissionTiming(true)` on the Vulkan device for ordered graphics
pass timestamps (first eight passes) and submission duration. Draw and dispatch
counts are cumulative recording totals. Sample differences around the frame.
`ray_build_ms` measures CPU elapsed time including the build fence.
`ray_resident_bytes` counts retained AS storage allocations, excluding scratch,
driver overhead, images and other renderer resources.
