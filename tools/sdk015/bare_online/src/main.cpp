// Saints Reborn on rexglue v0.15 - stage 5 test title: the bare title plus
// the online layer (project/src/online). See tools/sdk015/README.md.

#include <rex/app/title_app.h>

#include "generated/default/saintsrow_init.h"
#include "online/online.h"

class SaintsrowApp : public rex::app::TitleApp {
 public:
  SaintsrowApp() : TitleApp("saintsrow", GetRecompiledModule()) {}

 protected:
  rex::Result<void> OnConfigure(rex::SettingsRegistry& settings) override {
    REX_TRY_VOID(TitleApp::OnConfigure(settings));
    return sr::online::Configure(settings);
  }
};

REX_TITLE_APP(SaintsrowApp)
