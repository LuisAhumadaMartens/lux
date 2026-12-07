export type Theme = "dark" | "light";
export type Contrast = "normal" | "high";
export type Density = "phone" | "tablet" | "desktop" | "tv";
export type Motion = "full" | "reduced";
export type DynamicRange = "sdr" | "hdr";

export interface Context {
  readonly theme: Theme;
  readonly contrast: Contrast;
  readonly density: Density;
  readonly motion: Motion;
  readonly dynamicRange: DynamicRange;
}

export const contexts = {
  theme: ["dark", "light"],
  contrast: ["normal", "high"],
  density: ["phone", "tablet", "desktop", "tv"],
  motion: ["full", "reduced"],
  dynamicRange: ["sdr", "hdr"],
} as const;

export const defaultContext: Context = {
  theme: "dark",
  contrast: "normal",
  density: "desktop",
  motion: "full",
  dynamicRange: "sdr",
};

export type ColorSpace = "srgb" | "display-p3" | "rec2020";

export type TokenType =
  | "color"
  | "dimension"
  | "duration"
  | "number"
  | "fontWeight"
  | "fontFamily"
  | "cubicBezier"
  | "shadow";

export interface Rgb {
  readonly red: number;
  readonly green: number;
  readonly blue: number;
}

export interface Color {
  readonly colorSpace: ColorSpace;
  readonly components: Rgb;
  readonly alpha: number;
  readonly srgb: Rgb;
}

export interface CubicBezier {
  readonly x1: number;
  readonly y1: number;
  readonly x2: number;
  readonly y2: number;
}

export interface ShadowLayer {
  readonly color: Color;
  readonly offsetX: number;
  readonly offsetY: number;
  readonly blur: number;
  readonly spread: number;
  readonly inset: boolean;
}

export type FontFamily = readonly string[];

export type Shadow = readonly ShadowLayer[];

export interface Tokens {
  readonly lux_token_color_saccent_splayed: Color;
  readonly lux_token_color_sborder_ssubtle: Color;
  readonly lux_token_color_scontrol_sbackground: Color;
  readonly lux_token_color_scontrol_sdisabled: Color;
  readonly lux_token_color_scontrol_sforeground: Color;
  readonly lux_token_color_scontrol_shover: Color;
  readonly lux_token_color_scontrol_spressed: Color;
  readonly lux_token_color_sfocus_sring: Color;
  readonly lux_token_color_ssurface_sbase: Color;
  readonly lux_token_color_ssurface_selevated: Color;
  readonly lux_token_color_ssurface_soverlay: Color;
  readonly lux_token_color_ssurface_sscrim: Color;
  readonly lux_token_color_stext_sdisabled: Color;
  readonly lux_token_color_stext_sprimary: Color;
  readonly lux_token_color_stext_ssecondary: Color;
  readonly lux_token_elevation_smodal: Shadow;
  readonly lux_token_elevation_spanel: Shadow;
  readonly lux_token_elevation_sraised: Shadow;
  readonly lux_token_layer_sad_uchrome: number;
  readonly lux_token_layer_sad_usdk_ucontainer: number;
  readonly lux_token_layer_scaptions: number;
  readonly lux_token_layer_scontrols: number;
  readonly lux_token_layer_svideo_usurface: number;
  readonly lux_token_luminance_shdr_uhighlight_uceiling: number;
  readonly lux_token_luminance_sreference_uwhite: number;
  readonly lux_token_motion_sduration_sinstant: number;
  readonly lux_token_motion_sduration_slong: number;
  readonly lux_token_motion_sduration_smedium: number;
  readonly lux_token_motion_sduration_sshort: number;
  readonly lux_token_motion_seasing_semphasized: CubicBezier;
  readonly lux_token_motion_seasing_sstandard: CubicBezier;
  readonly lux_token_opacity_sdisabled: number;
  readonly lux_token_radius_slarge: number;
  readonly lux_token_radius_smedium: number;
  readonly lux_token_radius_spill: number;
  readonly lux_token_radius_ssmall: number;
  readonly lux_token_spacing_sextra_ularge: number;
  readonly lux_token_spacing_slarge: number;
  readonly lux_token_spacing_smedium: number;
  readonly lux_token_spacing_snone: number;
  readonly lux_token_spacing_ssmall: number;
  readonly lux_token_spacing_stight: number;
  readonly lux_token_target_sminimum: number;
  readonly lux_token_typography_sfont_ufamily_sui: FontFamily;
  readonly lux_token_typography_sfont_usize_sbody: number;
  readonly lux_token_typography_sfont_usize_scaption: number;
  readonly lux_token_typography_sfont_usize_sdisplay: number;
  readonly lux_token_typography_sfont_usize_stitle: number;
  readonly lux_token_typography_sfont_uweight_sbold: number;
  readonly lux_token_typography_sfont_uweight_smedium: number;
  readonly lux_token_typography_sfont_uweight_sregular: number;
  readonly lux_token_typography_sline_uheight_sbody: number;
  readonly lux_token_typography_sline_uheight_scompact: number;
  readonly lux_token_player_sad_sband_sbackground: Color;
  readonly lux_token_player_sad_uband_sbackground: Color;
  readonly lux_token_player_sad_uchrome_sbadge_sbackground: Color;
  readonly lux_token_player_sbutton_sbackground: Color;
  readonly lux_token_player_sbutton_sbackground_sdisabled: Color;
  readonly lux_token_player_sbutton_sbackground_sfocus: Color;
  readonly lux_token_player_sbutton_sbackground_shover: Color;
  readonly lux_token_player_sbutton_sbackground_spressed: Color;
  readonly lux_token_player_sbutton_sforeground: Color;
  readonly lux_token_player_sbutton_sforeground_sdisabled: Color;
  readonly lux_token_player_sbutton_sforeground_sfocus: Color;
  readonly lux_token_player_sbutton_sforeground_shover: Color;
  readonly lux_token_player_sbutton_sforeground_spressed: Color;
  readonly lux_token_player_sbutton_sradius: number;
  readonly lux_token_player_scaptions_sfont_usize: number;
  readonly lux_token_player_scaptions_stext: Color;
  readonly lux_token_player_scaptions_swindow: Color;
  readonly lux_token_player_sfocus_sring: Color;
  readonly lux_token_player_sseekbar_splayed: Color;
  readonly lux_token_player_sseekbar_strack: Color;
}

