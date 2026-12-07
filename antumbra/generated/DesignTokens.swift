#if canImport(SwiftUI)
  import SwiftUI
#endif

public enum DesignTokens {
  public enum Theme: String, CaseIterable, Sendable {
    case dark
    case light

    var position: Int {
      switch self {
      case .dark: 0
      case .light: 1
      }
    }
  }

  public enum Contrast: String, CaseIterable, Sendable {
    case normal
    case high

    var position: Int {
      switch self {
      case .normal: 0
      case .high: 1
      }
    }
  }

  public enum Density: String, CaseIterable, Sendable {
    case phone
    case tablet
    case desktop
    case tv

    var position: Int {
      switch self {
      case .phone: 0
      case .tablet: 1
      case .desktop: 2
      case .tv: 3
      }
    }
  }

  public enum Motion: String, CaseIterable, Sendable {
    case full
    case reduced

    var position: Int {
      switch self {
      case .full: 0
      case .reduced: 1
      }
    }
  }

  public enum DynamicRange: String, CaseIterable, Sendable {
    case sdr
    case hdr

    var position: Int {
      switch self {
      case .sdr: 0
      case .hdr: 1
      }
    }
  }

  public struct Context: Equatable, Sendable {
    public var theme: Theme
    public var contrast: Contrast
    public var density: Density
    public var motion: Motion
    public var dynamicRange: DynamicRange

    public init(
      theme: Theme = .dark,
      contrast: Contrast = .normal,
      density: Density = .desktop,
      motion: Motion = .full,
      dynamicRange: DynamicRange = .sdr
    ) {
      self.theme = theme
      self.contrast = contrast
      self.density = density
      self.motion = motion
      self.dynamicRange = dynamicRange
    }
  }

  public enum ColorSpace: String, Sendable {
    case srgb
    case displayP3 = "display-p3"
    case rec2020
  }

  public struct Rgb: Equatable, Sendable {
    public let red: Double
    public let green: Double
    public let blue: Double

    public init(red: Double, green: Double, blue: Double) {
      self.red = red
      self.green = green
      self.blue = blue
    }
  }

  public struct Color: Equatable, Sendable {
    public let colorSpace: ColorSpace
    public let components: Rgb
    public let alpha: Double
    public let srgb: Rgb

    public init(colorSpace: ColorSpace, components: Rgb, alpha: Double, srgb: Rgb) {
      self.colorSpace = colorSpace
      self.components = components
      self.alpha = alpha
      self.srgb = srgb
    }
  }

  public struct CubicBezier: Equatable, Sendable {
    public let x1: Double
    public let y1: Double
    public let x2: Double
    public let y2: Double

    public init(x1: Double, y1: Double, x2: Double, y2: Double) {
      self.x1 = x1
      self.y1 = y1
      self.x2 = x2
      self.y2 = y2
    }
  }

  public struct ShadowLayer: Equatable, Sendable {
    public let color: Color
    public let offsetX: Double
    public let offsetY: Double
    public let blur: Double
    public let spread: Double
    public let inset: Bool

    public init(
      color: Color, offsetX: Double, offsetY: Double, blur: Double, spread: Double, inset: Bool
    ) {
      self.color = color
      self.offsetX = offsetX
      self.offsetY = offsetY
      self.blur = blur
      self.spread = spread
      self.inset = inset
    }
  }

  public enum Value: Equatable, Sendable {
    case color(Color)
    case dimension(Double)
    case duration(Double)
    case number(Double)
    case fontWeight(Double)
    case fontFamily([String])
    case cubicBezier(CubicBezier)
    case shadow([ShadowLayer])
  }

