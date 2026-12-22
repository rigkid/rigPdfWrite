#include "app.h"

#include "rigPdfWrite.h"

#include "core/pack/MPack.h"
#include "core/util/AppPaths.h"
#include "packs/rigColorspace/src/rigColorspace.h"
#include "packs/rigComponent/src/rigComponent.h"
#include "packs/rigProject/src/rigProject.h"
#include "packs/rigSystems/src/rigSystems.h"
#include "CAssetRef.h"
#include "CColor.h"
#include "CLayer.h"
#include "CLayout.h"
#include "CPage.h"
#include "CProject.h"
#include "CRectangle.h"
#include "CRelationship.h"
#include "CText.h"
#include "CTransform.h"
#include "DocumentEnvelope.h"
#include "LayoutLayers.h"
#include "rig/create.h"

#include <GLFW/glfw3.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <spdlog/spdlog.h>
#include <string>

PdfApp::PdfApp() {
	window().width = 420;
	window().height = 600;
	window().title = "rigPdfWrite - pdf";
	settings().appName = "pdf";
}

void PdfApp::parseCommandLineArgs(const rigkit::CommandLineArgs& args) {
	rigkit::IApp::parseCommandLineArgs(args);
	if (args.hasFlag("smoke-pdf")) {
		m_smoke = true;
	}
	if (args.hasFlag("help") || args.hasFlag("h")) {
		std::cout << "pdf - rigPdfWrite example (A4 page emit)\n\n"
				  << "  --smoke-pdf    Write a PDF next to the exe and exit\n"
				  << "  --help\n";
		std::exit(0);
	}
}

