// No-op GPU seam so varfont_core links without OpenGL / varfont_gl.
// PDF emit only needs LayoutGlyphs + Face; Ready()/MorphReady() stay false.

#include "varfont_gl.h"

namespace ImVarFont {
namespace glr {

void SetForceCpuFallback(bool) {}
void SetPreferSlug(bool) {}
bool PreferSlug() {
	return false;
}
void SetCullEnabled(bool) {}
bool CullEnabled() {
	return false;
}
int LivePageCount() {
	return 0;
}

bool Init(GLProc) {
	return false;
}
void Shutdown() {}
bool Ready() {
	return false;
}
bool CoverageReady() {
	return false;
}
unsigned int AtlasGen() {
	return 0;
}
void BeginFrame() {}

GlyphTex RenderGlyph(const float*, int, int, int, float, bool) {
	return {};
}
GlyphTex RenderGlyphCurves(const Curve*, int, int, int, float, bool) {
	return {};
}
bool LoopBlinnReady() {
	return false;
}
GlyphTex RenderGlyphSlug(const Curve*, int, int, int, float, bool) {
	return {};
}
bool SlugReady() {
	return false;
}

bool MorphReady() {
	return false;
}
int MorphMaxTerms() {
	return 0;
}
bool UpdateMorphCurves(unsigned int*, const Curve*, const Curve*, int, int) {
	return false;
}
GlyphTex RenderMorphGlyph(unsigned int, int, int, const float*, float, float, float, float, int,
						  int, float, bool) {
	return {};
}
void DeleteMorphCurves(unsigned int* tex) {
	if (tex) {
		*tex = 0;
	}
}

GlyphTex UploadGlyph(const unsigned char*, int, int, bool) {
	return {};
}

} // namespace glr
} // namespace ImVarFont
