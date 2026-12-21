#include "RenderGpu2D.h"
#include "RenderGpu2DPath.h"

#include <cmath>
#include <limits>

// Keep the base replay and feature extensions in one translation unit so text/vector
// wrappers can reuse UiRenderer2D private state without publishing a second internal API.
// General paths/glyphs prepare bounded GPU coverage; SVG retains its counted CPU image fallback.
#define BuildGeometry BuildGeometryBase
#define Render RenderBase
#define RenderFrame RenderFrameBase
#define Close CloseBase
#include "RenderGpu2DBase.inc"
#undef BuildGeometry
#undef Render
#undef RenderFrame
#undef Close

namespace Upp {

// Keep destruction outside the renamed base implementation so every extension closes.
UiRenderer2D::~UiRenderer2D()
{
	Close();
}

float UiRenderer2D::ColorChannel(byte channel) const
{
	const float value = channel / 255.0f;
	if(working_color_format != GpuFormat::RGBA8Srgb && working_color_format != GpuFormat::BGRA8Srgb)
		return value;
	return value <= 0.04045f ? value / 12.92f : (float)std::pow((value + 0.055f) / 1.055f, 2.4f);
}

bool UiRenderer2D::BuildGeometry(const UiDisplayList& list, Size target_size, Point origin)
{

	vertices.Clear();
	textured_vertices.Clear();
	batches.Clear();
	stats = UiRenderer2DStats();
	stats.display_op_count = list.GetCount();
	stats.vertex_buffer_capacity = vertex_buffer_capacity;
	stats.textured_vertex_buffer_capacity = textured_vertex_buffer_capacity;
	if(!list.IsValid())
		return Fail(list.GetError());
	if(target_size.cx <= 0 || target_size.cy <= 0)
		return Fail("UiRenderer2D target size must be positive");

	const Rectf target_clip(origin.x, origin.y, (double)origin.x + target_size.cx, (double)origin.y + target_size.cy);
	ReplayState state;
	Vector<ReplayState> stack;

	auto extend_solid_batch = [&](int first, int count, BatchKind kind) {
		if(count <= 0)
			return;
		if(!batches.IsEmpty() && batches.Top().kind == kind &&
		   batches.Top().first_vertex + batches.Top().vertex_count == first)
			batches.Top().vertex_count += count;
		else {
			Batch& batch = batches.Add();
			batch.kind = kind;
			batch.first_vertex = first;
			batch.vertex_count = count;
		}
	};

	auto append_polygon = [&](const Vector<Pointf>& source, Rgba8 color,
	                          BatchKind kind = BatchKind::Solid) -> bool {
		Rectf effective_clip = target_clip;
		if(state.has_clip)
			effective_clip = IntersectRectf(effective_clip, state.clip);
		if(IsEmptyRectf(effective_clip)) {
			stats.clipped_primitive_count++;
			return true;
		}
		Vector<Pointf> polygon = ClipPolygon(source, effective_clip);
		if(polygon.GetCount() < 3) {
			stats.clipped_primitive_count++;
			return true;
		}
		if(polygon.GetCount() != source.GetCount())
			stats.clipped_primitive_count++;
		for(const Pointf& p : polygon)
			if(!IsFinitePoint(p))
				return Fail("UiRenderer2D generated non-finite geometry");
		const float scale = 1.0f / 255.0f;
		const float r = ColorChannel(color.r);
		const float g = ColorChannel(color.g);
		const float b = ColorChannel(color.b);
		const float a = color.a * scale;
		if(!GeometryFits((int64)(polygon.GetCount() - 2) * 3 * sizeof(Vertex))) return false;
		const int first = vertices.GetCount();
		auto add_vertex = [&](const Pointf& p) {
			Vertex& v = vertices.Add();
			v.x = (float)(2.0 * (p.x - origin.x) / target_size.cx - 1.0);
			v.y = (float)(1.0 - 2.0 * (p.y - origin.y) / target_size.cy);
			v.r = r; v.g = g; v.b = b; v.a = a;
			if(a > 0.0f && a < 1.0f)
				stats.translucent_vertex_count++;
		};
		for(int i = 1; i + 1 < polygon.GetCount(); ++i) {
			add_vertex(polygon[0]);
			add_vertex(polygon[i]);
			add_vertex(polygon[i + 1]);
			stats.triangle_count++;
		}
		extend_solid_batch(first, vertices.GetCount() - first, kind);
		stats.emitted_primitive_count++;
		return true;
	};

	auto append_rect = [&](const Rectf& rect, Rgba8 color,
	                       BatchKind kind = BatchKind::Solid) -> bool {
		if(!IsFiniteRect(rect) || rect.right <= rect.left || rect.bottom <= rect.top)
			return Fail("UiRenderer2D received an invalid rectangle");
		return append_polygon(TransformRect(rect, state.transform), color, kind);
	};

	auto append_textured = [&](const Rectf& rect, const Rectf& uv, GpuTextureId texture,
	                           Rgba8 tint, const char *kind, bool alpha_mask = false) -> bool {
		if(!texture.IsValid())
			return Fail(String("UiRenderer2D ") + kind + " has no sampled texture");
		if(!IsFiniteRect(rect) || rect.right <= rect.left || rect.bottom <= rect.top ||
		   !IsFiniteRect(uv))
			return Fail(String("UiRenderer2D received invalid ") + kind + " geometry");
		Rectf effective_clip = target_clip;
		if(state.has_clip)
			effective_clip = IntersectRectf(effective_clip, state.clip);
		if(IsEmptyRectf(effective_clip)) {
			stats.clipped_primitive_count++;
			return true;
		}
		Vector<TexturedPoint> source;
		source.SetCount(4);
		source[0].position = state.transform.TransformPoint(Pointf(rect.left, rect.top));
		source[0].uv = Pointf(uv.left, uv.top);
		source[1].position = state.transform.TransformPoint(Pointf(rect.right, rect.top));
		source[1].uv = Pointf(uv.right, uv.top);
		source[2].position = state.transform.TransformPoint(Pointf(rect.right, rect.bottom));
		source[2].uv = Pointf(uv.right, uv.bottom);
		source[3].position = state.transform.TransformPoint(Pointf(rect.left, rect.bottom));
		source[3].uv = Pointf(uv.left, uv.bottom);
		Vector<TexturedPoint> polygon = ClipTexturedPolygon(source, effective_clip);
		if(polygon.GetCount() < 3) {
			stats.clipped_primitive_count++;
			return true;
		}
		if(polygon.GetCount() != source.GetCount())
			stats.clipped_primitive_count++;
		for(const TexturedPoint& p : polygon)
			if(!IsFinitePoint(p.position) || !IsFinitePoint(p.uv))
				return Fail(String("UiRenderer2D generated non-finite ") + kind + " geometry");

		const float scale = 1.0f / 255.0f;
		const float a = tint.a * scale;
		const float rgb_alpha = alpha_mask ? 1.0f : a;
		const float r = ColorChannel(tint.r) * rgb_alpha;
		const float g = ColorChannel(tint.g) * rgb_alpha;
		const float b = ColorChannel(tint.b) * rgb_alpha;
		const BatchKind image_kind = alpha_mask ? BatchKind::ImageMask : BatchKind::Image;
		if(!GeometryFits((int64)(polygon.GetCount() - 2) * 3 * sizeof(TexturedVertex))) return false;
		const int first = textured_vertices.GetCount();
		auto add_vertex = [&](const TexturedPoint& p) {
			TexturedVertex& v = textured_vertices.Add();
			v.x = (float)(2.0 * (p.position.x - origin.x) / target_size.cx - 1.0);
			v.y = (float)(1.0 - 2.0 * (p.position.y - origin.y) / target_size.cy);
			v.u = (float)p.uv.x;
			v.v = (float)p.uv.y;
			v.r = r; v.g = g; v.b = b; v.a = a;
			if(a > 0.0f && a < 1.0f)
				stats.translucent_vertex_count++;
		};
		for(int i = 1; i + 1 < polygon.GetCount(); ++i) {
			add_vertex(polygon[0]);
			add_vertex(polygon[i]);
			add_vertex(polygon[i + 1]);
			stats.triangle_count++;
		}
		const int count = textured_vertices.GetCount() - first;
		if(!batches.IsEmpty() && batches.Top().kind == image_kind &&
		   batches.Top().texture == texture &&
		   batches.Top().first_vertex + batches.Top().vertex_count == first)
			batches.Top().vertex_count += count;
		else if(count > 0) {
			Batch& batch = batches.Add();
			batch.kind = image_kind;
			batch.first_vertex = first;
			batch.vertex_count = count;
			batch.texture = texture;
		}
		return true;
	};

	auto append_image = [&](const UiDisplayOp& op) -> bool {
		if(!IsFiniteRect(op.rect) || op.rect.IsEmpty()) return Fail("invalid image rectangle");
		if(op.image.IsEmpty() || op.image_tint.a == 0) return true;
		const Rect& src = op.image_source;
		if(src.IsEmpty() || src.left < 0 || src.top < 0 ||
		   src.right > op.image.GetWidth() || src.bottom > op.image.GetHeight())
			return Fail("image source rectangle outside image bounds");
		GpuTextureId texture;
		if(!EnsureImageTexture(op.image, texture)) return false;
		const int before = textured_vertices.GetCount();
		if(!EmitImageCrop(op.rect, src, op.image.GetSize(), [&](const Rectf& rect, const Rectf& uv) {
			return append_textured(rect, uv, texture, op.image_tint, "image", op.image_alpha_mask);
		})) return false;
		stats.image_count++;
		if(textured_vertices.GetCount() > before) stats.emitted_primitive_count++;
		return true;
	};


	auto append_gpu_path = [&](const UiDisplayOp& op) -> bool {
		const GpuPathMesh *prepared = PreparePath(op, state.transform);
		if(!prepared) {
			VectorRaster raster;
			if(!EnsureGpuVectorRaster(op, state.transform, raster)) return false;
			stats.vector_op_count++; stats.vector_path_count++; stats.primitive_count++;
			if(op.paint.kind != UiPaintKind::Solid) stats.gradient_count++;
			if(!raster.drawable) { stats.clipped_primitive_count++; return true; }
			Transform2D saved = state.transform;
			state.transform = Transform2D();
			bool ok = append_textured(raster.local_rect, Rectf(0, 0, 1, 1), raster.gpu_texture,
			                          raster.tint, "GPU vector", raster.alpha_mask);
			state.transform = saved;
			if(!ok) return false;
			stats.gpu_vector_draw_count++; stats.emitted_primitive_count++;
			return true;
		}
		// Reuse raster coverage only at exact device-pixel translations. Fractional
		// placement stays direct geometry, avoiding a second AA filtering kernel.
		if(current_path_entry && state.transform.t.x == floor(state.transform.t.x) &&
		   state.transform.t.y == floor(state.transform.t.y)) {
			if(!EnsurePathCoverage(*current_path_entry)) return false;
			if(!current_path_entry->coverage_slot.IsEmpty()) {
				const Rect& slot = current_path_entry->coverage_slot;
				const Rect& bounds = current_path_entry->coverage_bounds;
				Rectf uv((double)slot.left / path_coverage_side, (double)slot.top / path_coverage_side,
				         (double)slot.right / path_coverage_side, (double)slot.bottom / path_coverage_side);
				Transform2D saved = state.transform;
				state.transform = Transform2D::Translation(saved.t.x, saved.t.y);
				bool ok = append_textured(Rectf(bounds), uv, path_coverage_texture,
				                          op.paint.color, "GPU path coverage", true);
				state.transform = saved;
				if(!ok) return false;
				stats.gpu_path_count++; stats.gpu_path_coverage_draw_count++;
				stats.vector_op_count++; stats.vector_path_count++; stats.primitive_count++;
				stats.emitted_primitive_count++;
				return true;
			}
		}
		const GpuPathMesh& mesh = *prepared;
		Rectf clip = state.has_clip ? IntersectRectf(target_clip, state.clip) : target_clip;
		int first = vertices.GetCount();
		const float r = ColorChannel(op.paint.color.r), g = ColorChannel(op.paint.color.g);
		const float b = ColorChannel(op.paint.color.b), alpha = op.paint.color.a / 255.0f;
		auto vertex = [&](Pointf p, double coverage) {
			Vertex& v = vertices.Add();
			v.x = (float)(2 * (p.x - origin.x) / target_size.cx - 1);
			v.y = (float)(1 - 2 * (p.y - origin.y) / target_size.cy);
			v.r = r; v.g = g; v.b = b; v.a = (float)(alpha * coverage);
			if(v.a > 0 && v.a < 1) stats.translucent_vertex_count++;
		};
		for(int i = 0; !clip.IsEmpty() && i < mesh.triangles.GetCount(); i += 3) {
			bool inside = true;
			for(int j = 0; j < 3; ++j) {
				Pointf p = (mesh.triangles[i + j].point + state.transform.t);
				inside &= p.x >= clip.left && p.x <= clip.right &&
				          p.y >= clip.top && p.y <= clip.bottom;
			}
			if(inside) {
				if(!GeometryFits(3 * (int64)sizeof(Vertex))) return false;
				for(int j = 0; j < 3; ++j)
					vertex((mesh.triangles[i + j].point + state.transform.t), mesh.triangles[i + j].coverage);
				stats.triangle_count++;
			}
			else {
				// Reuse attribute-aware clipping: uv.x carries scalar coverage.
				Vector<TexturedPoint> triangle;
				for(int j = 0; j < 3; ++j) {
					TexturedPoint& p = triangle.Add();
					p.position = (mesh.triangles[i + j].point + state.transform.t);
					p.uv = Pointf(mesh.triangles[i + j].coverage, 0);
				}
				Vector<TexturedPoint> polygon = ClipTexturedPolygon(triangle, clip);
				if(polygon.GetCount() >= 3 &&
				   !GeometryFits((int64)(polygon.GetCount() - 2) * 3 * sizeof(Vertex))) return false;
				for(int j = 1; j + 1 < polygon.GetCount(); ++j) {
					vertex(polygon[0].position, polygon[0].uv.x);
					vertex(polygon[j].position, polygon[j].uv.x);
					vertex(polygon[j + 1].position, polygon[j + 1].uv.x);
					stats.triangle_count++;
				}
			}
		}
		int count = vertices.GetCount() - first;
		extend_solid_batch(first, count, BatchKind::Solid);
		stats.gpu_path_count++;
		stats.gpu_path_vertex_count += count;
		stats.vector_op_count++;
		stats.vector_path_count++;
		stats.primitive_count++;
		if(count) stats.emitted_primitive_count++; else stats.clipped_primitive_count++;
		return true;
	};

	for(int i = 0; i < list.GetCount(); ++i) {
		const UiDisplayOp& op = list[i];
		switch(op.type) {
		case UiDisplayOpType::Save:
			stack.Add(state);
			break;
		case UiDisplayOpType::Restore:
			if(stack.IsEmpty())
				return Fail("UiRenderer2D restore without matching save");
			state = stack.Pop();
			break;
		case UiDisplayOpType::BlurLayer: return Fail("unmaterialized blur layer");
		case UiDisplayOpType::ClipPath: return Fail("unmaterialized path clip");
		case UiDisplayOpType::ClipRect:
			if(!IsFiniteRect(op.rect))
				return Fail("UiRenderer2D received a non-finite clip rectangle");
			{
				Rectf resolved_clip;
				if(!TransformAxisAlignedClipRect(op.rect, state.transform, resolved_clip))
					return Fail("UiRenderer2D ClipRect under a non-axis-aligned transform is not representable by the current rectangular clip contract");
				if(!state.has_clip) {
					state.clip = resolved_clip;
					state.has_clip = true;
				}
				else
					state.clip = IntersectRectf(state.clip, resolved_clip);
			}
			break;
		case UiDisplayOpType::ConcatTransform:
			if(!IsFiniteTransform(op.transform))
				return Fail("UiRenderer2D received a non-finite transform");
			state.transform = state.transform * op.transform;
			break;
		case UiDisplayOpType::FillRect:
			stats.primitive_count++;
			if(!append_rect(op.rect, op.color))
				return false;
			break;
		case UiDisplayOpType::InvertRect:
			stats.primitive_count++;
			if(!append_rect(op.rect, Rgba8(255, 255, 255, 255), BatchKind::Invert))
				return false;
			break;
		case UiDisplayOpType::StrokeRect: {
			stats.primitive_count++;
			if(!IsFiniteRect(op.rect) || !IsFinite(op.width) || op.width <= 0.0 ||
			   op.rect.right <= op.rect.left || op.rect.bottom <= op.rect.top)
				return Fail("UiRenderer2D received an invalid stroke rectangle");
			const double h = op.width * 0.5;
			Rectf outer(op.rect.left - h, op.rect.top - h, op.rect.right + h, op.rect.bottom + h);
			Rectf inner(op.rect.left + h, op.rect.top + h, op.rect.right - h, op.rect.bottom - h);
			if(IsEmptyRectf(inner)) {
				if(!append_rect(outer, op.color)) return false;
				break;
			}
			if(!append_rect(Rectf(outer.left, outer.top, outer.right, inner.top), op.color)) return false;
			if(!append_rect(Rectf(outer.left, inner.bottom, outer.right, outer.bottom), op.color)) return false;
			if(!append_rect(Rectf(outer.left, inner.top, inner.left, inner.bottom), op.color)) return false;
			if(!append_rect(Rectf(inner.right, inner.top, outer.right, inner.bottom), op.color)) return false;
			break;
		}
		case UiDisplayOpType::FillRoundedRect:
			stats.primitive_count++;
			if(!IsFiniteRect(op.rounded.rect) || !IsFinite(op.rounded.radius) ||
			   op.rounded.rect.right <= op.rounded.rect.left || op.rounded.rect.bottom <= op.rounded.rect.top)
				return Fail("UiRenderer2D received an invalid rounded rectangle");
			if(!append_polygon(RoundedPolygon(op.rounded, state.transform), op.color))
				return false;
			break;
		case UiDisplayOpType::DrawImage:
			stats.primitive_count++;
			if(!append_image(op))
				return false;
			break;
		case UiDisplayOpType::DrawShapedText: {
			stats.primitive_count++; stats.text_run_count++;
			if(!IsFinitePoint(op.point) || !op.shaped_text || !op.shaped_text->IsValid())
				return Fail("UiRenderer2D received invalid shaped text");
			bool emitted=false;
			for(const auto& run:op.shaped_text->runs) {
				if(!run.opacity) continue;
				if(!run.bitmap.IsEmpty()) {
					UiDisplayOp image; image.type=UiDisplayOpType::DrawImage;
					image.rect=run.bitmap_bounds+op.point; image.image=run.bitmap;
					image.image_source=Rect(run.bitmap.GetSize()); image.image_alpha_mask=op.text_ink_override;
					image.image_tint=op.text_ink_override?op.color:Rgba8(255,255,255,op.color.a);
					image.image_tint.a=(image.image_tint.a*run.opacity+127)/255;
					int before=textured_vertices.GetCount(); if(!append_image(image)) return false;
					emitted=emitted || textured_vertices.GetCount()>before; stats.glyph_count++; continue;
				}
				Rgba8 ink=op.text_ink_override || IsNull(run.ink)?op.color:Rgba8::FromColor(run.ink);
				ink.a=(op.color.a*run.opacity+127)/255;
				for(const auto& positioned:run.glyphs) {
				GlyphDraw glyph;
				Pointf origin=op.point+positioned.origin;
				Pointf phase(origin.x-floor(origin.x),origin.y-floor(origin.y));
				if(!EnsureGlyph(Font(),positioned.glyph,glyph,0,run.face.get(),run.em_size,phase)) return false;
				stats.glyph_count++;
				if(!glyph.drawable) continue;
				Pointf p=op.point+positioned.origin+glyph.offset;
				Rectf rect(p.x,p.y,p.x+glyph.size.cx,p.y+glyph.size.cy);
				int before=textured_vertices.GetCount();
				if(!append_textured(rect,glyph.uv,glyph.texture,
				    ink,"shaped glyph",true)) return false;
				emitted=emitted || textured_vertices.GetCount()>before;
			}
			}
			if(emitted) stats.emitted_primitive_count++;
			for(const auto& decoration:op.shaped_text->decorations) {
				Rectf r=decoration.rect+op.point;
				UiDisplayOp line; line.type=UiDisplayOpType::FillPath;
				Rgba8 ink=op.text_ink_override || IsNull(decoration.ink)?op.color:Rgba8::FromColor(decoration.ink);
				ink.a=op.color.a; line.paint=UiPaint::Solid(ink);
				line.path.MoveTo(r.TopLeft()).LineTo(r.TopRight()).LineTo(r.BottomRight()).LineTo(r.BottomLeft()).Close();
				// Thin fractional decorations need area coverage rather than a
				// one-pixel tessellation fringe. Reuse the bounded GPU vector cache.
				VectorRaster raster;
				if(!EnsureGpuVectorRaster(line,state.transform,raster,true)) return false;
				if(raster.drawable) {
					Transform2D saved=state.transform; state.transform=Transform2D();
					bool ok=append_textured(raster.local_rect,Rectf(0,0,1,1),raster.gpu_texture,
					                        raster.tint,"shaped decoration",raster.alpha_mask);
					state.transform=saved; if(!ok) return false;
				}
				stats.vector_op_count++; stats.vector_path_count++;
			}
			break;
		}
		case UiDisplayOpType::DrawText: {
			stats.primitive_count++;
			stats.text_run_count++;
			if(!IsFinitePoint(op.point))
				return Fail("UiRenderer2D received a non-finite text position");
			if(op.text.IsEmpty())
				break;

			Font run_font = op.font;
			run_font.RealizeStd();
			double pen_x = op.point.x;
			bool emitted = false;
			for(int c = 0; c < op.text.GetCount(); ++c) {
				GlyphDraw glyph;
				if(!EnsureGlyph(run_font, op.text[c], glyph))
					return false;
				stats.glyph_count++;
				auto emit_glyph = [&](GpuTextureId texture, Rectf uv, Pointf offset, Size size) {
					Rectf glyph_rect(pen_x + offset.x, op.point.y + offset.y,
					                 pen_x + offset.x + size.cx, op.point.y + offset.y + size.cy);
					const int before = textured_vertices.GetCount();
					if(!append_textured(glyph_rect, uv, texture, op.color, "glyph", true)) return false;
					emitted = emitted || textured_vertices.GetCount() > before;
					return true;
				};
				if(glyph.drawable && !emit_glyph(glyph.texture,glyph.uv,glyph.offset,glyph.size)) return false;
				for(const auto& part : glyph.parts)
					if(!emit_glyph(part.texture,part.uv,part.offset,part.size)) return false;
				pen_x += glyph.advance;
			}
			if(emitted)
				stats.emitted_primitive_count++;

			const double ascent = run_font.GetAscent();
			const double thickness = max(ascent / 16.0, 1.0);
			const double run_width = pen_x - op.point.x;
			if(run_width > 0 && run_font.IsUnderline()) {
				const double y = op.point.y + ascent + thickness;
				if(!append_rect(Rectf(op.point.x, y, op.point.x + run_width, y + thickness), op.color))
					return false;
			}
			if(run_width > 0 && run_font.IsStrikeout()) {
				const double y = op.point.y + 2 * ascent / 3.0;
				if(!append_rect(Rectf(op.point.x, y, op.point.x + run_width, y + thickness), op.color))
					return false;
			}
			break;
		}
		case UiDisplayOpType::FillPath:
		case UiDisplayOpType::StrokePath:
			if(!append_gpu_path(op)) return false;
			break;
		case UiDisplayOpType::DrawSvg:
			return Fail("UiRenderer2D internal error: SVG was not materialized");
		}
	}
	if(!stack.IsEmpty())
		return Fail("UiRenderer2D replay ended with unbalanced save state");
	stats.textured_vertex_count = textured_vertices.GetCount();
	stats.vertex_count = vertices.GetCount() + textured_vertices.GetCount();
	stats.uploaded_bytes = (int64)vertices.GetCount() * sizeof(Vertex) +
	                       (int64)textured_vertices.GetCount() * sizeof(TexturedVertex);
	stats.batch_count = batches.GetCount();
	if(text_impl)
		stats.glyph_atlas_page_count = text_impl->pages.GetCount();
	return true;
}

bool UiRenderer2D::RenderInternal(const UiDisplayList& list, const UiRenderer2DTarget& target)
{
	working_color_format = target.color_format;
	for(int i=0;i<list.GetCount();++i)
		if(list[i].type==UiDisplayOpType::ClipPath || list[i].type==UiDisplayOpType::BlurLayer) return RenderClippedList(list,target,i);
	bool has_vector = false;
	Transform2D transform;
	Vector<Transform2D> transforms;
	for(int i = 0; i < list.GetCount(); ++i) {
		const UiDisplayOp& op = list[i];
		if(op.type == UiDisplayOpType::Save) transforms.Add(transform);
		else if(op.type == UiDisplayOpType::Restore) {
			if(transforms.IsEmpty()) return Fail("restore without save");
			transform = transforms.Pop();
		}
		else if(op.type == UiDisplayOpType::ConcatTransform) transform = transform * op.transform;
		else if(op.type == UiDisplayOpType::FillPath || op.type == UiDisplayOpType::StrokePath ||
		        op.type == UiDisplayOpType::DrawSvg) {
			if(!PreparePath(op, transform) &&
			   !(op.type != UiDisplayOpType::DrawSvg && CanGpuVector())) {
				has_vector = true;
				break;
			}
		}
	}
	if(has_vector) {
		error.Clear();
		if(!ready || !device)
			return Fail("UiRenderer2D is not ready");
		if(!target.color_target.IsValid() || target.size.cx <= 0 || target.size.cy <= 0 ||
		   !IsSupportedColorFormat(target.color_format))
			return Fail("UiRenderer2D target is invalid or unsupported");

		UiDisplayList materialized;
		UiRenderer2DStats vector_stats;
		if(!MaterializeVectorList(list, materialized, vector_stats))
			return false;
		if(!RenderInternal(materialized, target))
			return false;

		stats.display_op_count = list.GetCount();
		stats.vector_op_count = vector_stats.vector_op_count;
		stats.vector_path_count = vector_stats.vector_path_count;
		stats.gradient_count = vector_stats.gradient_count;
		stats.svg_count = vector_stats.svg_count;
		stats.vector_cache_miss_count += vector_stats.vector_cache_miss_count;
		stats.vector_cache_entry_count = vector_stats.vector_cache_entry_count;
		stats.vector_raster_count = vector_stats.vector_raster_count;
		return true;
	}

	// One geometry/replay path for images with or without text.

	error.Clear();
	if(!ready || !device)
		return Fail("UiRenderer2D is not ready");
	if(!target.color_target.IsValid() || target.size.cx <= 0 || target.size.cy <= 0 ||
	   !IsSupportedColorFormat(target.color_format))
		return Fail("UiRenderer2D target is invalid or unsupported");
	if(!BuildGeometry(list, target.size, target.origin) || !FlushGlyphUploads()) {
		DestroyTextExtension(); // Discard queued glyph writes and their unpublished cache entries.
		return false;
	}
	if(gpu_vector_rasterizer) {
		String detail;
		if(!gpu_vector_rasterizer->Flush(detail)) {
			DestroyTextExtension();
			return Fail("GPU glyph batch: " + detail);
		}
	}

	GpuPipelineId solid_pipeline;
	GpuPipelineId invert_pipeline;
	GpuPipelineId textured_pipeline;
	GpuPipelineId mask_pipeline;
	bool has_invert = false;
	for(const Batch& batch : batches)
		if(batch.kind == BatchKind::Invert) {
			has_invert = true;
			break;
		}
	if(!vertices.IsEmpty() && !EnsurePipeline(target.color_format, false, solid_pipeline))
		return false;
	if(has_invert && !EnsurePipeline(target.color_format, false, invert_pipeline,
	                                GpuBlendMode::DestinationInvert))
		return false;
	if(!textured_vertices.IsEmpty() && !EnsurePipeline(target.color_format, true, textured_pipeline, GpuBlendMode::PremultipliedSourceOver))
		return false;

	for(const Batch& batch : batches)
		if(batch.kind == BatchKind::ImageMask && !mask_pipeline.IsValid() &&
		   !EnsurePipeline(target.color_format, true, mask_pipeline, GpuBlendMode::SourceOver, true)) return false;

	const int64 solid_bytes = (int64)vertices.GetCount() * sizeof(Vertex);
	const int64 textured_bytes = (int64)textured_vertices.GetCount() * sizeof(TexturedVertex);
	if(!EnsureVertexBuffer(false, solid_bytes) || !EnsureVertexBuffer(true, textured_bytes))
		return false;
	stats.vertex_buffer_capacity = vertex_buffer_capacity;
	stats.textured_vertex_buffer_capacity = textured_vertex_buffer_capacity;
	if(!vertices.IsEmpty()) {
		GpuResult result = device->WriteBuffer(vertex_buffer, 0, vertices.Begin(), solid_bytes);
		if(result != GpuResult::Ok)
			return Fail("UiRenderer2D vertex upload failed: " + DumpGpuResult(result));
	}
	if(!textured_vertices.IsEmpty()) {
		GpuResult result = device->WriteBuffer(textured_vertex_buffer, 0, textured_vertices.Begin(), textured_bytes);
		if(result != GpuResult::Ok)
			return Fail("UiRenderer2D textured vertex upload failed: " + DumpGpuResult(result));
	}
	return Submit(target, solid_pipeline, invert_pipeline, textured_pipeline, mask_pipeline);
}

void UiRenderer2D::ClosePathCoverage()
{
	path_coverage_renderer.Clear();
	if(path_coverage_texture.IsValid()) device->DestroyTexture(path_coverage_texture);
	path_coverage_texture = GpuTextureId();
	path_coverage_side = 0; path_coverage_x = path_coverage_y = 1; path_coverage_row = 0;
	path_coverage_unsupported = false; current_path_entry = nullptr;
	for(PathCacheEntry& entry : path_cache) entry.coverage_slot = Rect(0, 0, 0, 0);
}

bool UiRenderer2D::EnsurePathCoverage(PathCacheEntry& entry)
{
	if(!entry.coverage_slot.IsEmpty() || path_coverage_unsupported ||
	   cache_limits.path_coverage_bytes < 64 * 64 * 4) return true;
	int side = 64;
	while(side < 512 && (int64)side * side * 16 <= cache_limits.path_coverage_bytes) side *= 2;
	Rect bounds;
	bool first = true;
	for(const GpuPathVertex& vertex : entry.mesh.triangles) {
		Point p((int)floor(vertex.point.x), (int)floor(vertex.point.y));
		if(first) { bounds = Rect(p.x, p.y, p.x + 1, p.y + 1); first = false; }
		else { bounds.left = min(bounds.left, p.x); bounds.top = min(bounds.top, p.y);
		       bounds.right = max(bounds.right, p.x + 1); bounds.bottom = max(bounds.bottom, p.y + 1); }
	}
	if(first) return true;
	bounds.Inflate(1);
	const int coverage_scale = 1; // One-to-one texel alignment is required by the caller.
	Size size = bounds.GetSize() * coverage_scale;
	if(size.cx + 2 > side || size.cy + 2 > side) return true;
	int x = path_coverage_x, y = path_coverage_y, row = path_coverage_row;
	if(x + size.cx + 1 > side) { x = 1; y += row + 2; row = 0; }
	if(y + size.cy + 1 > side) return true; // Full atlas uses direct geometry; no reset/churn.
	if(!path_coverage_texture.IsValid()) {
		GpuTextureDesc desc; desc.size = Size(side, side); desc.format = GpuFormat::RGBA8;
		desc.usage = GpuTextureUsage_ColorAttachment | GpuTextureUsage_Sampled;
		GpuTextureCapabilities caps;
		GpuResult query = device->GetTextureCapabilities(desc.format, desc.usage, caps);
		if(query == GpuResult::Unsupported) { path_coverage_unsupported = true; return true; }
		if(query != GpuResult::Ok) return Fail("GPU path coverage capability query failed");
		if(!caps.color_attachment || !caps.color_blend || !caps.sampled || !caps.linear_filter ||
		   caps.max_size.cx < side || caps.max_size.cy < side) {
			path_coverage_unsupported = true; return true;
		}
		if(device->CreateTexture(desc, path_coverage_texture) != GpuResult::Ok)
			return Fail("GPU path coverage atlas creation failed");
		path_coverage_side = side;
		path_coverage_renderer.Create(*device);
		UiRenderer2DCacheLimits limits;
		limits.image_bytes = limits.vector_bytes = limits.glyph_bytes = 0;
		limits.image_entries = limits.vector_entries = limits.glyph_entries = 0;
		limits.path_geometry_bytes = limits.path_coverage_bytes = 0;
		limits.path_geometry_entries = 0; limits.geometry_bytes = 1024 * 1024;
		path_coverage_renderer->SetCacheLimits(limits);
		UiDisplayListBuilder empty; UiDisplayList list; empty.Finish(list);
		UiRenderer2DTarget target; target.color_target = path_coverage_texture;
		target.size = desc.size; target.color_format = desc.format; target.clear_color.alpha = 0;
		if(!path_coverage_renderer->Render(list, target))
			return Fail("GPU path coverage clear failed: " + path_coverage_renderer->GetError());
	}
	Transform2D transform = entry.transform;
	transform.x *= coverage_scale; transform.y *= coverage_scale;
	transform.t = Pointf(x - coverage_scale * bounds.left, y - coverage_scale * bounds.top);
	UiDisplayListBuilder builder; builder.ConcatTransform(transform);
	if(entry.key.type == UiDisplayOpType::FillPath)
		builder.FillPath(entry.key.path, entry.key.paint, entry.key.fill_rule);
	else builder.StrokePath(entry.key.path, entry.key.paint, entry.key.stroke);
	UiDisplayList list;
	if(!builder.Finish(list)) return Fail("GPU path coverage list failed");
	UiRenderer2DTarget target; target.color_target = path_coverage_texture;
	target.size = Size(side, side); target.color_format = GpuFormat::RGBA8; target.load_op = GpuLoadOp::Load;
	if(!path_coverage_renderer->Render(list, target))
		return Fail("GPU path coverage render failed: " + path_coverage_renderer->GetError());
	entry.coverage_slot = RectC(x, y, size.cx, size.cy); entry.coverage_bounds = bounds;
	path_coverage_x = x + size.cx + 2; path_coverage_y = y; path_coverage_row = max(row, size.cy);
	stats.gpu_path_coverage_render_count++;
	return true;
}

bool UiRenderer2D::GeometryFits(int64 additional_bytes)
{
	int64 used = (int64)vertices.GetCount() * sizeof(Vertex) +
	             (int64)textured_vertices.GetCount() * sizeof(TexturedVertex);
	return (additional_bytes >= 0 && used <= cache_limits.geometry_bytes &&
	        additional_bytes <= cache_limits.geometry_bytes - used) ||
	       Fail("UiRenderer2D frame exceeds the configured geometry byte budget");
}

const GpuPathMesh *UiRenderer2D::PreparePath(const UiDisplayOp& op, const Transform2D& transform)
{
	current_path_entry = nullptr;
	if((op.type != UiDisplayOpType::FillPath && op.type != UiDisplayOpType::StrokePath) ||
	   op.paint.kind != UiPaintKind::Solid || !IsFiniteTransform(transform))
		return nullptr;
	// Translation and colour do not change device-space coverage geometry.
	// The full linear transform remains in the key: no scale buckets.
	Transform2D linear = transform; linear.t = Pointf(0, 0);
	for(PathCacheEntry& entry : path_cache)
		if(entry.transform == linear && entry.key.type == op.type &&
		   entry.key.path == op.path && entry.key.fill_rule == op.fill_rule &&
		   (op.type != UiDisplayOpType::StrokePath || entry.key.stroke == op.stroke)) {
			entry.last_frame = cache_frame;
			current_path_entry = &entry;
			return &entry.mesh;
		}
	// Warm frames compare borrowed geometry; allocate a stored key only on a miss.
	UiDisplayOp key = op; key.paint.color = Rgba8(255, 255, 255);
	if(!PrepareGpuConvexPath(key, linear, scratch_path)) return nullptr;
	frame_path_misses++;
	int64 bytes = (int64)scratch_path.triangles.GetAlloc() * sizeof(GpuPathVertex) +
	              (int64)key.path.GetCount() * sizeof(UiPathCommand) + sizeof(PathCacheEntry);
	if(cache_limits.path_geometry_entries == 0 || bytes > cache_limits.path_geometry_bytes)
		return &scratch_path; // Bounded transient work; never an unbounded alternate cache.
	while(!path_cache.IsEmpty() &&
	      (path_cache.GetCount() >= cache_limits.path_geometry_entries ||
	       path_cache_bytes > cache_limits.path_geometry_bytes - bytes)) {
		int oldest = 0;
		for(int i = 1; i < path_cache.GetCount(); ++i)
			if(path_cache[i].last_frame < path_cache[oldest].last_frame) oldest = i;
		path_cache_bytes -= path_cache[oldest].bytes;
		path_cache.Remove(oldest);
	}
	PathCacheEntry& entry = path_cache.Add();
	entry.key = pick(key); entry.transform = linear; entry.mesh = pick(scratch_path);
	entry.bytes = bytes; entry.last_frame = cache_frame;
	path_cache_bytes += bytes;
	current_path_entry = &entry;
	return &entry.mesh;
}

void UiRenderer2D::SetCacheLimits(const UiRenderer2DCacheLimits& limits)
{
	ClosePathCoverage();
	gpu_vector_rasterizer.Clear();
	cache_limits.path_coverage_bytes = max<int64>(0, limits.path_coverage_bytes);
	cache_limits.path_geometry_bytes = max<int64>(0, limits.path_geometry_bytes);
	cache_limits.path_geometry_entries = max(0, limits.path_geometry_entries);
	cache_limits.geometry_bytes = max<int64>(0, limits.geometry_bytes);
	path_cache.Clear(); path_cache_bytes = 0;
	cache_limits.image_bytes = max<int64>(0, limits.image_bytes);
	cache_limits.image_entries = max(0, limits.image_entries);
	cache_limits.vector_bytes = max<int64>(0, limits.vector_bytes);
	cache_limits.vector_entries = max(0, limits.vector_entries);
	cache_limits.glyph_bytes = max<int64>(0, limits.glyph_bytes);
	cache_limits.glyph_entries = max(0, limits.glyph_entries);
	TrimCaches();
	UpdateCacheStats();
}

int64 UiRenderer2D::ImageCacheBytes() const
{
	int64 bytes = 0;
	for(const ImageCacheEntry& entry : image_cache)
		bytes += (int64)entry.size.cx * entry.size.cy * sizeof(RGBA);
	return bytes;
}

int64 UiRenderer2D::VectorCacheBytes() const
{
	int64 bytes = 0;
	if(vector_impl)
		for(const VectorImpl::CacheEntry& entry : vector_impl->cache)
			bytes += (int64)entry.image.GetLength() * sizeof(RGBA) + entry.gpu_bytes;
	return bytes;
}

bool UiRenderer2D::ReserveImageCache(int64 bytes)
{
	if(bytes > cache_limits.image_bytes || cache_limits.image_entries == 0)
		return Fail("UiRenderer2D image exceeds the configured pixel cache budget");
	while(ImageCacheBytes() > cache_limits.image_bytes - bytes ||
	      image_cache.GetCount() >= cache_limits.image_entries) {
		int oldest = -1;
		for(int i = 0; i < image_cache.GetCount(); ++i)
			if(image_cache[i].last_frame != cache_frame &&
			   (oldest < 0 || image_cache[i].last_frame < image_cache[oldest].last_frame))
				oldest = i;
		if(oldest < 0)
			return Fail("UiRenderer2D active image frame exceeds the configured pixel cache budget");
		GpuResult result = device->DestroyTexture(image_cache[oldest].texture);
		if(result != GpuResult::Ok)
			return Fail("UiRenderer2D cache retirement failed: " + DumpGpuResult(result));
		image_cache.Remove(oldest);
		frame_image_evictions++;
	}
	return true;
}

bool UiRenderer2D::ReserveVectorCache(int64 bytes)
{
	if(bytes > cache_limits.vector_bytes || cache_limits.vector_entries == 0)
		return Fail("UiRenderer2D vector exceeds the configured raster cache budget");
	while(VectorCacheBytes() > cache_limits.vector_bytes - bytes ||
	      vector_impl->cache.GetCount() >= cache_limits.vector_entries) {
		int oldest = -1;
		for(int i = 0; i < vector_impl->cache.GetCount(); ++i)
			if(vector_impl->cache[i].last_frame != cache_frame &&
			   (oldest < 0 || vector_impl->cache[i].last_frame < vector_impl->cache[oldest].last_frame))
				oldest = i;
		if(oldest < 0)
			return Fail("UiRenderer2D active vector frame exceeds the configured raster cache budget");
		if(vector_impl->cache[oldest].gpu_texture.IsValid() &&
		   device->DestroyTexture(vector_impl->cache[oldest].gpu_texture) != GpuResult::Ok)
			return Fail("GPU vector cache retirement failed: " + device->GetLastError());
		vector_impl->cache.Remove(oldest);
		frame_vector_evictions++;
	}
	return true;
}

void UiRenderer2D::TrimCaches()
{
	if(text_impl && ((int64)text_impl->pages.GetCount() * TextImpl::ATLAS_SIZE *
	                  TextImpl::ATLAS_SIZE * sizeof(RGBA) > cache_limits.glyph_bytes ||
	                  text_impl->glyphs.GetCount() > cache_limits.glyph_entries))
		DestroyTextExtension();
	// Only called between replays. Existing backend destruction waits for GPU
	// completion; this must remain true if submission later becomes asynchronous.
	for(int i = image_cache.GetCount() - 1; i >= 0 && (ImageCacheBytes() > cache_limits.image_bytes ||
	     image_cache.GetCount() > cache_limits.image_entries); --i)
		if(device->DestroyTexture(image_cache[i].texture) == GpuResult::Ok)
			image_cache.Remove(i);
	if(vector_impl)
		while(!vector_impl->cache.IsEmpty() &&
		      (VectorCacheBytes() > cache_limits.vector_bytes ||
		       vector_impl->cache.GetCount() > cache_limits.vector_entries))
		{
			if(vector_impl->cache[0].gpu_texture.IsValid() &&
			   device->DestroyTexture(vector_impl->cache[0].gpu_texture) != GpuResult::Ok) break;
			vector_impl->cache.Remove(0);
		}
}

void UiRenderer2D::UpdateCacheStats()
{
	stats.glyph_cache_bytes = text_impl ? (int64)text_impl->pages.GetCount() *
	                         TextImpl::ATLAS_SIZE * TextImpl::ATLAS_SIZE * sizeof(RGBA) : 0;
	stats.glyph_cache_entry_count = text_impl ? text_impl->glyphs.GetCount() : 0;
	stats.image_cache_bytes = ImageCacheBytes();
	stats.vector_cache_bytes = VectorCacheBytes();
	stats.image_cache_entry_count = image_cache.GetCount();
	stats.image_cache_hit_count = frame_image_hits;
	stats.image_cache_eviction_count = frame_image_evictions;
	stats.vector_cache_eviction_count = frame_vector_evictions;
	stats.image_upload_bytes = frame_image_upload_bytes;
	stats.gpu_vector_scratch_bytes = gpu_vector_rasterizer ? gpu_vector_rasterizer->GetScratchBytes() : 0;
	if(vector_impl)
		stats.vector_cache_entry_count = vector_impl->cache.GetCount();
}

bool UiRenderer2D::Render(const UiDisplayList& list, const UiRenderer2DTarget& target)
{
	const int64 submits_before = gpu_vector_rasterizer ? gpu_vector_rasterizer->GetSubmitCount() : 0;
	++cache_frame;
	frame_clip_layers = 0;
	frame_image_hits = frame_image_evictions = frame_vector_evictions = 0;
	frame_image_upload_bytes = 0;
	frame_path_misses = 0;
	// Reset an exhausted atlas only between frames. Never invalidate glyph
	// handles already referenced by the frame currently being recorded.
	bool reset_glyphs = text_impl &&
		((int64)text_impl->pages.GetCount() * TextImpl::ATLAS_SIZE *
		 TextImpl::ATLAS_SIZE * sizeof(RGBA) >= cache_limits.glyph_bytes ||
		 text_impl->glyphs.GetCount() >= cache_limits.glyph_entries);
	if(reset_glyphs) DestroyTextExtension();
	bool result = RenderInternal(list, target);
	stats.gpu_vector_submit_count = gpu_vector_rasterizer ? (int)(gpu_vector_rasterizer->GetSubmitCount() - submits_before) : 0;
	stats.glyph_cache_reset_count = reset_glyphs ? 1 : 0;
	stats.gpu_path_cache_miss_count = frame_path_misses;
	stats.gpu_path_cache_entry_count = path_cache.GetCount();
	stats.gpu_path_cache_bytes = path_cache_bytes;
	stats.gpu_path_coverage_bytes = (int64)path_coverage_side * path_coverage_side * 4;
	UpdateCacheStats();
	stats.gpu_clip_layer_count=frame_clip_layers; stats.gpu_clip_layer_bytes=clip_layer_bytes;
	return result;
}

bool UiRenderer2D::RenderFrame(const UiDisplayList& list, const GpuFrameInfo& frame,
                               const GpuClearColor& clear_color)
{
	UiRenderer2DTarget target;
	target.color_target = frame.color_target;
	target.size = frame.size;
	target.color_format = frame.color_format;
	target.load_op = GpuLoadOp::Clear;
	target.store_op = GpuStoreOp::Store;
	target.clear_color = clear_color;
	return Render(list, target);
}

void UiRenderer2D::Close()
{
	CloseClipLayers();
	ClosePathCoverage();
	path_cache.Clear(); scratch_path.triangles.Clear(); path_cache_bytes = 0;
	DestroyVectorExtension();
	gpu_vector_rasterizer.Clear();
	DestroyTextExtension();
	CloseBase();
	stats = UiRenderer2DStats();
}

}
