#pragma once

#include <RenderCanvas/RenderCanvas.h>
#include <RenderRhi/RenderRhi.h>
#include "RenderGpu2DPath.h"
#include "GpuVectorRasterizer.h"

namespace Upp {

struct UiRenderer2DTarget : Moveable<UiRenderer2DTarget> {
	GpuTextureId color_target;
	Size size = Size(0, 0);
	Point origin = Point(0, 0); // Global pixel origin represented by this target.
	GpuFormat color_format = GpuFormat::Unknown;
	GpuLoadOp load_op = GpuLoadOp::Clear;
	GpuStoreOp store_op = GpuStoreOp::Store;
	GpuClearColor clear_color;
};

// Retained pixel payload limits, independent of backend allocation alignment.
// Entries used by a frame are pinned until replay completes; oversized frames
// fail explicitly rather than evicting a texture referenced by that frame.
struct UiRenderer2DCacheLimits {
	int64 image_bytes = 64 * 1024 * 1024;
	int image_entries = 4096;
	int64 path_geometry_bytes = 8 * 1024 * 1024;
	int path_geometry_entries = 256;
	int64 path_coverage_bytes = 1024 * 1024; // Optional GPU-rendered coverage atlas.
	int64 geometry_bytes = 32 * 1024 * 1024; // Combined active vertex payload.
	int64 vector_bytes = 32 * 1024 * 1024;
	// Small raster textures still carry native allocation/view overhead.
	// Bound their count as well as pixel payload during animated artwork.
	int vector_entries = 256;
	int64 glyph_bytes = 16 * 1024 * 1024;
	int glyph_entries = 8192;
};

struct UiRenderer2DStats : Moveable<UiRenderer2DStats> {
	int display_op_count = 0;
	int gpu_clip_layer_count = 0;
	int64 gpu_clip_layer_bytes = 0;
	int primitive_count = 0;
	int emitted_primitive_count = 0;
	int clipped_primitive_count = 0;
	int image_count = 0;
	int text_run_count = 0;
	int glyph_count = 0;
	int glyph_cache_miss_count = 0;
	int glyph_atlas_page_count = 0;
	int glyph_atlas_upload_count = 0; // Atlas updates from CPU upload or GPU transfer.
	int gpu_glyph_raster_count = 0;
	int cpu_glyph_raster_count = 0;
	int vector_op_count = 0;
	int vector_path_count = 0;
	int gradient_count = 0;
	int svg_count = 0;
	int vector_cache_miss_count = 0;
	int vector_cache_entry_count = 0;
	int vector_raster_count = 0;
	int gpu_vector_submit_count = 0; // Completed general-path/glyph compute batches this frame.
	int gpu_vector_raster_count = 0;
	int gpu_vector_draw_count = 0;
	int64 gpu_vector_scratch_bytes = 0;
	int gpu_path_count = 0; // Direct coverage geometry; no image raster/upload.
	int gpu_path_vertex_count = 0;
	int gpu_path_coverage_draw_count = 0;
	int gpu_path_coverage_render_count = 0;
	int64 gpu_path_coverage_bytes = 0;
	int gpu_path_cache_miss_count = 0;
	int gpu_path_cache_entry_count = 0;
	int64 gpu_path_cache_bytes = 0;
	int texture_upload_count = 0;
	int triangle_count = 0;
	int vertex_count = 0;
	int textured_vertex_count = 0;
	int translucent_vertex_count = 0;
	int draw_count = 0;
	int batch_count = 0;
	int64 uploaded_bytes = 0;
	int64 image_upload_bytes = 0;
	int64 glyph_cache_bytes = 0;
	int glyph_cache_entry_count = 0;
	int glyph_cache_reset_count = 0;
	int64 image_cache_bytes = 0;
	int64 vector_cache_bytes = 0;
	int image_cache_entry_count = 0;
	int image_cache_hit_count = 0;
	int image_cache_eviction_count = 0;
	int vector_cache_eviction_count = 0;
	int64 vertex_buffer_capacity = 0;
	int64 textured_vertex_buffer_capacity = 0;
	bool vertex_buffer_grew = false;
	bool textured_vertex_buffer_grew = false;
};

// Backend-neutral 2D renderer. The GpuDevice must outlive this object.
// Solid convex paths use bounded cached coverage geometry and GPU rasterization.
// Compute-capable devices generate general path and glyph coverage on the GPU.
// SVG and compute-unsupported devices retain an explicitly counted CPU fallback.
// U++ owns scalar metrics/fallback; CFONTS + RenderFontWin32 removes GDI fonts.
class UiRenderer2D {
public:
	explicit UiRenderer2D(GpuDevice& device);
	~UiRenderer2D();

