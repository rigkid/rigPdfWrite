#include "PdfEmitInternal.h"

#include <glm/geometric.hpp>
#include <glm/vec3.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <spdlog/spdlog.h>
#include <type_traits>

#include "ecs/MEcs.h"

#include "AbstractContentContext.h"
#include "CAssetRef.h"
#include "CColor.h"
#include "CDrawStyle.h"
#include "CEllipse.h"
#include "CImageFit.h"
#include "CLine.h"
#include "CPath.h"
#include "CRectangle.h"
#include "CText.h"
#include "ColorConvert.h"
#include "DictionaryContext.h"
#include "Image.h"
#include "JPEGImageHandler.h"
#include "LayoutOps.h"
#include "ObjectsContext.h"
#include "PDFPage.h"
#include "PDFStream.h"
#include "PDFWriter.h"
#include "PageContentContext.h"
#include "Rigz.h"

namespace rigkit {
namespace pdf {
namespace detail {

static_assert(std::is_same_v<PdfObjectId, ObjectIDType>, "PdfObjectId must match ObjectIDType");

namespace {

constexpr double kKappa = 0.5522847498307936;

struct ResolvedStyle {
	ColorSlot fill;
	ColorSlot stroke;
	float strokeWidth = 1.f;
	ecs::CDrawStyle::StrokeCap strokeCap = ecs::CDrawStyle::StrokeCap::Butt;
	ecs::CDrawStyle::StrokeJoin strokeJoin = ecs::CDrawStyle::StrokeJoin::Miter;
	std::vector<float> dashPattern;
	float dashOffset = 0.f;
};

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

glm::vec4 convertRgbSlotToCmyk(float r, float g, float b, const PdfEmitState& state) {
	return color::rgbToCmykIcc(glm::vec3(r, g, b), state.srcIccPath, state.dstIccPath,
							   state.intent);
}

ObjectIDType ensurePolicyRgbIcc(PDFWriter& pdf, PdfEmitState& state) {
	if (state.policyRgbIccObject != 0) {
		return state.policyRgbIccObject;
	}
	if (state.srcIccPath.empty()) {
		return 0;
	}
	state.policyRgbIccObject = writeIccProfile(pdf, state.srcIccPath, 3);
	return state.policyRgbIccObject;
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

void rgbaToRgb8(const rigkit::pixel::Raster& raster, std::vector<std::uint8_t>& rgb,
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

bool rgb8ToCmyk8Print(const std::vector<std::uint8_t>& rgb, std::vector<std::uint8_t>& cmyk,
					  const PdfEmitState& state) {
	const size_t pixels = rgb.size() / 3;
	if (pixels == 0) {
		return false;
	}
	cmyk.resize(pixels * 4);
	if (color::convertRgb8ToCmyk8(rgb.data(), pixels, cmyk.data(), state.srcIccPath,
								  state.dstIccPath, state.intent)) {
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

ResolvedStyle resolveStyle(MEcs& ecs, entt::entity entity, const PdfEmitState& state) {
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
			fromColor(out.fill, ecs.getComponent<ecs::CColor>(paint), state);
		}
	}
	if (ecs.hasComponent<ecs::CPaintStroke>(entity)) {
		const auto& stroke = ecs.getComponent<ecs::CPaintStroke>(entity);
		out.strokeWidth = stroke.width;
		if (stroke.paint != entt::null && ecs.hasComponent<ecs::CColor>(stroke.paint)) {
			fromColor(out.stroke, ecs.getComponent<ecs::CColor>(stroke.paint), state);
		}
	}
	forceSlotCmykFromRgb(out.fill, state);
	forceSlotCmykFromRgb(out.stroke, state);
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

void applyStyle(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ResolvedStyle& style,
				double widthScale, PdfEmitState& state) {
	const bool opFill = style.fill.on && style.fill.overprintFill;
	const bool opStroke = style.stroke.on && style.stroke.overprintStroke;
	if (opFill || opStroke) {
		const ObjectIDType id = ensureOverprint(pdf, opFill, opStroke, state.overprints);
		cxt->gs(page->GetResourcesDictionary().AddExtGStateMapping(id));
	}
	applyOpacity(cxt, page, pdf, style.fill.on ? style.fill.a : 1.f,
				 style.stroke.on ? style.stroke.a : 1.f, state);
	applySlot(cxt, page, pdf, style.fill, false, state);
	if (style.stroke.on) {
		applySlot(cxt, page, pdf, style.stroke, true, state);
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

void emitPath(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ecs::CPath& path,
			  const glm::mat4& m, const PageMap& map, const ResolvedStyle* style,
			  PdfEmitState& state) {
	if (path.empty()) {
		return;
	}
	if (style) {
		applyStyle(cxt, page, pdf, *style, widthScale(m, map.k), state);
	}
	emitPathContour(cxt, path, m, map);
	if (style) {
		paint(cxt, *style, path.evenOdd);
	}
}

void emitRect(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ecs::CRectangle& r,
			  const glm::mat4& m, const PageMap& map, const ResolvedStyle& style,
			  PdfEmitState& state) {
	applyStyle(cxt, page, pdf, style, widthScale(m, map.k), state);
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
				 PdfEmitState& state) {
	applyStyle(cxt, page, pdf, style, widthScale(m, map.k), state);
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
			  PdfEmitState& state) {
	ResolvedStyle stroke = style;
	stroke.fill.on = false;
	stroke.stroke.on = true;
	applyStyle(cxt, page, pdf, stroke, widthScale(m, map.k), state);
	const auto a = map.toPdf(xform(m, line.x1, line.y1));
	const auto b = map.toPdf(xform(m, line.x2, line.y2));
	cxt->m(a.x, a.y);
	cxt->l(b.x, b.y);
	cxt->S();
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

void emitImage(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, MEcs& ecs,
			   entt::entity entity, const glm::mat4& m, const PageMap& map, PdfEmitState& state) {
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
	const bool rewriteColour = (state.forceDeviceCmyk || state.tagUntaggedRgb) && !alreadyCmyk;

	double dimW = 0.0;
	double dimH = 0.0;
	rigkit::pixel::Raster raster;
	std::vector<std::uint8_t> rgb;
	std::vector<std::uint8_t> alpha;
	std::vector<std::uint8_t> cmyk;
	ObjectIDType imageId = 0;

	if (rewriteColour) {
		if (!rigkit::image::load(path, raster, 0) || raster.width < 1 || raster.height < 1) {
			spdlog::warn("[rigPdfWrite] image decode failed path='{}'", path);
			return;
		}
		if (state.forceDeviceCmyk) {
			rigkit::image::flattenOnWhiteInPlace(raster);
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
		if (state.forceDeviceCmyk) {
			if (!rgb8ToCmyk8Print(rgb, cmyk, state)) {
				spdlog::warn("[rigPdfWrite] CMYK convert failed path='{}'", path);
			} else {
				imageId = writeRawImageXObject(pdf, raster.width, raster.height, 4, cmyk.data(),
											   cmyk.size(), 0, true, false, 0);
			}
		} else {
			const ObjectIDType iccId = ensurePolicyRgbIcc(pdf, state);
			if (iccId == 0) {
				spdlog::warn("[rigPdfWrite] X-4 missing untagged RGB ICC path='{}'",
							 state.srcIccPath);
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

} // namespace

void fromColor(ColorSlot& slot, const ecs::CColor& color, const PdfEmitState& state) {
	slot.on = true;
	slot.r = color.rgba.r;
	slot.g = color.rgba.g;
	slot.b = color.rgba.b;
	slot.a = color.rgba.a;
	slot.c = color.cmyk.x;
	slot.m = color.cmyk.y;
	slot.y = color.cmyk.z;
	slot.k = color.cmyk.w;
	// A CMYK-authored colour is DeviceCMYK even at 0,0,0,0 (paper white).
	slot.useCmyk = color.model == static_cast<int>(ecs::ColorModel::CMYK) ||
				   (color.cmyk.x + color.cmyk.y + color.cmyk.z + color.cmyk.w) > 0.f;
	// Ink Manager: aliases and "to process" decide the plate before any colour maths.
	const color::InkTarget target = color::resolveInk(state.inkSetup, color.ink);
	const bool convertedSpot = !color.ink.empty() && !target.spot;
	if (!slot.useCmyk && !target.spot && (state.forceDeviceCmyk || convertedSpot)) {
		const glm::vec4 cmyk = convertRgbSlotToCmyk(slot.r, slot.g, slot.b, state);
		slot.c = cmyk.x;
		slot.m = cmyk.y;
		slot.y = cmyk.z;
		slot.k = cmyk.w;
		slot.useCmyk = true;
	}
	slot.ink = target.ink;
	slot.spot = target.spot;
	slot.overprintFill = color.overprintFill;
	slot.overprintStroke = color.overprintStroke;
}

void forceSlotCmykFromRgb(ColorSlot& slot, const PdfEmitState& state) {
	if (!state.forceDeviceCmyk || slot.useCmyk || slot.spot) {
		return;
	}
	const glm::vec4 cmyk = convertRgbSlotToCmyk(slot.r, slot.g, slot.b, state);
	slot.c = cmyk.x;
	slot.m = cmyk.y;
	slot.y = cmyk.z;
	slot.k = cmyk.w;
	slot.useCmyk = true;
}

void applyOpacity(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, float fillA,
				  float strokeA, PdfEmitState& state) {
	if (!cxt || !page) {
		return;
	}
	const float fa = std::clamp(fillA, 0.f, 1.f);
	const float sa = std::clamp(strokeA, 0.f, 1.f);
	if (fa >= 0.999f && sa >= 0.999f) {
		return;
	}
	// X-1a refuses vector opacity before write; live ca/CA for everything else (X-4 / POD).
	if (state.forceDeviceCmyk) {
		return;
	}
	const ObjectIDType id = ensureOpacity(pdf, fa, sa, state.opacities);
	cxt->gs(page->GetResourcesDictionary().AddExtGStateMapping(id));
}

void applySlot(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, const ColorSlot& slot,
			   bool stroke, PdfEmitState& state) {
	if (!slot.on) {
		return;
	}
	if (slot.spot) {
		const ObjectIDType id = ensureSeparation(pdf, slot, state.separations);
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

void emitEntityPrimitives(PageContentContext* cxt, PDFPage* page, PDFWriter& pdf, MEcs& ecs,
						  entt::entity entity, const glm::mat4& m, const PageMap& map,
						  PdfEmitState& state) {
	const bool isText = ecs.hasComponent<ecs::CText>(entity);
	const ResolvedStyle style = resolveStyle(ecs, entity, state);
	const bool hasPaint = style.fill.on || style.stroke.on;

	const bool imageFrame = !isText && layout::isImageFrame(ecs, entity);
	// Image frames: fill under the picture, stroke over it.
	if (imageFrame && hasPaint && style.fill.on) {
		ResolvedStyle fillOnly = style;
		fillOnly.stroke.on = false;
		if (ecs.hasComponent<ecs::CPath>(entity)) {
			emitPath(cxt, page, pdf, ecs.getComponent<ecs::CPath>(entity), m, map, &fillOnly,
					 state);
		} else if (ecs.hasComponent<ecs::CRectangle>(entity)) {
			emitRect(cxt, page, pdf, ecs.getComponent<ecs::CRectangle>(entity), m, map, fillOnly,
					 state);
		}
	}
	if (!imageFrame && ecs.hasComponent<ecs::CPath>(entity) && hasPaint) {
		emitPath(cxt, page, pdf, ecs.getComponent<ecs::CPath>(entity), m, map, &style, state);
	}
	if (!imageFrame && ecs.hasComponent<ecs::CRectangle>(entity) && hasPaint) {
		emitRect(cxt, page, pdf, ecs.getComponent<ecs::CRectangle>(entity), m, map, style, state);
	}
	if (ecs.hasComponent<ecs::CEllipse>(entity) && hasPaint) {
		emitEllipse(cxt, page, pdf, ecs.getComponent<ecs::CEllipse>(entity), m, map, style, state);
	}
	if (ecs.hasComponent<ecs::CLine>(entity) && hasPaint) {
		emitLine(cxt, page, pdf, ecs.getComponent<ecs::CLine>(entity), m, map, style, state);
	}
	if (imageFrame) {
		emitImage(cxt, page, pdf, ecs, entity, m, map, state);
	}
	if (imageFrame && hasPaint && style.stroke.on) {
		ResolvedStyle strokeOnly = style;
		strokeOnly.fill.on = false;
		if (ecs.hasComponent<ecs::CPath>(entity)) {
			emitPath(cxt, page, pdf, ecs.getComponent<ecs::CPath>(entity), m, map, &strokeOnly,
					 state);
		} else if (ecs.hasComponent<ecs::CRectangle>(entity)) {
			emitRect(cxt, page, pdf, ecs.getComponent<ecs::CRectangle>(entity), m, map, strokeOnly,
					 state);
		}
	}
}

} // namespace detail
} // namespace pdf
} // namespace rigkit
