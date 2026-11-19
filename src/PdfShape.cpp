#include "PdfShape.h"

#include "core/util/AppPaths.h"
#include "varfont_core.h"

#include <cmath>
#include <filesystem>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

namespace rigkit {
namespace pdf {
namespace {

struct DecomposeCtx {
	std::vector<GlyphPathCmd>* out = nullptr;
};

int moveTo(const FT_Vector* to, void* user) {
	auto* ctx = static_cast<DecomposeCtx*>(user);
	GlyphPathCmd cmd;
	cmd.type = GlyphPathCmd::Type::Move;
	cmd.x = static_cast<float>(to->x);
	cmd.y = static_cast<float>(to->y);
	ctx->out->push_back(cmd);
	return 0;
}

int lineTo(const FT_Vector* to, void* user) {
	auto* ctx = static_cast<DecomposeCtx*>(user);
	GlyphPathCmd cmd;
	cmd.type = GlyphPathCmd::Type::Line;
	cmd.x = static_cast<float>(to->x);
	cmd.y = static_cast<float>(to->y);
	ctx->out->push_back(cmd);
	return 0;
}

int conicTo(const FT_Vector* control, const FT_Vector* to, void* user) {
	auto* ctx = static_cast<DecomposeCtx*>(user);
	if (ctx->out->empty()) {
		return 0;
	}
	const GlyphPathCmd& prev = ctx->out->back();
	const float x0 = prev.x;
	const float y0 = prev.y;
	// Elevate quadratic to cubic: c1 = p0 + 2/3 (k-p0), c2 = p + 2/3 (k-p).
	const float kx = static_cast<float>(control->x);
	const float ky = static_cast<float>(control->y);
	const float px = static_cast<float>(to->x);
	const float py = static_cast<float>(to->y);
	GlyphPathCmd cmd;
	cmd.type = GlyphPathCmd::Type::Cubic;
	cmd.x1 = x0 + (2.f / 3.f) * (kx - x0);
	cmd.y1 = y0 + (2.f / 3.f) * (ky - y0);
	cmd.x2 = px + (2.f / 3.f) * (kx - px);
	cmd.y2 = py + (2.f / 3.f) * (ky - py);
	cmd.x = px;
	cmd.y = py;
	ctx->out->push_back(cmd);
	return 0;
}

int cubicTo(const FT_Vector* c1, const FT_Vector* c2, const FT_Vector* to, void* user) {
	auto* ctx = static_cast<DecomposeCtx*>(user);
	GlyphPathCmd cmd;
	cmd.type = GlyphPathCmd::Type::Cubic;
	cmd.x1 = static_cast<float>(c1->x);
	cmd.y1 = static_cast<float>(c1->y);
	cmd.x2 = static_cast<float>(c2->x);
	cmd.y2 = static_cast<float>(c2->y);
	cmd.x = static_cast<float>(to->x);
	cmd.y = static_cast<float>(to->y);
	ctx->out->push_back(cmd);
	return 0;
}

float axisValueFor(const ecs::CText& text, std::uint32_t tag, float fallback) {
	for (const ecs::FontAxisValue& av : text.axes) {
		if (av.tag == tag) {
			return av.value;
		}
	}
	return fallback;
}

} // namespace

void syncFaceFromText(VarFont::Face* face, const ecs::CText& text) {
	if (!face) {
		return;
	}
	VarFont::SetUseKerning(face, text.useKerning);
	if (VarFont::UsesHarfBuzz(face) || VarFont::HasGpos(face)) {
		VarFont::SetUseHarfBuzz(face, text.useKerning);
	}
	if (!text.features.empty()) {
		VarFont::SetFeaturesString(face, text.features.c_str());
	} else {
		VarFont::ClearAllFeatures(face);
	}

	VarFont::Axis* axes = VarFont::GetAxes(face);
	const int n = VarFont::GetAxisCount(face);
	if (axes && n > 0) {
		for (int i = 0; i < n; ++i) {
			axes[i].Value = axisValueFor(text, axes[i].Tag, axes[i].Default);
		}
	}
	// PDF has no GPU morph: always re-instance FreeType so outlines match POD.
	VarFont::ApplyAxes(face, false);
}

std::string resolveFontPath(const std::string& fontPath, const std::string& packetRoot) {
	// Same search order as layout::resolveFontFilePath (packet + host fonts).
	if (fontPath.empty()) {
		return {};
	}
	namespace fs = std::filesystem;
	fs::path p(fontPath);
	if (p.is_absolute() || fs::exists(p)) {
		return p.string();
	}
	if (!packetRoot.empty()) {
		const fs::path underPacket = fs::path(packetRoot) / p;
		if (fs::exists(underPacket)) {
			return underPacket.string();
		}
		const fs::path underData = fs::path(packetRoot) / "data" / p;
		if (fs::exists(underData)) {
			return underData.string();
		}
	}
	const fs::path underFonts = fs::path(AppPaths::getFontsDir()) / fontPath;
	if (fs::exists(underFonts)) {
		return underFonts.string();
	}
	const fs::path withTtf = fs::path(AppPaths::getFontsDir()) / (fontPath + ".ttf");
	if (fs::exists(withTtf)) {
		return withTtf.string();
	}
	return fontPath;
}

bool layoutText(VarFont::Face* face, const ecs::CText& text, float emPx,
				std::vector<VarFont::PlacedGlyph>& out) {
	out.clear();
	if (!face || text.text.empty() || emPx <= 0.f) {
		return false;
	}
	syncFaceFromText(face, text);
	VarFont::LayoutGlyphs(face, text.text.c_str(), emPx, 0.f, 0.f, out);
	if (text.tracking != 0.f && out.size() > 1) {
		const float extra = emPx * (text.tracking / 1000.f);
		for (size_t i = 1; i < out.size(); ++i) {
			out[i].x += extra * static_cast<float>(i);
		}
	}
	return !out.empty();
}

bool needsOutlineEmit(VarFont::Face* face, const ecs::CText& text) {
	if (!face) {
		return false;
	}
	if (text.tracking != 0.f || !text.features.empty()) {
		return true;
	}
	VarFont::Axis* axes = VarFont::GetAxes(face);
	const int n = VarFont::GetAxisCount(face);
	if (!axes || n <= 0) {
		return false;
	}
	constexpr float kEps = 0.5f;
	for (int i = 0; i < n; ++i) {
		const float v = axisValueFor(text, axes[i].Tag, axes[i].Default);
		if (std::fabs(v - axes[i].Default) > kEps) {
			return true;
		}
	}
	return false;
}

bool glyphOutline(VarFont::Face* face, std::uint32_t glyphIndex, std::vector<GlyphPathCmd>& out) {
	out.clear();
	FT_Face ft = static_cast<FT_Face>(VarFont::GetFtFace(face));
	if (!ft || glyphIndex == 0) {
		return false;
	}
	if (FT_Load_Glyph(ft, glyphIndex, FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING | FT_LOAD_NO_SCALE) !=
		0) {
		return false;
	}
	if (ft->glyph->format != FT_GLYPH_FORMAT_OUTLINE) {
		return false;
	}
	DecomposeCtx ctx;
	ctx.out = &out;
	static const FT_Outline_Funcs kFuncs = {moveTo, lineTo, conicTo, cubicTo, 0, 0};
	if (FT_Outline_Decompose(&ft->glyph->outline, &kFuncs, &ctx) != 0) {
		out.clear();
		return false;
	}
	if (!out.empty() && out.back().type != GlyphPathCmd::Type::Close) {
		GlyphPathCmd close;
		close.type = GlyphPathCmd::Type::Close;
		out.push_back(close);
	}
	return !out.empty();
}

float faceUnitsPerEm(VarFont::Face* face) {
	FT_Face ft = static_cast<FT_Face>(VarFont::GetFtFace(face));
	if (!ft || ft->units_per_EM <= 0) {
		return 1000.f;
	}
	return static_cast<float>(ft->units_per_EM);
}

float faceAscenderPx(VarFont::Face* face, float emPx) {
	return VarFont::CalcAscenderPx(face, emPx);
}

} // namespace pdf
} // namespace rigkit