	UiRenderer2D(const UiRenderer2D&) = delete;
	UiRenderer2D& operator=(const UiRenderer2D&) = delete;

	bool Render(const UiDisplayList& list, const UiRenderer2DTarget& target);
	bool RenderFrame(const UiDisplayList& list, const GpuFrameInfo& frame,
	                 const GpuClearColor& clear_color = GpuClearColor());
	// Display an already GPU-resident premultiplied image. Caller retains its lifetime;
	// no CPU Image, texture upload or readback occurs. Texture colour encoding is explicit.
	bool RenderTexture(GpuTextureId image, const UiRenderer2DTarget& target,
	                   GpuBlendMode blend = GpuBlendMode::PremultipliedSourceOver);
	bool RenderTextureFrame(GpuTextureId image, const GpuFrameInfo& frame);
	void Close();
	// Configure between frames. Zero rejects new cached content.
	void SetCacheLimits(const UiRenderer2DCacheLimits& limits);
	const UiRenderer2DCacheLimits& GetCacheLimits() const { return cache_limits; }

	bool IsReady() const { return ready; }
	const String& GetError() const { return error; }
	const UiRenderer2DStats& GetStats() const { return stats; }

private:
	struct Vertex : Moveable<Vertex> {
		float x = 0;
		float y = 0;
		float r = 0;
		float g = 0;
		float b = 0;
		float a = 1;
	};

	struct TexturedVertex : Moveable<TexturedVertex> {
		float x = 0;
		float y = 0;
		float u = 0;
		float v = 0;
		float r = 1;
		float g = 1;
		float b = 1;
		float a = 1;
	};

	struct PipelineEntry : Moveable<PipelineEntry> {
		GpuFormat format = GpuFormat::Unknown;
		bool textured = false;
		bool alpha_mask = false;
		GpuBlendMode blend_mode = GpuBlendMode::SourceOver;
		GpuPipelineId pipeline;
	};

	struct ImageCacheEntry : Moveable<ImageCacheEntry> {
		int64 serial = 0;
		GpuFormat format = GpuFormat::Unknown;
		Size size = Size(0, 0);
		GpuTextureId texture;
		uint64 last_frame = 0;
	};

	enum class BatchKind {
		Solid,
		Invert,
		Image,
		ImageMask,
	};

	struct Batch : Moveable<Batch> {
		BatchKind kind = BatchKind::Solid;
		int first_vertex = 0;
		int vertex_count = 0;
		GpuTextureId texture;
	};

	struct ReplayState : Moveable<ReplayState> {
		Transform2D transform;
		bool has_clip = false;
		Rectf clip = Rectf(0, 0, 0, 0);
	};

	struct GlyphPart : Moveable<GlyphPart> {
		GpuTextureId texture;
		Rectf uv;
		Pointf offset;
		Size size;
	};

	struct GlyphDraw : Moveable<GlyphDraw> {
		Vector<GlyphPart> parts; // Independently composited fallback/diacritic components.
		GpuTextureId texture;
		Rectf uv = Rectf(0, 0, 0, 0);
		Pointf offset = Pointf(0, 0);
		Size size = Size(0, 0);
		double advance = 0;
		bool drawable = false;
	};

	struct TextImpl {
		static constexpr int ATLAS_SIZE = 1024;
		static constexpr int ATLAS_PADDING = 1;

