// Saints Reborn on rexglue v0.15 - stage 1 bare title (see tools/sdk015).

#include <rex/app/title_app.h>

#include "generated/default/saintsrow_init.h"

class SaintsrowApp : public rex::app::TitleApp {
 public:
  SaintsrowApp() : TitleApp("saintsrow", GetRecompiledModule()) {}
};

REX_TITLE_APP(SaintsrowApp)