export type Overrides = Partial<Tokens>;

export const tokenNames: { readonly [K in keyof Tokens]: string } = {
  lux_token_color_saccent_splayed: "color.accent.played",
  lux_token_color_sborder_ssubtle: "color.border.subtle",
  lux_token_color_scontrol_sbackground: "color.control.background",
  lux_token_color_scontrol_sdisabled: "color.control.disabled",
  lux_token_color_scontrol_sforeground: "color.control.foreground",
  lux_token_color_scontrol_shover: "color.control.hover",
  lux_token_color_scontrol_spressed: "color.control.pressed",
  lux_token_color_sfocus_sring: "color.focus.ring",
  lux_token_color_ssurface_sbase: "color.surface.base",
  lux_token_color_ssurface_selevated: "color.surface.elevated",
  lux_token_color_ssurface_soverlay: "color.surface.overlay",
  lux_token_color_ssurface_sscrim: "color.surface.scrim",
  lux_token_color_stext_sdisabled: "color.text.disabled",
  lux_token_color_stext_sprimary: "color.text.primary",
  lux_token_color_stext_ssecondary: "color.text.secondary",
  lux_token_elevation_smodal: "elevation.modal",
  lux_token_elevation_spanel: "elevation.panel",
  lux_token_elevation_sraised: "elevation.raised",
  lux_token_layer_sad_uchrome: "layer.ad_chrome",
  lux_token_layer_sad_usdk_ucontainer: "layer.ad_sdk_container",
  lux_token_layer_scaptions: "layer.captions",
  lux_token_layer_scontrols: "layer.controls",
  lux_token_layer_svideo_usurface: "layer.video_surface",
  lux_token_luminance_shdr_uhighlight_uceiling: "luminance.hdr_highlight_ceiling",
  lux_token_luminance_sreference_uwhite: "luminance.reference_white",
  lux_token_motion_sduration_sinstant: "motion.duration.instant",
  lux_token_motion_sduration_slong: "motion.duration.long",
  lux_token_motion_sduration_smedium: "motion.duration.medium",
  lux_token_motion_sduration_sshort: "motion.duration.short",
  lux_token_motion_seasing_semphasized: "motion.easing.emphasized",
  lux_token_motion_seasing_sstandard: "motion.easing.standard",
  lux_token_opacity_sdisabled: "opacity.disabled",
  lux_token_radius_slarge: "radius.large",
  lux_token_radius_smedium: "radius.medium",
  lux_token_radius_spill: "radius.pill",
  lux_token_radius_ssmall: "radius.small",
  lux_token_spacing_sextra_ularge: "spacing.extra_large",
  lux_token_spacing_slarge: "spacing.large",
  lux_token_spacing_smedium: "spacing.medium",
  lux_token_spacing_snone: "spacing.none",
  lux_token_spacing_ssmall: "spacing.small",
  lux_token_spacing_stight: "spacing.tight",
  lux_token_target_sminimum: "target.minimum",
  lux_token_typography_sfont_ufamily_sui: "typography.font_family.ui",
  lux_token_typography_sfont_usize_sbody: "typography.font_size.body",
  lux_token_typography_sfont_usize_scaption: "typography.font_size.caption",
  lux_token_typography_sfont_usize_sdisplay: "typography.font_size.display",
  lux_token_typography_sfont_usize_stitle: "typography.font_size.title",
  lux_token_typography_sfont_uweight_sbold: "typography.font_weight.bold",
  lux_token_typography_sfont_uweight_smedium: "typography.font_weight.medium",
  lux_token_typography_sfont_uweight_sregular: "typography.font_weight.regular",
  lux_token_typography_sline_uheight_sbody: "typography.line_height.body",
  lux_token_typography_sline_uheight_scompact: "typography.line_height.compact",
  lux_token_player_sad_sband_sbackground: "player.ad.band.background",
  lux_token_player_sad_uband_sbackground: "player.ad_band.background",
  lux_token_player_sad_uchrome_sbadge_sbackground: "player.ad_chrome.badge.background",
  lux_token_player_sbutton_sbackground: "player.button.background",
  lux_token_player_sbutton_sbackground_sdisabled: "player.button.background.disabled",
  lux_token_player_sbutton_sbackground_sfocus: "player.button.background.focus",
  lux_token_player_sbutton_sbackground_shover: "player.button.background.hover",
  lux_token_player_sbutton_sbackground_spressed: "player.button.background.pressed",
  lux_token_player_sbutton_sforeground: "player.button.foreground",
  lux_token_player_sbutton_sforeground_sdisabled: "player.button.foreground.disabled",
  lux_token_player_sbutton_sforeground_sfocus: "player.button.foreground.focus",
  lux_token_player_sbutton_sforeground_shover: "player.button.foreground.hover",
  lux_token_player_sbutton_sforeground_spressed: "player.button.foreground.pressed",
  lux_token_player_sbutton_sradius: "player.button.radius",
  lux_token_player_scaptions_sfont_usize: "player.captions.font_size",
  lux_token_player_scaptions_stext: "player.captions.text",
  lux_token_player_scaptions_swindow: "player.captions.window",
  lux_token_player_sfocus_sring: "player.focus.ring",
  lux_token_player_sseekbar_splayed: "player.seekbar.played",
  lux_token_player_sseekbar_strack: "player.seekbar.track",
};

