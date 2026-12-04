# pdf

A4 page (`CPage` in mm, 3 mm bleed) with a paper plate, spot bar, crop tick, and shaped `CText` (`RobotoFlex.ttf`, `features=liga`). Setup writes `data/export/page.pdf`.

Needs FreeType + [ImVarFont](https://github.com/GitBruno/ImVarFont) for shaped text (`-DIMVARFONT_ROOT=...`). HarfBuzz optional (system).

```bash
cmake -S packs/rigPdfWrite/examples/pdf -B packs/rigPdfWrite/examples/pdf/build -DIMVARFONT_ROOT=../ImVarFont
cmake --build packs/rigPdfWrite/examples/pdf/build --target example-pdf
./packs/rigPdfWrite/examples/pdf/build/bin/example-pdf --smoke-pdf
```
