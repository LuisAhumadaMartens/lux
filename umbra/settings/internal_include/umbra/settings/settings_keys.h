#ifndef UMBRA_SETTINGS_SETTINGS_KEYS_H_
#define UMBRA_SETTINGS_SETTINGS_KEYS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/time/time.h"
#include "umbra/settings/setting_types.h"

namespace umbra::settings {

enum class AdsMediaPreferredDelivery {
  kProgressive,
  kStreaming,
  kAny,
};

enum class AdsSeekPlaySkippedBreaks {
  kLast,
  kAll,
  kNone,
};

enum class AdsUiKeyboardShortcutsDuringAds {
  kNone,
  kMediaKeysOnly,
  kAll,
};

enum class AudioDownmixMode {
  kAuto,
  kStereo,
  kNone,
};

enum class AudioResamplerQuality {
  kLow,
  kMedium,
  kHigh,
};

enum class DecodePreferHardware {
  kAuto,
  kAlways,
  kNever,
};

enum class DemuxFfmpegMode {
  kFallback,
  kPrefer,
  kOff,
};

enum class EngineMseManagedMediaSource {
  kAuto,
  kAlways,
  kNever,
};

enum class EngineOutputPath {
  kAuto,
  kMse,
  kWebcodecs,
};

enum class EngineThreading {
  kAuto,
  kSingle,
  kThreaded,
};

enum class NetworkCmcdMode {
  kHeader,
  kQuery,
};

enum class NetworkHttpCredentials {
  kOmit,
  kSameOrigin,
  kInclude,
};

enum class NetworkProtocolClockRecovery {
  kAuto,
  kPcr,
  kRtcp,
  kNone,
};

enum class NetworkRtspTransport {
  kAuto,
  kUdp,
  kTcp,
};

enum class NetworkSrtMode {
  kCaller,
  kListener,
  kRendezvous,
};

enum class NetworkSrtPbkeylen {
  k0,
  k16,
  k24,
  k32,
};

enum class NetworkTlsPostQuantum {
  kPrefer,
  kOff,
  kRequire,
};

enum class ObservabilityLogLevel {
  kVerbose,
  kDebug,
  kInfo,
  kWarning,
  kError,
};

enum class PerfProfile {
  kAuto,
  kStandard,
  kLowMemory,
};

enum class PlaybackDisplayRateMatch {
  kOff,
  kSeamless,
  kAlways,
};

enum class PlaybackPath {
  kAuto,
  kPipeline,
  kAvplayer,
};

enum class PlaybackSeekDefaultMode {
  kAccurate,
  kFast,
};

enum class PlaybackSeekFastModeSnap {
  kPrevious,
  kNearest,
};

enum class PlaybackSyncMode {
  kAudio,
  kDisplayResample,
};

enum class PlaybackVideoSurfaceType {
  kSurfaceView,
  kTextureView,
};

enum class PlaybackVideoTunneling {
  kOff,
  kAuto,
  kOn,
};

enum class RenderVideoScalingFilter {
  kLinear,
  kNearest,
};

enum class TextAutoSelect {
  kNone,
  kForced,
  kPreferredLanguage,
};

enum class TextCea608DefaultChannel {
  kCc1,
  kCc2,
  kCc3,
  kCc4,
};

enum class TextEdge {
  kNone,
  kRaised,
  kDepressed,
  kUniform,
  kDropShadow,
};

enum class TextFontFamily {
  kDefault,
  kMonospaceSerif,
  kProportionalSerif,
  kMonospaceSans,
  kProportionalSans,
  kCasual,
  kCursive,
  kSmallCaps,
};

enum class TextStyleSource {
  kSettings,
  kPlatform,
};

enum class UiFullscreenLockOrientation {
  kNone,
  kLandscape,
};

enum class UiFullscreenMode {
  kAuto,
  kElement,
  kPseudo,
  kNativeVideo,
};

inline constexpr Key<std::uint64_t> kAbrBandwidthMinSampleBytes{0};
inline constexpr Key<bool> kAbrCapToViewport{1};
inline constexpr Key<std::int64_t> kAbrDefaultBandwidthBps{2};
inline constexpr Key<bool> kAbrEnabled{3};
inline constexpr Key<absl::Duration> kAbrEstimatorFastHalfLifeMs{4};
inline constexpr Key<absl::Duration> kAbrEstimatorSlowHalfLifeMs{5};
inline constexpr Key<std::int64_t> kAbrMaxBitrateBps{6};
inline constexpr Key<std::int64_t> kAbrMaxHeight{7};
inline constexpr Key<absl::Duration> kAbrRenditionExclusionMs{8};
inline constexpr Key<absl::Duration> kAbrSwitchBufferMs{9};
inline constexpr Key<std::int64_t> kAdsBeaconTimeoutMs{10};
inline constexpr Key<bool> kAdsClickThroughPauseOnClick{11};
inline constexpr Key<bool> kAdsConsentChildDirectedEnabled{12};
inline constexpr Key<std::string> kAdsConsentGppString{13};
inline constexpr Key<bool> kAdsConsentLimitedAdsEnabled{14};
inline constexpr Key<std::string> kAdsConsentTcfString{15};
inline constexpr Key<bool> kAdsEnabled{16};
inline constexpr Key<bool> kAdsImaDebugEnabled{17};
inline constexpr Key<std::string> kAdsImaLocale{18};
inline constexpr Key<std::string> kAdsImaPpid{19};
inline constexpr Key<std::int64_t> kAdsMediaMaxBitrateKbps{20};
inline constexpr Key<AdsMediaPreferredDelivery> kAdsMediaPreferredDelivery{21};
inline constexpr Key<absl::Duration> kAdsPrefetchLeadMs{22};
inline constexpr Key<bool> kAdsPreloadEnabled{23};
inline constexpr Key<std::int64_t> kAdsRequestTimeoutMs{24};
inline constexpr Key<AdsSeekPlaySkippedBreaks> kAdsSeekPlaySkippedBreaks{25};
inline constexpr Key<std::string> kAdsTrackingAppBundle{26};
inline constexpr Key<bool> kAdsTrackingLimitAdTracking{27};
inline constexpr Key<AdsUiKeyboardShortcutsDuringAds>
    kAdsUiKeyboardShortcutsDuringAds{28};
inline constexpr Key<bool> kAdsUiShowCountdown{29};
inline constexpr Key<bool> kAdsUiShowPodPosition{30};
inline constexpr Key<std::uint64_t> kAdsVastMaxResponseBytes{31};
inline constexpr Key<std::int64_t> kAdsVastMaxWrapperDepth{32};
inline constexpr Key<absl::Duration> kAdsVastRequestTimeoutMs{33};
inline constexpr Key<AudioDownmixMode> kAudioDownmixMode{34};
inline constexpr Key<std::int64_t> kAudioOutputChannels{35};
inline constexpr Key<std::string> kAudioOutputDevice{36};
inline constexpr Key<AudioResamplerQuality> kAudioResamplerQuality{37};
inline constexpr Key<std::uint64_t> kBufferAudioMaxBytes{38};
inline constexpr Key<absl::Duration> kBufferBackGoalMs{39};
inline constexpr Key<absl::Duration> kBufferForwardGoalMs{40};
inline constexpr Key<absl::Duration> kBufferRebufferThresholdMs{41};
inline constexpr Key<absl::Duration> kBufferStartThresholdMs{42};
inline constexpr Key<std::uint64_t> kBufferVideoMaxBytes{43};
inline constexpr Key<std::string> kDashLiveDefaultUtcTimingUrl{44};
inline constexpr Key<std::int64_t> kDashLiveStartDelayMs{45};
inline constexpr Key<std::uint64_t> kDashMpdMaxBytes{46};
inline constexpr Key<bool> kDecodeAddonEnabled{47};
inline constexpr Key<std::string> kDecodeAddonUrl{48};
inline constexpr Key<bool> kDecodeAv1ApplyFilmGrain{49};
inline constexpr Key<std::int64_t> kDecodeAv1MaxFrameDelay{50};
inline constexpr Key<std::vector<std::string>> kDecodeBlocklistExtraDecoders{
    51};
inline constexpr Key<std::vector<std::string>> kDecodeBlocklistIgnoredEntries{
    52};
inline constexpr Key<std::int64_t> kDecodeDroppedFramesMaxPercent{53};
inline constexpr Key<absl::Duration> kDecodeDroppedFramesWindowMs{54};
inline constexpr Key<std::vector<std::string>> kDecodeExcludedCodecs{55};
inline constexpr Key<bool> kDecodeFallbackEnabled{56};
inline constexpr Key<DecodePreferHardware> kDecodePreferHardware{57};
inline constexpr Key<std::int64_t> kDecodeSoftwareMaxHeight{58};
inline constexpr Key<std::int64_t> kDecodeVideoMaxHeight{59};
inline constexpr Key<std::vector<std::string>> kDecodeVideoPreferredDecoders{
    60};
inline constexpr Key<std::int64_t> kDecodeVideoThreads{61};
inline constexpr Key<DemuxFfmpegMode> kDemuxFfmpegMode{62};
inline constexpr Key<bool> kDemuxMp4EditListsEnabled{63};
inline constexpr Key<std::int64_t> kDemuxTsProgramNumber{64};
inline constexpr Key<bool> kEngineMseAirplayAlternateSourceEnabled{65};
inline constexpr Key<EngineMseManagedMediaSource> kEngineMseManagedMediaSource{
    66};
inline constexpr Key<EngineOutputPath> kEngineOutputPath{67};
inline constexpr Key<EngineThreading> kEngineThreading{68};
inline constexpr Key<std::int64_t> kEngineThreadsDecoderMax{69};
inline constexpr Key<std::int64_t> kEngineThreadsMaxWorkers{70};
inline constexpr Key<absl::Duration> kEngineThreadsYieldBudgetMs{71};
inline constexpr Key<bool> kEngineUseWorker{72};
inline constexpr Key<bool> kHlsKeysAllowInsecureKeyUri{73};
inline constexpr Key<bool> kHlsLiveStalePlaylistFailover{74};
inline constexpr Key<std::int64_t> kHlsLiveStartOffsetMs{75};
inline constexpr Key<bool> kHlsParserStrict{76};
inline constexpr Key<std::int64_t> kLiveCatchupMaxRatePercent{77};
inline constexpr Key<std::int64_t> kLiveCatchupMinRatePercent{78};
inline constexpr Key<bool> kLiveLowLatencyEnabled{79};
inline constexpr Key<bool> kNetworkCmcdEnabled{80};
inline constexpr Key<NetworkCmcdMode> kNetworkCmcdMode{81};
inline constexpr Key<bool> kNetworkHttpAllowHttpsToHttpRedirect{82};
inline constexpr Key<bool> kNetworkHttpAllowsConstrainedNetworkAccess{83};
inline constexpr Key<bool> kNetworkHttpAllowsExpensiveNetworkAccess{84};
inline constexpr Key<bool> kNetworkHttpAssumeHttp3Capable{85};
inline constexpr Key<absl::Duration> kNetworkHttpConnectTimeoutMs{86};
inline constexpr Key<NetworkHttpCredentials> kNetworkHttpCredentials{87};
inline constexpr Key<std::int64_t> kNetworkHttpMaxRedirects{88};
inline constexpr Key<absl::Duration> kNetworkHttpReadTimeoutMs{89};
inline constexpr Key<bool> kNetworkHttpUsePriorityHints{90};
inline constexpr Key<std::string> kNetworkHttpUserAgent{91};
inline constexpr Key<absl::Duration> kNetworkPathwayExclusionMs{92};
inline constexpr Key<NetworkProtocolClockRecovery>
    kNetworkProtocolClockRecovery{93};
inline constexpr Key<absl::Duration> kNetworkProtocolReconnectBackoffMs{94};
inline constexpr Key<std::int64_t> kNetworkProtocolReconnectMaxAttempts{95};
inline constexpr Key<absl::Duration> kNetworkRetryInitialBackoffMs{96};
inline constexpr Key<std::int64_t> kNetworkRetryMaxAttempts{97};
inline constexpr Key<absl::Duration> kNetworkRetryMaxBackoffMs{98};
inline constexpr Key<absl::Duration> kNetworkRtmpConnectTimeoutMs{99};
inline constexpr Key<NetworkRtspTransport> kNetworkRtspTransport{100};
inline constexpr Key<absl::Duration> kNetworkRtspUdpFallbackTimeoutMs{101};
inline constexpr Key<absl::Duration> kNetworkSrtConnectTimeoutMs{102};
inline constexpr Key<absl::Duration> kNetworkSrtLatencyMs{103};
inline constexpr Key<NetworkSrtMode> kNetworkSrtMode{104};
inline constexpr Key<NetworkSrtPbkeylen> kNetworkSrtPbkeylen{105};
inline constexpr Key<NetworkTlsPostQuantum> kNetworkTlsPostQuantum{106};
inline constexpr Key<std::string> kNetworkUdpMulticastSourceFilter{107};
inline constexpr Key<std::string> kNetworkUdpMulticastInterface{108};
inline constexpr Key<std::vector<std::string>> kObservabilityLogCategories{109};
inline constexpr Key<ObservabilityLogLevel> kObservabilityLogLevel{110};
inline constexpr Key<std::vector<std::string>> kObservabilityTraceCategories{
    111};
inline constexpr Key<std::int64_t> kPerfLowMemoryMaxVideoHeight{112};
inline constexpr Key<PerfProfile> kPerfProfile{113};
inline constexpr Key<PlaybackDisplayRateMatch> kPlaybackDisplayRateMatch{114};
inline constexpr Key<PlaybackPath> kPlaybackPath{115};
inline constexpr Key<bool> kPlaybackPreservesPitch{116};
inline constexpr Key<double> kPlaybackRateMax{117};
inline constexpr Key<double> kPlaybackRateMin{118};
inline constexpr Key<PlaybackSeekDefaultMode> kPlaybackSeekDefaultMode{119};
inline constexpr Key<PlaybackSeekFastModeSnap> kPlaybackSeekFastModeSnap{120};
inline constexpr Key<std::int64_t> kPlaybackSyncAudioOffsetMs{121};
inline constexpr Key<std::int64_t> kPlaybackSyncFrameDropLatenessPercent{122};
inline constexpr Key<absl::Duration> kPlaybackSyncKeyframeSkipLagMs{123};
inline constexpr Key<PlaybackSyncMode> kPlaybackSyncMode{124};
inline constexpr Key<double> kPlaybackSyncResampleMaxChangePercent{125};
inline constexpr Key<PlaybackVideoSurfaceType> kPlaybackVideoSurfaceType{126};
inline constexpr Key<PlaybackVideoTunneling> kPlaybackVideoTunneling{127};
inline constexpr Key<absl::Duration> kPlayerEventsTimeupdateIntervalMs{128};
inline constexpr Key<bool> kQoeEnabled{129};
inline constexpr Key<std::int64_t> kQoeSnapshotIntervalMs{130};
inline constexpr Key<RenderVideoScalingFilter> kRenderVideoScalingFilter{131};
inline constexpr Key<std::uint64_t> kSourceProbeMaxBytes{132};
inline constexpr Key<std::uint64_t> kSourceReadAheadBytes{133};
inline constexpr Key<std::string> kSourceTypeHint{134};
inline constexpr Key<bool> kStreamingContentSteeringEnabled{135};
inline constexpr Key<bool> kStreamingFailoverEnabled{136};
inline constexpr Key<bool> kTextAssEnabled{137};
inline constexpr Key<TextAutoSelect> kTextAutoSelect{138};
inline constexpr Key<std::string> kTextBackgroundColour{139};
inline constexpr Key<std::int64_t> kTextBackgroundOpacityPercent{140};
inline constexpr Key<TextCea608DefaultChannel> kTextCea608DefaultChannel{141};
inline constexpr Key<bool> kTextCea708PreferOver608{142};
inline constexpr Key<bool> kTextCharsetAutoDetect{143};
inline constexpr Key<std::int64_t> kTextCueMemoryBudgetKb{144};
inline constexpr Key<TextEdge> kTextEdge{145};
inline constexpr Key<bool> kTextEnabled{146};
inline constexpr Key<TextFontFamily> kTextFontFamily{147};
inline constexpr Key<std::int64_t> kTextFontSizePercent{148};
inline constexpr Key<std::int64_t> kTextPositionOffsetPercent{149};
inline constexpr Key<bool> kTextSideloadAutoDiscover{150};
inline constexpr Key<std::int64_t> kTextSideloadMaxBytes{151};
inline constexpr Key<std::string> kTextSrtFallbackEncoding{152};
inline constexpr Key<TextStyleSource> kTextStyleSource{153};
inline constexpr Key<std::string> kTextTextColour{154};
inline constexpr Key<std::int64_t> kTextTextOpacityPercent{155};
inline constexpr Key<std::int64_t> kTextTtmlMaxDocumentBytes{156};
inline constexpr Key<bool> kTextWebvttEnableStyleBlocks{157};
inline constexpr Key<std::int64_t> kTextWebvttMaxCueTextBytes{158};
inline constexpr Key<std::string> kTextWindowColour{159};
inline constexpr Key<std::int64_t> kTextWindowOpacityPercent{160};
inline constexpr Key<bool> kTracksAudioPreferDescriptions{161};
inline constexpr Key<std::vector<std::string>> kTracksAudioPreferredLanguages{
    162};
inline constexpr Key<absl::Duration> kUiControlsAutoHideMs{163};
inline constexpr Key<std::vector<std::string>> kUiControlsHidden{164};
inline constexpr Key<std::vector<std::string>> kUiControlsOrder{165};
inline constexpr Key<absl::Duration> kUiControlsSeekStepMs{166};
inline constexpr Key<double> kUiControlsVolumeStep{167};
inline constexpr Key<bool> kUiDoubleTapSeekEnabled{168};
inline constexpr Key<UiFullscreenLockOrientation> kUiFullscreenLockOrientation{
    169};
inline constexpr Key<UiFullscreenMode> kUiFullscreenMode{170};
inline constexpr Key<bool> kUiPipAutoEnter{171};
inline constexpr Key<bool> kUiPipEnabled{172};
inline constexpr Key<bool> kUiPipMirrorCaptions{173};
inline constexpr Key<absl::Duration> kUiSpinnerDelayMs{174};

[[nodiscard]] Registry GetRegistry();

}

