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

void markStroke(PageContentContext* cxt, double x0, double y0, double x1, double y1,
				double width = 0.25) {
	cxt->w(width);
	// Registration-like ink on every plate (not DeviceRGB — PDF/X rejects RGB marks).
	cxt->K(1.0, 1.0, 1.0, 1.0);
	cxt->m(x0, y0);
	cxt->l(x1, y1);
	cxt->S();
}

void markCropCorner(PageContentContext* cxt, double tx, double ty, double dx, double dy,
					double outsetX, double outsetY, double length) {
	// Marks sit outside the bleed. `tx`/`ty` stay on the edge the mark names
	// (trim for crop marks, bleed for bleed marks).
	markStroke(cxt, tx + dx * outsetX, ty, tx + dx * (outsetX + length), ty);
	markStroke(cxt, tx, ty + dy * outsetY, tx, ty + dy * (outsetY + length));
}

void markRegistration(PageContentContext* cxt, double cx, double cy, double r) {
	markStroke(cxt, cx - r, cy, cx + r, cy, 0.25);
	markStroke(cxt, cx, cy - r, cx, cy + r, 0.25);
	const double k = 0.5522847498 * r;
	cxt->w(0.25);
	cxt->K(1.0, 1.0, 1.0, 1.0);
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

bool wantsMarks(const PdfExportOptions& opts) {
	return opts.cropMarks || opts.bleedMarks || opts.registrationMarks || opts.colorBars ||
		   opts.pageInfo;
}

void ensureMarkSlug(ecs::CPage& page, const PdfExportOptions& opts) {
	if (!wantsMarks(opts)) {
		if (!opts.includeSlug) {
			page.slugLeft = 0.f;
			page.slugRight = 0.f;
			page.slugTop = 0.f;
			page.slugBottom = 0.f;
		}
		return;
	}
	const double k = unitToPoints(page.unit);
	const float off = std::max(0.f, opts.markOffsetPt);
	const float len = std::max(1.f, opts.markLengthPt);
	const float room = static_cast<float>((off + len + 10.f) / k);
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

void clipToPageSlug(PageContentContext* cxt, const PageMap& map, const ecs::CPage& page) {
	if (!cxt) {
		return;
	}
	const double bleedL = static_cast<double>(page.bleedLeft) * map.k;
	const double bleedR = static_cast<double>(page.bleedRight) * map.k;
	const double bleedB = static_cast<double>(page.bleedBottom) * map.k;
	const double bleedT = static_cast<double>(page.bleedTop) * map.k;
	const double slugL = static_cast<double>(page.slugLeft) * map.k;
	const double slugR = static_cast<double>(page.slugRight) * map.k;
	const double slugB = static_cast<double>(page.slugBottom) * map.k;
	const double slugT = static_cast<double>(page.slugTop) * map.k;
	const double x0 = map.trimLeft - bleedL - slugL;
	const double y0 = map.trimBottom - bleedB - slugB;
	const double x1 = map.trimLeft + map.trimW + bleedR + slugR;
	const double y1 = map.trimBottom + map.trimH + bleedT + slugT;
	cxt->q();
	cxt->m(x0, y0);
	cxt->l(x1, y0);
	cxt->l(x1, y1);
	cxt->l(x0, y1);
	cxt->h();
	cxt->W();
	cxt->n();
}

void emitSpineMarks(PageContentContext* cxt, const PageMap& map, double leftTrimW, double bleedB,
					double bleedT, double offset, double length) {
	if (!cxt) {
		return;
	}
	const double spineX = map.trimLeft + leftTrimW;
	const double gap = std::max(0.0, offset);
	const double len = std::max(1.0, length);
	markStroke(cxt, spineX, map.trimBottom - bleedB - gap - len, spineX,
			   map.trimBottom - bleedB - gap, 0.25);
	markStroke(cxt, spineX, map.trimBottom + map.trimH + bleedT + gap, spineX,
			   map.trimBottom + map.trimH + bleedT + gap + len, 0.25);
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
	const double off = std::max(0.0, static_cast<double>(opts.markOffsetPt));
	const double len = std::max(1.0, static_cast<double>(opts.markLengthPt));

	if (opts.cropMarks) {
		markCropCorner(cxt, tL, tB, -1.0, -1.0, bleedL + off, bleedB + off, len);
		markCropCorner(cxt, tR, tB, 1.0, -1.0, bleedR + off, bleedB + off, len);
		markCropCorner(cxt, tL, tT, -1.0, 1.0, bleedL + off, bleedT + off, len);
		markCropCorner(cxt, tR, tT, 1.0, 1.0, bleedR + off, bleedT + off, len);
	}
	if (opts.bleedMarks && (bleedL + bleedR + bleedB + bleedT) > 0.1) {
		const double bL = tL - bleedL;
		const double bB = tB - bleedB;
		const double bR = tR + bleedR;
		const double bT = tT + bleedT;
		markCropCorner(cxt, bL, bB, -1.0, -1.0, off, off, len * 0.65);
		markCropCorner(cxt, bR, bB, 1.0, -1.0, off, off, len * 0.65);
		markCropCorner(cxt, bL, bT, -1.0, 1.0, off, off, len * 0.65);
		markCropCorner(cxt, bR, bT, 1.0, 1.0, off, off, len * 0.65);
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
		const double y = tT + bleedT + std::max(off, 3.0);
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
			cxt->WriteText(tL + 12.0, tB - bleedB - std::max(off, 6.0) - 12.0, info, opt);
		}
	}
}

} // namespace detail
} // namespace pdf
} // namespace rigkit