  public struct Overrides: Sendable {
    public var lux_token_color_saccent_splayed: Color?
    public var lux_token_color_sborder_ssubtle: Color?
    public var lux_token_color_scontrol_sbackground: Color?
    public var lux_token_color_scontrol_sdisabled: Color?
    public var lux_token_color_scontrol_sforeground: Color?
    public var lux_token_color_scontrol_shover: Color?
    public var lux_token_color_scontrol_spressed: Color?
    public var lux_token_color_sfocus_sring: Color?
    public var lux_token_color_ssurface_sbase: Color?
    public var lux_token_color_ssurface_selevated: Color?
    public var lux_token_color_ssurface_soverlay: Color?
    public var lux_token_color_ssurface_sscrim: Color?
    public var lux_token_color_stext_sdisabled: Color?
    public var lux_token_color_stext_sprimary: Color?
    public var lux_token_color_stext_ssecondary: Color?
    public var lux_token_elevation_smodal: [ShadowLayer]?
    public var lux_token_elevation_spanel: [ShadowLayer]?
    public var lux_token_elevation_sraised: [ShadowLayer]?
    public var lux_token_layer_sad_uchrome: Double?
    public var lux_token_layer_sad_usdk_ucontainer: Double?
    public var lux_token_layer_scaptions: Double?
    public var lux_token_layer_scontrols: Double?
    public var lux_token_layer_svideo_usurface: Double?
    public var lux_token_luminance_shdr_uhighlight_uceiling: Double?
    public var lux_token_luminance_sreference_uwhite: Double?
    public var lux_token_motion_sduration_sinstant: Double?
    public var lux_token_motion_sduration_slong: Double?
    public var lux_token_motion_sduration_smedium: Double?
    public var lux_token_motion_sduration_sshort: Double?
    public var lux_token_motion_seasing_semphasized: CubicBezier?
    public var lux_token_motion_seasing_sstandard: CubicBezier?
    public var lux_token_opacity_sdisabled: Double?
    public var lux_token_radius_slarge: Double?
    public var lux_token_radius_smedium: Double?
    public var lux_token_radius_spill: Double?
    public var lux_token_radius_ssmall: Double?
    public var lux_token_spacing_sextra_ularge: Double?
    public var lux_token_spacing_slarge: Double?
    public var lux_token_spacing_smedium: Double?
    public var lux_token_spacing_snone: Double?
    public var lux_token_spacing_ssmall: Double?
    public var lux_token_spacing_stight: Double?
    public var lux_token_target_sminimum: Double?
    public var lux_token_typography_sfont_ufamily_sui: [String]?
    public var lux_token_typography_sfont_usize_sbody: Double?
    public var lux_token_typography_sfont_usize_scaption: Double?
    public var lux_token_typography_sfont_usize_sdisplay: Double?
    public var lux_token_typography_sfont_usize_stitle: Double?
    public var lux_token_typography_sfont_uweight_sbold: Double?
    public var lux_token_typography_sfont_uweight_smedium: Double?
    public var lux_token_typography_sfont_uweight_sregular: Double?
    public var lux_token_typography_sline_uheight_sbody: Double?
    public var lux_token_typography_sline_uheight_scompact: Double?
    public var lux_token_player_sad_sband_sbackground: Color?
    public var lux_token_player_sad_uband_sbackground: Color?
    public var lux_token_player_sad_uchrome_sbadge_sbackground: Color?
    public var lux_token_player_sbutton_sbackground: Color?
    public var lux_token_player_sbutton_sbackground_sdisabled: Color?
    public var lux_token_player_sbutton_sbackground_sfocus: Color?
    public var lux_token_player_sbutton_sbackground_shover: Color?
    public var lux_token_player_sbutton_sbackground_spressed: Color?
    public var lux_token_player_sbutton_sforeground: Color?
    public var lux_token_player_sbutton_sforeground_sdisabled: Color?
    public var lux_token_player_sbutton_sforeground_sfocus: Color?
    public var lux_token_player_sbutton_sforeground_shover: Color?
    public var lux_token_player_sbutton_sforeground_spressed: Color?
    public var lux_token_player_sbutton_sradius: Double?
    public var lux_token_player_scaptions_sfont_usize: Double?
    public var lux_token_player_scaptions_stext: Color?
    public var lux_token_player_scaptions_swindow: Color?
    public var lux_token_player_sfocus_sring: Color?
    public var lux_token_player_sseekbar_splayed: Color?
    public var lux_token_player_sseekbar_strack: Color?

    public init() {}
  }

  public struct Tokens: Sendable {
    public let lux_token_color_saccent_splayed: Color
    public let lux_token_color_sborder_ssubtle: Color
    public let lux_token_color_scontrol_sbackground: Color
    public let lux_token_color_scontrol_sdisabled: Color
    public let lux_token_color_scontrol_sforeground: Color
    public let lux_token_color_scontrol_shover: Color
    public let lux_token_color_scontrol_spressed: Color
    public let lux_token_color_sfocus_sring: Color
    public let lux_token_color_ssurface_sbase: Color
    public let lux_token_color_ssurface_selevated: Color
    public let lux_token_color_ssurface_soverlay: Color
    public let lux_token_color_ssurface_sscrim: Color
    public let lux_token_color_stext_sdisabled: Color
    public let lux_token_color_stext_sprimary: Color
    public let lux_token_color_stext_ssecondary: Color
    public let lux_token_elevation_smodal: [ShadowLayer]
    public let lux_token_elevation_spanel: [ShadowLayer]
    public let lux_token_elevation_sraised: [ShadowLayer]
    public let lux_token_layer_sad_uchrome: Double
    public let lux_token_layer_sad_usdk_ucontainer: Double
    public let lux_token_layer_scaptions: Double
    public let lux_token_layer_scontrols: Double
    public let lux_token_layer_svideo_usurface: Double
    public let lux_token_luminance_shdr_uhighlight_uceiling: Double
    public let lux_token_luminance_sreference_uwhite: Double
    public let lux_token_motion_sduration_sinstant: Double
    public let lux_token_motion_sduration_slong: Double
    public let lux_token_motion_sduration_smedium: Double
    public let lux_token_motion_sduration_sshort: Double
    public let lux_token_motion_seasing_semphasized: CubicBezier
    public let lux_token_motion_seasing_sstandard: CubicBezier
    public let lux_token_opacity_sdisabled: Double
    public let lux_token_radius_slarge: Double
    public let lux_token_radius_smedium: Double
    public let lux_token_radius_spill: Double
    public let lux_token_radius_ssmall: Double
    public let lux_token_spacing_sextra_ularge: Double
    public let lux_token_spacing_slarge: Double
    public let lux_token_spacing_smedium: Double
    public let lux_token_spacing_snone: Double
    public let lux_token_spacing_ssmall: Double
    public let lux_token_spacing_stight: Double
    public let lux_token_target_sminimum: Double
    public let lux_token_typography_sfont_ufamily_sui: [String]
    public let lux_token_typography_sfont_usize_sbody: Double
    public let lux_token_typography_sfont_usize_scaption: Double
    public let lux_token_typography_sfont_usize_sdisplay: Double
    public let lux_token_typography_sfont_usize_stitle: Double
    public let lux_token_typography_sfont_uweight_sbold: Double
    public let lux_token_typography_sfont_uweight_smedium: Double
    public let lux_token_typography_sfont_uweight_sregular: Double
    public let lux_token_typography_sline_uheight_sbody: Double
    public let lux_token_typography_sline_uheight_scompact: Double
    public let lux_token_player_sad_sband_sbackground: Color
    public let lux_token_player_sad_uband_sbackground: Color
    public let lux_token_player_sad_uchrome_sbadge_sbackground: Color
    public let lux_token_player_sbutton_sbackground: Color
    public let lux_token_player_sbutton_sbackground_sdisabled: Color
    public let lux_token_player_sbutton_sbackground_sfocus: Color
    public let lux_token_player_sbutton_sbackground_shover: Color
    public let lux_token_player_sbutton_sbackground_spressed: Color
    public let lux_token_player_sbutton_sforeground: Color
    public let lux_token_player_sbutton_sforeground_sdisabled: Color
    public let lux_token_player_sbutton_sforeground_sfocus: Color
    public let lux_token_player_sbutton_sforeground_shover: Color
    public let lux_token_player_sbutton_sforeground_spressed: Color
    public let lux_token_player_sbutton_sradius: Double
    public let lux_token_player_scaptions_sfont_usize: Double
    public let lux_token_player_scaptions_stext: Color
    public let lux_token_player_scaptions_swindow: Color
    public let lux_token_player_sfocus_sring: Color
    public let lux_token_player_sseekbar_splayed: Color
    public let lux_token_player_sseekbar_strack: Color