		struct AtlasPage : Moveable<AtlasPage> {
			GpuTextureId texture;
			int cursor_x = ATLAS_PADDING;
			int cursor_y = ATLAS_PADDING;
			int row_height = 0;
		};

		struct GlyphEntry : Moveable<GlyphEntry> {
			int page = -1;
			Rect pixel_rect;
			Pointf offset = Pointf(0, 0);
			Size size = Size(0, 0);
			double advance = 0;
			bool drawable = false;
		};

		struct PendingUpload : Moveable<PendingUpload> {
			GpuTextureId texture;
			GpuTextureWriteDesc region;
			Vector<RGBA> pixels;
		};
		Vector<PendingUpload> pending;
		int64 pending_bytes = 0;
		Vector<AtlasPage> pages;
		VectorMap<String, GlyphEntry> glyphs;
	};

	struct TextCleanup {
		UiRenderer2D *owner = nullptr;
		~TextCleanup();
	};

	struct PathCacheEntry : Moveable<PathCacheEntry> {
		UiDisplayOp key;
		Transform2D transform;
		GpuPathMesh mesh;
		Rect coverage_slot = Rect(0, 0, 0, 0);
		Rect coverage_bounds = Rect(0, 0, 0, 0);
		int64 bytes = 0;
		uint64 last_frame = 0;
	};
	Vector<PathCacheEntry> path_cache;
	PathCacheEntry *current_path_entry = nullptr;
	GpuTextureId path_coverage_texture;
	int path_coverage_side = 0, path_coverage_x = 1, path_coverage_y = 1, path_coverage_row = 0;
	bool path_coverage_unsupported = false;
	One<UiRenderer2D> path_coverage_renderer;
	bool EnsurePathCoverage(PathCacheEntry& entry);
	void ClosePathCoverage();
	GpuPathMesh scratch_path;
	int64 path_cache_bytes = 0;
	int frame_path_misses = 0;
	const GpuPathMesh *PreparePath(const UiDisplayOp& op, const Transform2D& transform);
	bool GeometryFits(int64 additional_bytes);

	struct VectorRaster : Moveable<VectorRaster> {
		Image image;
		GpuTextureId gpu_texture;
		Rgba8 tint = Rgba8(255, 255, 255, 255);
		bool alpha_mask = false;
		Rectf local_rect = Rectf(0, 0, 0, 0);
		bool drawable = false;
	};

	struct VectorImpl {
		struct CacheEntry : Moveable<CacheEntry> {
			UiDisplayOp op;
			Image image;
			GpuTextureId gpu_texture;
			Transform2D transform;
			GpuFormat format = GpuFormat::Unknown;
			int64 gpu_bytes = 0;
			Rectf local_rect = Rectf(0, 0, 0, 0);
			int raster_scale = 1;
			bool font_coverage = false;
			uint64 last_frame = 0;
		};

		Vector<CacheEntry> cache;
	};

	struct VectorCleanup {
		UiRenderer2D *owner = nullptr;
		~VectorCleanup();
	};

