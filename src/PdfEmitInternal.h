#pragma once

/**
 * @file
 * @brief Internal seam between PdfEmit translation units.
 * @details Forward-declares PDF-Writer types and hides VarFont behind an opaque
 * face cache so pure-data TUs (such as PdfEmitPreflight.cpp) never pull
 * PDF-Writer or VarFont headers.
 */

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <entt/entt.hpp>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "ColorIcc.h"
#include "InkSetup.h"
#include "PdfEmit.h"

class PDFPage;
class PDFUsedFont;
class PDFWriter;
class PageContentContext;

namespace rigkit {

class MEcs;

namespace ecs {
struct CColor;
struct CPage;
struct CSpatialFrame;
} // namespace ecs

namespace pdf {
namespace detail {

using PdfObjectId = unsigned long;
using SeparationCache = std::map<std::string, PdfObjectId>;
using OverprintCache = std::map<int, PdfObjectId>;
using OpacityCache = std::map<int, PdfObjectId>;

struct PageMap {
	double k = 1.0;
	double trimLeft = 0.0;
	double trimBottom = 0.0;
	double trimW = 0.0;
	double trimH = 0.0;
	/// Origin corner from sibling `rig.spatial.anchor` (offset only, never axis flip).
	int anchorPoint = 0;
	/// Vertical axis sense from root `rig.spatial.frame` (`+y` = PDF/PostScript, `-y` =
	/// screen/SVG).
	bool yUp = false;

	glm::dvec2 toPdf(glm::dvec2 page) const;
};

inline glm::dvec2 xform(const glm::mat4& m, float x, float y) {
	const glm::vec4 p = m * glm::vec4(x, y, 0.f, 1.f);
	return {p.x, p.y};
}

struct ColorSlot {
	bool on = false;
	bool spot = false;
	bool useCmyk = false;
	bool overprintFill = false;
	bool overprintStroke = false;
	std::string ink;
	float r = 0.f, g = 0.f, b = 0.f;
	float c = 0.f, m = 0.f, y = 0.f, k = 0.f;
	float a = 1.f;
};

struct PdfEmitState {
	/// Document Ink Manager rules (alias / to-process); null when none. Export-time only.
	const ecs::CInkSetup* inkSetup = nullptr;
	bool forceDeviceCmyk = false;
	bool tagUntaggedRgb = false;
	std::string srcIccPath;
	std::string dstIccPath;
	color::RenderingIntent intent = color::RenderingIntent::RelativeColorimetric;
	PdfObjectId policyRgbIccObject = 0;
	SeparationCache separations;
	OverprintCache overprints;
	OpacityCache opacities;
};

/// One output PDF page: a single leaf, or a spread of two or more leaves side by side
/// (left to right, same order and offsets as the page reader).
struct EmitSheet {
	std::vector<entt::entity> panels;
};

class TextFaceCache {
  public:
	TextFaceCache();
	~TextFaceCache();
	TextFaceCache(const TextFaceCache&) = delete;
	TextFaceCache& operator=(const TextFaceCache&) = delete;

	struct Impl;
	Impl* impl() const { return m_impl.get(); }

  private:
	std::unique_ptr<Impl> m_impl;
};

// PdfEmitPreflight.cpp (pure data — zero PDF-Writer or VarFont includes)
double unitToPoints(const std::string& unit);
bool wantsPdfX1a(const PdfExportOptions& opts);
bool wantsPdfX4(const PdfExportOptions& opts);
bool hidden(MEcs& ecs, entt::entity entity);
bool omittedByLayerTag(MEcs& ecs, entt::entity entity, const PdfExportOptions& opts);
glm::mat4 pageLocalMatrix(MEcs& ecs, entt::entity entity, entt::entity page);
std::string documentPacketRoot(MEcs& ecs);
std::string resolveFontAssetPath(const std::string& fontPath, const std::string& packetRoot);
const ecs::CSpatialFrame* findSpatialFrameFor(MEcs& ecs, entt::entity entity);
std::string resolvePageUnit(MEcs& ecs, entt::entity pageEntity, const ecs::CPage& page);
PageMap makePageMap(MEcs& ecs, entt::entity pageEntity, const ecs::CPage& page);
std::vector<entt::entity> collectExportPages(MEcs& ecs);
/// @param spreads Group leaves into the document's own spreads (`layout::documentSpreads`:
/// facing start side, keepWithNext chains, allPagesSpread cover wraps). A document with facing
/// off has no spreads of its own; it falls back to a lone first leaf, then verso|recto pairs.
std::vector<EmitSheet> buildSheets(MEcs& ecs, const std::vector<entt::entity>& pages,
								   bool spreads);
void collectTransparencyProblems(MEcs& ecs, const std::vector<entt::entity>& pages,
								 std::vector<PdfWriteProblem>& out);
void collectFontProblems(MEcs& ecs, const std::vector<entt::entity>& pages,
						 const PdfExportOptions& opts, std::vector<PdfWriteProblem>& out);

// PdfEmitPrimitives.cpp
void fromColor(ColorSlot& slot, const ecs::CColor& color, const PdfEmitState& state);
void forceSlotCmykFromRgb(ColorSlot& slot, const PdfEmitState& state);
void applyOpacity(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, float fillA,
				  float strokeA, PdfEmitState& state);
void applySlot(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ColorSlot& slot,
			   bool stroke, PdfEmitState& state);
void emitEntityPrimitives(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, MEcs& ecs,
						  entt::entity entity, const glm::mat4& m, const PageMap& map,
						  PdfEmitState& state);

// PdfEmitText.cpp
void emitEntityText(PDFWriter& pdf, PageContentContext* cxt, PDFPage* page, MEcs& ecs,
					entt::entity entity, const glm::mat4& m, const PageMap& map,
					PdfEmitState& state, entt::entity parentPage, TextFaceCache& faces);

// PdfEmitMarks.cpp
bool wantsMarks(const PdfExportOptions& opts);
void ensureMarkSlug(ecs::CPage& page, const PdfExportOptions& opts);
void setPageBoxes(PDFPage* pdfPage, const ecs::CPage& page, const PageMap& map);
void clipToPageBleed(PageContentContext* cxt, const PageMap& map, const ecs::CPage& page);
void clipToPageSlug(PageContentContext* cxt, const PageMap& map, const ecs::CPage& page);
void emitSpineMarks(PageContentContext* cxt, const PageMap& map, double leftTrimW, double bleedB,
					double bleedT, double offset, double length);
void emitPrinterMarks(PageContentContext* cxt, PDFWriter& pdf, const ecs::CPage& page,
					  const PageMap& map, const PdfExportOptions& opts, const std::string& info);

// PdfEmit.cpp
PdfObjectId writeIccProfile(PDFWriter& pdf, const std::string& path, int channels);

} // namespace detail
} // namespace pdf
} // namespace rigkit