    public init(context: Context = Context(), overrides: Overrides = Overrides()) {
      lux_token_color_saccent_splayed =
        overrides.lux_token_color_saccent_splayed
        ?? select(Defaults.lux_token_color_saccent_splayed, context, [])
      lux_token_color_sborder_ssubtle =
        overrides.lux_token_color_sborder_ssubtle
        ?? select(Defaults.lux_token_color_sborder_ssubtle, context, [.theme, .contrast])
      lux_token_color_scontrol_sbackground =
        overrides.lux_token_color_scontrol_sbackground
        ?? select(Defaults.lux_token_color_scontrol_sbackground, context, [.theme, .contrast])
      lux_token_color_scontrol_sdisabled =
        overrides.lux_token_color_scontrol_sdisabled
        ?? select(Defaults.lux_token_color_scontrol_sdisabled, context, [.theme, .contrast])
      lux_token_color_scontrol_sforeground =
        overrides.lux_token_color_scontrol_sforeground
        ?? select(Defaults.lux_token_color_scontrol_sforeground, context, [.theme, .contrast])
      lux_token_color_scontrol_shover =
        overrides.lux_token_color_scontrol_shover
        ?? select(Defaults.lux_token_color_scontrol_shover, context, [.theme, .contrast])
      lux_token_color_scontrol_spressed =
        overrides.lux_token_color_scontrol_spressed
        ?? select(Defaults.lux_token_color_scontrol_spressed, context, [.theme, .contrast])
      lux_token_color_sfocus_sring =
        overrides.lux_token_color_sfocus_sring
        ?? select(Defaults.lux_token_color_sfocus_sring, context, [.theme, .contrast])
      lux_token_color_ssurface_sbase =
        overrides.lux_token_color_ssurface_sbase
        ?? select(Defaults.lux_token_color_ssurface_sbase, context, [.theme, .contrast])
      lux_token_color_ssurface_selevated =
        overrides.lux_token_color_ssurface_selevated
        ?? select(Defaults.lux_token_color_ssurface_selevated, context, [.theme, .contrast])
      lux_token_color_ssurface_soverlay =
        overrides.lux_token_color_ssurface_soverlay
        ?? select(Defaults.lux_token_color_ssurface_soverlay, context, [.theme, .contrast])
      lux_token_color_ssurface_sscrim =
        overrides.lux_token_color_ssurface_sscrim
        ?? select(Defaults.lux_token_color_ssurface_sscrim, context, [])
      lux_token_color_stext_sdisabled =
        overrides.lux_token_color_stext_sdisabled
        ?? select(Defaults.lux_token_color_stext_sdisabled, context, [])
      lux_token_color_stext_sprimary =
        overrides.lux_token_color_stext_sprimary
        ?? select(Defaults.lux_token_color_stext_sprimary, context, [.theme, .contrast])
      lux_token_color_stext_ssecondary =
        overrides.lux_token_color_stext_ssecondary
        ?? select(Defaults.lux_token_color_stext_ssecondary, context, [.theme, .contrast])
      lux_token_elevation_smodal =
        overrides.lux_token_elevation_smodal
        ?? select(Defaults.lux_token_elevation_smodal, context, [])
      lux_token_elevation_spanel =
        overrides.lux_token_elevation_spanel
        ?? select(Defaults.lux_token_elevation_spanel, context, [])
      lux_token_elevation_sraised =
        overrides.lux_token_elevation_sraised
        ?? select(Defaults.lux_token_elevation_sraised, context, [])
      lux_token_layer_sad_uchrome =
        overrides.lux_token_layer_sad_uchrome
        ?? select(Defaults.lux_token_layer_sad_uchrome, context, [])
      lux_token_layer_sad_usdk_ucontainer =
        overrides.lux_token_layer_sad_usdk_ucontainer
        ?? select(Defaults.lux_token_layer_sad_usdk_ucontainer, context, [])
      lux_token_layer_scaptions =
        overrides.lux_token_layer_scaptions
        ?? select(Defaults.lux_token_layer_scaptions, context, [])
      lux_token_layer_scontrols =
        overrides.lux_token_layer_scontrols
        ?? select(Defaults.lux_token_layer_scontrols, context, [])
      lux_token_layer_svideo_usurface =
        overrides.lux_token_layer_svideo_usurface
        ?? select(Defaults.lux_token_layer_svideo_usurface, context, [])
      lux_token_luminance_shdr_uhighlight_uceiling =
        overrides.lux_token_luminance_shdr_uhighlight_uceiling
        ?? select(Defaults.lux_token_luminance_shdr_uhighlight_uceiling, context, [.dynamicRange])
      lux_token_luminance_sreference_uwhite =
        overrides.lux_token_luminance_sreference_uwhite
        ?? select(Defaults.lux_token_luminance_sreference_uwhite, context, [])
      lux_token_motion_sduration_sinstant =
        overrides.lux_token_motion_sduration_sinstant
        ?? select(Defaults.lux_token_motion_sduration_sinstant, context, [])
      lux_token_motion_sduration_slong =
        overrides.lux_token_motion_sduration_slong
        ?? select(Defaults.lux_token_motion_sduration_slong, context, [.motion])
      lux_token_motion_sduration_smedium =
        overrides.lux_token_motion_sduration_smedium
        ?? select(Defaults.lux_token_motion_sduration_smedium, context, [.motion])
      lux_token_motion_sduration_sshort =
        overrides.lux_token_motion_sduration_sshort
        ?? select(Defaults.lux_token_motion_sduration_sshort, context, [.motion])
      lux_token_motion_seasing_semphasized =
        overrides.lux_token_motion_seasing_semphasized
        ?? select(Defaults.lux_token_motion_seasing_semphasized, context, [])
      lux_token_motion_seasing_sstandard =
        overrides.lux_token_motion_seasing_sstandard
        ?? select(Defaults.lux_token_motion_seasing_sstandard, context, [])
      lux_token_opacity_sdisabled =
        overrides.lux_token_opacity_sdisabled
        ?? select(Defaults.lux_token_opacity_sdisabled, context, [])
      lux_token_radius_slarge =
        overrides.lux_token_radius_slarge
        ?? select(Defaults.lux_token_radius_slarge, context, [])
      lux_token_radius_smedium =
        overrides.lux_token_radius_smedium
        ?? select(Defaults.lux_token_radius_smedium, context, [])
      lux_token_radius_spill =
        overrides.lux_token_radius_spill
        ?? select(Defaults.lux_token_radius_spill, context, [])
      lux_token_radius_ssmall =
        overrides.lux_token_radius_ssmall
        ?? select(Defaults.lux_token_radius_ssmall, context, [])
      lux_token_spacing_sextra_ularge =
        overrides.lux_token_spacing_sextra_ularge
        ?? select(Defaults.lux_token_spacing_sextra_ularge, context, [.density])
      lux_token_spacing_slarge =
        overrides.lux_token_spacing_slarge
        ?? select(Defaults.lux_token_spacing_slarge, context, [.density])
      lux_token_spacing_smedium =
        overrides.lux_token_spacing_smedium
        ?? select(Defaults.lux_token_spacing_smedium, context, [.density])
      lux_token_spacing_snone =
        overrides.lux_token_spacing_snone
        ?? select(Defaults.lux_token_spacing_snone, context, [])
      lux_token_spacing_ssmall =
        overrides.lux_token_spacing_ssmall
        ?? select(Defaults.lux_token_spacing_ssmall, context, [.density])
      lux_token_spacing_stight =
        overrides.lux_token_spacing_stight
        ?? select(Defaults.lux_token_spacing_stight, context, [.density])
      lux_token_target_sminimum =
        overrides.lux_token_target_sminimum
        ?? select(Defaults.lux_token_target_sminimum, context, [.density])
      lux_token_typography_sfont_ufamily_sui =
        overrides.lux_token_typography_sfont_ufamily_sui
        ?? select(Defaults.lux_token_typography_sfont_ufamily_sui, context, [])
      lux_token_typography_sfont_usize_sbody =
        overrides.lux_token_typography_sfont_usize_sbody
        ?? select(Defaults.lux_token_typography_sfont_usize_sbody, context, [.density])
      lux_token_typography_sfont_usize_scaption =
        overrides.lux_token_typography_sfont_usize_scaption
        ?? select(Defaults.lux_token_typography_sfont_usize_scaption, context, [.density])
      lux_token_typography_sfont_usize_sdisplay =
        overrides.lux_token_typography_sfont_usize_sdisplay
        ?? select(Defaults.lux_token_typography_sfont_usize_sdisplay, context, [.density])
      lux_token_typography_sfont_usize_stitle =
        overrides.lux_token_typography_sfont_usize_stitle
        ?? select(Defaults.lux_token_typography_sfont_usize_stitle, context, [.density])
      lux_token_typography_sfont_uweight_sbold =
        overrides.lux_token_typography_sfont_uweight_sbold
        ?? select(Defaults.lux_token_typography_sfont_uweight_sbold, context, [])
      lux_token_typography_sfont_uweight_smedium =
        overrides.lux_token_typography_sfont_uweight_smedium
        ?? select(Defaults.lux_token_typography_sfont_uweight_smedium, context, [])
      lux_token_typography_sfont_uweight_sregular =
        overrides.lux_token_typography_sfont_uweight_sregular
        ?? select(Defaults.lux_token_typography_sfont_uweight_sregular, context, [])
      lux_token_typography_sline_uheight_sbody =
        overrides.lux_token_typography_sline_uheight_sbody
        ?? select(Defaults.lux_token_typography_sline_uheight_sbody, context, [])
      lux_token_typography_sline_uheight_scompact =
        overrides.lux_token_typography_sline_uheight_scompact
        ?? select(Defaults.lux_token_typography_sline_uheight_scompact, context, [])
      lux_token_player_sad_sband_sbackground =
        overrides.lux_token_player_sad_sband_sbackground
        ?? lux_token_color_ssurface_selevated
      lux_token_player_sad_uband_sbackground =
        overrides.lux_token_player_sad_uband_sbackground
        ?? lux_token_color_ssurface_soverlay
      lux_token_player_sad_uchrome_sbadge_sbackground =
        overrides.lux_token_player_sad_uchrome_sbadge_sbackground
        ?? lux_token_color_scontrol_sbackground
      lux_token_player_sbutton_sbackground =
        overrides.lux_token_player_sbutton_sbackground
        ?? lux_token_color_scontrol_sbackground
      lux_token_player_sbutton_sbackground_sdisabled =
        overrides.lux_token_player_sbutton_sbackground_sdisabled
        ?? lux_token_color_scontrol_sdisabled
      lux_token_player_sbutton_sbackground_sfocus =
        overrides.lux_token_player_sbutton_sbackground_sfocus
        ?? lux_token_color_scontrol_sbackground
      lux_token_player_sbutton_sbackground_shover =
        overrides.lux_token_player_sbutton_sbackground_shover
        ?? lux_token_color_scontrol_shover
      lux_token_player_sbutton_sbackground_spressed =
        overrides.lux_token_player_sbutton_sbackground_spressed
        ?? lux_token_color_scontrol_spressed
      lux_token_player_sbutton_sforeground =
        overrides.lux_token_player_sbutton_sforeground
        ?? lux_token_color_scontrol_sforeground
      lux_token_player_sbutton_sforeground_sdisabled =
        overrides.lux_token_player_sbutton_sforeground_sdisabled
        ?? lux_token_color_stext_sdisabled
      lux_token_player_sbutton_sforeground_sfocus =
        overrides.lux_token_player_sbutton_sforeground_sfocus
        ?? lux_token_color_scontrol_sforeground
      lux_token_player_sbutton_sforeground_shover =
        overrides.lux_token_player_sbutton_sforeground_shover
        ?? lux_token_color_scontrol_sforeground
      lux_token_player_sbutton_sforeground_spressed =
        overrides.lux_token_player_sbutton_sforeground_spressed
        ?? lux_token_color_scontrol_sforeground
      lux_token_player_sbutton_sradius =
        overrides.lux_token_player_sbutton_sradius
        ?? lux_token_radius_smedium
      lux_token_player_scaptions_sfont_usize =
        overrides.lux_token_player_scaptions_sfont_usize
        ?? lux_token_typography_sfont_usize_scaption
      lux_token_player_scaptions_stext =
        overrides.lux_token_player_scaptions_stext
        ?? lux_token_color_stext_sprimary
      lux_token_player_scaptions_swindow =
        overrides.lux_token_player_scaptions_swindow
        ?? lux_token_color_ssurface_sscrim
      lux_token_player_sfocus_sring =
        overrides.lux_token_player_sfocus_sring
        ?? lux_token_color_sfocus_sring
      lux_token_player_sseekbar_splayed =
        overrides.lux_token_player_sseekbar_splayed
        ?? lux_token_color_saccent_splayed
      lux_token_player_sseekbar_strack =
        overrides.lux_token_player_sseekbar_strack
        ?? lux_token_color_sborder_ssubtle
    }

