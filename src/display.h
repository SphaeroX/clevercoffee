// Optionales OLED (SH1106 oder SSD1306, 128x64). Fehlt es oder faellt es aus, passiert nichts.
#pragma once

#include "logic/app_config.h"

namespace silvia::display {

/// Startet eine Task niedriger Prioritaet, die das Display sucht und bei Misserfolg endet.
void begin(DisplayType type);

} // namespace silvia::display
