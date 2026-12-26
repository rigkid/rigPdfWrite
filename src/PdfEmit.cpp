#include "PdfEmit.h"
#include "PdfEmitInternal.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <spdlog/spdlog.h>
#include <type_traits>

#include "ecs/MEcs.h"

#include "CPage.h"
#include "CProject.h"
#include "DictionaryContext.h"
#include "DocumentContextExtenderAdapter.h"
#include "DocumentEnvelope.h"
#include "InfoDictionary.h"
#include "LayoutLayers.h"
#include "LayoutOps.h"
#include "ObjectsContext.h"
#include "PDFPage.h"
#include "PDFStream.h"
#include "PDFTextString.h"
#include "PDFWriter.h"
#include "PageContentContext.h"

namespace rigkit {
namespace pdf {

static_assert(std::is_same_v<detail::PdfObjectId, ObjectIDType>,
			  "PdfObjectId must match ObjectIDType");

namespace {

glm::mat4 shiftPageMatrix(float dx) {
	glm::mat4 m(1.f);
	m[3][0] = -dx;
	return m;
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

ObjectIDType writeOutputIntent(PDFWriter& pdf, const ecs::CProject& project) {
	if (project.pdfX.empty()) {
		return 0;
	}
	ObjectIDType profileId = 0;
	if (!project.outputProfile.empty()) {
		profileId = detail::writeIccProfile(pdf, project.outputProfile, iccChannelsFor(project));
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

} // namespace

namespace detail {

PdfObjectId writeIccProfile(PDFWriter& pdf, const std::string& path, int channels) {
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

} // namespace detail

PdfWriteResult writeFile(MEcs& ecs, const std::string& path, const PdfExportOptions& opts) {
	PdfWriteResult result;
	if (path.empty()) {
		spdlog::error("[rigPdfWrite] empty path");
		result.problems.push_back({"empty_path", "empty output path", {}, -1});
		return result;
	}

	const std::vector<entt::entity> pages = detail::collectExportPages(ecs);
	if (pages.empty()) {
		spdlog::error("[rigPdfWrite] no CPage");
		result.problems.push_back({"no_page", "document has no CPage", {}, -1});
		return result;
	}

	detail::collectFontProblems(ecs, pages, opts, result.problems);
	if (detail::wantsPdfX1a(opts)) {
		detail::collectTransparencyProblems(ecs, pages, result.problems);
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

	detail::PdfEmitState state;
	ecs::CInkSetup exportInks;
	if (const auto* docInks = color::findInkSetup(ecs.registry())) {
		exportInks = *docInks;
	}
	if (opts.convertSpotsToProcess) {
		exportInks.allToProcess = true;
	}
	state.inkSetup = exportInks.empty() ? nullptr : &exportInks;
	state.forceDeviceCmyk = detail::wantsPdfX1a(opts);
	state.tagUntaggedRgb = detail::wantsPdfX4(opts);
	state.srcIccPath = opts.untaggedRgbProfilePath;
	state.dstIccPath = opts.outputProfile;
	state.intent = color::parseRenderingIntent(opts.renderingIntent);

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
	detail::TextFaceCache faces;

	const auto sheets = detail::buildSheets(ecs, pages, opts.spreads);

	const bool emitSlug = opts.includeSlug || detail::wantsMarks(opts);
	auto emitPageContent = [&](PageContentContext* cxt, PDFPage* pdfPage, entt::entity pageEntity,
							   const detail::PageMap& map, const detail::PageMap& sheetMap,
							   const ecs::CPage& combinedSheet, bool spanningNeighbours) {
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
		std::vector<Paint> slugPaints;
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
				detail::hidden(ecs, item.entity) ||
				detail::omittedByLayerTag(ecs, item.entity, opts)) {
				continue;
			}
			const bool isSlugItem = layout::entityHasTag(ecs, item.entity, "cover-slug") ||
									layout::entityHasTag(ecs, item.entity, "slug");
			if (isSlugItem) {
				if (!emitSlug || item.shiftX != 0.f) {
					continue;
				}
				glm::mat4 m = detail::pageLocalMatrix(ecs, item.entity, item.parent);
				slugPaints.push_back({item.entity, item.parent, m});
				continue;
			}
			glm::mat4 m = detail::pageLocalMatrix(ecs, item.entity, item.parent);
			if (item.shiftX != 0.f) {
				m = shiftPageMatrix(item.shiftX) * m;
			}
			paints.push_back({item.entity, item.parent, m});
		}
		if (!paints.empty()) {
			const auto& sheet = ecs.getComponent<ecs::CPage>(pageEntity);
			detail::clipToPageBleed(cxt, map, sheet);
			for (const auto& paint : paints) {
				detail::emitEntityPrimitives(cxt, pdfPage, pdfWriter, ecs, paint.entity,
											 paint.matrix, map, state);
				detail::emitEntityText(pdfWriter, cxt, pdfPage, ecs, paint.entity, paint.matrix,
									   map, state, paint.parent, faces);
			}
			cxt->Q();
		}
		if (!slugPaints.empty()) {
			detail::clipToPageSlug(cxt, sheetMap, combinedSheet);
			for (const auto& paint : slugPaints) {
				detail::emitEntityPrimitives(cxt, pdfPage, pdfWriter, ecs, paint.entity,
											 paint.matrix, map, state);
				detail::emitEntityText(pdfWriter, cxt, pdfPage, ecs, paint.entity, paint.matrix,
									   map, state, paint.parent, faces);
			}
			cxt->Q();
		}
	};

	for (const auto& sheet : sheets) {
		if (sheet.panels.empty()) {
			continue;
		}
		// The last panel supplies the sheet's page properties (name, boxes), as the recto did
		// for a two-leaf spread.
		const auto primary = sheet.panels.back();
		ecs::CPage combined = ecs.getComponent<ecs::CPage>(primary);
		combined.unit = detail::resolvePageUnit(ecs, primary, combined);
		detail::ensureMarkSlug(combined, opts);

		if (sheet.panels.size() >= 2) {
			// Two or more leaves side by side: a printer spread, or a flat cover wrap
			// (back | spine | front, with flaps when present).
			std::vector<ecs::CPage> panelPages;
			std::vector<detail::PageMap> panelMaps;
			for (auto panel : sheet.panels) {
				ecs::CPage p = ecs.getComponent<ecs::CPage>(panel);
				p.unit = detail::resolvePageUnit(ecs, panel, p);
				detail::ensureMarkSlug(p, opts);
				panelMaps.push_back(detail::makePageMap(ecs, panel, p));
				panelPages.push_back(std::move(p));
			}
			const auto& first = panelPages.front();
			const auto& last = panelPages.back();
			combined.width = 0.f;
			combined.height = 0.f;
			combined.bleedTop = 0.f;
			combined.bleedBottom = 0.f;
			combined.slugTop = 0.f;
			combined.slugBottom = 0.f;
			for (const auto& p : panelPages) {
				combined.width += p.width;
				combined.height = std::max(combined.height, p.height);
				combined.bleedTop = std::max(combined.bleedTop, p.bleedTop);
				combined.bleedBottom = std::max(combined.bleedBottom, p.bleedBottom);
				combined.slugTop = std::max(combined.slugTop, p.slugTop);
				combined.slugBottom = std::max(combined.slugBottom, p.slugBottom);
			}
			combined.bleedLeft = first.bleedLeft;
			combined.bleedRight = last.bleedRight;
			combined.slugLeft = first.slugLeft;
			combined.slugRight = last.slugRight;
			combined.unit = first.unit;
			auto map = detail::makePageMap(ecs, sheet.panels.front(), combined);
			map.trimW = 0.0;
			map.trimH = 0.0;
			for (const auto& pm : panelMaps) {
				map.trimW += pm.trimW;
				map.trimH = std::max(map.trimH, pm.trimH);
			}
			// Each leaf's trim box sits after the previous ones; `foldX` records the
			// boundaries (spine and flap folds) for the fold marks.
			std::vector<double> foldX;
			double cursor = map.trimLeft;
			for (auto& pm : panelMaps) {
				const double w = pm.trimW;
				pm.trimLeft = cursor;
				pm.trimBottom = map.trimBottom;
				cursor += w;
				foldX.push_back(cursor - map.trimLeft);
			}
			foldX.pop_back(); // no fold after the last leaf

			auto* pdfPage = new PDFPage();
			detail::setPageBoxes(pdfPage, combined, map);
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
			for (size_t i = 0; i < sheet.panels.size(); ++i) {
				emitPageContent(cxt, pdfPage, sheet.panels[i], panelMaps[i], map, combined, true);
			}
			if (opts.cropMarks) {
				const double bleedB = static_cast<double>(combined.bleedBottom) * map.k;
				const double bleedT = static_cast<double>(combined.bleedTop) * map.k;
				for (const double x : foldX) {
					detail::emitSpineMarks(cxt, map, x, bleedB, bleedT,
										   static_cast<double>(opts.markOffsetPt),
										   static_cast<double>(opts.markLengthPt));
				}
			}
			std::string names;
			for (auto panel : sheet.panels) {
				names += (names.empty() ? "" : "|") + ecs.getComponent<ecs::CPage>(panel).name;
			}
			const std::string label =
				std::filesystem::path(path).filename().string() + "  " + names;
			detail::emitPrinterMarks(cxt, pdfWriter, combined, map, opts, label.c_str());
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
			detail::ensureMarkSlug(combined, opts);
			const detail::PageMap map = detail::makePageMap(ecs, primary, combined);
			auto* pdfPage = new PDFPage();
			detail::setPageBoxes(pdfPage, combined, map);
			PageContentContext* cxt = pdfWriter.StartPageContentContext(pdfPage);
			if (!cxt) {
				spdlog::error("[rigPdfWrite] StartPageContentContext failed");
				delete pdfPage;
				pdfWriter.EndPDF();
				result.problems.push_back(
					{"page_context", "StartPageContentContext failed", {}, -1});
				return result;
			}
			emitPageContent(cxt, pdfPage, primary, map, map, combined, true);
			char label[160];
			std::snprintf(label, sizeof(label), "%s  %s",
						  std::filesystem::path(path).filename().string().c_str(),
						  combined.name.c_str());
			detail::emitPrinterMarks(cxt, pdfWriter, combined, map, opts, label);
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