    public var entries: [(name: String, value: Value)] {
      [
        ("color.accent.played", .color(lux_token_color_saccent_splayed)),
        ("color.border.subtle", .color(lux_token_color_sborder_ssubtle)),
        ("color.control.background", .color(lux_token_color_scontrol_sbackground)),
        ("color.control.disabled", .color(lux_token_color_scontrol_sdisabled)),
        ("color.control.foreground", .color(lux_token_color_scontrol_sforeground)),
        ("color.control.hover", .color(lux_token_color_scontrol_shover)),
        ("color.control.pressed", .color(lux_token_color_scontrol_spressed)),
        ("color.focus.ring", .color(lux_token_color_sfocus_sring)),
        ("color.surface.base", .color(lux_token_color_ssurface_sbase)),
        ("color.surface.elevated", .color(lux_token_color_ssurface_selevated)),
        ("color.surface.overlay", .color(lux_token_color_ssurface_soverlay)),
        ("color.surface.scrim", .color(lux_token_color_ssurface_sscrim)),
        ("color.text.disabled", .color(lux_token_color_stext_sdisabled)),
        ("color.text.primary", .color(lux_token_color_stext_sprimary)),
        ("color.text.secondary", .color(lux_token_color_stext_ssecondary)),
        ("elevation.modal", .shadow(lux_token_elevation_smodal)),
        ("elevation.panel", .shadow(lux_token_elevation_spanel)),
        ("elevation.raised", .shadow(lux_token_elevation_sraised)),
        ("layer.ad_chrome", .number(lux_token_layer_sad_uchrome)),
        ("layer.ad_sdk_container", .number(lux_token_layer_sad_usdk_ucontainer)),
        ("layer.captions", .number(lux_token_layer_scaptions)),
        ("layer.controls", .number(lux_token_layer_scontrols)),
        ("layer.video_surface", .number(lux_token_layer_svideo_usurface)),
        ("luminance.hdr_highlight_ceiling", .number(lux_token_luminance_shdr_uhighlight_uceiling)),
        ("luminance.reference_white", .number(lux_token_luminance_sreference_uwhite)),
        ("motion.duration.instant", .duration(lux_token_motion_sduration_sinstant)),
        ("motion.duration.long", .duration(lux_token_motion_sduration_slong)),
        ("motion.duration.medium", .duration(lux_token_motion_sduration_smedium)),
        ("motion.duration.short", .duration(lux_token_motion_sduration_sshort)),
        ("motion.easing.emphasized", .cubicBezier(lux_token_motion_seasing_semphasized)),
        ("motion.easing.standard", .cubicBezier(lux_token_motion_seasing_sstandard)),
        ("opacity.disabled", .number(lux_token_opacity_sdisabled)),
        ("radius.large", .dimension(lux_token_radius_slarge)),
        ("radius.medium", .dimension(lux_token_radius_smedium)),
        ("radius.pill", .dimension(lux_token_radius_spill)),
        ("radius.small", .dimension(lux_token_radius_ssmall)),
        ("spacing.extra_large", .dimension(lux_token_spacing_sextra_ularge)),
        ("spacing.large", .dimension(lux_token_spacing_slarge)),
        ("spacing.medium", .dimension(lux_token_spacing_smedium)),
        ("spacing.none", .dimension(lux_token_spacing_snone)),
        ("spacing.small", .dimension(lux_token_spacing_ssmall)),
        ("spacing.tight", .dimension(lux_token_spacing_stight)),
        ("target.minimum", .dimension(lux_token_target_sminimum)),
        ("typography.font_family.ui", .fontFamily(lux_token_typography_sfont_ufamily_sui)),
        ("typography.font_size.body", .dimension(lux_token_typography_sfont_usize_sbody)),
        ("typography.font_size.caption", .dimension(lux_token_typography_sfont_usize_scaption)),
        ("typography.font_size.display", .dimension(lux_token_typography_sfont_usize_sdisplay)),
        ("typography.font_size.title", .dimension(lux_token_typography_sfont_usize_stitle)),
        ("typography.font_weight.bold", .fontWeight(lux_token_typography_sfont_uweight_sbold)),
        ("typography.font_weight.medium", .fontWeight(lux_token_typography_sfont_uweight_smedium)),
        ("typography.font_weight.regular", .fontWeight(lux_token_typography_sfont_uweight_sregular)),
        ("typography.line_height.body", .number(lux_token_typography_sline_uheight_sbody)),
        ("typography.line_height.compact", .number(lux_token_typography_sline_uheight_scompact)),
        ("player.ad.band.background", .color(lux_token_player_sad_sband_sbackground)),
        ("player.ad_band.background", .color(lux_token_player_sad_uband_sbackground)),
        ("player.ad_chrome.badge.background", .color(lux_token_player_sad_uchrome_sbadge_sbackground)),
        ("player.button.background", .color(lux_token_player_sbutton_sbackground)),
        ("player.button.background.disabled", .color(lux_token_player_sbutton_sbackground_sdisabled)),
        ("player.button.background.focus", .color(lux_token_player_sbutton_sbackground_sfocus)),
        ("player.button.background.hover", .color(lux_token_player_sbutton_sbackground_shover)),
        ("player.button.background.pressed", .color(lux_token_player_sbutton_sbackground_spressed)),
        ("player.button.foreground", .color(lux_token_player_sbutton_sforeground)),
        ("player.button.foreground.disabled", .color(lux_token_player_sbutton_sforeground_sdisabled)),
        ("player.button.foreground.focus", .color(lux_token_player_sbutton_sforeground_sfocus)),
        ("player.button.foreground.hover", .color(lux_token_player_sbutton_sforeground_shover)),
        ("player.button.foreground.pressed", .color(lux_token_player_sbutton_sforeground_spressed)),
        ("player.button.radius", .dimension(lux_token_player_sbutton_sradius)),
        ("player.captions.font_size", .dimension(lux_token_player_scaptions_sfont_usize)),
        ("player.captions.text", .color(lux_token_player_scaptions_stext)),
        ("player.captions.window", .color(lux_token_player_scaptions_swindow)),
        ("player.focus.ring", .color(lux_token_player_sfocus_sring)),
        ("player.seekbar.played", .color(lux_token_player_sseekbar_splayed)),
        ("player.seekbar.track", .color(lux_token_player_sseekbar_strack)),
      ]
    }
  }

