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
#include "CLayout.h"
#include "CPage.h"
#include "CProject.h"
#include "CText.h"
#include "LayoutLayers.h"
#include "rig/create.h"

#include <GLFW/glfw3.h>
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

	namespace fs = std::filesystem;
	const fs::path out = fs::path(AppPaths::getDataDir()) / "export" / "page.pdf";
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
		}
		if (auto* win = m_engine->getWindow()) {
			glfwSetWindowShouldClose(win, GLFW_TRUE);
		}
	}
}
