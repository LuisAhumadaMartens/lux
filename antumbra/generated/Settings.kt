package cat.lux.settings

import cat.lux.core.LuxSettingKey
import cat.lux.core.LuxSettingValue
import cat.lux.core.booleanSetting
import cat.lux.core.doubleSetting
import cat.lux.core.enumSetting
import cat.lux.core.longSetting
import cat.lux.core.stringListSetting
import cat.lux.core.stringSetting

public enum class AbrLlEstimator(override val value: String) : LuxSettingValue {
  Auto("auto"),
  ChunkBurst("chunk_burst"),
  Request("request"),
}

public enum class AdsInterstitialsStrategy(override val value: String) : LuxSettingValue {
  InPlace("in_place"),
  SecondPipeline("second_pipeline"),
}

public enum class AdsMediaPreferredDelivery(override val value: String) : LuxSettingValue {
  Progressive("progressive"),
  Streaming("streaming"),
  Any("any"),
}

public enum class AdsSeekPlaySkippedBreaks(override val value: String) : LuxSettingValue {
  Last("last"),
  All("all"),
  None("none"),
}

public enum class AdsUiKeyboardShortcutsDuringAds(override val value: String) : LuxSettingValue {
  None("none"),
  MediaKeysOnly("media_keys_only"),
  All("all"),
}

public enum class DecodePreferHardware(override val value: String) : LuxSettingValue {
  Auto("auto"),
  Always("always"),
  Never("never"),
}

public enum class DrmDistinctiveIdentifier(override val value: String) : LuxSettingValue {
  Optional("optional"),
  Required("required"),
  NotAllowed("not_allowed"),
}

public enum class DrmHdcpMinimumVersion(override val value: String) : LuxSettingValue {
  None("none"),
  Hdcp10("hdcp_1_0"),
  Hdcp11("hdcp_1_1"),
  Hdcp12("hdcp_1_2"),
  Hdcp13("hdcp_1_3"),
  Hdcp14("hdcp_1_4"),
  Hdcp20("hdcp_2_0"),
  Hdcp21("hdcp_2_1"),
  Hdcp22("hdcp_2_2"),
  Hdcp23("hdcp_2_3"),
}

public enum class DrmPersistentState(override val value: String) : LuxSettingValue {
  Optional("optional"),
  Required("required"),
  NotAllowed("not_allowed"),
}

public enum class LiveBehindWindowRecovery(override val value: String) : LuxSettingValue {
  SeekToWindowStart("seek_to_window_start"),
  SeekToLive("seek_to_live"),
  Error("error"),
}

public enum class LiveClockSyncSource(override val value: String) : LuxSettingValue {
  Auto("auto"),
  Manifest("manifest"),
  HttpDate("http_date"),
  Device("device"),
}

public enum class NetworkCmcdMode(override val value: String) : LuxSettingValue {
  Header("header"),
  Query("query"),
}

public enum class NetworkProtocolClockRecovery(override val value: String) : LuxSettingValue {
  Auto("auto"),
  Pcr("pcr"),
  Rtcp("rtcp"),
  None("none"),
}

public enum class NetworkRtspTransport(override val value: String) : LuxSettingValue {
  Auto("auto"),
  Udp("udp"),
  Tcp("tcp"),
}

public enum class NetworkSrtMode(override val value: String) : LuxSettingValue {
  Caller("caller"),
  Listener("listener"),
  Rendezvous("rendezvous"),
}

public enum class NetworkSrtPbkeylen(override val value: String) : LuxSettingValue {
  Value0("0"),
  Value16("16"),
  Value24("24"),
  Value32("32"),
}

public enum class ObservabilityLogLevel(override val value: String) : LuxSettingValue {
  Verbose("verbose"),
  Debug("debug"),
  Info("info"),
  Warning("warning"),
  Error("error"),
}

public enum class PerfProfile(override val value: String) : LuxSettingValue {
  Auto("auto"),
  Standard("standard"),
  LowMemory("low_memory"),
}

public enum class PlaybackDisplayRateMatch(override val value: String) : LuxSettingValue {
  Off("off"),
  Seamless("seamless"),
  Always("always"),
}

public enum class PlaybackSeekDefaultMode(override val value: String) : LuxSettingValue {
  Accurate("accurate"),
  Fast("fast"),
}

public enum class PlaybackSeekFastModeSnap(override val value: String) : LuxSettingValue {
  Previous("previous"),
  Nearest("nearest"),
}

public enum class PlaybackVideoSurfaceType(override val value: String) : LuxSettingValue {
  SurfaceView("surface_view"),
  TextureView("texture_view"),
}

public enum class PlaybackVideoTunneling(override val value: String) : LuxSettingValue {
  Off("off"),
  Auto("auto"),
  On("on"),
}

public enum class TextAutoSelect(override val value: String) : LuxSettingValue {
  None("none"),
  Forced("forced"),
  PreferredLanguage("preferred_language"),
}

public enum class TextCea608DefaultChannel(override val value: String) : LuxSettingValue {
  Cc1("cc1"),
  Cc2("cc2"),
  Cc3("cc3"),
  Cc4("cc4"),
}

public enum class TextEdge(override val value: String) : LuxSettingValue {
  None("none"),
  Raised("raised"),
  Depressed("depressed"),
  Uniform("uniform"),
  DropShadow("drop_shadow"),
}

public enum class TextFontFamily(override val value: String) : LuxSettingValue {
  Default("default"),
  MonospaceSerif("monospace_serif"),
  ProportionalSerif("proportional_serif"),
  MonospaceSans("monospace_sans"),
  ProportionalSans("proportional_sans"),
  Casual("casual"),
  Cursive("cursive"),
  SmallCaps("small_caps"),
}

public enum class TextStyleSource(override val value: String) : LuxSettingValue {
  Settings("settings"),
  Platform("platform"),
}

public enum class UiControlsIdle(override val value: String) : LuxSettingValue {
  Hidden("hidden"),
  Progress("progress"),
}

public enum class UiControlsRtlLayout(override val value: String) : LuxSettingValue {
  Mirror("mirror"),
  MenusOnly("menus-only"),
}

public enum class UiProgressKnob(override val value: String) : LuxSettingValue {
  Always("always"),
  Awake("awake"),
  Never("never"),
}

public enum class UiProgressPreview(override val value: String) : LuxSettingValue {
  None("none"),
  Time("time"),
  Thumbnail("thumbnail"),
}

public enum class UiProgressRest(override val value: String) : LuxSettingValue {
  Hidden("hidden"),
  Line("line"),
  Buffered("buffered"),
}

public enum class UiProgressSegments(override val value: String) : LuxSettingValue {
  None("none"),
  Chapters("chapters"),
}

public enum class UiProgressWake(override val value: String) : LuxSettingValue {
  Always("always"),
  Hover("hover"),
  Proximity("proximity"),
}

public enum class UiSizeMode(override val value: String) : LuxSettingValue {
  Fixed("fixed"),
  Dynamic("dynamic"),
}

public enum class UiThemeSignature(override val value: String) : LuxSettingValue {
  Optional("optional"),
  Required("required"),
}