  enum Modifier {
    case theme
    case contrast
    case density
    case motion
    case dynamicRange
  }

  static func select<T>(_ values: [T], _ context: Context, _ modifiers: [Modifier]) -> T {
    var index = 0
    for modifier in modifiers {
      switch modifier {
      case .theme:
        index = index * Theme.allCases.count + context.theme.position
      case .contrast:
        index = index * Contrast.allCases.count + context.contrast.position
      case .density:
        index = index * Density.allCases.count + context.density.position
      case .motion:
        index = index * Motion.allCases.count + context.motion.position
      case .dynamicRange:
        index = index * DynamicRange.allCases.count + context.dynamicRange.position
      }
    }
    return values[index]
  }

  static func srgb(_ red: Double, _ green: Double, _ blue: Double, _ alpha: Double = 1)
    -> Color
  {
    let components = Rgb(red: red, green: green, blue: blue)
    return Color(colorSpace: .srgb, components: components, alpha: alpha, srgb: components)
  }

  static func wide(
    _ colorSpace: ColorSpace, _ red: Double, _ green: Double, _ blue: Double,
    _ alpha: Double, _ srgbRed: Double, _ srgbGreen: Double, _ srgbBlue: Double
  ) -> Color {
    Color(
      colorSpace: colorSpace, components: Rgb(red: red, green: green, blue: blue),
      alpha: alpha, srgb: Rgb(red: srgbRed, green: srgbGreen, blue: srgbBlue))
  }

