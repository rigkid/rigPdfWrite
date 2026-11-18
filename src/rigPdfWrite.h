#pragma once

#include <string>

#include "PdfEmit.h"
#include "core/pack/IPack.h"

namespace rigkit {

class MEcs;

/**
 * @brief PDF emit pack - pages, paths, and text to a file (PDF-Writer).
 * @details Leaf IO. Walks `CPage` / `CPath` / primitives / `CText`; writes
 * TrimBox / BleedBox from the page POD and Info from `CProject`. Does not
 * store Hummus handles on components. Named ink (`CColor::ink`) emits as
 * Separation. Document envelope maps to Info + XMP (`CProject` title/author/
 * dates/`colorSpace`). `overprintFill`/`overprintStroke` to ExtGState. Non-empty
 * `pdfX` to OutputIntent (+ DestOutputProfile when `outputProfile` is set).
 * When ImVarFont + FreeType are available, `CText` is shaped with
 * `varfont_core` (optional system HarfBuzz) before glyph emit - no OpenGL.
 */
class rigPdfWrite : public IPack {
  public:
	rigPdfWrite();
	bool init() override;
	void setup() override;

	/**
	 * @brief Write the current ECS document to @p path.
	 * @return `ok` false when the engine/ECS is missing or emit fails.
	 */
	pdf::PdfWriteResult writeFile(const std::string& path, const pdf::PdfExportOptions& opts = {});
};

} // namespace rigkit