export const cssProperties: { readonly [K in keyof Tokens]: string } = {
  lux_token_color_saccent_splayed: "--lux-color-accent-played",
  lux_token_color_sborder_ssubtle: "--lux-color-border-subtle",
  lux_token_color_scontrol_sbackground: "--lux-color-control-background",
  lux_token_color_scontrol_sdisabled: "--lux-color-control-disabled",
  lux_token_color_scontrol_sforeground: "--lux-color-control-foreground",
  lux_token_color_scontrol_shover: "--lux-color-control-hover",
  lux_token_color_scontrol_spressed: "--lux-color-control-pressed",
  lux_token_color_sfocus_sring: "--lux-color-focus-ring",
  lux_token_color_ssurface_sbase: "--lux-color-surface-base",
  lux_token_color_ssurface_selevated: "--lux-color-surface-elevated",
  lux_token_color_ssurface_soverlay: "--lux-color-surface-overlay",
  lux_token_color_ssurface_sscrim: "--lux-color-surface-scrim",
  lux_token_color_stext_sdisabled: "--lux-color-text-disabled",
  lux_token_color_stext_sprimary: "--lux-color-text-primary",
  lux_token_color_stext_ssecondary: "--lux-color-text-secondary",
  lux_token_elevation_smodal: "--lux-elevation-modal",
  lux_token_elevation_spanel: "--lux-elevation-panel",
  lux_token_elevation_sraised: "--lux-elevation-raised",
  lux_token_layer_sad_uchrome: "--lux-layer-ad_chrome",
  lux_token_layer_sad_usdk_ucontainer: "--lux-layer-ad_sdk_container",
  lux_token_layer_scaptions: "--lux-layer-captions",
  lux_token_layer_scontrols: "--lux-layer-controls",
  lux_token_layer_svideo_usurface: "--lux-layer-video_surface",
  lux_token_luminance_shdr_uhighlight_uceiling: "--lux-luminance-hdr_highlight_ceiling",
  lux_token_luminance_sreference_uwhite: "--lux-luminance-reference_white",
  lux_token_motion_sduration_sinstant: "--lux-motion-duration-instant",
  lux_token_motion_sduration_slong: "--lux-motion-duration-long",
  lux_token_motion_sduration_smedium: "--lux-motion-duration-medium",
  lux_token_motion_sduration_sshort: "--lux-motion-duration-short",
  lux_token_motion_seasing_semphasized: "--lux-motion-easing-emphasized",
  lux_token_motion_seasing_sstandard: "--lux-motion-easing-standard",
  lux_token_opacity_sdisabled: "--lux-opacity-disabled",
  lux_token_radius_slarge: "--lux-radius-large",
  lux_token_radius_smedium: "--lux-radius-medium",
  lux_token_radius_spill: "--lux-radius-pill",
  lux_token_radius_ssmall: "--lux-radius-small",
  lux_token_spacing_sextra_ularge: "--lux-spacing-extra_large",
  lux_token_spacing_slarge: "--lux-spacing-large",
  lux_token_spacing_smedium: "--lux-spacing-medium",
  lux_token_spacing_snone: "--lux-spacing-none",
  lux_token_spacing_ssmall: "--lux-spacing-small",
  lux_token_spacing_stight: "--lux-spacing-tight",
  lux_token_target_sminimum: "--lux-target-minimum",
  lux_token_typography_sfont_ufamily_sui: "--lux-typography-font_family-ui",
  lux_token_typography_sfont_usize_sbody: "--lux-typography-font_size-body",
  lux_token_typography_sfont_usize_scaption: "--lux-typography-font_size-caption",
  lux_token_typography_sfont_usize_sdisplay: "--lux-typography-font_size-display",
  lux_token_typography_sfont_usize_stitle: "--lux-typography-font_size-title",
  lux_token_typography_sfont_uweight_sbold: "--lux-typography-font_weight-bold",
  lux_token_typography_sfont_uweight_smedium: "--lux-typography-font_weight-medium",
  lux_token_typography_sfont_uweight_sregular: "--lux-typography-font_weight-regular",
  lux_token_typography_sline_uheight_sbody: "--lux-typography-line_height-body",
  lux_token_typography_sline_uheight_scompact: "--lux-typography-line_height-compact",
  lux_token_player_sad_sband_sbackground: "--lux-player-ad-band-background",
  lux_token_player_sad_uband_sbackground: "--lux-player-ad_band-background",
  lux_token_player_sad_uchrome_sbadge_sbackground: "--lux-player-ad_chrome-badge-background",
  lux_token_player_sbutton_sbackground: "--lux-player-button-background",
  lux_token_player_sbutton_sbackground_sdisabled: "--lux-player-button-background-disabled",
  lux_token_player_sbutton_sbackground_sfocus: "--lux-player-button-background-focus",
  lux_token_player_sbutton_sbackground_shover: "--lux-player-button-background-hover",
  lux_token_player_sbutton_sbackground_spressed: "--lux-player-button-background-pressed",
  lux_token_player_sbutton_sforeground: "--lux-player-button-foreground",
  lux_token_player_sbutton_sforeground_sdisabled: "--lux-player-button-foreground-disabled",
  lux_token_player_sbutton_sforeground_sfocus: "--lux-player-button-foreground-focus",
  lux_token_player_sbutton_sforeground_shover: "--lux-player-button-foreground-hover",
  lux_token_player_sbutton_sforeground_spressed: "--lux-player-button-foreground-pressed",
  lux_token_player_sbutton_sradius: "--lux-player-button-radius",
  lux_token_player_scaptions_sfont_usize: "--lux-player-captions-font_size",
  lux_token_player_scaptions_stext: "--lux-player-captions-text",
  lux_token_player_scaptions_swindow: "--lux-player-captions-window",
  lux_token_player_sfocus_sring: "--lux-player-focus-ring",
  lux_token_player_sseekbar_splayed: "--lux-player-seekbar-played",
  lux_token_player_sseekbar_strack: "--lux-player-seekbar-track",
};