  static func bezier(_ x1: Double, _ y1: Double, _ x2: Double, _ y2: Double)
    -> CubicBezier
  {
    CubicBezier(x1: x1, y1: y1, x2: x2, y2: y2)
  }

  static func layer(
    _ color: Color, _ offsetX: Double, _ offsetY: Double, _ blur: Double, _ spread: Double,
    _ inset: Bool
  ) -> ShadowLayer {
    ShadowLayer(
      color: color, offsetX: offsetX, offsetY: offsetY, blur: blur, spread: spread,
      inset: inset)
  }

  private enum Defaults {
    static let lux_token_color_saccent_splayed: [Color] = [
        srgb(0.055, 0.647, 0.914),
      ]
    static let lux_token_color_sborder_ssubtle: [Color] = [
        srgb(0.392, 0.455, 0.545),
        srgb(1.0, 1.0, 1.0),
        srgb(0.278, 0.333, 0.412),
        srgb(0.0, 0.0, 0.0),
      ]
    static let lux_token_color_scontrol_sbackground: [Color] = [
        srgb(0.118, 0.161, 0.231),
        srgb(0.0, 0.0, 0.0),
        srgb(0.886, 0.91, 0.941),
        srgb(1.0, 1.0, 1.0),
      ]
    static let lux_token_color_scontrol_sdisabled: [Color] = [
        srgb(0.118, 0.161, 0.231),
        srgb(0.0, 0.0, 0.0),
        srgb(0.945, 0.961, 0.976),
        srgb(1.0, 1.0, 1.0),
      ]
    static let lux_token_color_scontrol_sforeground: [Color] = [
        srgb(1.0, 1.0, 1.0),
        srgb(1.0, 1.0, 1.0),
        srgb(0.059, 0.09, 0.165),
        srgb(0.0, 0.0, 0.0),
      ]
    static let lux_token_color_scontrol_shover: [Color] = [
        srgb(0.2, 0.255, 0.333),
        srgb(0.059, 0.09, 0.165),
        srgb(0.796, 0.835, 0.882),
        srgb(0.886, 0.91, 0.941),
      ]
    static let lux_token_color_scontrol_spressed: [Color] = [
        srgb(0.278, 0.333, 0.412),
        srgb(0.118, 0.161, 0.231),
        srgb(0.58, 0.639, 0.722),
        srgb(0.796, 0.835, 0.882),
      ]
    static let lux_token_color_sfocus_sring: [Color] = [
        srgb(0.055, 0.647, 0.914),
        srgb(1.0, 1.0, 0.0),
        srgb(0.012, 0.412, 0.631),
        srgb(0.0, 0.0, 0.0),
      ]
    static let lux_token_color_ssurface_sbase: [Color] = [
        srgb(0.035, 0.055, 0.094),
        srgb(0.0, 0.0, 0.0),
        srgb(1.0, 1.0, 1.0),
        srgb(1.0, 1.0, 1.0),
      ]
    static let lux_token_color_ssurface_selevated: [Color] = [
        srgb(0.059, 0.09, 0.165),
        srgb(0.0, 0.0, 0.0),
        srgb(0.973, 0.98, 0.988),
        srgb(1.0, 1.0, 1.0),
      ]
    static let lux_token_color_ssurface_soverlay: [Color] = [
        srgb(0.118, 0.161, 0.231),
        srgb(0.0, 0.0, 0.0),
        srgb(0.945, 0.961, 0.976),
        srgb(1.0, 1.0, 1.0),
      ]
    static let lux_token_color_ssurface_sscrim: [Color] = [
        srgb(0.0, 0.0, 0.0, 0.72),
      ]
    static let lux_token_color_stext_sdisabled: [Color] = [
        srgb(0.392, 0.455, 0.545),
      ]
    static let lux_token_color_stext_sprimary: [Color] = [
        srgb(0.973, 0.98, 0.988),
        srgb(1.0, 1.0, 1.0),
        srgb(0.059, 0.09, 0.165),
        srgb(0.0, 0.0, 0.0),
      ]
    static let lux_token_color_stext_ssecondary: [Color] = [
        srgb(0.796, 0.835, 0.882),
        srgb(1.0, 1.0, 1.0),
        srgb(0.2, 0.255, 0.333),
        srgb(0.0, 0.0, 0.0),
      ]
    static let lux_token_elevation_smodal: [[ShadowLayer]] = [
        [layer(srgb(0.0, 0.0, 0.0), 0.0, 8.0, 24.0, 0.0, false)],
      ]
    static let lux_token_elevation_spanel: [[ShadowLayer]] = [
        [layer(srgb(0.0, 0.0, 0.0), 0.0, 4.0, 12.0, 0.0, false)],
      ]
    static let lux_token_elevation_sraised: [[ShadowLayer]] = [
        [layer(srgb(0.0, 0.0, 0.0), 0.0, 2.0, 6.0, 0.0, false)],
      ]
    static let lux_token_layer_sad_uchrome: [Double] = [
        30.0,
      ]
    static let lux_token_layer_sad_usdk_ucontainer: [Double] = [
        40.0,
      ]
    static let lux_token_layer_scaptions: [Double] = [
        10.0,
      ]
    static let lux_token_layer_scontrols: [Double] = [
        20.0,
      ]
    static let lux_token_layer_svideo_usurface: [Double] = [
        0.0,
      ]
    static let lux_token_luminance_shdr_uhighlight_uceiling: [Double] = [
        203.0,
        600.0,
      ]
    static let lux_token_luminance_sreference_uwhite: [Double] = [
        203.0,
      ]
    static let lux_token_motion_sduration_sinstant: [Double] = [
        0.0,
      ]
    static let lux_token_motion_sduration_slong: [Double] = [
        320.0,
        0.0,
      ]
    static let lux_token_motion_sduration_smedium: [Double] = [
        200.0,
        0.0,
      ]
    static let lux_token_motion_sduration_sshort: [Double] = [
        120.0,
        0.0,
      ]
    static let lux_token_motion_seasing_semphasized: [CubicBezier] = [
        bezier(0.2, 0.0, 0.0, 1.4),
      ]
    static let lux_token_motion_seasing_sstandard: [CubicBezier] = [
        bezier(0.2, 0.0, 0.0, 1.0),
      ]
    static let lux_token_opacity_sdisabled: [Double] = [
        0.48,
      ]
    static let lux_token_radius_slarge: [Double] = [
        16.0,
      ]
    static let lux_token_radius_smedium: [Double] = [
        8.0,
      ]
    static let lux_token_radius_spill: [Double] = [
        999.0,
      ]
    static let lux_token_radius_ssmall: [Double] = [
        4.0,
      ]
    static let lux_token_spacing_sextra_ularge: [Double] = [
        28.0,
        36.0,
        32.0,
        56.0,
      ]
    static let lux_token_spacing_slarge: [Double] = [
        20.0,
        28.0,
        24.0,
        40.0,
      ]
    static let lux_token_spacing_smedium: [Double] = [
        12.0,
        20.0,
        16.0,
        28.0,
      ]
    static let lux_token_spacing_snone: [Double] = [
        0.0,
      ]
    static let lux_token_spacing_ssmall: [Double] = [
        8.0,
        8.0,
        8.0,
        16.0,
      ]
    static let lux_token_spacing_stight: [Double] = [
        4.0,
        4.0,
        4.0,
        8.0,
      ]
    static let lux_token_target_sminimum: [Double] = [
        48.0,
        48.0,
        44.0,
        72.0,
      ]
    static let lux_token_typography_sfont_ufamily_sui: [[String]] = [
        ["system-ui"],
      ]
    static let lux_token_typography_sfont_usize_sbody: [Double] = [
        17.0,
        18.0,
        16.0,
        24.0,
      ]
    static let lux_token_typography_sfont_usize_scaption: [Double] = [
        13.0,
        14.0,
        12.0,
        18.0,
      ]
    static let lux_token_typography_sfont_usize_sdisplay: [Double] = [
        34.0,
        36.0,
        32.0,
        52.0,
      ]
    static let lux_token_typography_sfont_usize_stitle: [Double] = [
        25.0,
        26.0,
        24.0,
        36.0,
      ]
    static let lux_token_typography_sfont_uweight_sbold: [Double] = [
        700.0,
      ]
    static let lux_token_typography_sfont_uweight_smedium: [Double] = [
        500.0,
      ]
    static let lux_token_typography_sfont_uweight_sregular: [Double] = [
        400.0,
      ]
    static let lux_token_typography_sline_uheight_sbody: [Double] = [
        1.5,
      ]
    static let lux_token_typography_sline_uheight_scompact: [Double] = [
        1.2,
      ]
  }
}

#if canImport(SwiftUI)
  extension DesignTokens.Color {
    public var swiftUIColor: SwiftUI.Color {
      switch colorSpace {
      case .srgb:
        SwiftUI.Color(
          .sRGB, red: components.red, green: components.green, blue: components.blue,
          opacity: alpha)
      case .displayP3:
        SwiftUI.Color(
          .displayP3, red: components.red, green: components.green, blue: components.blue,
          opacity: alpha)
      case .rec2020:
        SwiftUI.Color(.sRGB, red: srgb.red, green: srgb.green, blue: srgb.blue, opacity: alpha)
      }
    }
  }
#endif
