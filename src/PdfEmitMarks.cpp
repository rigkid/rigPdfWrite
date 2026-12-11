#include "PdfEmitInternal.h"

#include <algorithm>

#include "AbstractContentContext.h"
#include "CPage.h"
#include "PDFPage.h"
#include "PDFRectangle.h"
#include "PDFUsedFont.h"
#include "PDFWriter.h"
#include "PageContentContext.h"

namespace rigkit {
namespace pdf {
namespace detail {

namespace {

bool wantsMarks(const PdfExportOptions& opts) {
	return opts.cropMarks || opts.bleedMarks || opts.registrationMarks || opts.colorBars ||
		   opts.pageInfo;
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

} // namespace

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

void setPageBoxes(PDFPage* pdfPage, const ecs::CPage& page, const PageMap& map) {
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

void emitSpineMarks(PageContentContext* cxt, const PageMap& map, double leftTrimW) {
	if (!cxt) {
		return;
	}
	const double spineX = map.trimLeft + leftTrimW;
	markStroke(cxt, spineX, map.trimBottom - 8.0, spineX, map.trimBottom, 0.2);
	markStroke(cxt, spineX, map.trimBottom + map.trimH, spineX, map.trimBottom + map.trimH + 8.0,
			   0.2);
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

} // namespace detail
} // namespace pdf
} // namespace rigkit