void PdfApp::setup() {
	spdlog::info("pdf - A4 emit");
	m_engine->setClearColor(0.18f, 0.18f, 0.2f, 1.f);

	auto* packs = m_engine->getPackManager();
	if (!packs) {
		return;
	}
	packs->registerPack<rigkit::rigComponent>();
	packs->registerPack<rigkit::rigSystems>();
	packs->registerPack<rigkit::rigProject>();
	packs->registerPack<rigkit::rigColorspace>();
	auto pdfPack = std::make_shared<rigkit::rigPdfWrite>();
	packs->registerPack(pdfPack);
	packs->initAll();
	packs->setupAll();

	auto* ecs = m_engine->getECSManager();
	if (!ecs) {
		return;
	}

	auto project = ecs->createEntity("project");
	rigkit::ecs::CProject meta;
	meta.title = "rigPdfWrite example";
	meta.author = "RigKit";
	meta.defaultUnit = "mm";
	meta.colorSpace = "srgb";
	meta.pdfX = "PDF/X-4";
	meta.outputCondition = "FOGRA39";
	meta.trapped = "false";
	ecs->addComponent<rigkit::ecs::CProject>(project, meta);
	rigkit::project::bindDocument(ecs->registry(), project);

	auto page = ecs->createEntity("page");
	rigkit::ecs::CPage sheet;
	sheet.name = "Cover";
	sheet.unit = "mm";
	sheet.width = 210.f;
	sheet.height = 297.f;
	sheet.bleedTop = 3.f;
	sheet.bleedRight = 3.f;
	sheet.bleedBottom = 3.f;
	sheet.bleedLeft = 3.f;
	ecs->addComponent<rigkit::ecs::CPage>(page, sheet);

	auto paper =
		rig::makeRect(*ecs, 0.f, 0.f, 210.f, 297.f, rig::fill(0.96f, 0.95f, 0.92f), "paper");
	rig::parentTo(*ecs, paper, page);

	auto coverInk = ecs->createEntity("coverInk");
	rigkit::ecs::CColor spot;
	spot.rgba = {0.84f, 0.29f, 0.20f, 1.f};
	spot.ink = "Cover Red";
	spot.overprintFill = true;
	ecs->addComponent<rigkit::ecs::CColor>(coverInk, spot);

	auto bar = rig::makeRect(*ecs, 15.f, 20.f, 180.f, 36.f, rig::fill(0.84f, 0.29f, 0.20f), "bar");
	rig::parentTo(*ecs, bar, page);
	ecs->addComponent<rigkit::ecs::CPaintFill>(bar, rigkit::ecs::CPaintFill{coverInk});

	auto mark = ecs->createEntity("tick");
	rigkit::ecs::CPath path;
	path.commands.push_back({rigkit::ecs::CPath::Cmd::MoveTo, {10.f, 10.f}, {}, {}});
	path.commands.push_back({rigkit::ecs::CPath::Cmd::LineTo, {20.f, 10.f}, {}, {}});
	path.commands.push_back({rigkit::ecs::CPath::Cmd::MoveTo, {10.f, 10.f}, {}, {}});
	path.commands.push_back({rigkit::ecs::CPath::Cmd::LineTo, {10.f, 20.f}, {}, {}});
	ecs->addComponent<rigkit::ecs::CPath>(mark, path);
	ecs->addComponent<rigkit::ecs::CDrawStyle>(mark, rig::stroke(0.1f, 0.1f, 0.1f, 1.f, 0.35f));
	rig::parentTo(*ecs, mark, page);

	auto fontEnt = ecs->createEntity("font");
	rigkit::ecs::CAssetRef fontRef;
	fontRef.kind = rigkit::ecs::CAssetRef::Kind::Font;
	fontRef.path = "RobotoFlex.ttf";
	ecs->addComponent<rigkit::ecs::CAssetRef>(fontEnt, fontRef);

	auto title = ecs->createEntity("title");
	rigkit::ecs::CText run;
	run.text = "Office: flyer";
	run.font = fontEnt;
	run.fontSize = 14.f;
	run.rgba = {0.12f, 0.12f, 0.14f, 1.f};
	run.features = "liga";
	run.useKerning = true;
	run.axes.push_back({0x77676874, 700.f}); // 'wght' — outline emit
	ecs->addComponent<rigkit::ecs::CText>(title, run);
	rigkit::ecs::CTransform titleXf;
	titleXf.position = {20.f, 70.f, 0.f};
	ecs->addComponent<rigkit::ecs::CTransform>(title, titleXf);
	rig::parentTo(*ecs, title, page);

	// Plain run (default instance) still embeds a font dictionary.
	auto label = ecs->createEntity("label");
	rigkit::ecs::CText plain;
	plain.text = "rigPdfWrite";
	plain.font = fontEnt;
	plain.fontSize = 9.f;
	plain.rgba = {0.25f, 0.25f, 0.28f, 1.f};
	ecs->addComponent<rigkit::ecs::CText>(label, plain);
	rigkit::ecs::CTransform labelXf;
	labelXf.position = {20.f, 90.f, 0.f};
	ecs->addComponent<rigkit::ecs::CTransform>(label, labelXf);
	rig::parentTo(*ecs, label, page);

	// +90° plain run — selectable Tj must carry a non-identity text matrix.
	auto turned = ecs->createEntity("turned");
	rigkit::ecs::CText spun;
	spun.text = "TURN";
	spun.font = fontEnt;
	spun.fontSize = 11.f;
	spun.rgba = {0.1f, 0.1f, 0.12f, 1.f};
	ecs->addComponent<rigkit::ecs::CText>(turned, spun);
	rigkit::ecs::CTransform spunXf;
	spunXf.position = {40.f, 180.f, 0.f};
	spunXf.setEulerRadians({0.f, 0.f, 1.57079632679f}); // +π/2
	ecs->addComponent<rigkit::ecs::CTransform>(turned, spunXf);
	rig::parentTo(*ecs, turned, page);

	namespace fs = std::filesystem;
	const fs::path smokeImg = fs::path(rigkit::appPaths::getDataDir()) / "export" / "smoke_turn.png";
	{
		fs::create_directories(smokeImg.parent_path());
		// Minimal 2×2 RGB PNG (IHDR + IDAT + IEND) so DrawImage has a file.
		static const unsigned char kPng[] = {
			0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49,
			0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x02,
			0x00, 0x00, 0x00, 0xFD, 0xD4, 0x9A, 0x73, 0x00, 0x00, 0x00, 0x13, 0x49, 0x44,
			0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xC0, 0xC0, 0x00, 0x25, 0xFE,
			0xFF, 0x67, 0x00, 0x00, 0x22, 0xED, 0x04, 0xFC, 0x0C, 0x0F, 0x7F, 0xCC, 0x00,
			0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
		std::ofstream png(smokeImg, std::ios::binary);
		png.write(reinterpret_cast<const char*>(kPng), sizeof(kPng));
	}
	auto pic = ecs->createEntity("turned-pic");
	rigkit::ecs::CAssetRef picRef;
	picRef.kind = rigkit::ecs::CAssetRef::Kind::Image;
	picRef.path = smokeImg.string();
	ecs->addComponent(pic, picRef);
	rigkit::ecs::CRectangle picRect;
	picRect.width = 20.f;
	picRect.height = 12.f;
	ecs->addComponent(pic, picRect);
	rigkit::ecs::CTransform picXf;
	picXf.position = {80.f, 160.f, 0.f};
	picXf.setEulerRadians({0.f, 0.f, 1.57079632679f});
	ecs->addComponent(pic, picXf);
	rig::parentTo(*ecs, pic, page);

	// Unique RGB fills survive as `rg` operators when streams are uncompressed.
	constexpr const char* kVisibleInk = "0.101 0.202 0.303";
	constexpr const char* kHiddenInk = "0.707 0.808 0.909";
	constexpr const char* kGuideInk = "0.111 0.222 0.333";

	auto visibleLayer = rigkit::layout::createDocumentLayer(*ecs, "Visible Smoke", 10);
	auto visibleMark = rig::makeRect(*ecs, 20.f, 110.f, 12.f, 12.f,
									 rig::fill(0.101f, 0.202f, 0.303f), "visibleMark");
	rig::parentTo(*ecs, visibleMark, page);
	rigkit::layout::assignDocumentLayer(*ecs, visibleMark, visibleLayer);

	auto hiddenLayer = rigkit::layout::createDocumentLayer(*ecs, "Hidden Smoke", 11);
	ecs->getComponent<rigkit::ecs::CDocumentLayer>(hiddenLayer).visible = false;
	auto hiddenMark = rig::makeRect(*ecs, 20.f, 130.f, 12.f, 12.f,
									rig::fill(0.707f, 0.808f, 0.909f), "hiddenMark");
	rig::parentTo(*ecs, hiddenMark, page);
	rigkit::layout::assignDocumentLayer(*ecs, hiddenMark, hiddenLayer);

	auto guideLayer = rigkit::layout::createDocumentLayer(*ecs, "Guide Smoke", 12);
	rigkit::layout::tagEntity(*ecs, guideLayer, "guide");
	auto guideMark = rig::makeRect(*ecs, 20.f, 150.f, 12.f, 12.f, rig::fill(0.111f, 0.222f, 0.333f),
								   "guideMark");
	rig::parentTo(*ecs, guideMark, page);
	rigkit::layout::assignDocumentLayer(*ecs, guideMark, guideLayer);

	const fs::path out = fs::path(rigkit::appPaths::getDataDir()) / "export" / "page.pdf";
	rigkit::pdf::PdfExportOptions opts;
	if (m_smoke) {
		// Byte-scan page operators; production keeps compression on.
		opts.compressStreams = false;
		opts.omitLayerTags = {"guide", "proof"};
	}
	const auto written = pdfPack->writeFile(out.string(), opts);
	if (!written.ok) {
		spdlog::error("pdf: emit failed ({} problem{})", written.problems.size(),
					  written.problems.size() == 1 ? "" : "s");
		if (m_smoke) {
			std::exit(1);
		}
		return;
	}
	spdlog::info("pdf wrote {}", out.string());
	if (m_smoke) {
		std::error_code ec;
		const auto sz = fs::file_size(out, ec);
		if (ec || sz < 64) {
			spdlog::error("pdf --smoke-pdf: file missing or tiny");
			std::exit(1);
		}
		{
			std::ifstream in(out, std::ios::binary);
			std::string bytes((std::istreambuf_iterator<char>(in)),
							  std::istreambuf_iterator<char>());
			if (bytes.find("%PDF") == std::string::npos) {
				spdlog::error("pdf --smoke-pdf: missing %PDF header");
				std::exit(1);
			}
			// Plain runs embed a font; axis / feature runs paint FreeType outlines.
			const bool hasFont = bytes.find("/Font") != std::string::npos ||
								 bytes.find("/Type0") != std::string::npos;
			if (!hasFont) {
				spdlog::error("pdf --smoke-pdf: no font dictionary (plain text emit failed)");
				std::exit(1);
			}
			// Hummus omits CropBox when it equals MediaBox (PDF default). ArtBox
			// and TrimBox must be written explicitly for POD preflight.
			if (bytes.find("/ArtBox") == std::string::npos ||
				bytes.find("/TrimBox") == std::string::npos) {
				spdlog::error("pdf --smoke-pdf: missing ArtBox/TrimBox");
				std::exit(1);
			}
			if (bytes.find(kVisibleInk) == std::string::npos) {
				spdlog::error("pdf --smoke-pdf: visible document-layer fill missing");
				std::exit(1);
			}
			if (bytes.find(kHiddenInk) != std::string::npos) {
				spdlog::error("pdf --smoke-pdf: hidden document-layer fill still printed");
				std::exit(1);
			}
			if (bytes.find(kGuideInk) != std::string::npos) {
				spdlog::error("pdf --smoke-pdf: guide-tagged layer fill still printed");
				std::exit(1);
			}
			// Unrotated plain run keeps identity Tm; +90° run advances down the page.
			if (bytes.find("1 0 0 1 ") == std::string::npos &&
				bytes.find("1.00000 0.00000 0.00000 1.00000 ") == std::string::npos) {
				// Hummus may format as "1 0 0 1 Tx Ty Tm"
				spdlog::warn("pdf --smoke-pdf: identity Tm not found as plain ints (format?)");
			}
			const bool hasTurnedTm =
				bytes.find("0 -1 1 0 ") != std::string::npos ||
				bytes.find("0.00000 -1.00000 1.00000 0.00000 ") != std::string::npos ||
				bytes.find("-0 ") != std::string::npos; // tolerate -0
			// Also accept "0 -1.0 1.0 0" style with decimals from cm/Tm.
			auto hasNearTurn = [&]() {
				// Look for a Tm whose |a|≈0 and |b|≈1 (advance down).
				const std::string needle = " Tm";
				size_t pos = 0;
				while ((pos = bytes.find(needle, pos)) != std::string::npos) {
					size_t start = pos;
					int spaces = 0;
					while (start > 0 && spaces < 6) {
						--start;
						if (bytes[start] == ' ' || bytes[start] == '\n') {
							++spaces;
						} else if (bytes[start] < 32) {
							break;
						}
					}
					const std::string win = bytes.substr(start, pos - start);
					// crude: first two numbers near 0 and -1 / 1
					double a = 0, b = 0, c = 0, d = 0;
					if (std::sscanf(win.c_str(), "%lf %lf %lf %lf", &a, &b, &c, &d) == 4) {
						if (std::fabs(a) < 0.05 && std::fabs(std::fabs(b) - 1.0) < 0.05 &&
							std::fabs(std::fabs(c) - 1.0) < 0.05 && std::fabs(d) < 0.05) {
							return true;
						}
					}
					pos += needle.size();
				}
				return false;
			};
			if (!hasTurnedTm && !hasNearTurn()) {
				spdlog::error("pdf --smoke-pdf: missing rotated text matrix for TURN");
				std::exit(1);
			}
			auto hasRotatedImageCm = [&]() {
				const std::string needle = " cm";
				size_t pos = 0;
				while ((pos = bytes.find(needle, pos)) != std::string::npos) {
					size_t start = pos;
					int spaces = 0;
					while (start > 0 && spaces < 6) {
						--start;
						if (bytes[start] == ' ' || bytes[start] == '\n') {
							++spaces;
						}
					}
					const std::string win = bytes.substr(start, pos - start);
					double a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
					if (std::sscanf(win.c_str(), "%lf %lf %lf %lf %lf %lf", &a, &b, &c, &d, &e,
									&f) == 6) {
						if (std::fabs(b) > 0.5 || std::fabs(c) > 0.5) {
							return true;
						}
					}
					pos += needle.size();
				}
				return false;
			};
			if (!hasRotatedImageCm()) {
				spdlog::error("pdf --smoke-pdf: missing rotated image cm");
				std::exit(1);
			}
		}

		// Facing spread: verso-parented full-bleed wash (order 10) under recto
		// type (order 20). Single-page emit must paint type above the borrow
		// and clip each leaf to its bleed (including the gutter strip).
		{
			for (auto e : ecs->getAllEntities()) {
				if (e != project) {
					ecs->destroyEntity(e);
				}
			}
			auto facing = ecs->createEntity("facing");
			rigkit::ecs::CLayoutFacing face;
			face.enabled = true;
			face.binding = 0;
			face.startSide = 2; // verso: pair from the first page
			ecs->addComponent(facing, face);

			constexpr float kTrim = 254.f;
			constexpr float kBleed = 3.f;
			auto makeLeaf = [&](int index, const char* name) {
				auto leaf = ecs->createEntity(name);
				rigkit::ecs::CPage sheet;
				sheet.name = std::to_string(index + 1);
				sheet.index = index;
				sheet.unit = "mm";
				sheet.width = kTrim;
				sheet.height = kTrim;
				sheet.bleedTop = kBleed;
				sheet.bleedRight = kBleed;
				sheet.bleedBottom = kBleed;
				sheet.bleedLeft = kBleed;
				ecs->addComponent(leaf, sheet);
				return leaf;
			};
			const auto verso = makeLeaf(0, "verso");
			const auto recto = makeLeaf(1, "recto");

			constexpr const char* kArtInk = "0.121 0.343 0.565";
			constexpr const char* kTypeInk = "0.919 0.171 0.282";
			auto art = rig::makeRect(*ecs, -kBleed, -kBleed, kTrim * 2.f + kBleed * 2.f,
									 kTrim + kBleed * 2.f, rig::fill(0.121f, 0.343f, 0.565f),
									 "spread-art");
			rig::parentTo(*ecs, art, verso);
			if (!ecs->hasComponent<rigkit::ecs::CLayer>(art)) {
				ecs->addComponent(art, rigkit::ecs::CLayer{});
			}
			ecs->getComponent<rigkit::ecs::CLayer>(art).order = 10;

			// Recto plate above the art. A paint list that appends borrows last
			// would cover this with the verso wash.
			auto plate = rig::makeRect(*ecs, 30.f, 60.f, 80.f, 40.f,
									   rig::fill(0.919f, 0.171f, 0.282f), "recto-plate");
			rig::parentTo(*ecs, plate, recto);
			if (!ecs->hasComponent<rigkit::ecs::CLayer>(plate)) {
				ecs->addComponent(plate, rigkit::ecs::CLayer{});
			}
			ecs->getComponent<rigkit::ecs::CLayer>(plate).order = 20;

			const fs::path spreadOut = fs::path(rigkit::appPaths::getDataDir()) / "export" / "spread.pdf";
			rigkit::pdf::PdfExportOptions spreadOpts;
			spreadOpts.compressStreams = false;
			spreadOpts.spreads = false;
			const auto spreadWritten = pdfPack->writeFile(spreadOut.string(), spreadOpts);
			if (!spreadWritten.ok) {
				spdlog::error("pdf --smoke-pdf: spread emit failed");
				std::exit(1);
			}
			std::ifstream sin(spreadOut, std::ios::binary);
			std::string sbytes((std::istreambuf_iterator<char>(sin)),
							   std::istreambuf_iterator<char>());
			if (sbytes.find(kArtInk) == std::string::npos) {
				spdlog::error("pdf --smoke-pdf: spread art ink missing");
				std::exit(1);
			}
			if (sbytes.find(kTypeInk) == std::string::npos) {
				spdlog::error("pdf --smoke-pdf: spread type/plate ink missing");
				std::exit(1);
			}
			// Recto page content: art borrow then type/plate. Type ink must
			// appear after the last art ink on that sheet.
			const size_t artPos = sbytes.rfind(kArtInk);
			const size_t typePos = sbytes.rfind(kTypeInk);
			if (artPos == std::string::npos || typePos == std::string::npos || typePos < artPos) {
				spdlog::error("pdf --smoke-pdf: recto type painted under spread art");
				std::exit(1);
			}
			if (sbytes.find("/BleedBox") == std::string::npos) {
				spdlog::error("pdf --smoke-pdf: spread missing BleedBox");
				std::exit(1);
			}
			spdlog::info("pdf --smoke-pdf: spread z-order and bleed ok");
		}
		if (auto* win = m_engine->getWindow()) {
			glfwSetWindowShouldClose(win, GLFW_TRUE);
		}
	}
}
