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

pdf::PdfWriteResult rigPdfWrite::writeFile(const std::string& path,
										   const pdf::PdfExportOptions& opts) {
	pdf::PdfWriteResult result;
	auto* engine = getEngine();
	if (!engine) {
		result.problems.push_back({"no_engine", "engine missing", {}, -1});
		return result;
	}
	auto* ecs = engine->getECSManager();
	if (!ecs) {
		result.problems.push_back({"no_ecs", "ECS missing", {}, -1});
		return result;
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
