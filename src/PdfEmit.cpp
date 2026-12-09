#include "PdfEmit.h"

#include "ecs/MEcs.h"
#include "CAnchor.h"
#include "CAssetRef.h"
#include "CColor.h"
#include "CDrawStyle.h"
#include "CEllipse.h"
#include "CImageFit.h"
#include "CLayer.h"
#include "CLayout.h"
#include "CLine.h"
#include "CPage.h"
#include "CPath.h"
#include "CProject.h"
#include "CRectangle.h"
#include "CRelationship.h"
#include "CSpatialFrame.h"
#include "CText.h"
#include "CTransform.h"
#include "ColorConvert.h"
#include "ColorIcc.h"
#include "DocumentEnvelope.h"
#include "Image.h"
#include "LayoutCompose.h"
#include "LayoutLayers.h"
#include "LayoutOps.h"
#include "Rigz.h"

#include "AbstractContentContext.h"
#include "DictionaryContext.h"
#include "DocumentContextExtenderAdapter.h"
#include "InfoDictionary.h"
#include "JPEGImageHandler.h"
#include "ObjectsContext.h"
#include "PDFPage.h"
#include "PDFRectangle.h"
#include "PDFStream.h"
#include "PDFTextString.h"
#include "PDFUsedFont.h"
#include "PDFWriter.h"
#include "PageContentContext.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <spdlog/spdlog.h>
#include <string>
#include <vector>

#if RIGKIT_HAS_VARFONT
#include "PdfShape.h"
#include "varfont_core.h"
#endif

namespace rigkit {
namespace pdf {
namespace {

constexpr double kKappa = 0.5522847498307936;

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

struct PageMap {
	double k = 1.0;
	double trimLeft = 0.0;
	double trimBottom = 0.0;
	double trimW = 0.0;
	double trimH = 0.0;
	/// Origin corner from sibling `rig.spatial.anchor` (offset only, never axis flip).
	int anchorPoint = ecs::CAnchor::kPointTopLeft;
	/// Vertical axis sense from root `rig.spatial.frame` (`+y` = PDF/PostScript, `-y` =
	/// screen/SVG).
	bool yUp = false;

