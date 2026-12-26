#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"

static void PrintThemeReport(lux_handle player) {
  size_t size = 0;
  char* report = NULL;
  if (lux_theme_read_report(player, NULL, &size) !=
      LUX_STATUS_BUFFER_TOO_SMALL) {
    return;
  }
  report = malloc(size);
  if (report != NULL &&
      lux_theme_read_report(player, report, &size) == LUX_STATUS_OK &&
      fwrite(report, 1, size, stdout) == size) {
    putchar('\n');
  }
  free(report);
}

int UseDuskTheme(lux_handle player, const uint8_t* bundle, size_t bundle_size) {
  static const char kKey[] = "ui.theme.id";
  static const char kDusk[] = "com.example.theme.dusk";
  lux_theme_registration registration = {0};
  uint8_t registered = 0;
  int selected = 0;
  registration.struct_size = sizeof(registration);
  registration.bundle = bundle;
  registration.bundle_size = bundle_size;
  if (lux_theme_register(player, &registration, &registered) == LUX_STATUS_OK &&
      registered != 0) {
    selected = lux_settings_set(player, kKey, sizeof(kKey) - 1, kDusk,
                                sizeof(kDusk) - 1) == LUX_STATUS_OK;
  }
  PrintThemeReport(player);
  return selected;
}
