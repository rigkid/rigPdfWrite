#include "PdfEmitInternal.h"

#include <algorithm>
#include <filesystem>

#include "core/util/AppPaths.h"
#include "ecs/MEcs.h"

#include "CAnchor.h"
#include "CAssetRef.h"
#include "CColor.h"
#include "CDrawStyle.h"
#include "CPage.h"
#include "CProject.h"
#include "CRelationship.h"
#include "CSpatialFrame.h"
#include "CText.h"
#include "CTransform.h"
#include "DocumentEnvelope.h"
#include "LayoutLayers.h"
#include "LayoutOps.h"

namespace rigkit {
namespace pdf {
namespace detail {

static_assert(ecs::CAnchor::kPointTopLeft == 0, "PageMap::anchorPoint default mismatch");

double unitToPoints(const std::string& unit) {
	if (unit == "pt") {
		return 1.0;
	}
	if (unit == "mm") {
		return 72.0 / 25.4;
	}
	if (unit == "cm") {
		return 72.0 / 2.54;
	}
	if (unit == "m") {
		return 72.0 / 0.0254;
	}
	if (unit == "in") {
		return 72.0;
	}
	if (unit == "ft") {
		return 72.0 * 12.0;
	}
	// px and unknown: 1 user unit = 1 pt
	return 1.0;
}

glm::dvec2 PageMap::toPdf(glm::dvec2 page) const {
	double ox = trimLeft;
	double oy = trimBottom + trimH;
	switch (anchorPoint) {
	case ecs::CAnchor::kPointTopCenter:
		ox = trimLeft + trimW * 0.5;
		oy = trimBottom + trimH;
		break;
	case ecs::CAnchor::kPointTopRight:
		ox = trimLeft + trimW;
		oy = trimBottom + trimH;
		break;
	case ecs::CAnchor::kPointMiddleLeft:
		ox = trimLeft;
		oy = trimBottom + trimH * 0.5;
		break;
	case ecs::CAnchor::kPointCenter:
		ox = trimLeft + trimW * 0.5;
		oy = trimBottom + trimH * 0.5;
		break;
	case ecs::CAnchor::kPointMiddleRight:
		ox = trimLeft + trimW;
		oy = trimBottom + trimH * 0.5;
		break;
	case ecs::CAnchor::kPointBottomLeft:
		ox = trimLeft;
		oy = trimBottom;
		break;
	case ecs::CAnchor::kPointBottomCenter:
		ox = trimLeft + trimW * 0.5;
		oy = trimBottom;
		break;
	case ecs::CAnchor::kPointBottomRight:
		ox = trimLeft + trimW;
		oy = trimBottom;
		break;
	case ecs::CAnchor::kPointTopLeft:
	default:
		ox = trimLeft;
		oy = trimBottom + trimH;
		break;
	}
	const double x = page.x * k;
	const double y = page.y * k;
	return {ox + x, yUp ? (oy + y) : (oy - y)};
}

bool wantsPdfX1a(const PdfExportOptions& opts) {
	return opts.pdfX.find("X-1a") != std::string::npos;
}

bool wantsPdfX4(const PdfExportOptions& opts) {
	return opts.pdfX.find("X-4") != std::string::npos;
}

bool hidden(MEcs& ecs, entt::entity entity) {
	// Match the reader: document-layer visibility, Print Layer, and per-item CLayer.
	return !layout::layerVisible(ecs, entity) || !layout::documentLayerPrintable(ecs, entity);
}

bool omittedByLayerTag(MEcs& ecs, entt::entity entity, const PdfExportOptions& opts) {
	return layout::documentLayerHasAnyTag(ecs, entity, opts.omitLayerTags);
}

glm::mat4 pageLocalMatrix(MEcs& ecs, entt::entity entity, entt::entity page) {
	glm::mat4 m(1.0f);
	auto cur = entity;
	int guard = 0;
	while (cur != entt::null && cur != page && guard++ < 64) {
		if (ecs.hasComponent<ecs::CTransform>(cur)) {
			m = ecs.getComponent<ecs::CTransform>(cur).localMatrix() * m;
		}
		if (!ecs.hasComponent<ecs::CRelationship>(cur)) {
			break;
		}
		cur = ecs.getComponent<ecs::CRelationship>(cur).parent;
	}
	return m;
}

std::string documentPacketRoot(MEcs& ecs) {
	if (const ecs::CProject* project = project::documentProject(ecs.registry())) {
		if (!project->path.empty()) {
			return std::filesystem::path(project->path).parent_path().string();
		}
	}
	return {};
}

std::string resolveFontAssetPath(const std::string& fontPath, const std::string& packetRoot) {
	if (fontPath.empty()) {
		return {};
	}
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path p(fontPath);
	if (p.is_absolute() || fs::exists(p, ec)) {
		return p.string();
	}
	if (!packetRoot.empty()) {
		const fs::path underPacket = fs::path(packetRoot) / p;
		if (fs::exists(underPacket, ec)) {
			return underPacket.string();
		}
		const fs::path underData = fs::path(packetRoot) / "data" / p;
		if (fs::exists(underData, ec)) {
			return underData.string();
		}
	}
	const fs::path underFonts = fs::path(appPaths::getFontsDir()) / fontPath;
	if (fs::exists(underFonts, ec)) {
		return underFonts.string();
	}
	const fs::path withTtf = fs::path(appPaths::getFontsDir()) / (fontPath + ".ttf");
	if (fs::exists(withTtf, ec)) {
		return withTtf.string();
	}
	return fontPath;
}

const ecs::CSpatialFrame* findSpatialFrameFor(MEcs& ecs, entt::entity entity) {
	auto cur = entity;
	int guard = 0;
	while (cur != entt::null && guard++ < 64) {
		if (ecs.hasComponent<ecs::CSpatialFrame>(cur)) {
			return &ecs.getComponent<ecs::CSpatialFrame>(cur);
		}
		if (!ecs.hasComponent<ecs::CRelationship>(cur)) {
			break;
		}
		cur = ecs.getComponent<ecs::CRelationship>(cur).parent;
	}
	for (auto e : ecs.view<ecs::CSpatialFrame>()) {
		return &ecs.getComponent<ecs::CSpatialFrame>(e);
	}
	return nullptr;
}

std::string resolvePageUnit(MEcs& ecs, entt::entity pageEntity, const ecs::CPage& page) {
	if (!page.unit.empty()) {
		return page.unit;
	}
	if (const auto* frame = findSpatialFrameFor(ecs, pageEntity); frame && !frame->unit.empty()) {
		return frame->unit;
	}
	if (const ecs::CProject* doc = project::documentProject(ecs.registry())) {
		return doc->defaultUnit;
	}
	return std::string("in");
}

PageMap makePageMap(MEcs& ecs, entt::entity pageEntity, const ecs::CPage& page) {
	PageMap map;
	map.k = unitToPoints(page.unit);
	if (pageEntity != entt::null && ecs.hasComponent<ecs::CAnchor>(pageEntity)) {
		map.anchorPoint = ecs.getComponent<ecs::CAnchor>(pageEntity).point;
	}
	if (const auto* frame = findSpatialFrameFor(ecs, pageEntity)) {
		map.yUp = (frame->up == ecs::CSpatialFrame::kAxisPosY);
	}
	const double bleedL = static_cast<double>(page.bleedLeft) * map.k;
	const double bleedB = static_cast<double>(page.bleedBottom) * map.k;
	const double slugL = static_cast<double>(page.slugLeft) * map.k;
	const double slugB = static_cast<double>(page.slugBottom) * map.k;
	map.trimW = static_cast<double>(page.width) * map.k;
	map.trimH = static_cast<double>(page.height) * map.k;
	map.trimLeft = slugL + bleedL;
	map.trimBottom = slugB + bleedB;
	return map;
}

std::vector<entt::entity> collectExportPages(MEcs& ecs) {
	std::vector<entt::entity> pages;
	auto view = ecs.view<ecs::CPage>();
	for (auto entity : view) {
		if (ecs.getComponent<ecs::CPage>(entity).index < 0) {
			continue; // master sheets (A-Left / A-Right)
		}
		pages.push_back(entity);
	}
	std::sort(pages.begin(), pages.end(), [&](entt::entity a, entt::entity b) {
		return ecs.getComponent<ecs::CPage>(a).index < ecs.getComponent<ecs::CPage>(b).index;
	});
	return pages;
}

std::vector<EmitSheet> buildSheets(MEcs& ecs, const std::vector<entt::entity>& pages,
								   bool spreads) {
	std::vector<EmitSheet> sheets;
	if (pages.empty()) {
		return sheets;
	}
	if (!spreads) {
		for (auto e : pages) {
			sheets.push_back({{e}});
		}
		return sheets;
	}
	bool facingOn = false;
	int binding = 0;
	layout::documentFacing(ecs, facingOn, binding);
	if (facingOn) {
		// The document's spread model decides the grouping: the printer sheet matches
		// what the page reader shows (including 3+ leaf cover wraps).
		const auto exported = [&](entt::entity e) {
			return std::find(pages.begin(), pages.end(), e) != pages.end();
		};
		std::vector<entt::entity> placed;
		for (const auto& run : layout::documentSpreads(ecs)) {
			EmitSheet s;
			for (auto e : run) {
				if (exported(e)) {
					s.panels.push_back(e);
					placed.push_back(e);
				}
			}
			if (!s.panels.empty()) {
				sheets.push_back(std::move(s));
			}
		}
		// Anything the spread model skipped still prints, as its own sheet.
		for (auto e : pages) {
			if (std::find(placed.begin(), placed.end(), e) == placed.end()) {
				sheets.push_back({{e}});
			}
		}
		return sheets;
	}
	sheets.push_back({{pages.front()}});
	for (size_t i = 1; i < pages.size(); i += 2) {
		EmitSheet s;
		s.panels.push_back(pages[i]);
		if (i + 1 < pages.size()) {
			s.panels.push_back(pages[i + 1]);
		}
		sheets.push_back(std::move(s));
	}
	return sheets;
}

void collectTransparencyProblems(MEcs& ecs, const std::vector<entt::entity>& pages,
								 std::vector<PdfWriteProblem>& out) {
	auto directOnExportPage = [&](entt::entity e) {
		if (!ecs.hasComponent<ecs::CRelationship>(e)) {
			return false;
		}
		const auto parent = ecs.getComponent<ecs::CRelationship>(e).parent;
		for (auto page : pages) {
			if (parent == page) {
				return true;
			}
		}
		return false;
	};
	auto push = [&](const std::string& msg, entt::entity e, int pageIndex) {
		out.push_back({"transparency", msg, ecs.entityName(e), pageIndex});
	};
	for (auto e : ecs.getAllEntities()) {
		if (!directOnExportPage(e) || hidden(ecs, e)) {
			continue;
		}
		int pageIndex = -1;
		if (ecs.hasComponent<ecs::CRelationship>(e)) {
			const auto parent = ecs.getComponent<ecs::CRelationship>(e).parent;
			if (ecs.hasComponent<ecs::CPage>(parent)) {
				pageIndex = ecs.getComponent<ecs::CPage>(parent).index;
			}
		}
		if (ecs.hasComponent<ecs::CColor>(e)) {
			const auto& c = ecs.getComponent<ecs::CColor>(e);
			if (c.rgba.a < 0.999f) {
				push("vector colour opacity is not flattened for PDF/X-1a", e, pageIndex);
			}
		}
		if (ecs.hasComponent<ecs::CDrawStyle>(e)) {
			const auto& s = ecs.getComponent<ecs::CDrawStyle>(e);
			// Only a channel that paints can be transparent: a stroke-only
			// outline carries fillA 0 and prints no fill.
			if ((s.hasFill && s.fillA < 0.999f) || (s.hasStroke && s.strokeA < 0.999f)) {
				push("draw style opacity is not flattened for PDF/X-1a", e, pageIndex);
			}
		}
	}
}

void collectFontProblems(MEcs& ecs, const std::vector<entt::entity>& pages,
						 const PdfExportOptions& opts, std::vector<PdfWriteProblem>& out) {
	const std::string packetRoot = documentPacketRoot(ecs);
	for (auto pageEntity : pages) {
		const int pageIndex = ecs.getComponent<ecs::CPage>(pageEntity).index;
		for (const auto& paint : layout::spreadPaintsForPage(ecs, pageEntity, false)) {
			const auto entity = paint.entity;
			if (hidden(ecs, entity) || omittedByLayerTag(ecs, entity, opts) ||
				!ecs.hasComponent<ecs::CText>(entity)) {
				continue;
			}
			const auto& text = ecs.getComponent<ecs::CText>(entity);
			if (text.text.empty()) {
				continue;
			}
			const std::string name = ecs.entityName(entity);
			auto push = [&](const char* code, const std::string& message) {
				out.push_back(PdfWriteProblem{code, message, name, pageIndex});
			};
			if (text.font == entt::null || !ecs.hasComponent<ecs::CAssetRef>(text.font)) {
				push("missing_font", "text has no font asset");
				continue;
			}
			const auto& ref = ecs.getComponent<ecs::CAssetRef>(text.font);
			if (ref.path.empty()) {
				push("missing_font", "font asset has an empty path");
				continue;
			}
			std::string fontPath = resolveFontAssetPath(ref.path, packetRoot);
			if (fontPath.empty()) {
				fontPath = ref.path;
			}
			std::error_code existsEc;
			if (!std::filesystem::exists(fontPath, existsEc)) {
				push("missing_font", "font file not found: " + fontPath);
			}
		}
	}
}

} // namespace detail
} // namespace pdf
} // namespace rigkit