	GpuFormat working_color_format = GpuFormat::Unknown;
	float ColorChannel(byte channel) const;
	GpuDevice *device = nullptr;
	bool ready = false;
	String error;
	GpuShaderId vertex_shader;
	GpuShaderId fragment_shader;
	GpuShaderId textured_vertex_shader;
	GpuShaderId textured_fragment_shader;
	GpuShaderId mask_fragment_shader;
	GpuBufferId vertex_buffer;
	GpuBufferId textured_vertex_buffer;
	int64 vertex_buffer_capacity = 0;
	int64 textured_vertex_buffer_capacity = 0;
	Vector<PipelineEntry> pipelines;
	Vector<ImageCacheEntry> image_cache;
	Vector<Vertex> vertices;
	Vector<TexturedVertex> textured_vertices;
	Vector<Batch> batches;
	UiRenderer2DStats stats;
	UiRenderer2DCacheLimits cache_limits;
	uint64 cache_frame = 0;
	int frame_image_hits = 0;
	int frame_image_evictions = 0;
	int frame_vector_evictions = 0;
	int64 frame_image_upload_bytes = 0;
	struct ClipLayer {
		Size size = Size(0,0);
		GpuFormat format = GpuFormat::Unknown;
		GpuTextureId colour, mask;
		bool busy = false;
		uint64 last_use = 0;
	};
	GpuShaderId blur_fragment_shader;
	Vector<PipelineEntry> blur_pipelines;
	bool EnsureBlurPipeline(GpuFormat format, GpuPipelineId& out);
	bool RenderTexturePass(GpuTextureId image, const UiRenderer2DTarget& target, GpuBlendMode blend, bool blur, const Rect *destination = nullptr);
	Array<ClipLayer> clip_layers;
	int clip_depth = 0, frame_clip_layers = 0;
	int64 clip_layer_bytes = 0;
	uint64 clip_use_clock = 0;
	bool EnsureClipLayer(int depth, const UiRenderer2DTarget& target, int& slot);
	void CloseClipLayers();
	bool RenderClippedList(const UiDisplayList& list, const UiRenderer2DTarget& target, int clip);
	bool RenderInternal(const UiDisplayList& list, const UiRenderer2DTarget& target);
	int64 ImageCacheBytes() const;
	int64 VectorCacheBytes() const;
	bool ReserveImageCache(int64 bytes);
	bool ReserveVectorCache(int64 bytes);
	void TrimCaches();
	void UpdateCacheStats();
	TextImpl *text_impl = nullptr;
	TextCleanup text_cleanup;
	VectorImpl *vector_impl = nullptr;
	VectorCleanup vector_cleanup;
	One<GpuVectorRasterizer> gpu_vector_rasterizer;
	bool CanGpuVector();
	bool EnsureGpuVectorRaster(const UiDisplayOp& op, const Transform2D& transform, VectorRaster& out, bool font_coverage = false);

	static Image PrepareImagePixels(const Image& image, GpuFormat format);
	bool EnsureShaders(bool textured, bool alpha_mask = false);
	bool EnsurePipeline(GpuFormat format, bool textured, GpuPipelineId& out,
	                   GpuBlendMode blend_mode = GpuBlendMode::SourceOver, bool alpha_mask = false);
	bool EnsureVertexBuffer(bool textured, int64 required_bytes);
	bool EnsureImageTexture(const Image& image, GpuTextureId& out);
	bool EnsureGlyph(Font font, int ch, GlyphDraw& out, int depth = 0,
	                 const GpuGlyphFaceSource *source = nullptr, double em_size = 0,
	                 Pointf phase = Pointf(0,0));
	bool EnsureVectorRaster(const UiDisplayOp& op, const Transform2D& transform, VectorRaster& out,
	                        UiRenderer2DStats& vector_stats);
	bool MaterializeVectorList(const UiDisplayList& source, UiDisplayList& out,
	                           UiRenderer2DStats& vector_stats);
	bool BuildGeometry(const UiDisplayList& list, Size target_size, Point origin);
	bool Submit(const UiRenderer2DTarget& target, GpuPipelineId solid_pipeline,
	            GpuPipelineId invert_pipeline, GpuPipelineId textured_pipeline, GpuPipelineId mask_pipeline);
	bool Fail(const String& message);

	TextImpl& Text();
	bool FlushGlyphUploads();
	void DestroyTextExtension();
	VectorImpl& VectorCache();
	void DestroyVectorExtension();

	// Byte-preserved Stage-4/image implementation entry points wrapped by Stage 5.
	bool BuildGeometryBase(const UiDisplayList& list, Size target_size);
	bool RenderBase(const UiDisplayList& list, const UiRenderer2DTarget& target);
	bool RenderFrameBase(const UiDisplayList& list, const GpuFrameInfo& frame,
	                     const GpuClearColor& clear_color);
	void CloseBase();
};

}
