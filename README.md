# rigPdfWrite

PDF emit from existing page / path / text POD. Vendors [PDF-Writer](https://github.com/galkahana/PDF-Writer) (Apache-2.0) inside the pack. Leaf - nothing else should depend on it.

Walks `CPage` (trim, bleed, slug, unit, origin), content parented via `CRelationship`, and writes:

- `CPath`, `CRectangle`, `CEllipse`, `CLine` with `CDrawStyle` / Separation / overprint
- `CAssetRef` (Kind::Image) + `CRectangle` as a placed JPEG / PNG / TIFF
- `CText` shaped via ImVarFont `varfont_core` + FreeType (optional system HarfBuzz for GPOS / `features`), then embedded TTF/OTF through Hummus - no OpenGL / no `rigVarFont` pack dep
- Info / XMP / PDF/X OutputIntents from `CProject`

When ImVarFont or FreeType is missing at configure time, `CText` falls back to Hummus `WriteText` (no GSUB/GPOS).

Hummus types stay in the pack `.cpp`.

```cpp
auto pdf = std::make_shared<rigkit::rigPdfWrite>();
packs->registerPack(pdf);
packs->initAll();
packs->setupAll();
pdf->writeFile(rigkit::appPaths::joinPath(rigkit::appPaths::getDataDir(), "export/page.pdf"));
```

Or `rigkit::pdf::writeFile(*ecs, path)`.

## Shape deps

Same model as **rigVarFont**:

| Dep | Role |
|-----|------|
| [ImVarFont](https://github.com/GitBruno/ImVarFont) | External lib - `varfont_core` only (`-DIMVARFONT_ROOT=...`) |
| FreeType | System, required for shaped text |
| HarfBuzz | Optional system (pkg-config) - not a RigKit pack |

A no-op `varfont_gl` stub links so core does not pull OpenGL into this leaf.

## Example

```bash
cmake -S packs/rigPdfWrite/examples/pdf -B packs/rigPdfWrite/examples/pdf/build -DIMVARFONT_ROOT=../ImVarFont
cmake --build packs/rigPdfWrite/examples/pdf/build --target example-pdf
./packs/rigPdfWrite/examples/pdf/build/bin/example-pdf --smoke-pdf
```

Writes `<exeDir>/data/export/page.pdf`. Example ships `data/fonts/RobotoFlex.ttf` and a `CText` run with `features=liga`.

**Pi risk:** FetchContent pulls PDF-Writer + bundled FreeType/zlib/libpng/libjpeg. Compiles on arm64; first configure is heavy. OpenSSL is off (`PDFHUMMUS_NO_OPENSSL`). System FreeType (+ optional HarfBuzz) add another link path for shaping.

## Style

Format first-party `src/` and `examples/` with clang-format before commit (never `third_party/`).

```bash
./tools/format.sh
./tools/install-hooks.sh    # once per clone - pre-commit formats staged C/C++
```

Hooks only look for `clang-format` on PATH and warn, without formatting, when it is missing. Put it on PATH:

- **Windows:** install [LLVM](https://github.com/llvm/llvm-project/releases) (enable "Add LLVM to the system PATH"), or `winget install LLVM.LLVM`, then open a new shell. Confirm: `clang-format --version`.
- **macOS:** `brew install clang-format`
- **Linux:** `sudo apt install clang-format`

From a RigKit host checkout, `./tools/install-hooks.sh` wires every pack repo. Full policy: [RigKit packs Style](https://github.com/rigkid/RigKit/blob/main/packs/README.md#style).

[API/docs](https://rigkid.github.io/rigPdfWrite/)
