# Four runnable examples

| Package | Purpose | Try |
| --- | --- | --- |
| [GpuSurfaceDemo](GpuSurfaceDemo/README.md) | Two embedded surfaces, independent animation and antialiasing | `--self-test` |
| [GpuUiGallery](GpuUiGallery/README.md) | Interactive controls, text and a compute-generated image | `--compute` or `--controls` |
| RendererShowcase | Compare software and GPU drawing of the same scene | Open normally and inspect the two outputs |
| Ui3DViewDemo | Four linked views with orbit, picking and materials | Open normally or use `--lighting` for the physical scene |

`RendererShowcaseScene` supplies shared drawing commands. It has no entry point. Lighting is a mode of the viewer. See [build instructions](../docs/BUILD_WINDOWS.md) and [minimal integration snippets](../docs/snippets/README.md).
