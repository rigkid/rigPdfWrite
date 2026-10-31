#pragma once

#include "core/U_core.h"

class PdfApp : public rigkit::IApp {
  public:
	PdfApp();
	void parseCommandLineArgs(const rigkit::CommandLineArgs& args) override;
	void setup() override;
	void update(float) override {}
	void draw() override {}

  private:
	bool m_smoke = false;
};