export const tokenTypes: { readonly [K in keyof Tokens]: TokenType } = {
  lux_token_color_saccent_splayed: "color",
  lux_token_color_sborder_ssubtle: "color",
  lux_token_color_scontrol_sbackground: "color",
  lux_token_color_scontrol_sdisabled: "color",
  lux_token_color_scontrol_sforeground: "color",
  lux_token_color_scontrol_shover: "color",
  lux_token_color_scontrol_spressed: "color",
  lux_token_color_sfocus_sring: "color",
  lux_token_color_ssurface_sbase: "color",
  lux_token_color_ssurface_selevated: "color",
  lux_token_color_ssurface_soverlay: "color",
  lux_token_color_ssurface_sscrim: "color",
  lux_token_color_stext_sdisabled: "color",
  lux_token_color_stext_sprimary: "color",
  lux_token_color_stext_ssecondary: "color",
  lux_token_elevation_smodal: "shadow",
  lux_token_elevation_spanel: "shadow",
  lux_token_elevation_sraised: "shadow",
  lux_token_layer_sad_uchrome: "number",
  lux_token_layer_sad_usdk_ucontainer: "number",
  lux_token_layer_scaptions: "number",
  lux_token_layer_scontrols: "number",
  lux_token_layer_svideo_usurface: "number",
  lux_token_luminance_shdr_uhighlight_uceiling: "number",
  lux_token_luminance_sreference_uwhite: "number",
  lux_token_motion_sduration_sinstant: "duration",
  lux_token_motion_sduration_slong: "duration",
  lux_token_motion_sduration_smedium: "duration",
  lux_token_motion_sduration_sshort: "duration",
  lux_token_motion_seasing_semphasized: "cubicBezier",
  lux_token_motion_seasing_sstandard: "cubicBezier",
  lux_token_opacity_sdisabled: "number",
  lux_token_radius_slarge: "dimension",
  lux_token_radius_smedium: "dimension",
  lux_token_radius_spill: "dimension",
  lux_token_radius_ssmall: "dimension",
  lux_token_spacing_sextra_ularge: "dimension",
  lux_token_spacing_slarge: "dimension",
  lux_token_spacing_smedium: "dimension",
  lux_token_spacing_snone: "dimension",
  lux_token_spacing_ssmall: "dimension",
  lux_token_spacing_stight: "dimension",
  lux_token_target_sminimum: "dimension",
  lux_token_typography_sfont_ufamily_sui: "fontFamily",
  lux_token_typography_sfont_usize_sbody: "dimension",
  lux_token_typography_sfont_usize_scaption: "dimension",
  lux_token_typography_sfont_usize_sdisplay: "dimension",
  lux_token_typography_sfont_usize_stitle: "dimension",
  lux_token_typography_sfont_uweight_sbold: "fontWeight",
  lux_token_typography_sfont_uweight_smedium: "fontWeight",
  lux_token_typography_sfont_uweight_sregular: "fontWeight",
  lux_token_typography_sline_uheight_sbody: "number",
  lux_token_typography_sline_uheight_scompact: "number",
  lux_token_player_sad_sband_sbackground: "color",
  lux_token_player_sad_uband_sbackground: "color",
  lux_token_player_sad_uchrome_sbadge_sbackground: "color",
  lux_token_player_sbutton_sbackground: "color",
  lux_token_player_sbutton_sbackground_sdisabled: "color",
  lux_token_player_sbutton_sbackground_sfocus: "color",
  lux_token_player_sbutton_sbackground_shover: "color",
  lux_token_player_sbutton_sbackground_spressed: "color",
  lux_token_player_sbutton_sforeground: "color",
  lux_token_player_sbutton_sforeground_sdisabled: "color",
  lux_token_player_sbutton_sforeground_sfocus: "color",
  lux_token_player_sbutton_sforeground_shover: "color",
  lux_token_player_sbutton_sforeground_spressed: "color",
  lux_token_player_sbutton_sradius: "dimension",
  lux_token_player_scaptions_sfont_usize: "dimension",
  lux_token_player_scaptions_stext: "color",
  lux_token_player_scaptions_swindow: "color",
  lux_token_player_sfocus_sring: "color",
  lux_token_player_sseekbar_splayed: "color",
  lux_token_player_sseekbar_strack: "color",
};

export const tokenAliases: { readonly [K in keyof Tokens]?: keyof Tokens } = {
  lux_token_player_sad_sband_sbackground: "lux_token_color_ssurface_selevated",
  lux_token_player_sad_uband_sbackground: "lux_token_color_ssurface_soverlay",
  lux_token_player_sad_uchrome_sbadge_sbackground: "lux_token_color_scontrol_sbackground",
  lux_token_player_sbutton_sbackground: "lux_token_color_scontrol_sbackground",
  lux_token_player_sbutton_sbackground_sdisabled: "lux_token_color_scontrol_sdisabled",
  lux_token_player_sbutton_sbackground_sfocus: "lux_token_color_scontrol_sbackground",
  lux_token_player_sbutton_sbackground_shover: "lux_token_color_scontrol_shover",
  lux_token_player_sbutton_sbackground_spressed: "lux_token_color_scontrol_spressed",
  lux_token_player_sbutton_sforeground: "lux_token_color_scontrol_sforeground",
  lux_token_player_sbutton_sforeground_sdisabled: "lux_token_color_stext_sdisabled",
  lux_token_player_sbutton_sforeground_sfocus: "lux_token_color_scontrol_sforeground",
  lux_token_player_sbutton_sforeground_shover: "lux_token_color_scontrol_sforeground",
  lux_token_player_sbutton_sforeground_spressed: "lux_token_color_scontrol_sforeground",
  lux_token_player_sbutton_sradius: "lux_token_radius_smedium",
  lux_token_player_scaptions_sfont_usize: "lux_token_typography_sfont_usize_scaption",
  lux_token_player_scaptions_stext: "lux_token_color_stext_sprimary",
  lux_token_player_scaptions_swindow: "lux_token_color_ssurface_sscrim",
  lux_token_player_sfocus_sring: "lux_token_color_sfocus_sring",
  lux_token_player_sseekbar_splayed: "lux_token_color_saccent_splayed",
  lux_token_player_sseekbar_strack: "lux_token_color_sborder_ssubtle",
};

function rgb(red: number, green: number, blue: number): Rgb {
  return { red, green, blue };
}

function srgb(red: number, green: number, blue: number, alpha = 1): Color {
  const components = rgb(red, green, blue);
  return { colorSpace: "srgb", components, alpha, srgb: components };
}

function bezier(x1: number, y1: number, x2: number, y2: number): CubicBezier {
  return { x1, y1, x2, y2 };
}

function layer(
  color: Color,
  offsetX: number,
  offsetY: number,
  blur: number,
  spread: number,
  inset: boolean,
): ShadowLayer {
  return { color, offsetX, offsetY, blur, spread, inset };
}