	glm::dvec2 toPdf(glm::dvec2 page) const {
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
};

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

glm::mat4 shiftPageMatrix(float dx) {
	glm::mat4 m(1.f);
	m[3][0] = -dx;
	return m;
}

void clipToPageBleed(PageContentContext* cxt, const PageMap& map, const ecs::CPage& page) {
	if (!cxt) {
		return;
	}
	const double bleedL = static_cast<double>(page.bleedLeft) * map.k;
	const double bleedR = static_cast<double>(page.bleedRight) * map.k;
	const double bleedB = static_cast<double>(page.bleedBottom) * map.k;
	const double bleedT = static_cast<double>(page.bleedTop) * map.k;
	const double x0 = map.trimLeft - bleedL;
	const double y0 = map.trimBottom - bleedB;
	const double x1 = map.trimLeft + map.trimW + bleedR;
	const double y1 = map.trimBottom + map.trimH + bleedT;
	cxt->q();
	cxt->m(x0, y0);
	cxt->l(x1, y0);
	cxt->l(x1, y1);
	cxt->l(x0, y1);
	cxt->h();
	cxt->W();
	cxt->n();
}

bool hidden(MEcs& ecs, entt::entity entity) {
	// Match the reader: document-layer visibility and per-item CLayer.
	return !layout::layerVisible(ecs, entity);
}

bool omittedByLayerTag(MEcs& ecs, entt::entity entity, const PdfExportOptions& opts) {
	return layout::documentLayerHasAnyTag(ecs, entity, opts.omitLayerTags);
}

glm::dvec2 xform(const glm::mat4& m, float x, float y) {
	const glm::vec4 p = m * glm::vec4(x, y, 0.f, 1.f);
	return {p.x, p.y};
}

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

int pdfCap(ecs::CDrawStyle::StrokeCap cap) {
	switch (cap) {
	case ecs::CDrawStyle::StrokeCap::Round:
		return 1;
	case ecs::CDrawStyle::StrokeCap::Square:
		return 2;
	default:
		return 0;
	}
}

int pdfJoin(ecs::CDrawStyle::StrokeJoin join) {
	switch (join) {
	case ecs::CDrawStyle::StrokeJoin::Round:
		return 1;
	case ecs::CDrawStyle::StrokeJoin::Bevel:
		return 2;
	default:
		return 0;
	}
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

struct ResolvedStyle {
	ColorSlot fill;
	ColorSlot stroke;
	float strokeWidth = 1.f;
	ecs::CDrawStyle::StrokeCap strokeCap = ecs::CDrawStyle::StrokeCap::Butt;
	ecs::CDrawStyle::StrokeJoin strokeJoin = ecs::CDrawStyle::StrokeJoin::Miter;
	std::vector<float> dashPattern;
	float dashOffset = 0.f;
};

using SeparationCache = std::map<std::string, ObjectIDType>;
using OverprintCache = std::map<int, ObjectIDType>;
using OpacityCache = std::map<int, ObjectIDType>;

bool wantsPdfX1a(const PdfExportOptions& opts) {
	return opts.pdfX.find("X-1a") != std::string::npos;
}

bool wantsPdfX4(const PdfExportOptions& opts) {
	return opts.pdfX.find("X-4") != std::string::npos;
}

// Colour policy for the duration of writeFile (PDF/X-1a / X-4).
thread_local bool gForceDeviceCmyk = false;
thread_local bool gTagUntaggedRgb = false;
thread_local bool gRefuseVectorTransparency = false;
thread_local std::string gSrcIccPath;
thread_local std::string gDstIccPath;
thread_local color::RenderingIntent gIntent = color::RenderingIntent::RelativeColorimetric;
thread_local ObjectIDType gPolicyRgbIccObject = 0;

ObjectIDType writeIccProfile(PDFWriter& pdf, const std::string& path, int channels);

glm::vec4 convertRgbSlotToCmyk(float r, float g, float b) {
	return color::rgbToCmykIcc(glm::vec3(r, g, b), gSrcIccPath, gDstIccPath, gIntent);
}

ObjectIDType ensurePolicyRgbIcc(PDFWriter& pdf) {
	if (gPolicyRgbIccObject != 0) {
		return gPolicyRgbIccObject;
	}
	if (gSrcIccPath.empty()) {
		return 0;
	}
	gPolicyRgbIccObject = writeIccProfile(pdf, gSrcIccPath, 3);
	return gPolicyRgbIccObject;
}

bool extensionIsJpeg(const std::string& path) {
	std::string lower = std::filesystem::path(path).extension().string();
	std::transform(lower.begin(), lower.end(), lower.begin(),
				   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return lower == ".jpg" || lower == ".jpeg" || lower == ".jpe";
}

bool jpegIsDeviceCmyk(PDFWriter& pdf, const std::string& path) {
	if (!extensionIsJpeg(path)) {
		return false;
	}
	const auto info = pdf.GetDocumentContext().GetJPEGImageHandler().RetrieveImageInformation(path);
	return info.first && info.second.ColorComponentsCount == 4;
}

bool extensionIsTiff(const std::string& path) {
	std::string lower = std::filesystem::path(path).extension().string();
	std::transform(lower.begin(), lower.end(), lower.begin(),
				   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return lower == ".tif" || lower == ".tiff";
}

/** PhotometricInterpretation 5 = Separated (CMYK) in classic TIFF. */
bool tiffIsDeviceCmyk(const std::string& path) {
	if (!extensionIsTiff(path)) {
		return false;
	}
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return false;
	}
	unsigned char bo[2] = {};
	in.read(reinterpret_cast<char*>(bo), 2);
	if (in.gcount() != 2) {
		return false;
	}
	const bool le = bo[0] == 'I' && bo[1] == 'I';
	const bool be = bo[0] == 'M' && bo[1] == 'M';
	if (!le && !be) {
		return false;
	}
	auto u16 = [&](const unsigned char* p) -> std::uint16_t {
		return le ? static_cast<std::uint16_t>(p[0] | (p[1] << 8))
				  : static_cast<std::uint16_t>((p[0] << 8) | p[1]);
	};
	auto u32 = [&](const unsigned char* p) -> std::uint32_t {
		return le ? static_cast<std::uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24))
				  : static_cast<std::uint32_t>((p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]);
	};
	unsigned char magic[2] = {};
	in.read(reinterpret_cast<char*>(magic), 2);
	if (u16(magic) != 42) {
		return false;
	}
	unsigned char ifdOff[4] = {};
	in.read(reinterpret_cast<char*>(ifdOff), 4);
	const auto off = u32(ifdOff);
	in.seekg(static_cast<std::streamoff>(off), std::ios::beg);
	unsigned char countB[2] = {};
	in.read(reinterpret_cast<char*>(countB), 2);
	const auto count = u16(countB);
	for (std::uint16_t i = 0; i < count; ++i) {
		unsigned char ent[12] = {};
		in.read(reinterpret_cast<char*>(ent), 12);
		if (in.gcount() != 12) {
			return false;
		}
		if (u16(ent) == 262) { // PhotometricInterpretation
			const auto typ = u16(ent + 2);
			const auto n = u32(ent + 4);
			if (n < 1) {
				return false;
			}
			std::uint32_t value = 0;
			if (typ == 3 && n == 1) { // SHORT
				value = u16(ent + 8);
			} else if (typ == 4 && n == 1) { // LONG
				value = u32(ent + 8);
			} else {
				return false;
			}
			return value == 5; // Separated / CMYK
		}
	}
	return false;
}

bool imageIsDeviceCmyk(PDFWriter& pdf, const std::string& path) {
	return jpegIsDeviceCmyk(pdf, path) || tiffIsDeviceCmyk(path);
}

void rgbaToRgb8(const rig::pixel::Raster& raster, std::vector<std::uint8_t>& rgb,
				std::vector<std::uint8_t>& alpha, bool* hasTranslucent) {
	const size_t n = static_cast<size_t>(raster.width) * static_cast<size_t>(raster.height);
	rgb.resize(n * 3);
	alpha.clear();
	bool translucent = false;
	for (size_t i = 0; i < n; ++i) {
		const unsigned char* p = raster.rgba.data() + i * 4;
		rgb[i * 3 + 0] = p[0];
		rgb[i * 3 + 1] = p[1];
		rgb[i * 3 + 2] = p[2];
		if (p[3] < 255) {
			translucent = true;
		}
	}
	if (translucent) {
		alpha.resize(n);
		for (size_t i = 0; i < n; ++i) {
			alpha[i] = raster.rgba[i * 4 + 3];
		}
	}
	if (hasTranslucent) {
		*hasTranslucent = translucent;
	}
}

bool rgb8ToCmyk8Print(const std::vector<std::uint8_t>& rgb, std::vector<std::uint8_t>& cmyk) {
	const size_t pixels = rgb.size() / 3;
	if (pixels == 0) {
		return false;
	}
	cmyk.resize(pixels * 4);
	if (color::convertRgb8ToCmyk8(rgb.data(), pixels, cmyk.data(), gSrcIccPath, gDstIccPath,
								  gIntent)) {
		return true;
	}
	for (size_t i = 0; i < pixels; ++i) {
		const glm::vec4 c =
			color::rgbToCmyk({rgb[i * 3] / 255.f, rgb[i * 3 + 1] / 255.f, rgb[i * 3 + 2] / 255.f});
		cmyk[i * 4 + 0] = static_cast<std::uint8_t>(std::lround(c.x * 255.f));
		cmyk[i * 4 + 1] = static_cast<std::uint8_t>(std::lround(c.y * 255.f));
		cmyk[i * 4 + 2] = static_cast<std::uint8_t>(std::lround(c.z * 255.f));
		cmyk[i * 4 + 3] = static_cast<std::uint8_t>(std::lround(c.w * 255.f));
	}
	return true;
}

ObjectIDType writeRawImageXObject(PDFWriter& pdf, int width, int height, int components,
								  const std::uint8_t* samples, size_t sampleBytes,
								  ObjectIDType colorSpaceObject, bool deviceCmyk, bool deviceGray,
								  ObjectIDType softMask) {
	ObjectsContext& oc = pdf.GetObjectsContext();
	const ObjectIDType id = oc.StartNewIndirectObject();
	DictionaryContext* dict = oc.StartDictionary();
	dict->WriteKey("Type");
	dict->WriteNameValue("XObject");
	dict->WriteKey("Subtype");
	dict->WriteNameValue("Image");
	dict->WriteKey("Width");
	dict->WriteIntegerValue(width);
	dict->WriteKey("Height");
	dict->WriteIntegerValue(height);
	dict->WriteKey("BitsPerComponent");
	dict->WriteIntegerValue(8);
	dict->WriteKey("ColorSpace");
	if (colorSpaceObject != 0) {
		oc.StartArray();
		oc.WriteName("ICCBased");
		oc.WriteNewIndirectObjectReference(colorSpaceObject);
		oc.EndArray();
	} else if (deviceCmyk) {
		dict->WriteNameValue("DeviceCMYK");
	} else if (deviceGray) {
		dict->WriteNameValue("DeviceGray");
	} else {
		dict->WriteNameValue("DeviceRGB");
	}
	if (softMask != 0) {
		dict->WriteKey("SMask");
		dict->WriteNewObjectReferenceValue(softMask);
	}
	(void)components;
	PDFStream* stream = oc.StartPDFStream(dict);
	stream->GetWriteStream()->Write(reinterpret_cast<const IOBasicTypes::Byte*>(samples),
									static_cast<IOBasicTypes::LongBufferSizeType>(sampleBytes));
	oc.EndPDFStream(stream);
	oc.EndIndirectObject();
	return id;
}

void drawImageXObject(PageContentContext* cxt, PDFPage* page, ObjectIDType imageId,
					  const glm::dvec2& cBl, const glm::dvec2& cBr, const glm::dvec2& cTl) {
	const std::string name = page->GetResourcesDictionary().AddImageXObjectMapping(imageId);
	cxt->q();
	cxt->cm(cBr.x - cBl.x, cBr.y - cBl.y, cTl.x - cBl.x, cTl.y - cBl.y, cBl.x, cBl.y);
	cxt->Do(name);
	cxt->Q();
}

void fromColor(ColorSlot& slot, const ecs::CColor& color) {
	slot.on = true;
	slot.r = color.rgba.r;
	slot.g = color.rgba.g;
	slot.b = color.rgba.b;
	slot.a = color.rgba.a;
	slot.c = color.cmyk.x;
	slot.m = color.cmyk.y;
	slot.y = color.cmyk.z;
	slot.k = color.cmyk.w;
	slot.useCmyk = (color.cmyk.x + color.cmyk.y + color.cmyk.z + color.cmyk.w) > 0.f;
	if (gForceDeviceCmyk && !slot.useCmyk && color.ink.empty()) {
		const glm::vec4 cmyk = convertRgbSlotToCmyk(slot.r, slot.g, slot.b);
		slot.c = cmyk.x;
		slot.m = cmyk.y;
		slot.y = cmyk.z;
		slot.k = cmyk.w;
		slot.useCmyk = true;
	}
	slot.ink = color.ink;
	slot.spot = !color.ink.empty();
	slot.overprintFill = color.overprintFill;
	slot.overprintStroke = color.overprintStroke;
}

void forceSlotCmykFromRgb(ColorSlot& slot) {
	if (!gForceDeviceCmyk || slot.useCmyk || slot.spot) {
		return;
	}
	const glm::vec4 cmyk = convertRgbSlotToCmyk(slot.r, slot.g, slot.b);
	slot.c = cmyk.x;
	slot.m = cmyk.y;
	slot.y = cmyk.z;
	slot.k = cmyk.w;
	slot.useCmyk = true;
}

/// Text ink: CText.rgba is the screen value; a CPaintFill on the same entity
/// upgrades it to the paint's exact cmyk / separation, matching shape fills.
ColorSlot textFillSlot(MEcs& ecs, entt::entity entity, const ecs::CText& text) {
	ColorSlot slot;
	slot.on = true;
	slot.r = std::clamp(text.rgba.r, 0.f, 1.f);
	slot.g = std::clamp(text.rgba.g, 0.f, 1.f);
	slot.b = std::clamp(text.rgba.b, 0.f, 1.f);
	slot.a = std::clamp(text.rgba.a, 0.f, 1.f);
	if (ecs.hasComponent<ecs::CPaintFill>(entity)) {
		const auto paint = ecs.getComponent<ecs::CPaintFill>(entity).paint;
		if (paint != entt::null && ecs.hasComponent<ecs::CColor>(paint)) {
			fromColor(slot, ecs.getComponent<ecs::CColor>(paint));
		}
	}
	forceSlotCmykFromRgb(slot);
	return slot;
}

ResolvedStyle resolveStyle(MEcs& ecs, entt::entity entity) {
	ResolvedStyle out;
	if (ecs.hasComponent<ecs::CDrawStyle>(entity)) {
		const auto& s = ecs.getComponent<ecs::CDrawStyle>(entity);
		out.fill.on = s.hasFill;
		out.fill.r = s.fillR;
		out.fill.g = s.fillG;
		out.fill.b = s.fillB;
		out.fill.a = s.fillA;
		out.stroke.on = s.hasStroke;
		out.stroke.r = s.strokeR;
		out.stroke.g = s.strokeG;
		out.stroke.b = s.strokeB;
		out.stroke.a = s.strokeA;
		out.strokeWidth = s.strokeWidth;
		out.strokeCap = s.strokeCap;
		out.strokeJoin = s.strokeJoin;
		out.dashPattern = s.dashPattern;
		out.dashOffset = s.dashOffset;
	}
	if (ecs.hasComponent<ecs::CPaintFill>(entity)) {
		const auto paint = ecs.getComponent<ecs::CPaintFill>(entity).paint;
		if (paint != entt::null && ecs.hasComponent<ecs::CColor>(paint)) {
			fromColor(out.fill, ecs.getComponent<ecs::CColor>(paint));
		}
	}
	if (ecs.hasComponent<ecs::CPaintStroke>(entity)) {
		const auto& stroke = ecs.getComponent<ecs::CPaintStroke>(entity);
		out.strokeWidth = stroke.width;
		if (stroke.paint != entt::null && ecs.hasComponent<ecs::CColor>(stroke.paint)) {
			fromColor(out.stroke, ecs.getComponent<ecs::CColor>(stroke.paint));
		}
	}
	forceSlotCmykFromRgb(out.fill);
	forceSlotCmykFromRgb(out.stroke);
	return out;
}

ObjectIDType ensureSeparation(PDFWriter& pdf, const ColorSlot& slot, SeparationCache& cache) {
	const auto it = cache.find(slot.ink);
	if (it != cache.end()) {
		return it->second;
	}
	ObjectsContext& oc = pdf.GetObjectsContext();
	const ObjectIDType id = oc.StartNewIndirectObject();
	oc.StartArray();
	oc.WriteName("Separation");
	oc.WriteName(slot.ink);
	DictionaryContext* fn = nullptr;
	if (slot.useCmyk) {
		oc.WriteName("DeviceCMYK");
		fn = oc.StartDictionary();
		fn->WriteKey("FunctionType");
		fn->WriteIntegerValue(2);
		fn->WriteKey("Domain");
		oc.StartArray();
		oc.WriteDouble(0);
		oc.WriteDouble(1);
		oc.EndArray();
		fn->WriteKey("Range");
		oc.StartArray();
		for (int i = 0; i < 4; ++i) {
			oc.WriteDouble(0);
			oc.WriteDouble(1);
		}
		oc.EndArray();
		fn->WriteKey("C0");
		oc.StartArray();
		oc.WriteDouble(0);
		oc.WriteDouble(0);
		oc.WriteDouble(0);
		oc.WriteDouble(0);
		oc.EndArray();
		fn->WriteKey("C1");
		oc.StartArray();
		oc.WriteDouble(slot.c);
		oc.WriteDouble(slot.m);
		oc.WriteDouble(slot.y);
		oc.WriteDouble(slot.k);
		oc.EndArray();
		fn->WriteKey("N");
		fn->WriteDoubleValue(1);
	} else {
		oc.WriteName("DeviceRGB");
		fn = oc.StartDictionary();
		fn->WriteKey("FunctionType");
		fn->WriteIntegerValue(2);
		fn->WriteKey("Domain");
		oc.StartArray();
		oc.WriteDouble(0);
		oc.WriteDouble(1);
		oc.EndArray();
		fn->WriteKey("Range");
		oc.StartArray();
		for (int i = 0; i < 3; ++i) {
			oc.WriteDouble(0);
			oc.WriteDouble(1);
		}
		oc.EndArray();
		fn->WriteKey("C0");
		oc.StartArray();
		oc.WriteDouble(0);
		oc.WriteDouble(0);
		oc.WriteDouble(0);
		oc.EndArray();
		fn->WriteKey("C1");
		oc.StartArray();
		oc.WriteDouble(slot.r);
		oc.WriteDouble(slot.g);
		oc.WriteDouble(slot.b);
		oc.EndArray();
		fn->WriteKey("N");
		fn->WriteDoubleValue(1);
	}
	oc.EndDictionary(fn);
	oc.EndArray(eTokenSeparatorEndLine);
	oc.EndIndirectObject();
	cache.emplace(slot.ink, id);
	return id;
}

ObjectIDType ensureOverprint(PDFWriter& pdf, bool opFill, bool opStroke, OverprintCache& cache) {
	const int key = (opFill ? 1 : 0) | (opStroke ? 2 : 0);
	const auto it = cache.find(key);
	if (it != cache.end()) {
		return it->second;
	}
	ObjectsContext& oc = pdf.GetObjectsContext();
	const ObjectIDType id = oc.StartNewIndirectObject();
	DictionaryContext* dict = oc.StartDictionary();
	dict->WriteKey("Type");
	dict->WriteNameValue("ExtGState");
	dict->WriteKey("op");
	dict->WriteBooleanValue(opFill);
	dict->WriteKey("OP");
	dict->WriteBooleanValue(opStroke);
	dict->WriteKey("OPM");
	dict->WriteIntegerValue(1);
	oc.EndDictionary(dict);
	oc.EndIndirectObject();
	cache.emplace(key, id);
	return id;
}

ObjectIDType ensureOpacity(PDFWriter& pdf, float fillA, float strokeA, OpacityCache& cache) {
	const int key = (static_cast<int>(std::lround(std::clamp(fillA, 0.f, 1.f) * 1000.f)) << 16) |
					static_cast<int>(std::lround(std::clamp(strokeA, 0.f, 1.f) * 1000.f));
	const auto it = cache.find(key);
	if (it != cache.end()) {
		return it->second;
	}
	ObjectsContext& oc = pdf.GetObjectsContext();
	const ObjectIDType id = oc.StartNewIndirectObject();
	DictionaryContext* dict = oc.StartDictionary();
	dict->WriteKey("Type");
	dict->WriteNameValue("ExtGState");
	dict->WriteKey("ca");
	dict->WriteDoubleValue(static_cast<double>(std::clamp(fillA, 0.f, 1.f)));
	dict->WriteKey("CA");
	dict->WriteDoubleValue(static_cast<double>(std::clamp(strokeA, 0.f, 1.f)));
	oc.EndDictionary(dict);
	oc.EndIndirectObject();
	cache.emplace(key, id);
	return id;
}

void applyOpacity(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, float fillA,
				  float strokeA, OpacityCache& overs) {
	if (!cxt || !page) {
		return;
	}
	const float fa = std::clamp(fillA, 0.f, 1.f);
	const float sa = std::clamp(strokeA, 0.f, 1.f);
	if (fa >= 0.999f && sa >= 0.999f) {
		return;
	}
	// X-1a refuses vector opacity before write; live ca/CA for everything else (X-4 / POD).
	if (gForceDeviceCmyk) {
		return;
	}
	const ObjectIDType id = ensureOpacity(pdf, fa, sa, overs);
	cxt->gs(page->GetResourcesDictionary().AddExtGStateMapping(id));
}

void applySlot(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ColorSlot& slot,
			   bool stroke, SeparationCache& cache) {
	if (!slot.on) {
		return;
	}
	if (slot.spot) {
		const ObjectIDType id = ensureSeparation(pdf, slot, cache);
		const std::string res = page->GetResourcesDictionary().AddColorSpaceMapping(id);
		double tint = 1.0;
		if (stroke) {
			cxt->CS(res);
			cxt->SCN(&tint, 1);
		} else {
			cxt->cs(res);
			cxt->scn(&tint, 1);
		}
		return;
	}
	if (slot.useCmyk) {
		if (stroke) {
			cxt->K(slot.c, slot.m, slot.y, slot.k);
		} else {
			cxt->k(slot.c, slot.m, slot.y, slot.k);
		}
		return;
	}
	if (stroke) {
		cxt->RG(slot.r, slot.g, slot.b);
	} else {
		cxt->rg(slot.r, slot.g, slot.b);
	}
}

void applyStyle(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ResolvedStyle& style,
				double widthScale, SeparationCache& seps, OverprintCache& overs,
				OpacityCache& opacities) {
	const bool opFill = style.fill.on && style.fill.overprintFill;
	const bool opStroke = style.stroke.on && style.stroke.overprintStroke;
	if (opFill || opStroke) {
		const ObjectIDType id = ensureOverprint(pdf, opFill, opStroke, overs);
		cxt->gs(page->GetResourcesDictionary().AddExtGStateMapping(id));
	}
	applyOpacity(cxt, page, pdf, style.fill.on ? style.fill.a : 1.f,
				 style.stroke.on ? style.stroke.a : 1.f, opacities);
	applySlot(cxt, page, pdf, style.fill, false, seps);
	if (style.stroke.on) {
		applySlot(cxt, page, pdf, style.stroke, true, seps);
		cxt->w(static_cast<double>(style.strokeWidth) * widthScale);
		cxt->J(pdfCap(style.strokeCap));
		cxt->j(pdfJoin(style.strokeJoin));
		if (!style.dashPattern.empty()) {
			std::vector<double> dash;
			dash.reserve(style.dashPattern.size());
			for (float d : style.dashPattern) {
				dash.push_back(static_cast<double>(d) * widthScale);
			}
			cxt->d(dash.data(), static_cast<int>(dash.size()),
				   static_cast<double>(style.dashOffset) * widthScale);
		} else {
			cxt->d(nullptr, 0, 0.0);
		}
	}
}

void paint(PageContentContext* cxt, const ResolvedStyle& style, bool evenOdd = false) {
	if (style.fill.on && style.stroke.on) {
		evenOdd ? cxt->BStar() : cxt->B();
	} else if (style.fill.on) {
		evenOdd ? cxt->fStar() : cxt->f();
	} else if (style.stroke.on) {
		cxt->S();
	} else {
		cxt->n();
	}
}

double widthScale(const glm::mat4& m, double k) {
	const float sx = glm::length(glm::vec2(m[0][0], m[0][1]));
	return k * static_cast<double>(sx > 0.f ? sx : 1.f);
}

void emitPath(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ecs::CPath& path,
			  const glm::mat4& m, const PageMap& map, const ResolvedStyle* style,
			  SeparationCache& seps, OverprintCache& overs, OpacityCache& opacities) {
	if (path.empty()) {
		return;
	}
	if (style) {
		applyStyle(cxt, page, pdf, *style, widthScale(m, map.k), seps, overs, opacities);
	}
	glm::dvec2 last{0, 0};
	bool have = false;
	for (const auto& cmd : path.commands) {
		using Cmd = ecs::CPath::Cmd;
		switch (cmd.type) {
		case Cmd::MoveTo: {
			const auto p = map.toPdf(xform(m, cmd.p.x, cmd.p.y));
			cxt->m(p.x, p.y);
			last = {cmd.p.x, cmd.p.y};
			have = true;
			break;
		}
		case Cmd::LineTo: {
			const auto p = map.toPdf(xform(m, cmd.p.x, cmd.p.y));
			cxt->l(p.x, p.y);
			last = {cmd.p.x, cmd.p.y};
			have = true;
			break;
		}
		case Cmd::CubicTo: {
			const auto c1 = map.toPdf(xform(m, cmd.c1.x, cmd.c1.y));
			const auto c2 = map.toPdf(xform(m, cmd.c2.x, cmd.c2.y));
			const auto p = map.toPdf(xform(m, cmd.p.x, cmd.p.y));
			cxt->c(c1.x, c1.y, c2.x, c2.y, p.x, p.y);
			last = {cmd.p.x, cmd.p.y};
			have = true;
			break;
		}
		case Cmd::QuadTo: {
			if (!have) {
				break;
			}
			const glm::dvec2 p0 = last;
			const glm::dvec2 c{cmd.c1.x, cmd.c1.y};
			const glm::dvec2 p{cmd.p.x, cmd.p.y};
			const glm::dvec2 c1 = p0 + (2.0 / 3.0) * (c - p0);
			const glm::dvec2 c2 = p + (2.0 / 3.0) * (c - p);
			const auto pc1 =
				map.toPdf(xform(m, static_cast<float>(c1.x), static_cast<float>(c1.y)));
			const auto pc2 =
				map.toPdf(xform(m, static_cast<float>(c2.x), static_cast<float>(c2.y)));
			const auto pp = map.toPdf(xform(m, cmd.p.x, cmd.p.y));
			cxt->c(pc1.x, pc1.y, pc2.x, pc2.y, pp.x, pp.y);
			last = p;
			break;
		}
		case Cmd::Close:
			cxt->h();
			break;
		}
	}
	if (style) {
		paint(cxt, *style, path.evenOdd);
	}
}

void emitRect(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ecs::CRectangle& r,
			  const glm::mat4& m, const PageMap& map, const ResolvedStyle& style,
			  SeparationCache& seps, OverprintCache& overs, OpacityCache& opacities) {
	applyStyle(cxt, page, pdf, style, widthScale(m, map.k), seps, overs, opacities);
	const auto a = map.toPdf(xform(m, r.x, r.y));
	const auto b = map.toPdf(xform(m, r.x + r.width, r.y));
	const auto c = map.toPdf(xform(m, r.x + r.width, r.y + r.height));
	const auto d = map.toPdf(xform(m, r.x, r.y + r.height));
	cxt->m(a.x, a.y);
	cxt->l(b.x, b.y);
	cxt->l(c.x, c.y);
	cxt->l(d.x, d.y);
	cxt->h();
	paint(cxt, style);
}

void emitEllipse(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ecs::CEllipse& e,
				 const glm::mat4& m, const PageMap& map, const ResolvedStyle& style,
				 SeparationCache& seps, OverprintCache& overs, OpacityCache& opacities) {
	applyStyle(cxt, page, pdf, style, widthScale(m, map.k), seps, overs, opacities);
	const float cx = e.cx;
	const float cy = e.cy;
	const float rx = e.rx;
	const float ry = e.ry;
	const float ox = static_cast<float>(kKappa) * rx;
	const float oy = static_cast<float>(kKappa) * ry;
	const auto p0 = map.toPdf(xform(m, cx + rx, cy));
	cxt->m(p0.x, p0.y);
	auto cubic = [&](float x1, float y1, float x2, float y2, float x3, float y3) {
		const auto c1 = map.toPdf(xform(m, x1, y1));
		const auto c2 = map.toPdf(xform(m, x2, y2));
		const auto p = map.toPdf(xform(m, x3, y3));
		cxt->c(c1.x, c1.y, c2.x, c2.y, p.x, p.y);
	};
	cubic(cx + rx, cy + oy, cx + ox, cy + ry, cx, cy + ry);
	cubic(cx - ox, cy + ry, cx - rx, cy + oy, cx - rx, cy);
	cubic(cx - rx, cy - oy, cx - ox, cy - ry, cx, cy - ry);
	cubic(cx + ox, cy - ry, cx + rx, cy - oy, cx + rx, cy);
	cxt->h();
	paint(cxt, style);
}

void emitLine(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ecs::CLine& line,
			  const glm::mat4& m, const PageMap& map, const ResolvedStyle& style,
			  SeparationCache& seps, OverprintCache& overs, OpacityCache& opacities) {
	ResolvedStyle stroke = style;
	stroke.fill.on = false;
	stroke.stroke.on = true;
	applyStyle(cxt, page, pdf, stroke, widthScale(m, map.k), seps, overs, opacities);
	const auto a = map.toPdf(xform(m, line.x1, line.y1));
	const auto b = map.toPdf(xform(m, line.x2, line.y2));
	cxt->m(a.x, a.y);
	cxt->l(b.x, b.y);
	cxt->S();
}

#if RIGKIT_HAS_VARFONT
struct FaceCache {
	std::map<std::string, VarFont::Face*> faces;
	~FaceCache() {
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
};

#endif

std::string documentPacketRoot(MEcs& ecs) {
	if (const ecs::CProject* project = project::documentProject(ecs.registry())) {
		if (!project->path.empty()) {
			return std::filesystem::path(project->path).parent_path().string();
		}
	}
	return {};
}

std::string resolveImagePath(MEcs& ecs, const std::string& path) {
	if (path.empty()) {
		return {};
	}
	std::vector<std::string> roots;
	if (const auto root = documentPacketRoot(ecs); !root.empty()) {
		roots.push_back(root);
	}
	return project::resolvePacketAssetPath(roots, path);
}

bool isImageFrame(MEcs& ecs, entt::entity entity) {
	return layout::isImageFrame(ecs, entity);
}

void emitPathContour(PageContentContext* cxt, const ecs::CPath& path, const glm::mat4& m,
					 const PageMap& map) {
	glm::dvec2 last{0, 0};
	bool have = false;
	for (const auto& cmd : path.commands) {
		using Cmd = ecs::CPath::Cmd;
		switch (cmd.type) {
		case Cmd::MoveTo: {
			const auto p = map.toPdf(xform(m, cmd.p.x, cmd.p.y));
			cxt->m(p.x, p.y);
			last = {cmd.p.x, cmd.p.y};
			have = true;
			break;
		}
		case Cmd::LineTo: {
			const auto p = map.toPdf(xform(m, cmd.p.x, cmd.p.y));
			cxt->l(p.x, p.y);
			last = {cmd.p.x, cmd.p.y};
			have = true;
			break;
		}
		case Cmd::CubicTo: {
			const auto c1 = map.toPdf(xform(m, cmd.c1.x, cmd.c1.y));
			const auto c2 = map.toPdf(xform(m, cmd.c2.x, cmd.c2.y));
			const auto p = map.toPdf(xform(m, cmd.p.x, cmd.p.y));
			cxt->c(c1.x, c1.y, c2.x, c2.y, p.x, p.y);
			last = {cmd.p.x, cmd.p.y};
			have = true;
			break;
		}
		case Cmd::QuadTo: {
			if (!have) {
				break;
			}
			const glm::dvec2 p0 = last;
			const glm::dvec2 c{cmd.c1.x, cmd.c1.y};
			const glm::dvec2 p{cmd.p.x, cmd.p.y};
			const glm::dvec2 c1 = p0 + (2.0 / 3.0) * (c - p0);
			const glm::dvec2 c2 = p + (2.0 / 3.0) * (c - p);
			const auto pc1 =
				map.toPdf(xform(m, static_cast<float>(c1.x), static_cast<float>(c1.y)));
			const auto pc2 =
				map.toPdf(xform(m, static_cast<float>(c2.x), static_cast<float>(c2.y)));
			const auto pp = map.toPdf(xform(m, cmd.p.x, cmd.p.y));
			cxt->c(pc1.x, pc1.y, pc2.x, pc2.y, pp.x, pp.y);
			last = p;
			break;
		}
		case Cmd::Close:
			cxt->h();
			break;
		default:
			break;
		}
	}
}

void emitImage(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, MEcs& ecs,
			   entt::entity entity, const glm::mat4& m, const PageMap& map) {
	const auto& ref = ecs.getComponent<ecs::CAssetRef>(entity);
	float boxX = 0.f;
	float boxY = 0.f;
	float boxW = 0.f;
	float boxH = 0.f;
	const bool hasPath =
		ecs.hasComponent<ecs::CPath>(entity) && !ecs.getComponent<ecs::CPath>(entity).empty();
	if (ecs.hasComponent<ecs::CRectangle>(entity)) {
		const auto& rect = ecs.getComponent<ecs::CRectangle>(entity);
		boxX = rect.x;
		boxY = rect.y;
		boxW = rect.width;
		boxH = rect.height;
	} else if (hasPath) {
		if (!layout::pathLocalBounds(ecs.getComponent<ecs::CPath>(entity), boxX, boxY, boxW,
									 boxH)) {
			return;
		}
	} else {
		return;
	}
	if (boxW <= 0.f || boxH <= 0.f) {
		return;
	}
	std::string path = resolveImagePath(ecs, ref.path);
	std::error_code ec;
	if (path.empty() || !std::filesystem::exists(path, ec)) {
		spdlog::warn("[rigPdfWrite] image missing path='{}'", ref.path);
		return;
	}

	const bool alreadyCmyk = imageIsDeviceCmyk(pdf, path);
	const bool rewriteColour = (gForceDeviceCmyk || gTagUntaggedRgb) && !alreadyCmyk;

	double dimW = 0.0;
	double dimH = 0.0;
	rig::pixel::Raster raster;
	std::vector<std::uint8_t> rgb;
	std::vector<std::uint8_t> alpha;
	std::vector<std::uint8_t> cmyk;
	ObjectIDType imageId = 0;

	if (rewriteColour) {
		if (!rig::image::load(path, raster, 0) || raster.width < 1 || raster.height < 1) {
			spdlog::warn("[rigPdfWrite] image decode failed path='{}'", path);
			return;
		}
		if (gForceDeviceCmyk) {
			rig::image::flattenOnWhiteInPlace(raster);
		}
		dimW = static_cast<double>(raster.width);
		dimH = static_cast<double>(raster.height);
	} else {
		const auto dims = pdf.GetImageDimensions(path);
		dimW = dims.first;
		dimH = dims.second;
	}
	if (dimW <= 0.0 || dimH <= 0.0) {
		spdlog::warn("[rigPdfWrite] image dimensions unknown path='{}'", path);
		return;
	}

	ecs::CImageFit fit;
	if (ecs.hasComponent<ecs::CImageFit>(entity)) {
		fit = ecs.getComponent<ecs::CImageFit>(entity);
	}
	const float pxPerLocal = map.k > 0.0 ? static_cast<float>(map.k) : 0.f;
	const auto place = ecs::resolveImageContent(boxW, boxH, static_cast<float>(dimW),
												static_cast<float>(dimH), fit, pxPerLocal);
	if (place.width <= 0.f || place.height <= 0.f) {
		return;
	}
	const float cx0 = boxX + place.x;
	const float cy0 = boxY + place.y;
	const float cx1 = cx0 + place.width;
	const float cy1 = cy0 + place.height;
	const float yBottom = map.yUp ? cy0 : cy1;
	const float yTop = map.yUp ? cy1 : cy0;
	const auto cBl = map.toPdf(xform(m, cx0, yBottom));
	const auto cBr = map.toPdf(xform(m, cx1, yBottom));
	const auto cTl = map.toPdf(xform(m, cx0, yTop));
	const double destW = std::hypot(cBr.x - cBl.x, cBr.y - cBl.y);
	const double destH = std::hypot(cTl.x - cBl.x, cTl.y - cBl.y);
	if (!(destW > 0.01 && destH > 0.01)) {
		return;
	}
	const bool needsBoxClip = place.x < place.boxX - 1e-4f || place.y < place.boxY - 1e-4f ||
							  place.x + place.width > place.boxX + place.boxW + 1e-4f ||
							  place.y + place.height > place.boxY + place.boxH + 1e-4f;
	const bool needsClip = hasPath || needsBoxClip;
	if (needsClip) {
		cxt->q();
		if (hasPath) {
			const auto& clipPath = ecs.getComponent<ecs::CPath>(entity);
			emitPathContour(cxt, clipPath, m, map);
			cxt->W();
			cxt->n();
		} else {
			const float bx0 = boxX + place.boxX;
			const float by0 = boxY + place.boxY;
			const float bx1 = bx0 + place.boxW;
			const float by1 = by0 + place.boxH;
			const auto bBl = map.toPdf(xform(m, bx0, by1));
			const auto bBr = map.toPdf(xform(m, bx1, by1));
			const auto bTr = map.toPdf(xform(m, bx1, by0));
			const auto bTl = map.toPdf(xform(m, bx0, by0));
			cxt->m(bBl.x, bBl.y);
			cxt->l(bBr.x, bBr.y);
			cxt->l(bTr.x, bTr.y);
			cxt->l(bTl.x, bTl.y);
			cxt->h();
			cxt->W();
			cxt->n();
		}
	}

	pdf.PausePageContentContext(cxt);
	if (rewriteColour) {
		bool translucent = false;
		rgbaToRgb8(raster, rgb, alpha, &translucent);
		if (gForceDeviceCmyk) {
			if (!rgb8ToCmyk8Print(rgb, cmyk)) {
				spdlog::warn("[rigPdfWrite] CMYK convert failed path='{}'", path);
			} else {
				imageId = writeRawImageXObject(pdf, raster.width, raster.height, 4, cmyk.data(),
											   cmyk.size(), 0, true, false, 0);
			}
		} else {
			const ObjectIDType iccId = ensurePolicyRgbIcc(pdf);
			if (iccId == 0) {
				spdlog::warn("[rigPdfWrite] X-4 missing untagged RGB ICC path='{}'", gSrcIccPath);
			} else {
				ObjectIDType smask = 0;
				if (translucent && !alpha.empty()) {
					smask = writeRawImageXObject(pdf, raster.width, raster.height, 1, alpha.data(),
												 alpha.size(), 0, false, true, 0);
				}
				imageId = writeRawImageXObject(pdf, raster.width, raster.height, 3, rgb.data(),
											   rgb.size(), iccId, false, false, smask);
			}
		}
	}

	if (imageId != 0 && page) {
		drawImageXObject(cxt, page, imageId, cBl, cBr, cTl);
	} else {
		// DrawImage places a form whose user space is the pixel size (one point
		// per pixel). Scale that form onto the page rectangle. The page size
		// alone would multiply by the pixel count and the clip would show a
		// few samples blown up.
		AbstractContentContext::ImageOptions opt;
		opt.transformationMethod = AbstractContentContext::eMatrix;
		opt.matrix[0] = (cBr.x - cBl.x) / dimW;
		opt.matrix[1] = (cBr.y - cBl.y) / dimW;
		opt.matrix[2] = (cTl.x - cBl.x) / dimH;
		opt.matrix[3] = (cTl.y - cBl.y) / dimH;
		opt.matrix[4] = cBl.x;
		opt.matrix[5] = cBl.y;
		if (cxt->DrawImage(0.0, 0.0, path, opt) != PDFHummus::eSuccess) {
			spdlog::warn("[rigPdfWrite] DrawImage failed path='{}'", path);
		}
	}
	if (needsClip) {
		cxt->Q();
	}
}

// Filled for the duration of emitText so outline paint can share OpacityCache.
thread_local OpacityCache* gActiveOpacities = nullptr;

#if RIGKIT_HAS_VARFONT
bool emitTextOutlines(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, MEcs& ecs,
					  entt::entity entity, const ecs::CText& text, const glm::mat4& m,
					  const PageMap& map, SeparationCache& seps, FaceCache& faces,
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
	const ColorSlot ink = textFillSlot(ecs, entity, text);
	if (gActiveOpacities) {
		applyOpacity(cxt, page, pdf, ink.a, ink.a, *gActiveOpacities);
	}
	applySlot(cxt, page, pdf, ink, false, seps);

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
		applySlot(cxt, page, pdf, ink, true, seps);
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

void emitText(PDFWriter& pdf, PageContentContext* cxt, PDFPage* page, MEcs& ecs,
			  entt::entity entity, const ecs::CText& text, const glm::mat4& m, const PageMap& map,
			  SeparationCache& seps, OpacityCache& opacities, entt::entity parentPage
#if RIGKIT_HAS_VARFONT
			  ,
			  FaceCache& faces
#endif
) {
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

	std::string fontPath = ref.path;
#if RIGKIT_HAS_VARFONT
	fontPath = resolveFontPath(ref.path, documentPacketRoot(ecs));
#endif
	if (fontPath.empty()) {
		fontPath = ref.path;
	}

	OpacityCache* prevOp = gActiveOpacities;
	gActiveOpacities = &opacities;
	const entt::entity clipFrame = textClipFrame(ecs, entity, parentPage);
	const bool clipped = pushTextFrameClip(cxt, ecs, clipFrame, parentPage, map);

#if RIGKIT_HAS_VARFONT
	// Axes / tracking / features leave the file-on-disk instance: paint the
	// FreeType outlines so paper matches the screen morph. Selectable Tj stays
	// for plain runs that use the default instance.
	if (auto* face = faces.get(fontPath); face && needsOutlineEmit(face, text)) {
		if (emitTextOutlines(cxt, page, pdf, ecs, entity, text, m, map, seps, faces, fontPath)) {
			if (clipped) {
				cxt->Q();
			}
			gActiveOpacities = prevOp;
			return;
		}
		spdlog::warn("[rigPdfWrite] outline emit failed for '{}'; falling back to embedded font",
					 text.text.substr(0, 32));
	}
#endif

	PDFUsedFont* font = pdf.GetFontForFile(fontPath);
	if (!font) {
		spdlog::warn("[rigPdfWrite] font not loaded path='{}'", fontPath);
		if (clipped) {
			cxt->Q();
		}
		gActiveOpacities = prevOp;
		return;
	}
	// Page-unit size to PDF points via map.k (same as path geometry).
	// Tj(string) keeps PDFHummus's UTF-8 to glyph mapping (same as WriteText);
	// writing the text object by hand lets applySlot set the exact ink -
	// cmyk / spot separation from a CPaintFill instead of WriteText's RGB.
	const PdfBasis basis = pageBasis(m, map);
	const double size = static_cast<double>(text.fontSize) * map.k;
	const ColorSlot ink = textFillSlot(ecs, entity, text);
	cxt->BT();
	applyOpacity(cxt, page, pdf, ink.a, ink.a, opacities);
	applySlot(cxt, page, pdf, ink, false, seps);
	cxt->Tf(font, size);
	cxt->Tm(basis.a, basis.b, basis.c, basis.d, basis.e, basis.f);
	cxt->Tj(text.text);
	cxt->ET();
	if (text.underline || text.strikeThrough) {
		double advance = 0.0;
#if RIGKIT_HAS_VARFONT
		if (auto* face = faces.get(fontPath)) {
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
		applySlot(cxt, page, pdf, ink, true, seps);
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
	gActiveOpacities = prevOp;
}

void writeInfo(PDFWriter& pdf, MEcs& ecs) {
	InfoDictionary& info = pdf.GetDocumentContext().GetTrailerInformation().GetInfo();
	info.Producer = PDFTextString("rigPdfWrite");
	info.Creator = PDFTextString("RigKit");
	const ecs::CProject* project = project::documentProject(ecs.registry());
	if (!project) {
		return;
	}
	if (!project->title.empty()) {
		info.Title = PDFTextString(project->title);
	}
	if (!project->author.empty()) {
		info.Author = PDFTextString(project->author);
	}
	const std::string space =
		project->colorSpace.empty() ? std::string("srgb") : project->colorSpace;
	info.Keywords = PDFTextString(std::string("colorSpace=") + space);
	if (project->trapped == "true") {
		info.Trapped = EInfoTrappedTrue;
	} else if (project->trapped == "false") {
		info.Trapped = EInfoTrappedFalse;
	} else {
		info.Trapped = EInfoTrappedUnknown;
	}
	if (!project->pdfX.empty()) {
		info.AddAdditionalInfoEntry("GTS_PDFXVersion", PDFTextString(project->pdfX));
	}
}

std::string xmlEscape(const std::string& in) {
	std::string out;
	out.reserve(in.size());
	for (char c : in) {
		switch (c) {
		case '&':
			out += "&amp;";
			break;
		case '<':
			out += "&lt;";
			break;
		case '>':
			out += "&gt;";
			break;
		case '"':
			out += "&quot;";
			break;
		case '\'':
			out += "&apos;";
			break;
		default:
			out += c;
			break;
		}
	}
	return out;
}

std::string buildXmpPacket(const ecs::CProject& project) {
	const std::string title = xmlEscape(project.title);
	const std::string author = xmlEscape(project.author);
	const std::string created = xmlEscape(project.createdAt);
	const std::string modified = xmlEscape(project.modifiedAt);
	const std::string space = xmlEscape(project.colorSpace.empty() ? "srgb" : project.colorSpace);
	std::string xmp;
	xmp += "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n";
	xmp += "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n";
	xmp += "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n";
	xmp += "<rdf:Description rdf:about=\"\"";
	xmp += " xmlns:dc=\"http://purl.org/dc/elements/1.1/\"";
	xmp += " xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\"";
	xmp += " xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\"";
	xmp += " xmlns:pdfxid=\"http://www.npes.org/pdfx/ns/id/\"";
	xmp += " xmlns:rig=\"https://rig.works/ns/1.0/\">\n";
	if (!title.empty()) {
		xmp += "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">";
		xmp += title;
		xmp += "</rdf:li></rdf:Alt></dc:title>\n";
	}
	if (!author.empty()) {
		xmp += "<dc:creator><rdf:Seq><rdf:li>";
		xmp += author;
		xmp += "</rdf:li></rdf:Seq></dc:creator>\n";
	}
	if (!created.empty()) {
		xmp += "<xmp:CreateDate>";
		xmp += created;
		xmp += "</xmp:CreateDate>\n";
	}
	if (!modified.empty()) {
		xmp += "<xmp:ModifyDate>";
		xmp += modified;
		xmp += "</xmp:ModifyDate>\n";
	}
	xmp += "<pdf:Producer>rigPdfWrite</pdf:Producer>\n";
	xmp += "<pdf:Creator>RigKit</pdf:Creator>\n";
	xmp += "<rig:colorSpace>";
	xmp += space;
	xmp += "</rig:colorSpace>\n";
	if (!project.pdfX.empty()) {
		xmp += "<pdfxid:GTS_PDFXVersion>";
		xmp += xmlEscape(project.pdfX);
		xmp += "</pdfxid:GTS_PDFXVersion>\n";
	}
	xmp += "</rdf:Description>\n</rdf:RDF>\n</x:xmpmeta>\n";
	xmp += "<?xpacket end=\"w\"?>\n";
	return xmp;
}

ObjectIDType writeMetadataStream(PDFWriter& pdf, const std::string& xmp) {
	ObjectsContext& oc = pdf.GetObjectsContext();
	const ObjectIDType id = oc.StartNewIndirectObject();
	DictionaryContext* dict = oc.StartDictionary();
	dict->WriteKey("Type");
	dict->WriteNameValue("Metadata");
	dict->WriteKey("Subtype");
	dict->WriteNameValue("XML");
	PDFStream* stream = oc.StartUnfilteredPDFStream(dict);
	IByteWriter* writer = stream->GetWriteStream();
	writer->Write(reinterpret_cast<const IOBasicTypes::Byte*>(xmp.data()),
				  static_cast<IOBasicTypes::LongBufferSizeType>(xmp.size()));
	oc.EndPDFStream(stream);
	oc.EndIndirectObject();
	return id;
}

class CatalogExtender : public DocumentContextExtenderAdapter {
  public:
	ObjectIDType metaId = 0;
	ObjectIDType outputIntentId = 0;

	PDFHummus::EStatusCode OnCatalogWrite(CatalogInformation*, DictionaryContext* catalog,
										  ObjectsContext* oc,
										  PDFHummus::DocumentContext*) override {
		if (metaId != 0) {
			catalog->WriteKey("Metadata");
			catalog->WriteNewObjectReferenceValue(metaId);
		}
		if (outputIntentId != 0) {
			catalog->WriteKey("OutputIntents");
			oc->StartArray();
			oc->WriteNewIndirectObjectReference(outputIntentId);
			oc->EndArray(eTokenSeparatorEndLine);
		}
		return PDFHummus::eSuccess;
	}
};

int iccChannelsFor(const ecs::CProject& project) {
	const std::string x = project.pdfX;
	const std::string c = project.outputCondition;
	if (x.find("X-1a") != std::string::npos || x.find("X-3") != std::string::npos) {
		return 4;
	}
	if (c.find("FOGRA") != std::string::npos || c.find("GRACoL") != std::string::npos ||
		c.find("SWOP") != std::string::npos || c.find("Japan") != std::string::npos) {
		return 4;
	}
	return 3;
}

ObjectIDType writeIccProfile(PDFWriter& pdf, const std::string& path, int channels) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		spdlog::warn("[rigPdfWrite] outputProfile not readable path='{}'", path);
		return 0;
	}
	std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	if (bytes.empty()) {
		spdlog::warn("[rigPdfWrite] outputProfile empty path='{}'", path);
		return 0;
	}
	ObjectsContext& oc = pdf.GetObjectsContext();
	const ObjectIDType id = oc.StartNewIndirectObject();
	DictionaryContext* dict = oc.StartDictionary();
	dict->WriteKey("N");
	dict->WriteIntegerValue(channels < 4 ? 3 : 4);
	PDFStream* stream = oc.StartPDFStream(dict);
	stream->GetWriteStream()->Write(reinterpret_cast<const IOBasicTypes::Byte*>(bytes.data()),
									static_cast<IOBasicTypes::LongBufferSizeType>(bytes.size()));
	oc.EndPDFStream(stream);
	oc.EndIndirectObject();
	return id;
}

ObjectIDType writeOutputIntent(PDFWriter& pdf, const ecs::CProject& project) {
	if (project.pdfX.empty()) {
		return 0;
	}
	ObjectIDType profileId = 0;
	if (!project.outputProfile.empty()) {
		profileId = writeIccProfile(pdf, project.outputProfile, iccChannelsFor(project));
	} else {
		spdlog::warn("[rigPdfWrite] pdfX set without outputProfile - OutputIntent has no "
					 "DestOutputProfile (not a full PDF/X-1a package)");
	}
	const std::string condition =
		project.outputCondition.empty() ? std::string("Custom") : project.outputCondition;
	const std::string registry = project.outputRegistry.empty()
									 ? std::string("http://www.color.org")
									 : project.outputRegistry;
	ObjectsContext& oc = pdf.GetObjectsContext();
	const ObjectIDType id = oc.StartNewIndirectObject();
	DictionaryContext* dict = oc.StartDictionary();
	dict->WriteKey("Type");
	dict->WriteNameValue("OutputIntent");
	dict->WriteKey("S");
	dict->WriteNameValue("GTS_PDFX");
	dict->WriteKey("OutputConditionIdentifier");
	dict->WriteLiteralStringValue(condition);
	dict->WriteKey("Info");
	dict->WriteLiteralStringValue(condition);
	dict->WriteKey("RegistryName");
	dict->WriteLiteralStringValue(registry);
	if (profileId != 0) {
		dict->WriteKey("DestOutputProfile");
		dict->WriteNewObjectReferenceValue(profileId);
	}
	oc.EndDictionary(dict);
	oc.EndIndirectObject();
	return id;
}

void attachCatalogExtras(PDFWriter& pdf, MEcs& ecs, CatalogExtender& extender) {
	const ecs::CProject* project = project::documentProject(ecs.registry());
	if (!project) {
		return;
	}
	extender.metaId = writeMetadataStream(pdf, buildXmpPacket(*project));
	extender.outputIntentId = writeOutputIntent(pdf, *project);
	pdf.GetDocumentContext().AddDocumentContextExtender(&extender);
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

PageMap makeMap(MEcs& ecs, entt::entity pageEntity, const ecs::CPage& page) {
	std::string unit = page.unit;
	PageMap map;
	map.k = unitToPoints(unit);
	if (pageEntity != entt::null && ecs.hasComponent<ecs::CAnchor>(pageEntity)) {
		map.anchorPoint = ecs.getComponent<ecs::CAnchor>(pageEntity).point;
	}
	if (const auto* frame = findSpatialFrameFor(ecs, pageEntity)) {
		map.yUp = (frame->up == ecs::CSpatialFrame::kAxisPosY);
	}
	const double bleedL = static_cast<double>(page.bleedLeft) * map.k;
	const double bleedR = static_cast<double>(page.bleedRight) * map.k;
	const double bleedB = static_cast<double>(page.bleedBottom) * map.k;
	const double bleedT = static_cast<double>(page.bleedTop) * map.k;
	const double slugL = static_cast<double>(page.slugLeft) * map.k;
	const double slugB = static_cast<double>(page.slugBottom) * map.k;
	map.trimW = static_cast<double>(page.width) * map.k;
	map.trimH = static_cast<double>(page.height) * map.k;
	map.trimLeft = slugL + bleedL;
	map.trimBottom = slugB + bleedB;
	(void)bleedR;
	(void)bleedT;
	return map;
}

void setBoxes(PDFPage* pdfPage, const ecs::CPage& page, const PageMap& map) {
	const double bleedL = static_cast<double>(page.bleedLeft) * map.k;
	const double bleedR = static_cast<double>(page.bleedRight) * map.k;
	const double bleedB = static_cast<double>(page.bleedBottom) * map.k;
	const double bleedT = static_cast<double>(page.bleedTop) * map.k;
	const double slugL = static_cast<double>(page.slugLeft) * map.k;
	const double slugR = static_cast<double>(page.slugRight) * map.k;
	const double slugB = static_cast<double>(page.slugBottom) * map.k;
	const double slugT = static_cast<double>(page.slugTop) * map.k;
	const double mediaW = slugL + bleedL + map.trimW + bleedR + slugR;
	const double mediaH = slugB + bleedB + map.trimH + bleedT + slugT;
	pdfPage->SetMediaBox(PDFRectangle(0, 0, mediaW, mediaH));
	pdfPage->SetCropBox(PDFRectangle(0, 0, mediaW, mediaH));
	pdfPage->SetBleedBox(PDFRectangle(slugL, slugB, slugL + bleedL + map.trimW + bleedR,
									  slugB + bleedB + map.trimH + bleedT));
	const PDFRectangle trim(map.trimLeft, map.trimBottom, map.trimLeft + map.trimW,
							map.trimBottom + map.trimH);
	pdfPage->SetTrimBox(trim);
	// POD / preflight: ArtBox is the artwork extent (trim), not the full media.
	pdfPage->SetArtBox(trim);
}

void applyExportToProject(MEcs& ecs, const PdfExportOptions& opts) {
	if (opts.pdfX.empty() && opts.outputCondition.empty() && opts.outputProfile.empty() &&
		opts.untaggedRgbProfile.empty() && opts.renderingIntent.empty()) {
		return;
	}
	if (ecs::CProject* p = project::documentProject(ecs.registry())) {
		if (!opts.pdfX.empty()) {
			p->pdfX = opts.pdfX;
			// POD / PDF/X: unknown trapping is not claimed.
			if (p->trapped.empty() || p->trapped == "unknown") {
				p->trapped = "false";
			}
		}
		if (!opts.outputCondition.empty()) {
			p->outputCondition = opts.outputCondition;
		}
		if (!opts.outputProfile.empty()) {
			p->outputProfile = opts.outputProfile;
		}
		if (!opts.untaggedRgbProfile.empty()) {
			p->untaggedRgbProfile = opts.untaggedRgbProfile;
		}
		if (!opts.renderingIntent.empty()) {
			p->renderingIntent = opts.renderingIntent;
		}
	}
}

EPDFVersion pdfVersionForExport(const PdfExportOptions& opts) {
	const std::string& x = opts.pdfX;
	if (x.find("X-4") != std::string::npos) {
		return ePDFVersion16;
	}
	if (x.find("X-1a") != std::string::npos || x.find("X-3") != std::string::npos) {
		return ePDFVersion13;
	}
	return ePDFVersion14;
}

bool wantsMarks(const PdfExportOptions& opts) {
	return opts.cropMarks || opts.bleedMarks || opts.registrationMarks || opts.colorBars ||
		   opts.pageInfo;
}

void ensureMarkSlug(ecs::CPage& page, const PdfExportOptions& opts) {
	if (!wantsMarks(opts)) {
		return;
	}
	const double k = unitToPoints(page.unit);
	const float room = static_cast<float>((opts.markOffsetPt + opts.markLengthPt + 10.f) / k);
	page.slugLeft = std::max(page.slugLeft, room);
	page.slugRight = std::max(page.slugRight, room);
	page.slugTop = std::max(page.slugTop, room);
	page.slugBottom = std::max(page.slugBottom, room);
}

void markStroke(PageContentContext* cxt, double x0, double y0, double x1, double y1,
				double width = 0.25) {
	cxt->w(width);
	// Registration-like ink on every plate (not DeviceRGB — PDF/X rejects RGB marks).
	cxt->k(1.0, 1.0, 1.0, 1.0);
	cxt->m(x0, y0);
	cxt->l(x1, y1);
	cxt->S();
}

void markCropCorner(PageContentContext* cxt, double tx, double ty, double dx, double dy,
					double offset, double length) {
	markStroke(cxt, tx + dx * offset, ty, tx + dx * (offset + length), ty);
	markStroke(cxt, tx, ty + dy * offset, tx, ty + dy * (offset + length));
}

void markRegistration(PageContentContext* cxt, double cx, double cy, double r) {
	markStroke(cxt, cx - r, cy, cx + r, cy, 0.25);
	markStroke(cxt, cx, cy - r, cx, cy + r, 0.25);
	const double k = 0.5522847498 * r;
	cxt->w(0.25);
	cxt->k(1.0, 1.0, 1.0, 1.0);
	cxt->m(cx + r, cy);
	cxt->c(cx + r, cy + k, cx + k, cy + r, cx, cy + r);
	cxt->c(cx - k, cy + r, cx - r, cy + k, cx - r, cy);
	cxt->c(cx - r, cy - k, cx - k, cy - r, cx, cy - r);
	cxt->c(cx + k, cy - r, cx + r, cy - k, cx + r, cy);
	cxt->S();
}

void markFill(PageContentContext* cxt, double x, double y, double w, double h, double c, double m,
			  double yel, double k) {
	cxt->k(c, m, yel, k);
	cxt->re(x, y, w, h);
	cxt->f();
}

void emitPrinterMarks(PageContentContext* cxt, PDFWriter& pdf, const ecs::CPage& page,
					  const PageMap& map, const PdfExportOptions& opts, const std::string& info) {
	if (!wantsMarks(opts) || !cxt) {
		return;
	}
	const double bleedL = static_cast<double>(page.bleedLeft) * map.k;
	const double bleedR = static_cast<double>(page.bleedRight) * map.k;
	const double bleedB = static_cast<double>(page.bleedBottom) * map.k;
	const double bleedT = static_cast<double>(page.bleedTop) * map.k;
	const double tL = map.trimLeft;
	const double tB = map.trimBottom;
	const double tR = tL + map.trimW;
	const double tT = tB + map.trimH;
	const double off = static_cast<double>(opts.markOffsetPt);
	const double len = static_cast<double>(opts.markLengthPt);

	if (opts.cropMarks) {
		markCropCorner(cxt, tL, tB, -1.0, -1.0, off, len);
		markCropCorner(cxt, tR, tB, 1.0, -1.0, off, len);
		markCropCorner(cxt, tL, tT, -1.0, 1.0, off, len);
		markCropCorner(cxt, tR, tT, 1.0, 1.0, off, len);
	}
	if (opts.bleedMarks && (bleedL + bleedR + bleedB + bleedT) > 0.1) {
		const double bL = tL - bleedL;
		const double bB = tB - bleedB;
		const double bR = tR + bleedR;
		const double bT = tT + bleedT;
		markCropCorner(cxt, bL, bB, -1.0, -1.0, off * 0.5, len * 0.65);
		markCropCorner(cxt, bR, bB, 1.0, -1.0, off * 0.5, len * 0.65);
		markCropCorner(cxt, bL, bT, -1.0, 1.0, off * 0.5, len * 0.65);
		markCropCorner(cxt, bR, bT, 1.0, 1.0, off * 0.5, len * 0.65);
	}
	if (opts.registrationMarks) {
		const double r = 6.0;
		const double gap = off + len * 0.35;
		markRegistration(cxt, (tL + tR) * 0.5, tB - bleedB - gap - r, r);
		markRegistration(cxt, (tL + tR) * 0.5, tT + bleedT + gap + r, r);
		markRegistration(cxt, tL - bleedL - gap - r, (tB + tT) * 0.5, r);
		markRegistration(cxt, tR + bleedR + gap + r, (tB + tT) * 0.5, r);
	}
	if (opts.colorBars) {
		const double pw = 8.0;
		const double ph = 6.0;
		double x = tL + 12.0;
		const double y = tT + bleedT + off * 0.4;
		struct Patch {
			double c, m, y, k;
		};
		const Patch patches[] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1},
								 {0, 1, 1, 0}, {1, 0, 1, 0}, {1, 1, 0, 0}, {0, 0, 0, 0.5}};
		for (const auto& p : patches) {
			markFill(cxt, x, y, pw, ph, p.c, p.m, p.y, p.k);
			x += pw + 1.0;
		}
	}
	if (opts.pageInfo && !info.empty() && !opts.markFontPath.empty()) {
		PDFUsedFont* font = pdf.GetFontForFile(opts.markFontPath);
		if (font) {
			AbstractContentContext::TextOptions opt(font, 7.0, AbstractContentContext::eGray, 0);
			cxt->WriteText(tL, tB - bleedB - off - 10.0, info, opt);
		}
	}
}

struct EmitSheet {
	entt::entity left{entt::null};
	entt::entity right{entt::null};
};

std::vector<EmitSheet> buildSheets(const std::vector<entt::entity>& pages, bool spreads) {
	std::vector<EmitSheet> sheets;
	if (pages.empty()) {
		return sheets;
	}
	if (!spreads) {
		for (auto e : pages) {
			sheets.push_back({entt::null, e});
		}
		return sheets;
	}
	sheets.push_back({entt::null, pages.front()});
	for (size_t i = 1; i < pages.size(); i += 2) {
		EmitSheet s;
		s.left = pages[i];
		s.right = (i + 1 < pages.size()) ? pages[i + 1] : entt::null;
		sheets.push_back(s);
	}
	return sheets;
}

void collectTransparencyProblems(MEcs& ecs, const std::vector<entt::entity>& pages,
								 std::vector<PdfWriteProblem>& out) {
	auto onPage = [&](entt::entity e) {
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
		if (!onPage(e) || hidden(ecs, e)) {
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
			if (s.fillA < 0.999f || s.strokeA < 0.999f) {
				push("draw style opacity is not flattened for PDF/X-1a", e, pageIndex);
			}
		}
	}
}

void collectFontProblems(MEcs& ecs, const std::vector<entt::entity>& pages,
						 const PdfExportOptions& opts, std::vector<PdfWriteProblem>& out) {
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
			std::string fontPath = ref.path;
#if RIGKIT_HAS_VARFONT
			fontPath = resolveFontPath(ref.path, documentPacketRoot(ecs));
			if (fontPath.empty()) {
				fontPath = ref.path;
			}
#endif
			std::error_code existsEc;
			if (!std::filesystem::exists(fontPath, existsEc)) {
				push("missing_font", "font file not found: " + fontPath);
			}
		}
	}
}

} // namespace

PdfWriteResult writeFile(MEcs& ecs, const std::string& path, const PdfExportOptions& opts) {
	PdfWriteResult result;
	if (path.empty()) {
		spdlog::error("[rigPdfWrite] empty path");
		result.problems.push_back({"empty_path", "empty output path", {}, -1});
		return result;
	}

	std::vector<entt::entity> pages;
	{
		auto view = ecs.view<ecs::CPage>();
		for (auto entity : view) {
			if (ecs.getComponent<ecs::CPage>(entity).index < 0) {
				continue; // master sheets (A-Left / A-Right)
			}
			pages.push_back(entity);
		}
	}
	if (pages.empty()) {
		spdlog::error("[rigPdfWrite] no CPage");
		result.problems.push_back({"no_page", "document has no CPage", {}, -1});
		return result;
	}
	std::sort(pages.begin(), pages.end(), [&](entt::entity a, entt::entity b) {
		return ecs.getComponent<ecs::CPage>(a).index < ecs.getComponent<ecs::CPage>(b).index;
	});

	collectFontProblems(ecs, pages, opts, result.problems);
	if (wantsPdfX1a(opts)) {
		collectTransparencyProblems(ecs, pages, result.problems);
	}
	if (opts.strictFonts && !result.problems.empty()) {
		spdlog::error("[rigPdfWrite] {} problem(s); refusing write under strictFonts",
					  result.problems.size());
		return result;
	}

	std::error_code ec;
	const auto parent = std::filesystem::path(path).parent_path();
	if (!parent.empty()) {
		std::filesystem::create_directories(parent, ec);
	}

	applyExportToProject(ecs, opts);

	struct ColorExportGuard {
		bool prevCmyk = false;
		bool prevTag = false;
		std::string prevSrc;
		std::string prevDst;
		color::RenderingIntent prevIntent = color::RenderingIntent::RelativeColorimetric;
		ObjectIDType prevIcc = 0;
		explicit ColorExportGuard(const PdfExportOptions& o)
			: prevCmyk(gForceDeviceCmyk), prevTag(gTagUntaggedRgb), prevSrc(gSrcIccPath),
			  prevDst(gDstIccPath), prevIntent(gIntent), prevIcc(gPolicyRgbIccObject) {
			gForceDeviceCmyk = wantsPdfX1a(o);
			gTagUntaggedRgb = wantsPdfX4(o);
			gRefuseVectorTransparency = gForceDeviceCmyk;
			gSrcIccPath = o.untaggedRgbProfilePath;
			gDstIccPath = o.outputProfile;
			gIntent = color::parseRenderingIntent(o.renderingIntent);
			gPolicyRgbIccObject = 0;
		}
		~ColorExportGuard() {
			gForceDeviceCmyk = prevCmyk;
			gTagUntaggedRgb = prevTag;
			gRefuseVectorTransparency = false;
			gSrcIccPath = prevSrc;
			gDstIccPath = prevDst;
			gIntent = prevIntent;
			gPolicyRgbIccObject = prevIcc;
		}
	} colorExportGuard(opts);

	PDFWriter pdfWriter;
	const PDFCreationSettings creation(opts.compressStreams, true);
	const EPDFVersion pdfVersion = pdfVersionForExport(opts);
	if (pdfWriter.StartPDF(path, pdfVersion, LogConfiguration::DefaultLogConfiguration(),
						   creation) != PDFHummus::eSuccess) {
		spdlog::error("[rigPdfWrite] StartPDF failed path='{}'", path);
		result.problems.push_back({"start_failed", "StartPDF failed", {}, -1});
		return result;
	}
	writeInfo(pdfWriter, ecs);
	CatalogExtender catalogExtender;
	attachCatalogExtras(pdfWriter, ecs, catalogExtender);
	SeparationCache separations;
	OverprintCache overprints;
	OpacityCache opacities;
#if RIGKIT_HAS_VARFONT
	FaceCache faces;
#endif

	const auto sheets = buildSheets(pages, opts.spreads);

	auto resolveUnit = [&](entt::entity pageEntity, const ecs::CPage& page) {
		if (!page.unit.empty()) {
			return page.unit;
		}
		if (const auto* frame = findSpatialFrameFor(ecs, pageEntity);
			frame && !frame->unit.empty()) {
			return frame->unit;
		}
		if (const ecs::CProject* doc = project::documentProject(ecs.registry())) {
			return doc->defaultUnit;
		}
		return std::string("in");
	};

	auto emitOneItem = [&](PageContentContext* cxt, PDFPage* pdfPage, entt::entity entity,
						   entt::entity parentPage, const glm::mat4& m, const PageMap& map) {
		const bool isText = ecs.hasComponent<ecs::CText>(entity);
		const ResolvedStyle style = resolveStyle(ecs, entity);
		const bool hasPaint = style.fill.on || style.stroke.on;

		const bool imageFrame = !isText && isImageFrame(ecs, entity);
		// Image frames: fill under the picture, stroke over it.
		if (imageFrame && hasPaint && style.fill.on) {
			ResolvedStyle fillOnly = style;
			fillOnly.stroke.on = false;
			if (ecs.hasComponent<ecs::CPath>(entity)) {
				emitPath(cxt, pdfPage, pdfWriter, ecs.getComponent<ecs::CPath>(entity), m, map,
						 &fillOnly, separations, overprints, opacities);
			} else if (ecs.hasComponent<ecs::CRectangle>(entity)) {
				emitRect(cxt, pdfPage, pdfWriter, ecs.getComponent<ecs::CRectangle>(entity), m, map,
						 fillOnly, separations, overprints, opacities);
			}
		}
		if (!imageFrame && ecs.hasComponent<ecs::CPath>(entity) && hasPaint) {
			emitPath(cxt, pdfPage, pdfWriter, ecs.getComponent<ecs::CPath>(entity), m, map, &style,
					 separations, overprints, opacities);
		}
		if (!imageFrame && ecs.hasComponent<ecs::CRectangle>(entity) && hasPaint) {
			emitRect(cxt, pdfPage, pdfWriter, ecs.getComponent<ecs::CRectangle>(entity), m, map,
					 style, separations, overprints, opacities);
		}
		if (ecs.hasComponent<ecs::CEllipse>(entity) && hasPaint) {
			emitEllipse(cxt, pdfPage, pdfWriter, ecs.getComponent<ecs::CEllipse>(entity), m, map,
						style, separations, overprints, opacities);
		}
		if (ecs.hasComponent<ecs::CLine>(entity) && hasPaint) {
			emitLine(cxt, pdfPage, pdfWriter, ecs.getComponent<ecs::CLine>(entity), m, map, style,
					 separations, overprints, opacities);
		}
		if (imageFrame) {
			emitImage(cxt, pdfPage, pdfWriter, ecs, entity, m, map);
		}
		if (imageFrame && hasPaint && style.stroke.on) {
			ResolvedStyle strokeOnly = style;
			strokeOnly.fill.on = false;
			if (ecs.hasComponent<ecs::CPath>(entity)) {
				emitPath(cxt, pdfPage, pdfWriter, ecs.getComponent<ecs::CPath>(entity), m, map,
						 &strokeOnly, separations, overprints, opacities);
			} else if (ecs.hasComponent<ecs::CRectangle>(entity)) {
				emitRect(cxt, pdfPage, pdfWriter, ecs.getComponent<ecs::CRectangle>(entity), m, map,
						 strokeOnly, separations, overprints, opacities);
			}
		}
		if (isText) {
			emitText(pdfWriter, cxt, pdfPage, ecs, entity, ecs.getComponent<ecs::CText>(entity), m,
					 map, separations, opacities, parentPage
#if RIGKIT_HAS_VARFONT
					 ,
					 faces
#endif
			);
		}
	};

	auto emitPageContent = [&](PageContentContext* cxt, PDFPage* pdfPage, entt::entity pageEntity,
							   const PageMap& map, bool spanningNeighbours) {
		if (pageEntity == entt::null || !ecs.hasComponent<ecs::CPage>(pageEntity)) {
			return;
		}
		// Same paint list the page reader walks (LayoutOps::spreadPaintsForPage).
		struct Paint {
			entt::entity entity = entt::null;
			entt::entity parent = entt::null;
			glm::mat4 matrix{1.f};
		};
		std::vector<Paint> paints;
		const auto walk =
			spanningNeighbours ? layout::spreadPaintsForPage(ecs, pageEntity, false) : [&]() {
				std::vector<layout::SpreadPaintItem> own;
				for (auto e : layout::pageLayerStack(ecs, pageEntity, false)) {
					own.push_back({e, pageEntity, 0.f});
				}
				return own;
			}();
		for (const auto& item : walk) {
			if (item.entity == pageEntity || item.entity == item.parent ||
				hidden(ecs, item.entity) || omittedByLayerTag(ecs, item.entity, opts)) {
				continue;
			}
			glm::mat4 m = pageLocalMatrix(ecs, item.entity, item.parent);
			if (item.shiftX != 0.f) {
				m = shiftPageMatrix(item.shiftX) * m;
			}
			paints.push_back({item.entity, item.parent, m});
		}
		if (paints.empty()) {
			return;
		}
		const auto& sheet = ecs.getComponent<ecs::CPage>(pageEntity);
		clipToPageBleed(cxt, map, sheet);
		for (const auto& paint : paints) {
			emitOneItem(cxt, pdfPage, paint.entity, paint.parent, paint.matrix, map);
		}
		cxt->Q();
	};

	for (const auto& sheet : sheets) {
		const auto primary = sheet.right != entt::null ? sheet.right : sheet.left;
		if (primary == entt::null) {
			continue;
		}
		ecs::CPage combined = ecs.getComponent<ecs::CPage>(primary);
		combined.unit = resolveUnit(primary, combined);
		ensureMarkSlug(combined, opts);

		PageMap leftMap{};
		PageMap rightMap{};
		if (sheet.left != entt::null && sheet.right != entt::null) {
			ecs::CPage leftPage = ecs.getComponent<ecs::CPage>(sheet.left);
			ecs::CPage rightPage = ecs.getComponent<ecs::CPage>(sheet.right);
			leftPage.unit = resolveUnit(sheet.left, leftPage);
			rightPage.unit = resolveUnit(sheet.right, rightPage);
			ensureMarkSlug(leftPage, opts);
			ensureMarkSlug(rightPage, opts);
			leftMap = makeMap(ecs, sheet.left, leftPage);
			rightMap = makeMap(ecs, sheet.right, rightPage);
			rightMap.trimLeft = leftMap.trimLeft + leftMap.trimW;
			rightMap.trimBottom = leftMap.trimBottom;
			combined.width = leftPage.width + rightPage.width;
			combined.height = std::max(leftPage.height, rightPage.height);
			combined.bleedLeft = leftPage.bleedLeft;
			combined.bleedRight = rightPage.bleedRight;
			combined.bleedTop = std::max(leftPage.bleedTop, rightPage.bleedTop);
			combined.bleedBottom = std::max(leftPage.bleedBottom, rightPage.bleedBottom);
			combined.slugLeft = leftPage.slugLeft;
			combined.slugRight = rightPage.slugRight;
			combined.slugTop = std::max(leftPage.slugTop, rightPage.slugTop);
			combined.slugBottom = std::max(leftPage.slugBottom, rightPage.slugBottom);
			combined.unit = leftPage.unit;
			auto map = makeMap(ecs, sheet.left, combined);
			map.trimW = leftMap.trimW + rightMap.trimW;
			map.trimH = std::max(leftMap.trimH, rightMap.trimH);
			leftMap.trimLeft = map.trimLeft;
			leftMap.trimBottom = map.trimBottom;
			rightMap.trimLeft = map.trimLeft + leftMap.trimW;
			rightMap.trimBottom = map.trimBottom;

			auto* pdfPage = new PDFPage();
			setBoxes(pdfPage, combined, map);
			PageContentContext* cxt = pdfWriter.StartPageContentContext(pdfPage);
			if (!cxt) {
				spdlog::error("[rigPdfWrite] StartPageContentContext failed");
				delete pdfPage;
				pdfWriter.EndPDF();
				result.problems.push_back(
					{"page_context", "StartPageContentContext failed", {}, -1});
				return result;
			}
			// Same clip-and-borrow path as POD singles: without the borrow,
			// bleed clip would delete the right half of a verso-parented frame.
			emitPageContent(cxt, pdfPage, sheet.left, leftMap, true);
			emitPageContent(cxt, pdfPage, sheet.right, rightMap, true);
			if (opts.cropMarks) {
				const double spineX = map.trimLeft + leftMap.trimW;
				markStroke(cxt, spineX, map.trimBottom - 8.0, spineX, map.trimBottom, 0.2);
				markStroke(cxt, spineX, map.trimBottom + map.trimH, spineX,
						   map.trimBottom + map.trimH + 8.0, 0.2);
			}
			char label[160];
			std::snprintf(label, sizeof(label), "%s  %s|%s",
						  std::filesystem::path(path).filename().string().c_str(),
						  ecs.getComponent<ecs::CPage>(sheet.left).name.c_str(),
						  ecs.getComponent<ecs::CPage>(sheet.right).name.c_str());
			emitPrinterMarks(cxt, pdfWriter, combined, map, opts, label);
			if (pdfWriter.EndPageContentContext(cxt) != PDFHummus::eSuccess) {
				spdlog::error("[rigPdfWrite] EndPageContentContext failed");
				pdfWriter.EndPDF();
				result.problems.push_back({"page_context", "EndPageContentContext failed", {}, -1});
				return result;
			}
			if (pdfWriter.WritePageAndRelease(pdfPage) != PDFHummus::eSuccess) {
				spdlog::error("[rigPdfWrite] WritePageAndRelease failed");
				pdfWriter.EndPDF();
				result.problems.push_back({"write_page", "WritePageAndRelease failed", {}, -1});
				return result;
			}
		} else {
			ensureMarkSlug(combined, opts);
			const PageMap map = makeMap(ecs, primary, combined);
			auto* pdfPage = new PDFPage();
			setBoxes(pdfPage, combined, map);
			PageContentContext* cxt = pdfWriter.StartPageContentContext(pdfPage);
			if (!cxt) {
				spdlog::error("[rigPdfWrite] StartPageContentContext failed");
				delete pdfPage;
				pdfWriter.EndPDF();
				result.problems.push_back(
					{"page_context", "StartPageContentContext failed", {}, -1});
				return result;
			}
			emitPageContent(cxt, pdfPage, primary, map, true);
			char label[160];
			std::snprintf(label, sizeof(label), "%s  %s",
						  std::filesystem::path(path).filename().string().c_str(),
						  combined.name.c_str());
			emitPrinterMarks(cxt, pdfWriter, combined, map, opts, label);
			if (pdfWriter.EndPageContentContext(cxt) != PDFHummus::eSuccess) {
				spdlog::error("[rigPdfWrite] EndPageContentContext failed");
				pdfWriter.EndPDF();
				result.problems.push_back({"page_context", "EndPageContentContext failed", {}, -1});
				return result;
			}
			if (pdfWriter.WritePageAndRelease(pdfPage) != PDFHummus::eSuccess) {
				spdlog::error("[rigPdfWrite] WritePageAndRelease failed");
				pdfWriter.EndPDF();
				result.problems.push_back({"write_page", "WritePageAndRelease failed", {}, -1});
				return result;
			}
		}
	}

	if (pdfWriter.EndPDF() != PDFHummus::eSuccess) {
		spdlog::error("[rigPdfWrite] EndPDF failed path='{}'", path);
		result.problems.push_back({"end_failed", "EndPDF failed", {}, -1});
		return result;
	}
	spdlog::info("[rigPdfWrite] wrote {} ({} sheet{}{})", path, sheets.size(),
				 sheets.size() == 1 ? "" : "s", opts.spreads ? ", spreads" : "");
	result.ok = true;
	return result;
}

} // namespace pdf
} // namespace rigkit
