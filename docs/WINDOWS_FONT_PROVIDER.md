# Windows font provider for Vulkan UI

RenderFontWin32 implements U++'s existing CFONTS platform-font hook using
Windows DirectWrite. It replaces font enumeration, metrics, OpenType table/file
access and glyph outline extraction without modifying the U++ Draw checkout.
The renderer and Ui control tree retain their existing Font API and fallback
authority. Windows supplies dwrite.dll; application users do not install a
font SDK or a Rust toolchain.

## Assembly

Add RenderFontWin32 to an application's uses list and enable CFONTS for the
whole assembly. GpuUiGallery uses conditional dependencies and defaults
to GUI GPUUI CFONTS. Explicit builds
without CFONTS retain U++'s original platform provider.

Do not link two CFONTS providers into one assembly. The package is Windows only.
CoreText and browser font hosting need their own platform implementations later.

Example current build flags: `+GUI,GPUUI,CFONTS`.
## Contract and bounds

- U++ generic/symbol face indices remain stable. Missing family names resolve
  through DirectWrite's Arial fallback; scalar fallback/composition remains
  U++'s existing font logic.
- DirectWrite supplies grid-compatible integer metrics and unhinted outlines.
  The API name GetGdiCompatibleMetrics describes the metric convention; these
  operations do not create an HDC or call GDI text/outline functions.
- At most 64 opened font faces are retained, with least-recently-used eviction.
  The operating-system font-family inventory and DirectWrite's shared services
  are separate from that opened-face cache.
- Font table/file reads validate offsets and return at most 64 MiB per call.
  Collection font indices are preserved in CommonFontInfo.
- A bounded 64-entry native HFONT compatibility cache exists because ordinary
  CtrlCore SystemDraw still links that entry point. Every invocation increments
  legacy_gdi_font_requests. Current strict Gallery/test qualification requires
  zero such requests; CFONTS alone does not prohibit native drawing in other apps.
- Font/cache diagnostics and explicit cleanup are exposed without COM types.
  Font names resolve before taking the provider lock, preserving the U++ font
  lock order. Concurrent metric/outline/diagnostic access is tested.

## Current Ui text path — 2026-10-22

With GPUUI enabled, UiGetTextSize/UiDrawText and UiTextLayout share native
DirectWrite layout and system ICU boundaries. Shaped glyph IDs, actual fallback
faces, positions, decorations and native line geometry drive measurement,
wrapping, hit-testing, selection, caret movement and Vulkan drawing. Arabic,
Indic, mixed-direction, combining and supplementary text are covered by the
focused tests; editing uses scalar mappings and grapheme boundaries rather than
splitting UTF-16 surrogate pairs.

UiLabel and UiDoc use styled native paragraphs and retained line snapshots.
BaseEdit retains unchanged line layouts. The renderer-owned Windows IME bridge
routes composition/result strings and candidate positioning without editing
Core; Ui draws its composition overlay through the existing Vulkan device.
Native host-message tests pass; live OS conversion/candidate and physical
monitor/input review remain separate acceptance checks.

COLRv0 palette layers and embedded PNG/JPEG/TIFF/premultiplied BGRA font assets
are supported, including private font_file collections without system install.
SVG glyphs and COLRv1 paint trees are not implemented. Family fallback and
available glyphs still depend on installed/application fonts.

Layout cache:256 entries/4 MiB declared payload. Decoded font assets:128
entries/4 MiB, at most1024 pixels per axis. Shaped snapshots:4 MiB,1024 runs,
65536 glyphs. Repeated references to one immutable bitmap count its pixels once;
distinct image buffers still count fully. These limits do not bound native
DirectWrite/COM, driver allocations or total process memory.

## Legacy scalar DrawText path


The current neutral DrawText contract preserves U++ control text: per-scalar
integer Font advances, U++ fallback and decorations. Software replay supplies
those explicit advances to Painter; otherwise Painter implicitly measures a
larger font and uses different fractional spacing.

DirectWrite supplies outlines and metrics; compute-capable Vulkan devices now
generate grayscale glyph coverage directly on the GPU. CPU work prepares bounded
edges, without ImagePainter or an intermediate pixel image. Fixed 32-sample
vertical coverage integrates horizontal spans; the rare crossing-overflow case
uses a bounded 32 x 32 grid. Glyph masks remain cached in bounded atlas pages.
Cold glyphs share storage-buffer ranges and at most 128 dispatches per batch;
warm frames perform no glyph coverage submissions. Devices without optional
compute retain an explicitly counted CPU reference.

Fallback/composed characters resolve through U++'s existing GlyphInfo/Compose
authority. Base and diacritic components composite independently and share their
ordinary glyph entries. A cold-whitespace bug was fixed: empty outlines now
return the same advance on their first and cached frames.

The legacy scalar DrawText operation retains this narrower contract. Full Ui
shaping uses the shared layout path described above. Accessibility and physical
monitor-DPI acceptance are separate from glyph rendering tests.