function select<T>(
  values: readonly T[],
  context: Context,
  modifiers: readonly (keyof Context)[],
): T {
  let index = 0;
  for (const modifier of modifiers) {
    const options: readonly string[] = contexts[modifier];
    const position = options.indexOf(context[modifier]);
    if (position < 0) {
      throw new RangeError(`Unknown ${modifier} context: ${context[modifier]}`);
    }
    index = index * options.length + position;
  }
  const value = values[index];
  if (value === undefined) {
    throw new RangeError("Token table does not cover its contexts");
  }
  return value;
}

const defaults = {
  lux_token_color_saccent_splayed: [
    srgb(0.055, 0.647, 0.914),
  ],
  lux_token_color_sborder_ssubtle: [
    srgb(0.392, 0.455, 0.545),
    srgb(1.0, 1.0, 1.0),
    srgb(0.278, 0.333, 0.412),
    srgb(0.0, 0.0, 0.0),
  ],
  lux_token_color_scontrol_sbackground: [
    srgb(0.118, 0.161, 0.231),
    srgb(0.0, 0.0, 0.0),
    srgb(0.886, 0.91, 0.941),
    srgb(1.0, 1.0, 1.0),
  ],
  lux_token_color_scontrol_sdisabled: [
    srgb(0.118, 0.161, 0.231),
    srgb(0.0, 0.0, 0.0),
    srgb(0.945, 0.961, 0.976),
    srgb(1.0, 1.0, 1.0),
  ],
  lux_token_color_scontrol_sforeground: [
    srgb(1.0, 1.0, 1.0),
    srgb(1.0, 1.0, 1.0),
    srgb(0.059, 0.09, 0.165),
    srgb(0.0, 0.0, 0.0),
  ],
  lux_token_color_scontrol_shover: [
    srgb(0.2, 0.255, 0.333),
    srgb(0.059, 0.09, 0.165),
    srgb(0.796, 0.835, 0.882),
    srgb(0.886, 0.91, 0.941),
  ],
  lux_token_color_scontrol_spressed: [
    srgb(0.278, 0.333, 0.412),
    srgb(0.118, 0.161, 0.231),
    srgb(0.58, 0.639, 0.722),
    srgb(0.796, 0.835, 0.882),
  ],
  lux_token_color_sfocus_sring: [
    srgb(0.055, 0.647, 0.914),
    srgb(1.0, 1.0, 0.0),
    srgb(0.012, 0.412, 0.631),
    srgb(0.0, 0.0, 0.0),
  ],
  lux_token_color_ssurface_sbase: [
    srgb(0.035, 0.055, 0.094),
    srgb(0.0, 0.0, 0.0),
    srgb(1.0, 1.0, 1.0),
    srgb(1.0, 1.0, 1.0),
  ],
  lux_token_color_ssurface_selevated: [
    srgb(0.059, 0.09, 0.165),
    srgb(0.0, 0.0, 0.0),
    srgb(0.973, 0.98, 0.988),
    srgb(1.0, 1.0, 1.0),
  ],
  lux_token_color_ssurface_soverlay: [
    srgb(0.118, 0.161, 0.231),
    srgb(0.0, 0.0, 0.0),
    srgb(0.945, 0.961, 0.976),
    srgb(1.0, 1.0, 1.0),
  ],
  lux_token_color_ssurface_sscrim: [
    srgb(0.0, 0.0, 0.0, 0.72),
  ],
  lux_token_color_stext_sdisabled: [
    srgb(0.392, 0.455, 0.545),
  ],
  lux_token_color_stext_sprimary: [
    srgb(0.973, 0.98, 0.988),
    srgb(1.0, 1.0, 1.0),
    srgb(0.059, 0.09, 0.165),
    srgb(0.0, 0.0, 0.0),
  ],
  lux_token_color_stext_ssecondary: [
    srgb(0.796, 0.835, 0.882),
    srgb(1.0, 1.0, 1.0),
    srgb(0.2, 0.255, 0.333),
    srgb(0.0, 0.0, 0.0),
  ],
  lux_token_elevation_smodal: [
    [layer(srgb(0.0, 0.0, 0.0), 0.0, 8.0, 24.0, 0.0, false)],
  ],
  lux_token_elevation_spanel: [
    [layer(srgb(0.0, 0.0, 0.0), 0.0, 4.0, 12.0, 0.0, false)],
  ],
  lux_token_elevation_sraised: [
    [layer(srgb(0.0, 0.0, 0.0), 0.0, 2.0, 6.0, 0.0, false)],
  ],
  lux_token_layer_sad_uchrome: [
    30.0,
  ],
  lux_token_layer_sad_usdk_ucontainer: [
    40.0,
  ],
  lux_token_layer_scaptions: [
    10.0,
  ],
  lux_token_layer_scontrols: [
    20.0,
  ],
  lux_token_layer_svideo_usurface: [
    0.0,
  ],
  lux_token_luminance_shdr_uhighlight_uceiling: [
    203.0,
    600.0,
  ],
  lux_token_luminance_sreference_uwhite: [
    203.0,
  ],
  lux_token_motion_sduration_sinstant: [
    0.0,
  ],
  lux_token_motion_sduration_slong: [
    320.0,
    0.0,
  ],
  lux_token_motion_sduration_smedium: [
    200.0,
    0.0,
  ],
  lux_token_motion_sduration_sshort: [
    120.0,
    0.0,
  ],
  lux_token_motion_seasing_semphasized: [
    bezier(0.2, 0.0, 0.0, 1.4),
  ],
  lux_token_motion_seasing_sstandard: [
    bezier(0.2, 0.0, 0.0, 1.0),
  ],
  lux_token_opacity_sdisabled: [
    0.48,
  ],
  lux_token_radius_slarge: [
    16.0,
  ],
  lux_token_radius_smedium: [
    8.0,
  ],
  lux_token_radius_spill: [
    999.0,
  ],
  lux_token_radius_ssmall: [
    4.0,
  ],
  lux_token_spacing_sextra_ularge: [
    28.0,
    36.0,
    32.0,
    56.0,
  ],
  lux_token_spacing_slarge: [
    20.0,
    28.0,
    24.0,
    40.0,
  ],
  lux_token_spacing_smedium: [
    12.0,
    20.0,
    16.0,
    28.0,
  ],
  lux_token_spacing_snone: [
    0.0,
  ],
  lux_token_spacing_ssmall: [
    8.0,
    8.0,
    8.0,
    16.0,
  ],
  lux_token_spacing_stight: [
    4.0,
    4.0,
    4.0,
    8.0,
  ],
  lux_token_target_sminimum: [
    48.0,
    48.0,
    44.0,
    72.0,
  ],
  lux_token_typography_sfont_ufamily_sui: [
    ["system-ui"],
  ],
  lux_token_typography_sfont_usize_sbody: [
    17.0,
    18.0,
    16.0,
    24.0,
  ],
  lux_token_typography_sfont_usize_scaption: [
    13.0,
    14.0,
    12.0,
    18.0,
  ],
  lux_token_typography_sfont_usize_sdisplay: [
    34.0,
    36.0,
    32.0,
    52.0,
  ],
  lux_token_typography_sfont_usize_stitle: [
    25.0,
    26.0,
    24.0,
    36.0,
  ],
  lux_token_typography_sfont_uweight_sbold: [
    700.0,
  ],
  lux_token_typography_sfont_uweight_smedium: [
    500.0,
  ],
  lux_token_typography_sfont_uweight_sregular: [
    400.0,
  ],
  lux_token_typography_sline_uheight_sbody: [
    1.5,
  ],
  lux_token_typography_sline_uheight_scompact: [
    1.2,
  ],
} as const;

