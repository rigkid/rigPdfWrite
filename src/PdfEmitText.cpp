#include "PdfEmitInternal.h"

#include <algorithm>
#include <cmath>
#include <spdlog/spdlog.h>

#include "ecs/MEcs.h"

#include "CAssetRef.h"
#include "CColor.h"
#include "CLayout.h"
#include "CRectangle.h"
#include "CRelationship.h"
#include "CText.h"
#include "CTransform.h"
#include "LayoutOps.h"
#include "PDFPage.h"
#include "PDFUsedFont.h"
#include "PDFWriter.h"
#include "PageContentContext.h"

#if RIGKIT_HAS_VARFONT
#include "PdfShape.h"
#include "varfont_core.h"
#endif

namespace rigkit {
namespace pdf {
namespace detail {

struct TextFaceCache::Impl {
#if RIGKIT_HAS_VARFONT
	std::map<std::string, VarFont::Face*> faces;

	~Impl() {
		for (auto& kv : faces) {
			VarFont::FreeFace(kv.second);
		}
	}

	VarFont::Face* get(const std::string& path) {
		auto it = faces.find(path);
		if (it != faces.end()) {
			return it->second;
		}
		char err[256] = {};
		VarFont::Face* face = VarFont::LoadFace(path.c_str(), err, (int)sizeof(err));
		if (!face) {
			spdlog::warn("[rigPdfWrite] LoadFace failed for '{}': {}", path, err);
			return nullptr;
		}
		spdlog::info("[rigPdfWrite] face '{}' kerning={}", path,
					 VarFont::GetKerningEngineLabel(face));
		faces[path] = face;
		return face;
	}
#endif
};

TextFaceCache::TextFaceCache() : m_impl(std::make_unique<Impl>()) {}
TextFaceCache::~TextFaceCache() = default;

namespace {

/** Unit text / image basis in PDF space from a page-local matrix. */
struct PdfBasis {
	double a = 1.0; // advance X
	double b = 0.0; // advance Y
	double c = 0.0; // ascender X
	double d = 1.0; // ascender Y
	double e = 0.0; // origin X
	double f = 0.0; // origin Y
};

PdfBasis pageBasis(const glm::mat4& m, const PageMap& map) {
	const auto o = map.toPdf(xform(m, 0.f, 0.f));
	const auto px = map.toPdf(xform(m, 1.f, 0.f));
	// Visual ascender direction in page coordinates: +Y when y-up, -Y when y-down.
	const auto pyUp = map.toPdf(xform(m, 0.f, map.yUp ? 1.f : -1.f));
	double ax = px.x - o.x;
	double ay = px.y - o.y;
	double cx = pyUp.x - o.x;
	double cy = pyUp.y - o.y;
	const double alen = std::hypot(ax, ay);
	const double clen = std::hypot(cx, cy);
	if (alen > 1e-9) {
		ax /= alen;
		ay /= alen;
	} else {
		ax = 1.0;
		ay = 0.0;
	}
	if (clen > 1e-9) {
		cx /= clen;
		cy /= clen;
	} else {
		cx = 0.0;
		cy = 1.0;
	}
	return {ax, ay, cx, cy, o.x, o.y};
}

void strokeAlongBasis(PageContentContext* cxt, const PdfBasis& basis, double advance,
					  double ascenderOffset, double thick) {
	if (!cxt || !(advance > 0.0) || !(thick > 0.0)) {
		return;
	}
	cxt->w(thick);
	cxt->J(0);
	const double x0 = basis.e + basis.c * ascenderOffset;
	const double y0 = basis.f + basis.d * ascenderOffset;
	cxt->m(x0, y0);
	cxt->l(x0 + basis.a * advance, y0 + basis.b * advance);
	cxt->S();
}

/// Text ink: CText.rgba is the screen value; a CPaintFill on the same entity
/// upgrades it to the paint's exact cmyk / separation, matching shape fills.
ColorSlot textFillSlot(MEcs& ecs, entt::entity entity, const ecs::CText& text,
					   const PdfEmitState& state) {
	ColorSlot slot;
	slot.on = true;
	slot.r = std::clamp(text.rgba.r, 0.f, 1.f);
	slot.g = std::clamp(text.rgba.g, 0.f, 1.f);
	slot.b = std::clamp(text.rgba.b, 0.f, 1.f);
	slot.a = std::clamp(text.rgba.a, 0.f, 1.f);
	if (ecs.hasComponent<ecs::CPaintFill>(entity)) {
		const auto paint = ecs.getComponent<ecs::CPaintFill>(entity).paint;
		if (paint != entt::null && ecs.hasComponent<ecs::CColor>(paint)) {
			fromColor(slot, ecs.getComponent<ecs::CColor>(paint), state);
		}
	}
	forceSlotCmykFromRgb(slot, state);
	return slot;
}

bool onPage(MEcs& ecs, entt::entity entity, entt::entity page) {
	auto cur = entity;
	int guard = 0;
	while (cur != entt::null && guard++ < 64) {
		if (cur == page) {
			return true;
		}
		if (!ecs.hasComponent<ecs::CRelationship>(cur)) {
			return false;
		}
		cur = ecs.getComponent<ecs::CRelationship>(cur).parent;
	}
	return false;
}

entt::entity textClipFrame(MEcs& ecs, entt::entity entity, entt::entity page) {
	if (ecs.hasComponent<layout::CLayoutBake>(entity)) {
		const auto frame = ecs.getComponent<layout::CLayoutBake>(entity).frame;
		if (frame != entt::null && ecs.registry().valid(frame) &&
			ecs.hasComponent<ecs::CRectangle>(frame) && onPage(ecs, frame, page)) {
			return frame;
		}
	}
	float tx = 0.f;
	float ty = 0.f;
	if (ecs.hasComponent<ecs::CTransform>(entity)) {
		const auto& xf = ecs.getComponent<ecs::CTransform>(entity);
		tx = xf.position.x;
		ty = xf.position.y;
	}
	entt::entity best = entt::null;
	float bestD = 1e30f;
	for (auto e : ecs.view<ecs::CTextFrame, ecs::CRectangle>()) {
		if (!onPage(ecs, e, page)) {
			continue;
		}
		float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
		if (!layout::itemFootprint(ecs, e, x, y, w, h)) {
			continue;
		}
		const float cx = x + w * 0.5f;
		const float cy = y + h * 0.5f;
		const float d = std::hypot(tx - cx, ty - cy);
		const bool inside =
			tx >= x - 1.f && tx <= x + w + 1.f && ty >= y - 1.f && ty <= y + h + 1.f;
		if (inside && d < bestD) {
			bestD = d;
			best = e;
		}
	}
	return best;
}

bool pushTextFrameClip(PageContentContext* cxt, MEcs& ecs, entt::entity frame, entt::entity page,
					   const PageMap& map) {
	if (!cxt || frame == entt::null || !ecs.hasComponent<ecs::CRectangle>(frame)) {
		return false;
	}
	const auto& rect = ecs.getComponent<ecs::CRectangle>(frame);
	float insetL = 0.f, insetT = 0.f, insetR = 0.f, insetB = 0.f;
	if (ecs.hasComponent<ecs::CTextFrame>(frame)) {
		const auto& tf = ecs.getComponent<ecs::CTextFrame>(frame);
		insetL = tf.insetLeft;
		insetT = tf.insetTop;
		insetR = tf.insetRight;
		insetB = tf.insetBottom;
	}
	const float x0 = rect.x + insetL;
	const float y0 = rect.y + insetT;
	const float x1 = rect.x + rect.width - insetR;
	const float y1 = rect.y + rect.height - insetB;
	if (!(x1 > x0 + 1e-4f) || !(y1 > y0 + 1e-4f)) {
		return false;
	}
	const glm::mat4 fm = pageLocalMatrix(ecs, frame, page);
	const auto a = map.toPdf(xform(fm, x0, y0));
	const auto b = map.toPdf(xform(fm, x1, y0));
	const auto c = map.toPdf(xform(fm, x1, y1));
	const auto d = map.toPdf(xform(fm, x0, y1));
	cxt->q();
	cxt->m(a.x, a.y);
	cxt->l(b.x, b.y);
	cxt->l(c.x, c.y);
	cxt->l(d.x, d.y);
	cxt->h();
	cxt->W();
	cxt->n();
	return true;
}

#if RIGKIT_HAS_VARFONT
bool emitTextOutlines(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, MEcs& ecs,
					  entt::entity entity, const ecs::CText& text, const glm::mat4& m,
					  const PageMap& map, PdfEmitState& state, TextFaceCache::Impl& faces,
					  const std::string& fontPath) {
	VarFont::Face* face = faces.get(fontPath);
	if (!face) {
		return false;
	}
	std::vector<VarFont::PlacedGlyph> glyphs;
	if (!layoutText(face, text, text.fontSize, glyphs)) {
		return false;
	}
	const float upm = faceUnitsPerEm(face);
	if (upm <= 0.f) {
		return false;
	}
	const float scale = text.fontSize / upm;
	const float asc = faceAscenderPx(face, text.fontSize);
	const ColorSlot ink = textFillSlot(ecs, entity, text, state);
	applyOpacity(cxt, page, pdf, ink.a, ink.a, state);
	applySlot(cxt, page, pdf, ink, false, state);

	bool any = false;
	std::vector<GlyphPathCmd> outline;
	for (const auto& g : glyphs) {
		if (!glyphOutline(face, g.glyph_index, outline)) {
			continue;
		}
		// LayoutGlyphs y is the DrawString baseline (origin + ascender). CText
		// transform is the PDF baseline, so subtract ascender before xform.
		const float originX = g.x;
		const float originY = g.y - asc;
		bool open = false;
		for (const auto& cmd : outline) {
			auto pagePt = [&](float dx, float dy) {
				// FreeType Y-up design units to page Y (+dy when y-up, -dy when y-down).
				return map.toPdf(
					xform(m, originX + dx * scale, originY + (map.yUp ? dy * scale : -dy * scale)));
			};
			switch (cmd.type) {
			case GlyphPathCmd::Type::Move: {
				const auto p = pagePt(cmd.x, cmd.y);
				cxt->m(p.x, p.y);
				open = true;
				break;
			}
			case GlyphPathCmd::Type::Line: {
				const auto p = pagePt(cmd.x, cmd.y);
				cxt->l(p.x, p.y);
				open = true;
				break;
			}
			case GlyphPathCmd::Type::Cubic: {
				const auto c1 = pagePt(cmd.x1, cmd.y1);
				const auto c2 = pagePt(cmd.x2, cmd.y2);
				const auto p = pagePt(cmd.x, cmd.y);
				cxt->c(c1.x, c1.y, c2.x, c2.y, p.x, p.y);
				open = true;
				break;
			}
			case GlyphPathCmd::Type::Close:
				if (open) {
					cxt->h();
				}
				open = false;
				break;
			}
		}
		any = true;
	}
	if (!any) {
		return false;
	}
	cxt->f();

	if (text.underline || text.strikeThrough) {
		const PdfBasis basis = pageBasis(m, map);
		const double size = static_cast<double>(text.fontSize) * map.k;
		double advance =
			static_cast<double>(VarFont::CalcTextWidth(face, text.fontSize, text.text.c_str())) *
			map.k;
		if (text.tracking != 0.f && text.text.size() > 1) {
			advance += size * static_cast<double>(text.tracking / 1000.f) *
					   static_cast<double>(text.text.size() - 1);
		}
		const double thick = std::max(0.4, size * 0.06);
		applySlot(cxt, page, pdf, ink, true, state);
		if (text.underline) {
			strokeAlongBasis(cxt, basis, advance, -size * 0.12, thick);
		}
		if (text.strikeThrough) {
			strokeAlongBasis(cxt, basis, advance, size * 0.28, thick);
		}
	}
	return true;
}
#endif

} // namespace

void emitEntityText(PDFWriter& pdf, PageContentContext* cxt, PDFPage* page, MEcs& ecs,
					entt::entity entity, const glm::mat4& m, const PageMap& map,
					PdfEmitState& state, entt::entity parentPage, TextFaceCache& faces) {
	if (!ecs.hasComponent<ecs::CText>(entity)) {
		return;
	}
	const auto& text = ecs.getComponent<ecs::CText>(entity);
	if (text.text.empty()) {
		return;
	}
	if (text.font == entt::null || !ecs.hasComponent<ecs::CAssetRef>(text.font)) {
		spdlog::warn("[rigPdfWrite] text '{}' ({}) has no font asset - skipped",
					 text.text.substr(0, 32), ecs.entityName(entity));
		return;
	}
	const auto& ref = ecs.getComponent<ecs::CAssetRef>(text.font);
	if (ref.path.empty()) {
		spdlog::warn("[rigPdfWrite] text '{}' ({}) has a font asset with an empty path - skipped",
					 text.text.substr(0, 32), ecs.entityName(entity));
		return;
	}

	std::string fontPath = resolveFontAssetPath(ref.path, documentPacketRoot(ecs));
	if (fontPath.empty()) {
		fontPath = ref.path;
	}

	const entt::entity clipFrame = textClipFrame(ecs, entity, parentPage);
	const bool clipped = pushTextFrameClip(cxt, ecs, clipFrame, parentPage, map);

#if RIGKIT_HAS_VARFONT
	// Axes / tracking / features leave the file-on-disk instance: paint the
	// FreeType outlines so paper matches the screen morph. Selectable Tj stays
	// for plain runs that use the default instance.
	if (auto* face = faces.impl()->get(fontPath); face && needsOutlineEmit(face, text)) {
		if (emitTextOutlines(cxt, page, pdf, ecs, entity, text, m, map, state, *faces.impl(),
							 fontPath)) {
			if (clipped) {
				cxt->Q();
			}
			return;
		}
		spdlog::warn("[rigPdfWrite] outline emit failed for '{}'; falling back to embedded font",
					 text.text.substr(0, 32));
	}
#else
	(void)faces;
#endif

	PDFUsedFont* font = pdf.GetFontForFile(fontPath);
	if (!font) {
		spdlog::warn("[rigPdfWrite] font not loaded path='{}'", fontPath);
		if (clipped) {
			cxt->Q();
		}
		return;
	}
	// Page-unit size to PDF points via map.k (same as path geometry).
	// Tj(string) keeps PDFHummus's UTF-8 to glyph mapping (same as WriteText);
	// writing the text object by hand lets applySlot set the exact ink -
	// cmyk / spot separation from a CPaintFill instead of WriteText's RGB.
	const PdfBasis basis = pageBasis(m, map);
	const double size = static_cast<double>(text.fontSize) * map.k;
	const ColorSlot ink = textFillSlot(ecs, entity, text, state);
	cxt->BT();
	applyOpacity(cxt, page, pdf, ink.a, ink.a, state);
	applySlot(cxt, page, pdf, ink, false, state);
	cxt->Tf(font, size);
	cxt->Tm(basis.a, basis.b, basis.c, basis.d, basis.e, basis.f);
	cxt->Tj(text.text);
	cxt->ET();
	if (text.underline || text.strikeThrough) {
		double advance = 0.0;
#if RIGKIT_HAS_VARFONT
		if (auto* face = faces.impl()->get(fontPath)) {
			constexpr float kRefEm = 64.f;
			advance = static_cast<double>(VarFont::CalcTextWidth(face, kRefEm, text.text.c_str()) *
										  (text.fontSize / kRefEm)) *
					  map.k;
		}
#endif
		if (advance <= 0.0) {
			advance = size * 0.5 * static_cast<double>(text.text.size());
		}
		if (text.tracking != 0.f && text.text.size() > 1) {
			advance += size * static_cast<double>(text.tracking / 1000.f) *
					   static_cast<double>(text.text.size() - 1);
		}
		const double thick = std::max(0.4, size * 0.06);
		applySlot(cxt, page, pdf, ink, true, state);
		if (text.underline) {
			strokeAlongBasis(cxt, basis, advance, -size * 0.12, thick);
		}
		if (text.strikeThrough) {
			strokeAlongBasis(cxt, basis, advance, size * 0.28, thick);
		}
	}
	if (clipped) {
		cxt->Q();
	}
}

} // namespace detail
} // namespace pdf
} // namespace rigkit
