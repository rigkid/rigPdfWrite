#include "rigPdfWrite.h"

#include "PdfEmit.h"
#include "core/RigKitEngine.h"
#include "core/pack/PackRegistry.h"
#include "ecs/MEcs.h"

#include <memory>
#include <spdlog/spdlog.h>

namespace rigkit {

rigPdfWrite::rigPdfWrite() : IPack("rigPdfWrite") {}

bool rigPdfWrite::init() {
	spdlog::info("[rigPdfWrite] init");
	return true;
}

void rigPdfWrite::setup() {
	spdlog::info("[rigPdfWrite] setup (PDF emit)");
}

bool rigPdfWrite::writeFile(const std::string& path, const pdf::PdfExportOptions& opts) {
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
struct rigPdfWriteRegistrar {
	rigPdfWriteRegistrar() {
		rigkit::PackRegistry::instance().addFactory("rigPdfWrite", []() {
			return std::shared_ptr<rigkit::IPack>(std::make_shared<rigkit::rigPdfWrite>());
		});
	}
};
static rigPdfWriteRegistrar rigPdfWrite_auto_reg;
} // namespace