namespace umbra::settings {

template <>
struct EnumNames<AdsMediaPreferredDelivery> {
  static constexpr std::string_view kNames =
      "progressive\n"
      "streaming\n"
      "any\n";
};

template <>
struct EnumNames<AdsSeekPlaySkippedBreaks> {
  static constexpr std::string_view kNames =
      "last\n"
      "all\n"
      "none\n";
};

template <>
struct EnumNames<AdsUiKeyboardShortcutsDuringAds> {
  static constexpr std::string_view kNames =
      "none\n"
      "media_keys_only\n"
      "all\n";
};

template <>
struct EnumNames<AudioDownmixMode> {
  static constexpr std::string_view kNames =
      "auto\n"
      "stereo\n"
      "none\n";
};

template <>
struct EnumNames<AudioResamplerQuality> {
  static constexpr std::string_view kNames =
      "low\n"
      "medium\n"
      "high\n";
};

template <>
struct EnumNames<DecodePreferHardware> {
  static constexpr std::string_view kNames =
      "auto\n"
      "always\n"
      "never\n";
};

template <>
struct EnumNames<DemuxFfmpegMode> {
  static constexpr std::string_view kNames =
      "fallback\n"
      "prefer\n"
      "off\n";
};

template <>
struct EnumNames<EngineMseManagedMediaSource> {
  static constexpr std::string_view kNames =
      "auto\n"
      "always\n"
      "never\n";
};

template <>
struct EnumNames<EngineOutputPath> {
  static constexpr std::string_view kNames =
      "auto\n"
      "mse\n"
      "webcodecs\n";
};

template <>
struct EnumNames<EngineThreading> {
  static constexpr std::string_view kNames =
      "auto\n"
      "single\n"
      "threaded\n";
};

template <>
struct EnumNames<NetworkCmcdMode> {
  static constexpr std::string_view kNames =
      "header\n"
      "query\n";
};

template <>
struct EnumNames<NetworkHttpCredentials> {
  static constexpr std::string_view kNames =
      "omit\n"
      "same-origin\n"
      "include\n";
};

template <>
struct EnumNames<NetworkProtocolClockRecovery> {
  static constexpr std::string_view kNames =
      "auto\n"
      "pcr\n"
      "rtcp\n"
      "none\n";
};

template <>
struct EnumNames<NetworkRtspTransport> {
  static constexpr std::string_view kNames =
      "auto\n"
      "udp\n"
      "tcp\n";
};

template <>
struct EnumNames<NetworkSrtMode> {
  static constexpr std::string_view kNames =
      "caller\n"
      "listener\n"
      "rendezvous\n";
};

template <>
struct EnumNames<NetworkSrtPbkeylen> {
  static constexpr std::string_view kNames =
      "0\n"
      "16\n"
      "24\n"
      "32\n";
};

template <>
struct EnumNames<NetworkTlsPostQuantum> {
  static constexpr std::string_view kNames =
      "prefer\n"
      "off\n"
      "require\n";
};

template <>
struct EnumNames<ObservabilityLogLevel> {
  static constexpr std::string_view kNames =
      "verbose\n"
      "debug\n"
      "info\n"
      "warning\n"
      "error\n";
};

template <>
struct EnumNames<PerfProfile> {
  static constexpr std::string_view kNames =
      "auto\n"
      "standard\n"
      "low_memory\n";
};

template <>
struct EnumNames<PlaybackDisplayRateMatch> {
  static constexpr std::string_view kNames =
      "off\n"
      "seamless\n"
      "always\n";
};

template <>
struct EnumNames<PlaybackPath> {
  static constexpr std::string_view kNames =
      "auto\n"
      "pipeline\n"
      "avplayer\n";
};

template <>
struct EnumNames<PlaybackSeekDefaultMode> {
  static constexpr std::string_view kNames =
      "accurate\n"
      "fast\n";
};

template <>
struct EnumNames<PlaybackSeekFastModeSnap> {
  static constexpr std::string_view kNames =
      "previous\n"
      "nearest\n";
};

template <>
struct EnumNames<PlaybackSyncMode> {
  static constexpr std::string_view kNames =
      "audio\n"
      "display_resample\n";
};

template <>
struct EnumNames<PlaybackVideoSurfaceType> {
  static constexpr std::string_view kNames =
      "surface_view\n"
      "texture_view\n";
};

template <>
struct EnumNames<PlaybackVideoTunneling> {
  static constexpr std::string_view kNames =
      "off\n"
      "auto\n"
      "on\n";
};

template <>
struct EnumNames<RenderVideoScalingFilter> {
  static constexpr std::string_view kNames =
      "linear\n"
      "nearest\n";
};

template <>
struct EnumNames<TextAutoSelect> {
  static constexpr std::string_view kNames =
      "none\n"
      "forced\n"
      "preferred_language\n";
};

template <>
struct EnumNames<TextCea608DefaultChannel> {
  static constexpr std::string_view kNames =
      "cc1\n"
      "cc2\n"
      "cc3\n"
      "cc4\n";
};

template <>
struct EnumNames<TextEdge> {
  static constexpr std::string_view kNames =
      "none\n"
      "raised\n"
      "depressed\n"
      "uniform\n"
      "drop_shadow\n";
};

template <>
struct EnumNames<TextFontFamily> {
  static constexpr std::string_view kNames =
      "default\n"
      "monospace_serif\n"
      "proportional_serif\n"
      "monospace_sans\n"
      "proportional_sans\n"
      "casual\n"
      "cursive\n"
      "small_caps\n";
};

template <>
struct EnumNames<TextStyleSource> {
  static constexpr std::string_view kNames =
      "settings\n"
      "platform\n";
};

template <>
struct EnumNames<UiFullscreenLockOrientation> {
  static constexpr std::string_view kNames =
      "none\n"
      "landscape\n";
};

template <>
struct EnumNames<UiFullscreenMode> {
  static constexpr std::string_view kNames =
      "auto\n"
      "element\n"
      "pseudo\n"
      "native_video\n";
};

}

#endif
