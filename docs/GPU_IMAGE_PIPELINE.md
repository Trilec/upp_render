# GPU source images

The caller owns decoding, source caches, playback, colour intent and CPU sampling.

## Current precision resource contract

GpuFormat includes RGBA8/BGRA8, their explicit sRGB variants, RGBA16 (UNORM),
RGBA16F, RGBA32F, R16F and R32F. New enum values are appended to preserve existing
identities. GpuFormatBytesPerPixel reports native storage width. RGBA16 uses
four unsigned 16-bit channels; F formats use IEEE binary16/binary32 storage.
Channel order is explicit in the format; there is no arbitrary channel mapping.
The caller packs selected layers/channels and data-window offsets before upload.

GpuDevice::GetTextureCapabilities(format, usage, out) queries the actual device
for optimal 2D, one-mip, single-sample images. It reports sampling, linear
filtering, colour attachment/blending, transfer support and dimensions/resource
size for the exact requested usage plus the existing transfer-destination
requirement. Unsupported queries clear output and return Unsupported.
Absent providers do not claim physical support. Unknown usage bits are rejected.
Vulkan queries are cached; unsupported sizes fail before allocation.
The limits are device support limits, not a promise of available VRAM.

CreateTexture/WriteTexture accept native row pitch, dimensions and update origin.
Rows may have padding; the final row need not include trailing padding. Spans,
origins and integer overflow are checked before source access. Upload copies bits:
no alpha premultiplication, tone clipping, sRGB conversion or float reduction.
The sRGB formats explicitly request hardware sRGB sampling semantics; raw HDR
sources use linear formats. Origin is an update offset, not a vertical-flip flag.

AcquireImmutableTexture accepts tight native source pixels, including precision
formats. Content identity is immutable for its lifetime in the shared domain.
Same identity/description shares an allocation, returns independent handles and
reports whether a new upload occurred. Each handle pins its allocation until
DestroyTexture. Separate clip generations/revisions must receive distinct content
identities. This mechanism is for reused sources, not an asynchronous video ring.

ReadTexturePixels now preserves native bytes for owned colour TransferSrc
textures, with a 64 MiB output limit and restored image layout. It remains a
synchronous Vulkan-only diagnostic.

For a precision check, upload an RGBA32F image with negative values, HDR values
and fractional alpha. Read the bytes back and compare before applying colour
transforms. This checks transfer precision independently of display conversion.

## Direct Vulkan compute baseline — 2026-10-13

Storage-buffer compute, literal workgroup/device limits, push constants, access
barriers, bounded descriptor snapshots/reuse and GPU buffer-to-texture copies are
implemented. Device-local output forbids CPU mapping. Release and Debug tests
compare exhaustive UINT16 samples with independent references, chained dispatch,
dither off/on, guard regions and padded image copies; zero validation diagnostics.

GpuCtrl now accepts owned custom GPU content. The Gallery's Vulkan compute modal
contains ordinary Ui controls plus a GPU-only procedural scene/ramp. The example exercises resize,
pause and reopen. Colour management remains with the caller. See [Vulkan compute](VULKAN_COMPUTE.md).

Device query semantics follow the Vulkan specification:
[format properties](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetPhysicalDeviceFormatProperties.html)
and [image format/usage limits](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetPhysicalDeviceImageFormatProperties.html).
The source transfer uses
[buffer-to-image copies](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdCopyBufferToImage.html).