export function resolveTokens(
  context: Context = defaultContext,
  overrides: Overrides = {},
): Tokens {
  const lux_token_color_saccent_splayed =
    overrides.lux_token_color_saccent_splayed ??
    select(defaults.lux_token_color_saccent_splayed, context, []);
  const lux_token_color_sborder_ssubtle =
    overrides.lux_token_color_sborder_ssubtle ??
    select(defaults.lux_token_color_sborder_ssubtle, context, ["theme", "contrast"]);
  const lux_token_color_scontrol_sbackground =
    overrides.lux_token_color_scontrol_sbackground ??
    select(defaults.lux_token_color_scontrol_sbackground, context, ["theme", "contrast"]);
  const lux_token_color_scontrol_sdisabled =
    overrides.lux_token_color_scontrol_sdisabled ??
    select(defaults.lux_token_color_scontrol_sdisabled, context, ["theme", "contrast"]);
  const lux_token_color_scontrol_sforeground =
    overrides.lux_token_color_scontrol_sforeground ??
    select(defaults.lux_token_color_scontrol_sforeground, context, ["theme", "contrast"]);
  const lux_token_color_scontrol_shover =
    overrides.lux_token_color_scontrol_shover ??
    select(defaults.lux_token_color_scontrol_shover, context, ["theme", "contrast"]);
  const lux_token_color_scontrol_spressed =
    overrides.lux_token_color_scontrol_spressed ??
    select(defaults.lux_token_color_scontrol_spressed, context, ["theme", "contrast"]);
  const lux_token_color_sfocus_sring =
    overrides.lux_token_color_sfocus_sring ??
    select(defaults.lux_token_color_sfocus_sring, context, ["theme", "contrast"]);
  const lux_token_color_ssurface_sbase =
    overrides.lux_token_color_ssurface_sbase ??
    select(defaults.lux_token_color_ssurface_sbase, context, ["theme", "contrast"]);
  const lux_token_color_ssurface_selevated =
    overrides.lux_token_color_ssurface_selevated ??
    select(defaults.lux_token_color_ssurface_selevated, context, ["theme", "contrast"]);
  const lux_token_color_ssurface_soverlay =
    overrides.lux_token_color_ssurface_soverlay ??
    select(defaults.lux_token_color_ssurface_soverlay, context, ["theme", "contrast"]);
  const lux_token_color_ssurface_sscrim =
    overrides.lux_token_color_ssurface_sscrim ??
    select(defaults.lux_token_color_ssurface_sscrim, context, []);
  const lux_token_color_stext_sdisabled =
    overrides.lux_token_color_stext_sdisabled ??
    select(defaults.lux_token_color_stext_sdisabled, context, []);
  const lux_token_color_stext_sprimary =
    overrides.lux_token_color_stext_sprimary ??
    select(defaults.lux_token_color_stext_sprimary, context, ["theme", "contrast"]);
  const lux_token_color_stext_ssecondary =
    overrides.lux_token_color_stext_ssecondary ??
    select(defaults.lux_token_color_stext_ssecondary, context, ["theme", "contrast"]);
  const lux_token_elevation_smodal =
    overrides.lux_token_elevation_smodal ??
    select(defaults.lux_token_elevation_smodal, context, []);
  const lux_token_elevation_spanel =
    overrides.lux_token_elevation_spanel ??
    select(defaults.lux_token_elevation_spanel, context, []);
  const lux_token_elevation_sraised =
    overrides.lux_token_elevation_sraised ??
    select(defaults.lux_token_elevation_sraised, context, []);
  const lux_token_layer_sad_uchrome =
    overrides.lux_token_layer_sad_uchrome ??
    select(defaults.lux_token_layer_sad_uchrome, context, []);
  const lux_token_layer_sad_usdk_ucontainer =
    overrides.lux_token_layer_sad_usdk_ucontainer ??
    select(defaults.lux_token_layer_sad_usdk_ucontainer, context, []);
  const lux_token_layer_scaptions =
    overrides.lux_token_layer_scaptions ??
    select(defaults.lux_token_layer_scaptions, context, []);
  const lux_token_layer_scontrols =
    overrides.lux_token_layer_scontrols ??
    select(defaults.lux_token_layer_scontrols, context, []);
  const lux_token_layer_svideo_usurface =
    overrides.lux_token_layer_svideo_usurface ??
    select(defaults.lux_token_layer_svideo_usurface, context, []);
  const lux_token_luminance_shdr_uhighlight_uceiling =
    overrides.lux_token_luminance_shdr_uhighlight_uceiling ??
    select(defaults.lux_token_luminance_shdr_uhighlight_uceiling, context, ["dynamicRange"]);
  const lux_token_luminance_sreference_uwhite =
    overrides.lux_token_luminance_sreference_uwhite ??
    select(defaults.lux_token_luminance_sreference_uwhite, context, []);
  const lux_token_motion_sduration_sinstant =
    overrides.lux_token_motion_sduration_sinstant ??
    select(defaults.lux_token_motion_sduration_sinstant, context, []);
  const lux_token_motion_sduration_slong =
    overrides.lux_token_motion_sduration_slong ??
    select(defaults.lux_token_motion_sduration_slong, context, ["motion"]);
  const lux_token_motion_sduration_smedium =
    overrides.lux_token_motion_sduration_smedium ??
    select(defaults.lux_token_motion_sduration_smedium, context, ["motion"]);
  const lux_token_motion_sduration_sshort =
    overrides.lux_token_motion_sduration_sshort ??
    select(defaults.lux_token_motion_sduration_sshort, context, ["motion"]);
  const lux_token_motion_seasing_semphasized =
    overrides.lux_token_motion_seasing_semphasized ??
    select(defaults.lux_token_motion_seasing_semphasized, context, []);
  const lux_token_motion_seasing_sstandard =
    overrides.lux_token_motion_seasing_sstandard ??
    select(defaults.lux_token_motion_seasing_sstandard, context, []);
  const lux_token_opacity_sdisabled =
    overrides.lux_token_opacity_sdisabled ??
    select(defaults.lux_token_opacity_sdisabled, context, []);
  const lux_token_radius_slarge =
    overrides.lux_token_radius_slarge ??
    select(defaults.lux_token_radius_slarge, context, []);
  const lux_token_radius_smedium =
    overrides.lux_token_radius_smedium ??
    select(defaults.lux_token_radius_smedium, context, []);
  const lux_token_radius_spill =
    overrides.lux_token_radius_spill ??
    select(defaults.lux_token_radius_spill, context, []);
  const lux_token_radius_ssmall =
    overrides.lux_token_radius_ssmall ??
    select(defaults.lux_token_radius_ssmall, context, []);
  const lux_token_spacing_sextra_ularge =
    overrides.lux_token_spacing_sextra_ularge ??
    select(defaults.lux_token_spacing_sextra_ularge, context, ["density"]);
  const lux_token_spacing_slarge =
    overrides.lux_token_spacing_slarge ??
    select(defaults.lux_token_spacing_slarge, context, ["density"]);
  const lux_token_spacing_smedium =
    overrides.lux_token_spacing_smedium ??
    select(defaults.lux_token_spacing_smedium, context, ["density"]);
  const lux_token_spacing_snone =
    overrides.lux_token_spacing_snone ??
    select(defaults.lux_token_spacing_snone, context, []);
  const lux_token_spacing_ssmall =
    overrides.lux_token_spacing_ssmall ??
    select(defaults.lux_token_spacing_ssmall, context, ["density"]);
  const lux_token_spacing_stight =
    overrides.lux_token_spacing_stight ??
    select(defaults.lux_token_spacing_stight, context, ["density"]);
  const lux_token_target_sminimum =
    overrides.lux_token_target_sminimum ??
    select(defaults.lux_token_target_sminimum, context, ["density"]);
  const lux_token_typography_sfont_ufamily_sui =
    overrides.lux_token_typography_sfont_ufamily_sui ??
    select(defaults.lux_token_typography_sfont_ufamily_sui, context, []);
  const lux_token_typography_sfont_usize_sbody =
    overrides.lux_token_typography_sfont_usize_sbody ??
    select(defaults.lux_token_typography_sfont_usize_sbody, context, ["density"]);
  const lux_token_typography_sfont_usize_scaption =
    overrides.lux_token_typography_sfont_usize_scaption ??
    select(defaults.lux_token_typography_sfont_usize_scaption, context, ["density"]);
  const lux_token_typography_sfont_usize_sdisplay =
    overrides.lux_token_typography_sfont_usize_sdisplay ??
    select(defaults.lux_token_typography_sfont_usize_sdisplay, context, ["density"]);
  const lux_token_typography_sfont_usize_stitle =
    overrides.lux_token_typography_sfont_usize_stitle ??
    select(defaults.lux_token_typography_sfont_usize_stitle, context, ["density"]);
  const lux_token_typography_sfont_uweight_sbold =
    overrides.lux_token_typography_sfont_uweight_sbold ??
    select(defaults.lux_token_typography_sfont_uweight_sbold, context, []);
  const lux_token_typography_sfont_uweight_smedium =
    overrides.lux_token_typography_sfont_uweight_smedium ??
    select(defaults.lux_token_typography_sfont_uweight_smedium, context, []);
  const lux_token_typography_sfont_uweight_sregular =
    overrides.lux_token_typography_sfont_uweight_sregular ??
    select(defaults.lux_token_typography_sfont_uweight_sregular, context, []);
  const lux_token_typography_sline_uheight_sbody =
    overrides.lux_token_typography_sline_uheight_sbody ??
    select(defaults.lux_token_typography_sline_uheight_sbody, context, []);
  const lux_token_typography_sline_uheight_scompact =
    overrides.lux_token_typography_sline_uheight_scompact ??
    select(defaults.lux_token_typography_sline_uheight_scompact, context, []);
  const lux_token_player_sad_sband_sbackground =
    overrides.lux_token_player_sad_sband_sbackground ??
    lux_token_color_ssurface_selevated;
  const lux_token_player_sad_uband_sbackground =
    overrides.lux_token_player_sad_uband_sbackground ??
    lux_token_color_ssurface_soverlay;
  const lux_token_player_sad_uchrome_sbadge_sbackground =
    overrides.lux_token_player_sad_uchrome_sbadge_sbackground ??
    lux_token_color_scontrol_sbackground;
  const lux_token_player_sbutton_sbackground =
    overrides.lux_token_player_sbutton_sbackground ??
    lux_token_color_scontrol_sbackground;
  const lux_token_player_sbutton_sbackground_sdisabled =
    overrides.lux_token_player_sbutton_sbackground_sdisabled ??
    lux_token_color_scontrol_sdisabled;
  const lux_token_player_sbutton_sbackground_sfocus =
    overrides.lux_token_player_sbutton_sbackground_sfocus ??
    lux_token_color_scontrol_sbackground;
  const lux_token_player_sbutton_sbackground_shover =
    overrides.lux_token_player_sbutton_sbackground_shover ??
    lux_token_color_scontrol_shover;
  const lux_token_player_sbutton_sbackground_spressed =
    overrides.lux_token_player_sbutton_sbackground_spressed ??
    lux_token_color_scontrol_spressed;
  const lux_token_player_sbutton_sforeground =
    overrides.lux_token_player_sbutton_sforeground ??
    lux_token_color_scontrol_sforeground;
  const lux_token_player_sbutton_sforeground_sdisabled =
    overrides.lux_token_player_sbutton_sforeground_sdisabled ??
    lux_token_color_stext_sdisabled;
  const lux_token_player_sbutton_sforeground_sfocus =
    overrides.lux_token_player_sbutton_sforeground_sfocus ??
    lux_token_color_scontrol_sforeground;
  const lux_token_player_sbutton_sforeground_shover =
    overrides.lux_token_player_sbutton_sforeground_shover ??
    lux_token_color_scontrol_sforeground;
  const lux_token_player_sbutton_sforeground_spressed =
    overrides.lux_token_player_sbutton_sforeground_spressed ??
    lux_token_color_scontrol_sforeground;
  const lux_token_player_sbutton_sradius =
    overrides.lux_token_player_sbutton_sradius ??
    lux_token_radius_smedium;
  const lux_token_player_scaptions_sfont_usize =
    overrides.lux_token_player_scaptions_sfont_usize ??
    lux_token_typography_sfont_usize_scaption;
  const lux_token_player_scaptions_stext =
    overrides.lux_token_player_scaptions_stext ??
    lux_token_color_stext_sprimary;
  const lux_token_player_scaptions_swindow =
    overrides.lux_token_player_scaptions_swindow ??
    lux_token_color_ssurface_sscrim;
  const lux_token_player_sfocus_sring =
    overrides.lux_token_player_sfocus_sring ??
    lux_token_color_sfocus_sring;
  const lux_token_player_sseekbar_splayed =
    overrides.lux_token_player_sseekbar_splayed ??
    lux_token_color_saccent_splayed;
  const lux_token_player_sseekbar_strack =
    overrides.lux_token_player_sseekbar_strack ??
    lux_token_color_sborder_ssubtle;
  return {
    lux_token_color_saccent_splayed,
    lux_token_color_sborder_ssubtle,
    lux_token_color_scontrol_sbackground,
    lux_token_color_scontrol_sdisabled,
    lux_token_color_scontrol_sforeground,
    lux_token_color_scontrol_shover,
    lux_token_color_scontrol_spressed,
    lux_token_color_sfocus_sring,
    lux_token_color_ssurface_sbase,
    lux_token_color_ssurface_selevated,
    lux_token_color_ssurface_soverlay,
    lux_token_color_ssurface_sscrim,
    lux_token_color_stext_sdisabled,
    lux_token_color_stext_sprimary,
    lux_token_color_stext_ssecondary,
    lux_token_elevation_smodal,
    lux_token_elevation_spanel,
    lux_token_elevation_sraised,
    lux_token_layer_sad_uchrome,
    lux_token_layer_sad_usdk_ucontainer,
    lux_token_layer_scaptions,
    lux_token_layer_scontrols,
    lux_token_layer_svideo_usurface,
    lux_token_luminance_shdr_uhighlight_uceiling,
    lux_token_luminance_sreference_uwhite,
    lux_token_motion_sduration_sinstant,
    lux_token_motion_sduration_slong,
    lux_token_motion_sduration_smedium,
    lux_token_motion_sduration_sshort,
    lux_token_motion_seasing_semphasized,
    lux_token_motion_seasing_sstandard,
    lux_token_opacity_sdisabled,
    lux_token_radius_slarge,
    lux_token_radius_smedium,
    lux_token_radius_spill,
    lux_token_radius_ssmall,
    lux_token_spacing_sextra_ularge,
    lux_token_spacing_slarge,
    lux_token_spacing_smedium,
    lux_token_spacing_snone,
    lux_token_spacing_ssmall,
    lux_token_spacing_stight,
    lux_token_target_sminimum,
    lux_token_typography_sfont_ufamily_sui,
    lux_token_typography_sfont_usize_sbody,
    lux_token_typography_sfont_usize_scaption,
    lux_token_typography_sfont_usize_sdisplay,
    lux_token_typography_sfont_usize_stitle,
    lux_token_typography_sfont_uweight_sbold,
    lux_token_typography_sfont_uweight_smedium,
    lux_token_typography_sfont_uweight_sregular,
    lux_token_typography_sline_uheight_sbody,
    lux_token_typography_sline_uheight_scompact,
    lux_token_player_sad_sband_sbackground,
    lux_token_player_sad_uband_sbackground,
    lux_token_player_sad_uchrome_sbadge_sbackground,
    lux_token_player_sbutton_sbackground,
    lux_token_player_sbutton_sbackground_sdisabled,
    lux_token_player_sbutton_sbackground_sfocus,
    lux_token_player_sbutton_sbackground_shover,
    lux_token_player_sbutton_sbackground_spressed,
    lux_token_player_sbutton_sforeground,
    lux_token_player_sbutton_sforeground_sdisabled,
    lux_token_player_sbutton_sforeground_sfocus,
    lux_token_player_sbutton_sforeground_shover,
    lux_token_player_sbutton_sforeground_spressed,
    lux_token_player_sbutton_sradius,
    lux_token_player_scaptions_sfont_usize,
    lux_token_player_scaptions_stext,
    lux_token_player_scaptions_swindow,
    lux_token_player_sfocus_sring,
    lux_token_player_sseekbar_splayed,
    lux_token_player_sseekbar_strack,
  };
}
