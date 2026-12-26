export function useTheme(player, bundle) {
  const registration = player.registerTheme(bundle);
  if (!registration.registered) {
    return registration;
  }
  player.setSetting("ui.theme.id", registration.id);
  return player.getThemeReport();
}
