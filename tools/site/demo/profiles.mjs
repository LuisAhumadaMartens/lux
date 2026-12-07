export const profiles = Object.freeze({
  desktop: Object.freeze({
    viewport: Object.freeze({ width: 1280, height: 900 }),
  }),
  iphone: Object.freeze({
    viewport: Object.freeze({ width: 393, height: 852 }),
    deviceScaleFactor: 3,
    isMobile: true,
    hasTouch: true,
    userAgent: "Mozilla/5.0 (iPhone; CPU iPhone OS 18_0 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.0 Mobile/15E148 Safari/604.1",
  }),
  android: Object.freeze({
    viewport: Object.freeze({ width: 412, height: 915 }),
    deviceScaleFactor: 2.6,
    isMobile: true,
    hasTouch: true,
    userAgent: "Mozilla/5.0 (Linux; Android 14; Pixel 7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0.0.0 Mobile Safari/537.36",
  }),
});

export function contextOptions(name) {
  const profile = profiles[name];
  if (profile === undefined) {
    throw new Error(`Unknown profile ${name}; use one of ${Object.keys(profiles).join(", ")}`);
  }
  return { ...profile, viewport: { ...profile.viewport } };
}