public enum class UiTimeMode(override val value: String) : LuxSettingValue {
  ElapsedTotal("elapsed_total"),
  ElapsedRemaining("elapsed_remaining"),
  SplitTotal("split_total"),
  SplitRemaining("split_remaining"),
  Remaining("remaining"),
}

public object LuxSettings {
  @JvmField
  public val ABR_BANDWIDTH_MIN_SAMPLE_BYTES: LuxSettingKey<Long> = longSetting("abr.bandwidth.min_sample_bytes")
  @JvmField
  public val ABR_CAP_TO_VIEWPORT: LuxSettingKey<Boolean> = booleanSetting("abr.cap_to_viewport")
  @JvmField
  public val ABR_DEFAULT_BANDWIDTH_BPS: LuxSettingKey<Long> = longSetting("abr.default_bandwidth_bps")
  @JvmField
  public val ABR_ENABLED: LuxSettingKey<Boolean> = booleanSetting("abr.enabled")
  @JvmField
  public val ABR_ESTIMATOR_FAST_HALF_LIFE_MS: LuxSettingKey<Long> = longSetting("abr.estimator.fast_half_life_ms")
  @JvmField
  public val ABR_ESTIMATOR_SLOW_HALF_LIFE_MS: LuxSettingKey<Long> = longSetting("abr.estimator.slow_half_life_ms")
  @JvmField
  public val ABR_LL_BURST_GAP_MS: LuxSettingKey<Long> = longSetting("abr.ll.burst_gap_ms")
  @JvmField
  public val ABR_LL_ESTIMATOR: LuxSettingKey<AbrLlEstimator> = enumSetting("abr.ll.estimator", AbrLlEstimator.entries)
  @JvmField
  public val ABR_LL_MIN_BURST_BYTES: LuxSettingKey<Long> = longSetting("abr.ll.min_burst_bytes")
  @JvmField
  public val ABR_MAX_BITRATE_BPS: LuxSettingKey<Long> = longSetting("abr.max_bitrate_bps")
  @JvmField
  public val ABR_MAX_HEIGHT: LuxSettingKey<Long> = longSetting("abr.max_height")
  @JvmField
  public val ABR_RENDITION_EXCLUSION_MS: LuxSettingKey<Long> = longSetting("abr.rendition_exclusion_ms")
  @JvmField
  public val ABR_SWITCH_BUFFER_MS: LuxSettingKey<Long> = longSetting("abr.switch_buffer_ms")
  @JvmField
  public val ADS_BEACON_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("ads.beacon.timeout_ms")
  @JvmField
  public val ADS_CLICK_THROUGH_PAUSE_ON_CLICK: LuxSettingKey<Boolean> = booleanSetting("ads.click_through.pause_on_click")
  @JvmField
  public val ADS_CONSENT_CHILD_DIRECTED_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ads.consent.child_directed.enabled")
  @JvmField
  public val ADS_CONSENT_GPP_STRING: LuxSettingKey<String> = stringSetting("ads.consent.gpp_string")
  @JvmField
  public val ADS_CONSENT_LIMITED_ADS_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ads.consent.limited_ads.enabled")
  @JvmField
  public val ADS_CONSENT_TCF_STRING: LuxSettingKey<String> = stringSetting("ads.consent.tcf_string")
  @JvmField
  public val ADS_DASH_ALTERNATIVE_MPD_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ads.dash.alternative_mpd.enabled")
  @JvmField
  public val ADS_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ads.enabled")
  @JvmField
  public val ADS_IMA_DEBUG_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ads.ima.debug.enabled")
  @JvmField
  public val ADS_IMA_LOCALE: LuxSettingKey<String> = stringSetting("ads.ima.locale")
  @JvmField
  public val ADS_IMA_PPID: LuxSettingKey<String> = stringSetting("ads.ima.ppid")
  @JvmField
  public val ADS_INTERSTITIALS_ASSET_LIST_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("ads.interstitials.asset_list_timeout_ms")
  @JvmField
  public val ADS_INTERSTITIALS_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ads.interstitials.enabled")
  @JvmField
  public val ADS_INTERSTITIALS_LOOKAHEAD_MS: LuxSettingKey<Long> = longSetting("ads.interstitials.lookahead_ms")
  @JvmField
  public val ADS_INTERSTITIALS_STRATEGY: LuxSettingKey<AdsInterstitialsStrategy> = enumSetting("ads.interstitials.strategy", AdsInterstitialsStrategy.entries)
  @JvmField
  public val ADS_MEDIA_MAX_BITRATE_KBPS: LuxSettingKey<Long> = longSetting("ads.media.max_bitrate_kbps")
  @JvmField
  public val ADS_MEDIA_PREFERRED_DELIVERY: LuxSettingKey<AdsMediaPreferredDelivery> = enumSetting("ads.media.preferred_delivery", AdsMediaPreferredDelivery.entries)
  @JvmField
  public val ADS_PREFETCH_LEAD_MS: LuxSettingKey<Long> = longSetting("ads.prefetch_lead_ms")
  @JvmField
  public val ADS_PRELOAD_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ads.preload.enabled")
  @JvmField
  public val ADS_REQUEST_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("ads.request_timeout_ms")
  @JvmField
  public val ADS_SEEK_PLAY_SKIPPED_BREAKS: LuxSettingKey<AdsSeekPlaySkippedBreaks> = enumSetting("ads.seek.play_skipped_breaks", AdsSeekPlaySkippedBreaks.entries)
  @JvmField
  public val ADS_TRACKING_APP_BUNDLE: LuxSettingKey<String> = stringSetting("ads.tracking.app_bundle")
  @JvmField
  public val ADS_TRACKING_LIMIT_AD_TRACKING: LuxSettingKey<Boolean> = booleanSetting("ads.tracking.limit_ad_tracking")
  @JvmField
  public val ADS_UI_KEYBOARD_SHORTCUTS_DURING_ADS: LuxSettingKey<AdsUiKeyboardShortcutsDuringAds> = enumSetting("ads.ui.keyboard_shortcuts_during_ads", AdsUiKeyboardShortcutsDuringAds.entries)
  @JvmField
  public val ADS_UI_SHOW_COUNTDOWN: LuxSettingKey<Boolean> = booleanSetting("ads.ui.show_countdown")
  @JvmField
  public val ADS_UI_SHOW_POD_POSITION: LuxSettingKey<Boolean> = booleanSetting("ads.ui.show_pod_position")
  @JvmField
  public val ADS_VAST_MAX_RESPONSE_BYTES: LuxSettingKey<Long> = longSetting("ads.vast.max_response_bytes")
  @JvmField
  public val ADS_VAST_MAX_WRAPPER_DEPTH: LuxSettingKey<Long> = longSetting("ads.vast.max_wrapper_depth")
  @JvmField
  public val ADS_VAST_REQUEST_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("ads.vast.request_timeout_ms")
  @JvmField
  public val AUDIO_FOCUS_ENABLED: LuxSettingKey<Boolean> = booleanSetting("audio.focus.enabled")
  @JvmField
  public val AUDIO_PAUSE_ON_ROUTE_LOSS: LuxSettingKey<Boolean> = booleanSetting("audio.pause_on_route_loss")
  @JvmField
  public val AUDIO_RESUME_AFTER_INTERRUPTION: LuxSettingKey<Boolean> = booleanSetting("audio.resume_after_interruption")
  @JvmField
  public val BUFFER_AUDIO_MAX_BYTES: LuxSettingKey<Long> = longSetting("buffer.audio_max_bytes")
  @JvmField
  public val BUFFER_BACK_GOAL_MS: LuxSettingKey<Long> = longSetting("buffer.back_goal_ms")
  @JvmField
  public val BUFFER_FORWARD_GOAL_MS: LuxSettingKey<Long> = longSetting("buffer.forward_goal_ms")
  @JvmField
  public val BUFFER_REBUFFER_THRESHOLD_MS: LuxSettingKey<Long> = longSetting("buffer.rebuffer_threshold_ms")
  @JvmField
  public val BUFFER_START_THRESHOLD_MS: LuxSettingKey<Long> = longSetting("buffer.start_threshold_ms")
  @JvmField
  public val BUFFER_VIDEO_MAX_BYTES: LuxSettingKey<Long> = longSetting("buffer.video_max_bytes")
  @JvmField
  public val DASH_LIVE_DEFAULT_UTC_TIMING_URL: LuxSettingKey<String> = stringSetting("dash.live.default_utc_timing_url")
  @JvmField
  public val DASH_LIVE_START_DELAY_MS: LuxSettingKey<Long> = longSetting("dash.live.start_delay_ms")
  @JvmField
  public val DASH_LL_CHUNKED_APPEND: LuxSettingKey<Boolean> = booleanSetting("dash.ll.chunked_append")
  @JvmField
  public val DASH_LL_ENABLED: LuxSettingKey<Boolean> = booleanSetting("dash.ll.enabled")
  @JvmField
  public val DASH_LL_RESYNC_ENABLED: LuxSettingKey<Boolean> = booleanSetting("dash.ll.resync.enabled")
  @JvmField
  public val DASH_LL_USE_SERVICE_DESCRIPTION: LuxSettingKey<Boolean> = booleanSetting("dash.ll.use_service_description")
  @JvmField
  public val DASH_MPD_MAX_BYTES: LuxSettingKey<Long> = longSetting("dash.mpd.max_bytes")
  @JvmField
  public val DECODE_ALLOW_SOFTWARE_DECODERS: LuxSettingKey<Boolean> = booleanSetting("decode.allow_software_decoders")
  @JvmField
  public val DECODE_BLOCKLIST_EXTRA_DECODERS: LuxSettingKey<List<String>> = stringListSetting("decode.blocklist.extra_decoders")
  @JvmField
  public val DECODE_BLOCKLIST_IGNORED_ENTRIES: LuxSettingKey<List<String>> = stringListSetting("decode.blocklist.ignored_entries")
  @JvmField
  public val DECODE_DROPPED_FRAMES_MAX_PERCENT: LuxSettingKey<Long> = longSetting("decode.dropped_frames.max_percent")
  @JvmField
  public val DECODE_DROPPED_FRAMES_WINDOW_MS: LuxSettingKey<Long> = longSetting("decode.dropped_frames.window_ms")
  @JvmField
  public val DECODE_FALLBACK_ENABLED: LuxSettingKey<Boolean> = booleanSetting("decode.fallback.enabled")
  @JvmField
  public val DECODE_PREFER_HARDWARE: LuxSettingKey<DecodePreferHardware> = enumSetting("decode.prefer_hardware", DecodePreferHardware.entries)
  @JvmField
  public val DECODE_VIDEO_PREFERRED_DECODERS: LuxSettingKey<List<String>> = stringListSetting("decode.video.preferred_decoders")
  @JvmField
  public val DEMUX_MP4_EDIT_LISTS_ENABLED: LuxSettingKey<Boolean> = booleanSetting("demux.mp4.edit_lists.enabled")
  @JvmField
  public val DEMUX_TS_PROGRAM_NUMBER: LuxSettingKey<Long> = longSetting("demux.ts.program_number")
  @JvmField
  public val DRM_DISTINCTIVE_IDENTIFIER: LuxSettingKey<DrmDistinctiveIdentifier> = enumSetting("drm.distinctive_identifier", DrmDistinctiveIdentifier.entries)
  @JvmField
  public val DRM_HDCP_MINIMUM_VERSION: LuxSettingKey<DrmHdcpMinimumVersion> = enumSetting("drm.hdcp.minimum_version", DrmHdcpMinimumVersion.entries)
  @JvmField
  public val DRM_KEY_SYSTEM_PREFERENCE: LuxSettingKey<List<String>> = stringListSetting("drm.key_system.preference")
  @JvmField
  public val DRM_LICENSE_BODY_TEMPLATE: LuxSettingKey<String> = stringSetting("drm.license.body_template")
  @JvmField
  public val DRM_LICENSE_HEADERS: LuxSettingKey<List<String>> = stringListSetting("drm.license.headers")
  @JvmField
  public val DRM_LICENSE_RESPONSE_JSON_PATH: LuxSettingKey<String> = stringSetting("drm.license.response_json_path")
  @JvmField
  public val DRM_LICENSE_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("drm.license.timeout_ms")
  @JvmField
  public val DRM_PERSISTENT_STATE: LuxSettingKey<DrmPersistentState> = enumSetting("drm.persistent_state", DrmPersistentState.entries)
  @JvmField
  public val DRM_ROBUSTNESS_ALLOW_LOWER: LuxSettingKey<Boolean> = booleanSetting("drm.robustness.allow_lower")
  @JvmField
  public val DRM_ROBUSTNESS_AUDIO: LuxSettingKey<String> = stringSetting("drm.robustness.audio")
  @JvmField
  public val DRM_ROBUSTNESS_VIDEO: LuxSettingKey<String> = stringSetting("drm.robustness.video")
  @JvmField
  public val DRM_SERVERS_COM_MICROSOFT_PLAYREADY: LuxSettingKey<String> = stringSetting("drm.servers.com_microsoft_playready")
  @JvmField
  public val DRM_SERVERS_COM_WIDEVINE_ALPHA: LuxSettingKey<String> = stringSetting("drm.servers.com_widevine_alpha")
  @JvmField
  public val DRM_SERVERS_ORG_W3_CLEARKEY: LuxSettingKey<String> = stringSetting("drm.servers.org_w3_clearkey")
  @JvmField
  public val ENGINE_THREADS_DECODER_MAX: LuxSettingKey<Long> = longSetting("engine.threads.decoder_max")
  @JvmField
  public val ENGINE_THREADS_MAX_WORKERS: LuxSettingKey<Long> = longSetting("engine.threads.max_workers")
  @JvmField
  public val HLS_KEYS_ALLOW_INSECURE_KEY_URI: LuxSettingKey<Boolean> = booleanSetting("hls.keys.allow_insecure_key_uri")
  @JvmField
  public val HLS_LIVE_STALE_PLAYLIST_FAILOVER: LuxSettingKey<Boolean> = booleanSetting("hls.live.stale_playlist_failover")
  @JvmField
  public val HLS_LIVE_START_OFFSET_MS: LuxSettingKey<Long> = longSetting("hls.live.start_offset_ms")
  @JvmField
  public val HLS_LL_BLOCKING_RELOAD: LuxSettingKey<Boolean> = booleanSetting("hls.ll.blocking_reload")
  @JvmField
  public val HLS_LL_BLOCKING_RELOAD_TIMEOUT_FACTOR: LuxSettingKey<Double> = doubleSetting("hls.ll.blocking_reload_timeout_factor")
  @JvmField
  public val HLS_LL_DELTA_UPDATES: LuxSettingKey<Boolean> = booleanSetting("hls.ll.delta_updates")
  @JvmField
  public val HLS_LL_ENABLED: LuxSettingKey<Boolean> = booleanSetting("hls.ll.enabled")
  @JvmField
  public val HLS_LL_PRELOAD_HINTS: LuxSettingKey<Boolean> = booleanSetting("hls.ll.preload_hints")
  @JvmField
  public val HLS_LL_USE_RENDITION_REPORTS: LuxSettingKey<Boolean> = booleanSetting("hls.ll.use_rendition_reports")
  @JvmField
  public val HLS_PARSER_STRICT: LuxSettingKey<Boolean> = booleanSetting("hls.parser.strict")
  @JvmField
  public val LIVE_BEHIND_WINDOW_RECOVERY: LuxSettingKey<LiveBehindWindowRecovery> = enumSetting("live.behind_window.recovery", LiveBehindWindowRecovery.entries)
  @JvmField
  public val LIVE_CATCHUP_MAX_RATE_PERCENT: LuxSettingKey<Long> = longSetting("live.catchup.max_rate_percent")
  @JvmField
  public val LIVE_CATCHUP_MIN_RATE_PERCENT: LuxSettingKey<Long> = longSetting("live.catchup.min_rate_percent")
  @JvmField
  public val LIVE_CLOCK_SYNC_SOURCE: LuxSettingKey<LiveClockSyncSource> = enumSetting("live.clock_sync.source", LiveClockSyncSource.entries)
  @JvmField
  public val LIVE_DVR_ENABLED: LuxSettingKey<Boolean> = booleanSetting("live.dvr.enabled")
  @JvmField
  public val LIVE_LOW_LATENCY_ENABLED: LuxSettingKey<Boolean> = booleanSetting("live.low_latency.enabled")
  @JvmField
  public val LIVE_MAX_LATENCY_MS: LuxSettingKey<Long> = longSetting("live.max_latency_ms")
  @JvmField
  public val LIVE_MIN_LATENCY_MS: LuxSettingKey<Long> = longSetting("live.min_latency_ms")
  @JvmField
  public val LIVE_SEEK_TO_LIVE_THRESHOLD_MS: LuxSettingKey<Long> = longSetting("live.seek_to_live_threshold_ms")
  @JvmField
  public val LIVE_TARGET_LATENCY_MS: LuxSettingKey<Long> = longSetting("live.target_latency_ms")
  @JvmField
  public val NETWORK_CMCD_CONTENT_ID: LuxSettingKey<String> = stringSetting("network.cmcd.content_id")
  @JvmField
  public val NETWORK_CMCD_ENABLED: LuxSettingKey<Boolean> = booleanSetting("network.cmcd.enabled")
  @JvmField
  public val NETWORK_CMCD_MODE: LuxSettingKey<NetworkCmcdMode> = enumSetting("network.cmcd.mode", NetworkCmcdMode.entries)
  @JvmField
  public val NETWORK_CMSD_ENABLED: LuxSettingKey<Boolean> = booleanSetting("network.cmsd.enabled")
  @JvmField
  public val NETWORK_HTTP_ALLOW_HTTPS_TO_HTTP_REDIRECT: LuxSettingKey<Boolean> = booleanSetting("network.http.allow_https_to_http_redirect")
  @JvmField
  public val NETWORK_HTTP_CONNECT_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("network.http.connect_timeout_ms")
  @JvmField
  public val NETWORK_HTTP_MAX_REDIRECTS: LuxSettingKey<Long> = longSetting("network.http.max_redirects")
  @JvmField
  public val NETWORK_HTTP_READ_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("network.http.read_timeout_ms")
  @JvmField
  public val NETWORK_HTTP_USER_AGENT: LuxSettingKey<String> = stringSetting("network.http.user_agent")
  @JvmField
  public val NETWORK_PATHWAY_EXCLUSION_MS: LuxSettingKey<Long> = longSetting("network.pathway_exclusion_ms")
  @JvmField
  public val NETWORK_PROTOCOL_CLOCK_RECOVERY: LuxSettingKey<NetworkProtocolClockRecovery> = enumSetting("network.protocol.clock_recovery", NetworkProtocolClockRecovery.entries)
  @JvmField
  public val NETWORK_PROTOCOL_JITTER_BUFFER_MS: LuxSettingKey<Long> = longSetting("network.protocol.jitter_buffer_ms")
  @JvmField
  public val NETWORK_PROTOCOL_RECONNECT_BACKOFF_MS: LuxSettingKey<Long> = longSetting("network.protocol.reconnect.backoff_ms")
  @JvmField
  public val NETWORK_PROTOCOL_RECONNECT_MAX_ATTEMPTS: LuxSettingKey<Long> = longSetting("network.protocol.reconnect.max_attempts")
  @JvmField
  public val NETWORK_RETRY_INITIAL_BACKOFF_MS: LuxSettingKey<Long> = longSetting("network.retry.initial_backoff_ms")
  @JvmField
  public val NETWORK_RETRY_MAX_ATTEMPTS: LuxSettingKey<Long> = longSetting("network.retry.max_attempts")
  @JvmField
  public val NETWORK_RETRY_MAX_BACKOFF_MS: LuxSettingKey<Long> = longSetting("network.retry.max_backoff_ms")
  @JvmField
  public val NETWORK_RTMP_CONNECT_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("network.rtmp.connect_timeout_ms")
  @JvmField
  public val NETWORK_RTSP_TRANSPORT: LuxSettingKey<NetworkRtspTransport> = enumSetting("network.rtsp.transport", NetworkRtspTransport.entries)
  @JvmField
  public val NETWORK_RTSP_UDP_FALLBACK_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("network.rtsp.udp_fallback_timeout_ms")
  @JvmField
  public val NETWORK_SRT_CONNECT_TIMEOUT_MS: LuxSettingKey<Long> = longSetting("network.srt.connect_timeout_ms")
  @JvmField
  public val NETWORK_SRT_LATENCY_MS: LuxSettingKey<Long> = longSetting("network.srt.latency_ms")
  @JvmField
  public val NETWORK_SRT_MODE: LuxSettingKey<NetworkSrtMode> = enumSetting("network.srt.mode", NetworkSrtMode.entries)
  @JvmField
  public val NETWORK_SRT_PBKEYLEN: LuxSettingKey<NetworkSrtPbkeylen> = enumSetting("network.srt.pbkeylen", NetworkSrtPbkeylen.entries)
  @JvmField
  public val NETWORK_SRT_STREAMID: LuxSettingKey<String> = stringSetting("network.srt.streamid")
  @JvmField
  public val NETWORK_UDP_MULTICAST_SOURCE_FILTER: LuxSettingKey<String> = stringSetting("network.udp.multicast.source_filter")
  @JvmField
  public val NETWORK_UDP_MULTICAST_INTERFACE: LuxSettingKey<String> = stringSetting("network.udp.multicast_interface")
  @JvmField
  public val NETWORK_UDP_RECEIVE_BUFFER_BYTES: LuxSettingKey<Long> = longSetting("network.udp.receive_buffer_bytes")
  @JvmField
  public val OBSERVABILITY_LOG_CATEGORIES: LuxSettingKey<List<String>> = stringListSetting("observability.log.categories")
  @JvmField
  public val OBSERVABILITY_LOG_LEVEL: LuxSettingKey<ObservabilityLogLevel> = enumSetting("observability.log.level", ObservabilityLogLevel.entries)
  @JvmField
  public val OBSERVABILITY_TRACE_CATEGORIES: LuxSettingKey<List<String>> = stringListSetting("observability.trace.categories")
  @JvmField
  public val PERF_LOW_MEMORY_MAX_VIDEO_HEIGHT: LuxSettingKey<Long> = longSetting("perf.low_memory.max_video_height")
  @JvmField
  public val PERF_PROFILE: LuxSettingKey<PerfProfile> = enumSetting("perf.profile", PerfProfile.entries)
  @JvmField
  public val PLAYBACK_BACKGROUND_ENABLED: LuxSettingKey<Boolean> = booleanSetting("playback.background.enabled")
  @JvmField
  public val PLAYBACK_DISPLAY_RATE_MATCH: LuxSettingKey<PlaybackDisplayRateMatch> = enumSetting("playback.display.rate_match", PlaybackDisplayRateMatch.entries)
  @JvmField
  public val PLAYBACK_LIFECYCLE_PAUSE_ON_STOP: LuxSettingKey<Boolean> = booleanSetting("playback.lifecycle.pause_on_stop")
  @JvmField
  public val PLAYBACK_PRESERVES_PITCH: LuxSettingKey<Boolean> = booleanSetting("playback.preserves_pitch")
  @JvmField
  public val PLAYBACK_RATE_MAX: LuxSettingKey<Double> = doubleSetting("playback.rate.max")
  @JvmField
  public val PLAYBACK_RATE_MIN: LuxSettingKey<Double> = doubleSetting("playback.rate.min")
  @JvmField
  public val PLAYBACK_SEEK_DEFAULT_MODE: LuxSettingKey<PlaybackSeekDefaultMode> = enumSetting("playback.seek.default_mode", PlaybackSeekDefaultMode.entries)
  @JvmField
  public val PLAYBACK_SEEK_FAST_MODE_SNAP: LuxSettingKey<PlaybackSeekFastModeSnap> = enumSetting("playback.seek.fast_mode_snap", PlaybackSeekFastModeSnap.entries)
  @JvmField
  public val PLAYBACK_SYNC_AUDIO_OFFSET_MS: LuxSettingKey<Long> = longSetting("playback.sync.audio_offset_ms")
  @JvmField
  public val PLAYBACK_SYNC_FRAME_DROP_LATENESS_PERCENT: LuxSettingKey<Long> = longSetting("playback.sync.frame_drop_lateness_percent")
  @JvmField
  public val PLAYBACK_SYNC_KEYFRAME_SKIP_LAG_MS: LuxSettingKey<Long> = longSetting("playback.sync.keyframe_skip_lag_ms")
  @JvmField
  public val PLAYBACK_VIDEO_SURFACE_TYPE: LuxSettingKey<PlaybackVideoSurfaceType> = enumSetting("playback.video.surface_type", PlaybackVideoSurfaceType.entries)
  @JvmField
  public val PLAYBACK_VIDEO_TUNNELING: LuxSettingKey<PlaybackVideoTunneling> = enumSetting("playback.video.tunneling", PlaybackVideoTunneling.entries)
  @JvmField
  public val PLAYER_EVENTS_TIMEUPDATE_INTERVAL_MS: LuxSettingKey<Long> = longSetting("player.events.timeupdate_interval_ms")
  @JvmField
  public val QOE_ENABLED: LuxSettingKey<Boolean> = booleanSetting("qoe.enabled")
  @JvmField
  public val QOE_SNAPSHOT_INTERVAL_MS: LuxSettingKey<Long> = longSetting("qoe.snapshot_interval_ms")
  @JvmField
  public val SOURCE_PROBE_MAX_BYTES: LuxSettingKey<Long> = longSetting("source.probe.max_bytes")
  @JvmField
  public val SOURCE_READ_AHEAD_BYTES: LuxSettingKey<Long> = longSetting("source.read_ahead_bytes")
  @JvmField
  public val SOURCE_TYPE_HINT: LuxSettingKey<String> = stringSetting("source.type_hint")
  @JvmField
  public val STREAMING_CONTENT_STEERING_ENABLED: LuxSettingKey<Boolean> = booleanSetting("streaming.content_steering.enabled")
  @JvmField
  public val STREAMING_FAILOVER_ENABLED: LuxSettingKey<Boolean> = booleanSetting("streaming.failover.enabled")
  @JvmField
  public val TEXT_ASS_ENABLED: LuxSettingKey<Boolean> = booleanSetting("text.ass.enabled")
  @JvmField
  public val TEXT_AUTO_SELECT: LuxSettingKey<TextAutoSelect> = enumSetting("text.auto_select", TextAutoSelect.entries)
  @JvmField
  public val TEXT_BACKGROUND_COLOUR: LuxSettingKey<String> = stringSetting("text.background_colour")
  @JvmField
  public val TEXT_BACKGROUND_OPACITY_PERCENT: LuxSettingKey<Long> = longSetting("text.background_opacity_percent")
  @JvmField
  public val TEXT_CEA608_DEFAULT_CHANNEL: LuxSettingKey<TextCea608DefaultChannel> = enumSetting("text.cea608.default_channel", TextCea608DefaultChannel.entries)
  @JvmField
  public val TEXT_CEA708_PREFER_OVER_608: LuxSettingKey<Boolean> = booleanSetting("text.cea708.prefer_over_608")
  @JvmField
  public val TEXT_CHARSET_AUTO_DETECT: LuxSettingKey<Boolean> = booleanSetting("text.charset.auto_detect")
  @JvmField
  public val TEXT_CUE_MEMORY_BUDGET_KB: LuxSettingKey<Long> = longSetting("text.cue_memory_budget_kb")
  @JvmField
  public val TEXT_EDGE: LuxSettingKey<TextEdge> = enumSetting("text.edge", TextEdge.entries)
  @JvmField
  public val TEXT_ENABLED: LuxSettingKey<Boolean> = booleanSetting("text.enabled")
  @JvmField
  public val TEXT_FOLLOW_SYSTEM_PREFERENCE: LuxSettingKey<Boolean> = booleanSetting("text.follow_system_preference")
  @JvmField
  public val TEXT_FONT_FAMILY: LuxSettingKey<TextFontFamily> = enumSetting("text.font_family", TextFontFamily.entries)
  @JvmField
  public val TEXT_FONT_SIZE_PERCENT: LuxSettingKey<Long> = longSetting("text.font_size_percent")
  @JvmField
  public val TEXT_LAYOUT_AVOID_CONTROLS: LuxSettingKey<Boolean> = booleanSetting("text.layout.avoid_controls")
  @JvmField
  public val TEXT_LAYOUT_SAFE_AREA_PERCENT: LuxSettingKey<Long> = longSetting("text.layout.safe_area_percent")
  @JvmField
  public val TEXT_POSITION_OFFSET_PERCENT: LuxSettingKey<Long> = longSetting("text.position_offset_percent")
  @JvmField
  public val TEXT_SIDELOAD_AUTO_DISCOVER: LuxSettingKey<Boolean> = booleanSetting("text.sideload.auto_discover")
  @JvmField
  public val TEXT_SIDELOAD_MAX_BYTES: LuxSettingKey<Long> = longSetting("text.sideload.max_bytes")
  @JvmField
  public val TEXT_SRT_FALLBACK_ENCODING: LuxSettingKey<String> = stringSetting("text.srt.fallback_encoding")
  @JvmField
  public val TEXT_STYLE_SOURCE: LuxSettingKey<TextStyleSource> = enumSetting("text.style_source", TextStyleSource.entries)
  @JvmField
  public val TEXT_TEXT_COLOUR: LuxSettingKey<String> = stringSetting("text.text_colour")
  @JvmField
  public val TEXT_TEXT_OPACITY_PERCENT: LuxSettingKey<Long> = longSetting("text.text_opacity_percent")
  @JvmField
  public val TEXT_TTML_MAX_DOCUMENT_BYTES: LuxSettingKey<Long> = longSetting("text.ttml.max_document_bytes")
  @JvmField
  public val TEXT_WEBVTT_ENABLE_STYLE_BLOCKS: LuxSettingKey<Boolean> = booleanSetting("text.webvtt.enable_style_blocks")
  @JvmField
  public val TEXT_WEBVTT_MAX_CUE_TEXT_BYTES: LuxSettingKey<Long> = longSetting("text.webvtt.max_cue_text_bytes")
  @JvmField
  public val TEXT_WINDOW_COLOUR: LuxSettingKey<String> = stringSetting("text.window_colour")
  @JvmField
  public val TEXT_WINDOW_OPACITY_PERCENT: LuxSettingKey<Long> = longSetting("text.window_opacity_percent")
  @JvmField
  public val TRACKS_AUDIO_PREFER_DESCRIPTIONS: LuxSettingKey<Boolean> = booleanSetting("tracks.audio.prefer_descriptions")
  @JvmField
  public val TRACKS_AUDIO_PREFERRED_LANGUAGES: LuxSettingKey<List<String>> = stringListSetting("tracks.audio.preferred_languages")
  @JvmField
  public val UI_CONTROLS_AUTO_HIDE_MS: LuxSettingKey<Long> = longSetting("ui.controls.auto_hide_ms")
  @JvmField
  public val UI_CONTROLS_HIDDEN: LuxSettingKey<List<String>> = stringListSetting("ui.controls.hidden")
  @JvmField
  public val UI_CONTROLS_IDLE: LuxSettingKey<UiControlsIdle> = enumSetting("ui.controls.idle", UiControlsIdle.entries)
  @JvmField
  public val UI_CONTROLS_ORDER: LuxSettingKey<List<String>> = stringListSetting("ui.controls.order")
  @JvmField
  public val UI_CONTROLS_RTL_LAYOUT: LuxSettingKey<UiControlsRtlLayout> = enumSetting("ui.controls.rtl_layout", UiControlsRtlLayout.entries)
  @JvmField
  public val UI_CONTROLS_SEEK_STEP_MS: LuxSettingKey<Long> = longSetting("ui.controls.seek_step_ms")
  @JvmField
  public val UI_CONTROLS_VOLUME_STEP: LuxSettingKey<Double> = doubleSetting("ui.controls.volume_step")
  @JvmField
  public val UI_DOUBLE_TAP_SEEK_DEVICES: LuxSettingKey<List<String>> = stringListSetting("ui.double_tap_seek.devices")
  @JvmField
  public val UI_DOUBLE_TAP_SEEK_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ui.double_tap_seek.enabled")
  @JvmField
  public val UI_LAYOUT_DESKTOP: LuxSettingKey<String> = stringSetting("ui.layout.desktop")
  @JvmField
  public val UI_LAYOUT_MOBILE: LuxSettingKey<String> = stringSetting("ui.layout.mobile")
  @JvmField
  public val UI_LAYOUT_TV: LuxSettingKey<String> = stringSetting("ui.layout.tv")
  @JvmField
  public val UI_NOW_PLAYING_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ui.now_playing.enabled")
  @JvmField
  public val UI_PIP_AUTO_ENTER: LuxSettingKey<Boolean> = booleanSetting("ui.pip.auto_enter")
  @JvmField
  public val UI_PIP_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ui.pip.enabled")
  @JvmField
  public val UI_PIP_MIRROR_CAPTIONS: LuxSettingKey<Boolean> = booleanSetting("ui.pip.mirror_captions")
  @JvmField
  public val UI_PROGRESS_KNOB: LuxSettingKey<UiProgressKnob> = enumSetting("ui.progress.knob", UiProgressKnob.entries)
  @JvmField
  public val UI_PROGRESS_PREVIEW: LuxSettingKey<UiProgressPreview> = enumSetting("ui.progress.preview", UiProgressPreview.entries)
  @JvmField
  public val UI_PROGRESS_PROXIMITY_PX: LuxSettingKey<Long> = longSetting("ui.progress.proximity_px")
  @JvmField
  public val UI_PROGRESS_REST: LuxSettingKey<UiProgressRest> = enumSetting("ui.progress.rest", UiProgressRest.entries)
  @JvmField
  public val UI_PROGRESS_SEGMENTS: LuxSettingKey<UiProgressSegments> = enumSetting("ui.progress.segments", UiProgressSegments.entries)
  @JvmField
  public val UI_PROGRESS_WAKE: LuxSettingKey<UiProgressWake> = enumSetting("ui.progress.wake", UiProgressWake.entries)
  @JvmField
  public val UI_SIZE_ASPECT_RATIO: LuxSettingKey<String> = stringSetting("ui.size.aspect_ratio")
  @JvmField
  public val UI_SIZE_DYNAMIC_FOLLOW_ADS: LuxSettingKey<Boolean> = booleanSetting("ui.size.dynamic.follow_ads")
  @JvmField
  public val UI_SIZE_DYNAMIC_MAX_ASPECT_RATIO: LuxSettingKey<String> = stringSetting("ui.size.dynamic.max_aspect_ratio")
  @JvmField
  public val UI_SIZE_DYNAMIC_MIN_ASPECT_RATIO: LuxSettingKey<String> = stringSetting("ui.size.dynamic.min_aspect_ratio")
  @JvmField
  public val UI_SIZE_MODE: LuxSettingKey<UiSizeMode> = enumSetting("ui.size.mode", UiSizeMode.entries)
  @JvmField
  public val UI_SPINNER_DELAY_MS: LuxSettingKey<Long> = longSetting("ui.spinner.delay_ms")
  @JvmField
  public val UI_SURFACE_GLASS_ENABLED: LuxSettingKey<Boolean> = booleanSetting("ui.surface.glass.enabled")
  @JvmField
  public val UI_THEME_ID: LuxSettingKey<String> = stringSetting("ui.theme.id")
  @JvmField
  public val UI_THEME_OPTIONS: LuxSettingKey<List<String>> = stringListSetting("ui.theme.options")
  @JvmField
  public val UI_THEME_PUBLISHERS: LuxSettingKey<List<String>> = stringListSetting("ui.theme.publishers")
  @JvmField
  public val UI_THEME_SIGNATURE: LuxSettingKey<UiThemeSignature> = enumSetting("ui.theme.signature", UiThemeSignature.entries)
  @JvmField
  public val UI_THEME_TRUST_MAX_AGE_DAYS: LuxSettingKey<Long> = longSetting("ui.theme.trust.max_age_days")
  @JvmField
  public val UI_THEME_TRUST_UPDATE_URL: LuxSettingKey<String> = stringSetting("ui.theme.trust.update_url")
  @JvmField
  public val UI_TIME_MODE: LuxSettingKey<UiTimeMode> = enumSetting("ui.time.mode", UiTimeMode.entries)
  @JvmField
  public val UI_TIME_TOGGLE: LuxSettingKey<List<String>> = stringListSetting("ui.time.toggle")
  @JvmField
  public val UI_TV_SEEK_STEP_MS: LuxSettingKey<Long> = longSetting("ui.tv.seek_step_ms")
  @JvmStatic
  public val all: List<LuxSettingKey<*>>
    get() = listOf(
      ABR_BANDWIDTH_MIN_SAMPLE_BYTES,
      ABR_CAP_TO_VIEWPORT,
      ABR_DEFAULT_BANDWIDTH_BPS,
      ABR_ENABLED,
      ABR_ESTIMATOR_FAST_HALF_LIFE_MS,
      ABR_ESTIMATOR_SLOW_HALF_LIFE_MS,
      ABR_LL_BURST_GAP_MS,
      ABR_LL_ESTIMATOR,
      ABR_LL_MIN_BURST_BYTES,
      ABR_MAX_BITRATE_BPS,
      ABR_MAX_HEIGHT,
      ABR_RENDITION_EXCLUSION_MS,
      ABR_SWITCH_BUFFER_MS,
      ADS_BEACON_TIMEOUT_MS,
      ADS_CLICK_THROUGH_PAUSE_ON_CLICK,
      ADS_CONSENT_CHILD_DIRECTED_ENABLED,
      ADS_CONSENT_GPP_STRING,
      ADS_CONSENT_LIMITED_ADS_ENABLED,
      ADS_CONSENT_TCF_STRING,
      ADS_DASH_ALTERNATIVE_MPD_ENABLED,
      ADS_ENABLED,
      ADS_IMA_DEBUG_ENABLED,
      ADS_IMA_LOCALE,
      ADS_IMA_PPID,
      ADS_INTERSTITIALS_ASSET_LIST_TIMEOUT_MS,
      ADS_INTERSTITIALS_ENABLED,
      ADS_INTERSTITIALS_LOOKAHEAD_MS,
      ADS_INTERSTITIALS_STRATEGY,
      ADS_MEDIA_MAX_BITRATE_KBPS,
      ADS_MEDIA_PREFERRED_DELIVERY,
      ADS_PREFETCH_LEAD_MS,
      ADS_PRELOAD_ENABLED,
      ADS_REQUEST_TIMEOUT_MS,
      ADS_SEEK_PLAY_SKIPPED_BREAKS,
      ADS_TRACKING_APP_BUNDLE,
      ADS_TRACKING_LIMIT_AD_TRACKING,
      ADS_UI_KEYBOARD_SHORTCUTS_DURING_ADS,
      ADS_UI_SHOW_COUNTDOWN,
      ADS_UI_SHOW_POD_POSITION,
      ADS_VAST_MAX_RESPONSE_BYTES,
      ADS_VAST_MAX_WRAPPER_DEPTH,
      ADS_VAST_REQUEST_TIMEOUT_MS,
      AUDIO_FOCUS_ENABLED,
      AUDIO_PAUSE_ON_ROUTE_LOSS,
      AUDIO_RESUME_AFTER_INTERRUPTION,
      BUFFER_AUDIO_MAX_BYTES,
      BUFFER_BACK_GOAL_MS,
      BUFFER_FORWARD_GOAL_MS,
      BUFFER_REBUFFER_THRESHOLD_MS,
      BUFFER_START_THRESHOLD_MS,
      BUFFER_VIDEO_MAX_BYTES,
      DASH_LIVE_DEFAULT_UTC_TIMING_URL,
      DASH_LIVE_START_DELAY_MS,
      DASH_LL_CHUNKED_APPEND,
      DASH_LL_ENABLED,
      DASH_LL_RESYNC_ENABLED,
      DASH_LL_USE_SERVICE_DESCRIPTION,
      DASH_MPD_MAX_BYTES,
      DECODE_ALLOW_SOFTWARE_DECODERS,
      DECODE_BLOCKLIST_EXTRA_DECODERS,
      DECODE_BLOCKLIST_IGNORED_ENTRIES,
      DECODE_DROPPED_FRAMES_MAX_PERCENT,
      DECODE_DROPPED_FRAMES_WINDOW_MS,
      DECODE_FALLBACK_ENABLED,
      DECODE_PREFER_HARDWARE,
      DECODE_VIDEO_PREFERRED_DECODERS,
      DEMUX_MP4_EDIT_LISTS_ENABLED,
      DEMUX_TS_PROGRAM_NUMBER,
      DRM_DISTINCTIVE_IDENTIFIER,
      DRM_HDCP_MINIMUM_VERSION,
      DRM_KEY_SYSTEM_PREFERENCE,
      DRM_LICENSE_BODY_TEMPLATE,
      DRM_LICENSE_HEADERS,
      DRM_LICENSE_RESPONSE_JSON_PATH,
      DRM_LICENSE_TIMEOUT_MS,
      DRM_PERSISTENT_STATE,
      DRM_ROBUSTNESS_ALLOW_LOWER,
      DRM_ROBUSTNESS_AUDIO,
      DRM_ROBUSTNESS_VIDEO,
      DRM_SERVERS_COM_MICROSOFT_PLAYREADY,
      DRM_SERVERS_COM_WIDEVINE_ALPHA,
      DRM_SERVERS_ORG_W3_CLEARKEY,
      ENGINE_THREADS_DECODER_MAX,
      ENGINE_THREADS_MAX_WORKERS,
      HLS_KEYS_ALLOW_INSECURE_KEY_URI,
      HLS_LIVE_STALE_PLAYLIST_FAILOVER,
      HLS_LIVE_START_OFFSET_MS,
      HLS_LL_BLOCKING_RELOAD,
      HLS_LL_BLOCKING_RELOAD_TIMEOUT_FACTOR,
      HLS_LL_DELTA_UPDATES,
      HLS_LL_ENABLED,
      HLS_LL_PRELOAD_HINTS,
      HLS_LL_USE_RENDITION_REPORTS,
      HLS_PARSER_STRICT,
      LIVE_BEHIND_WINDOW_RECOVERY,
      LIVE_CATCHUP_MAX_RATE_PERCENT,
      LIVE_CATCHUP_MIN_RATE_PERCENT,
      LIVE_CLOCK_SYNC_SOURCE,
      LIVE_DVR_ENABLED,
      LIVE_LOW_LATENCY_ENABLED,
      LIVE_MAX_LATENCY_MS,
      LIVE_MIN_LATENCY_MS,
      LIVE_SEEK_TO_LIVE_THRESHOLD_MS,
      LIVE_TARGET_LATENCY_MS,
      NETWORK_CMCD_CONTENT_ID,
      NETWORK_CMCD_ENABLED,
      NETWORK_CMCD_MODE,
      NETWORK_CMSD_ENABLED,
      NETWORK_HTTP_ALLOW_HTTPS_TO_HTTP_REDIRECT,
      NETWORK_HTTP_CONNECT_TIMEOUT_MS,
      NETWORK_HTTP_MAX_REDIRECTS,
      NETWORK_HTTP_READ_TIMEOUT_MS,
      NETWORK_HTTP_USER_AGENT,
      NETWORK_PATHWAY_EXCLUSION_MS,
      NETWORK_PROTOCOL_CLOCK_RECOVERY,
      NETWORK_PROTOCOL_JITTER_BUFFER_MS,
      NETWORK_PROTOCOL_RECONNECT_BACKOFF_MS,
      NETWORK_PROTOCOL_RECONNECT_MAX_ATTEMPTS,
      NETWORK_RETRY_INITIAL_BACKOFF_MS,
      NETWORK_RETRY_MAX_ATTEMPTS,
      NETWORK_RETRY_MAX_BACKOFF_MS,
      NETWORK_RTMP_CONNECT_TIMEOUT_MS,
      NETWORK_RTSP_TRANSPORT,
      NETWORK_RTSP_UDP_FALLBACK_TIMEOUT_MS,
      NETWORK_SRT_CONNECT_TIMEOUT_MS,
      NETWORK_SRT_LATENCY_MS,
      NETWORK_SRT_MODE,
      NETWORK_SRT_PBKEYLEN,
      NETWORK_SRT_STREAMID,
      NETWORK_UDP_MULTICAST_SOURCE_FILTER,
      NETWORK_UDP_MULTICAST_INTERFACE,
      NETWORK_UDP_RECEIVE_BUFFER_BYTES,
      OBSERVABILITY_LOG_CATEGORIES,
      OBSERVABILITY_LOG_LEVEL,
      OBSERVABILITY_TRACE_CATEGORIES,
      PERF_LOW_MEMORY_MAX_VIDEO_HEIGHT,
      PERF_PROFILE,
      PLAYBACK_BACKGROUND_ENABLED,
      PLAYBACK_DISPLAY_RATE_MATCH,
      PLAYBACK_LIFECYCLE_PAUSE_ON_STOP,
      PLAYBACK_PRESERVES_PITCH,
      PLAYBACK_RATE_MAX,
      PLAYBACK_RATE_MIN,
      PLAYBACK_SEEK_DEFAULT_MODE,
      PLAYBACK_SEEK_FAST_MODE_SNAP,
      PLAYBACK_SYNC_AUDIO_OFFSET_MS,
      PLAYBACK_SYNC_FRAME_DROP_LATENESS_PERCENT,
      PLAYBACK_SYNC_KEYFRAME_SKIP_LAG_MS,
      PLAYBACK_VIDEO_SURFACE_TYPE,
      PLAYBACK_VIDEO_TUNNELING,
      PLAYER_EVENTS_TIMEUPDATE_INTERVAL_MS,
      QOE_ENABLED,
      QOE_SNAPSHOT_INTERVAL_MS,
      SOURCE_PROBE_MAX_BYTES,
      SOURCE_READ_AHEAD_BYTES,
      SOURCE_TYPE_HINT,
      STREAMING_CONTENT_STEERING_ENABLED,
      STREAMING_FAILOVER_ENABLED,
      TEXT_ASS_ENABLED,
      TEXT_AUTO_SELECT,
      TEXT_BACKGROUND_COLOUR,
      TEXT_BACKGROUND_OPACITY_PERCENT,
      TEXT_CEA608_DEFAULT_CHANNEL,
      TEXT_CEA708_PREFER_OVER_608,
      TEXT_CHARSET_AUTO_DETECT,
      TEXT_CUE_MEMORY_BUDGET_KB,
      TEXT_EDGE,
      TEXT_ENABLED,
      TEXT_FOLLOW_SYSTEM_PREFERENCE,
      TEXT_FONT_FAMILY,
      TEXT_FONT_SIZE_PERCENT,
      TEXT_LAYOUT_AVOID_CONTROLS,
      TEXT_LAYOUT_SAFE_AREA_PERCENT,
      TEXT_POSITION_OFFSET_PERCENT,
      TEXT_SIDELOAD_AUTO_DISCOVER,
      TEXT_SIDELOAD_MAX_BYTES,
      TEXT_SRT_FALLBACK_ENCODING,
      TEXT_STYLE_SOURCE,
      TEXT_TEXT_COLOUR,
      TEXT_TEXT_OPACITY_PERCENT,
      TEXT_TTML_MAX_DOCUMENT_BYTES,
      TEXT_WEBVTT_ENABLE_STYLE_BLOCKS,
      TEXT_WEBVTT_MAX_CUE_TEXT_BYTES,
      TEXT_WINDOW_COLOUR,
      TEXT_WINDOW_OPACITY_PERCENT,
      TRACKS_AUDIO_PREFER_DESCRIPTIONS,
      TRACKS_AUDIO_PREFERRED_LANGUAGES,
      UI_CONTROLS_AUTO_HIDE_MS,
      UI_CONTROLS_HIDDEN,
      UI_CONTROLS_IDLE,
      UI_CONTROLS_ORDER,
      UI_CONTROLS_RTL_LAYOUT,
      UI_CONTROLS_SEEK_STEP_MS,
      UI_CONTROLS_VOLUME_STEP,
      UI_DOUBLE_TAP_SEEK_DEVICES,
      UI_DOUBLE_TAP_SEEK_ENABLED,
      UI_LAYOUT_DESKTOP,
      UI_LAYOUT_MOBILE,
      UI_LAYOUT_TV,
      UI_NOW_PLAYING_ENABLED,
      UI_PIP_AUTO_ENTER,
      UI_PIP_ENABLED,
      UI_PIP_MIRROR_CAPTIONS,
      UI_PROGRESS_KNOB,
      UI_PROGRESS_PREVIEW,
      UI_PROGRESS_PROXIMITY_PX,
      UI_PROGRESS_REST,
      UI_PROGRESS_SEGMENTS,
      UI_PROGRESS_WAKE,
      UI_SIZE_ASPECT_RATIO,
      UI_SIZE_DYNAMIC_FOLLOW_ADS,
      UI_SIZE_DYNAMIC_MAX_ASPECT_RATIO,
      UI_SIZE_DYNAMIC_MIN_ASPECT_RATIO,
      UI_SIZE_MODE,
      UI_SPINNER_DELAY_MS,
      UI_SURFACE_GLASS_ENABLED,
      UI_THEME_ID,
      UI_THEME_OPTIONS,
      UI_THEME_PUBLISHERS,
      UI_THEME_SIGNATURE,
      UI_THEME_TRUST_MAX_AGE_DAYS,
      UI_THEME_TRUST_UPDATE_URL,
      UI_TIME_MODE,
      UI_TIME_TOGGLE,
      UI_TV_SEEK_STEP_MS,
    )
}
