# pdf

A4 page (`CPage` in mm, 3 mm bleed) with a paper plate, spot bar, crop tick, and shaped `CText` (`RobotoFlex.ttf`, `features=liga`). Setup writes `data/export/page.pdf`.

Needs FreeType + [ImVarFont](https://github.com/GitBruno/ImVarFont) for shaped text (`-DIMVARFONT_ROOT=...`). HarfBuzz optional (system).

```bash
cmake -S packs/rigPdf/examples/pdf -B packs/rigPdf/examples/pdf/build -DIMVARFONT_ROOT=D:/repos/ImVarFont
cmake --build packs/rigPdf/examples/pdf/build --target pdf
./packs/rigPdf/examples/pdf/build/bin/pdf --smoke-pdf
```
