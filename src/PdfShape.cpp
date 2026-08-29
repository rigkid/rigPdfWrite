#include "PdfShape.h"

#include "core/util/AppPaths.h"
#include "varfont_core.h"

#include <filesystem>

namespace rigkit {
namespace pdf {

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
	if (!axes || n <= 0) {
		return;
	}
	for (int i = 0; i < n; ++i) {
		float v = axes[i].Default;
		for (const ecs::FontAxisValue& av : text.axes) {
			if (av.tag == axes[i].Tag) {
				v = av.value;
				break;
			}
		}
		axes[i].Value = v;
	}
	if (!VarFont::MorphEnabled(face)) {
		VarFont::ApplyAxes(face, false);
	}
}

std::string resolveFontPath(const std::string& fontPath) {
	if (fontPath.empty()) {
		return {};
	}
	namespace fs = std::filesystem;
	fs::path p(fontPath);
	if (p.is_absolute() || fs::exists(p)) {
		return p.string();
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

} // namespace pdf
} // namespace rigkit
