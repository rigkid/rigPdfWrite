#include "rigPdf.h"

#include "PdfEmit.h"
#include "core/RigKitEngine.h"
#include "core/pack/PackRegistry.h"
#include "ecs/MEcs.h"

#include <memory>
#include <spdlog/spdlog.h>

namespace rigkit {

rigPdf::rigPdf() : IPack("rigPdf") {}

bool rigPdf::init() {
	spdlog::info("[rigPdf] init");
	return true;
}

void rigPdf::setup() {
	spdlog::info("[rigPdf] setup (PDF emit)");
}

bool rigPdf::writeFile(const std::string& path, const pdf::PdfExportOptions& opts) {
	auto* engine = getEngine();
	if (!engine) {
		return false;
	}
	auto* ecs = engine->getECSManager();
	if (!ecs) {
		return false;
	}
	return pdf::writeFile(*ecs, path, opts);
}

} // namespace rigkit

namespace {
struct rigPdfRegistrar {
	rigPdfRegistrar() {
		rigkit::PackRegistry::instance().addFactory("rigPdf", []() {
			return std::shared_ptr<rigkit::IPack>(std::make_shared<rigkit::rigPdf>());
		});
	}
};
static rigPdfRegistrar rigPdf_auto_reg;
} // namespace
