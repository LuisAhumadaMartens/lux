#ifndef UMBRA_C_API_UI_TESTING_H_
#define UMBRA_C_API_UI_TESTING_H_

#include "umbra/c_api/c_api.h"
#include "umbra/ui/driver.h"

namespace umbra::c_api::testing {

[[nodiscard]] ui::UiDriver* FindUiDriver(lux_ui_handle ui);

}

#endif
