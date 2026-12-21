# Windows build and validation

Use 64-bit U++ with UMK and Clang (tested with U++ 18468), a Vulkan 1.3 driver and Vulkan SDK with validation layers. Place `upp_render`, `upp_Ui` and `upp_animation` in sibling directories. The latter two supply `Ui/Ui.upp`, `Ui/UiPropertyInspector` and `Animation/Animation.upp`. The reference revisions are `31ddbaa` for Ui and `4a01b6f` for Animation. The Ui revision includes the compact colour picker layout fix.

1. In the renderer root copy `CLANGx64_Vulkan.bm.example` to `CLANGx64_Vulkan.bm`. Replace `<upp-root>` and `<vulkan-sdk>` with absolute paths using forward slashes. Check that the compiler, SDK include and library directories exist.
2. Open PowerShell on a visible desktop. Adjust the U++ path and run the commands below. Add `-BuildOnly` to skip tests. Use `-Ui`, `-Animation` or `-Method` to override paths.
3. Open the comparison scene and inspect both renderers. Drag, resize and switch views in the viewer. Check for white frames, flicker and stale shadows.

```powershell
$upp = "$HOME/upp"
./tools/test-windows.ps1 -Umk "$upp/umk.exe" -UppSrc "$upp/uppsrc"
./build/windows/RendererShowcase.exe
./build/windows/Ui3DViewDemo.exe --lighting
```

The build cache is separate for each resolved set of nests and compiler method. Choose a fresh `-OutputDir` when switching dependency revisions in place.

The script builds [four examples](../examples/README.md), [five tests](../tests/README.md) and [three tools](../tools/README.md). It uses only the `render`, `examples`, `tests`, `tools`, Ui, Animation and uppsrc nests. For TheIDE, use the same nest order and select each package's main configuration.

Material reports go to `build/windows/material-default` and `material-software`. Clear any inherited `UPP_RENDER_VULKAN_RAY_QUERY` override before comparing. On a device without inline queries both runs can select software. The [manual checks](WINDOWS_VULKAN_MANUAL_ACCEPTANCE.md) cover input and scaling.

For a source distribution, start from a reviewed commit and run `git archive --format=zip --prefix=upp_render/ --output=upp_render-source.zip HEAD`. Extract into a new folder and repeat the build. The archive excludes maintainer regressions, local configuration, history and ignored build outputs.
