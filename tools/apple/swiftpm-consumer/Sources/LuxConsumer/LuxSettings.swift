public enum LuxSettings {
    public enum AbrLlEstimator: String, Sendable, CaseIterable {
        case auto
        case chunkBurst = "chunk_burst"
        case request
    }

    public enum AdsInterstitialsStrategy: String, Sendable, CaseIterable {
        case inPlace = "in_place"
        case secondPipeline = "second_pipeline"
    }

    public enum AdsMediaPreferredDelivery: String, Sendable, CaseIterable {
        case progressive
        case streaming
        case any
    }

    public enum AdsSeekPlaySkippedBreaks: String, Sendable, CaseIterable {
        case last
        case all
        case none
    }

    public enum AdsUiKeyboardShortcutsDuringAds: String, Sendable, CaseIterable {
        case none
        case mediaKeysOnly = "media_keys_only"
        case all
    }

    public enum AudioSessionCategory: String, Sendable, CaseIterable {
        case playback
        case ambient
    }

    public enum AudioSessionMode: String, Sendable, CaseIterable {
        case moviePlayback = "movie_playback"
        case `default`
        case spokenAudio = "spoken_audio"
    }

    public enum AudioSessionRouteSharingPolicy: String, Sendable, CaseIterable {
        case `default`
        case longFormVideo = "long_form_video"
    }

    public enum DecodePreferHardware: String, Sendable, CaseIterable {
        case auto
        case always
        case never
    }

    public enum DrmDistinctiveIdentifier: String, Sendable, CaseIterable {
        case optional
        case required
        case notAllowed = "not_allowed"
    }

    public enum DrmHdcpMinimumVersion: String, Sendable, CaseIterable {
        case none
        case hdcp10 = "hdcp_1_0"
        case hdcp11 = "hdcp_1_1"
        case hdcp12 = "hdcp_1_2"
        case hdcp13 = "hdcp_1_3"
        case hdcp14 = "hdcp_1_4"
        case hdcp20 = "hdcp_2_0"
        case hdcp21 = "hdcp_2_1"
        case hdcp22 = "hdcp_2_2"
        case hdcp23 = "hdcp_2_3"
    }

    public enum DrmPersistentState: String, Sendable, CaseIterable {
        case optional
        case required
        case notAllowed = "not_allowed"
    }

    public enum LiveBehindWindowRecovery: String, Sendable, CaseIterable {
        case seekToWindowStart = "seek_to_window_start"
        case seekToLive = "seek_to_live"
        case error
    }

    public enum LiveClockSyncSource: String, Sendable, CaseIterable {
        case auto
        case manifest
        case httpDate = "http_date"
        case device
    }

    public enum NetworkCmcdMode: String, Sendable, CaseIterable {
        case header
        case query
    }

    public enum NetworkProtocolClockRecovery: String, Sendable, CaseIterable {
        case auto
        case pcr
        case rtcp
        case none
    }

    public enum NetworkRtspTransport: String, Sendable, CaseIterable {
        case auto
        case udp
        case tcp
    }

    public enum NetworkSrtMode: String, Sendable, CaseIterable {
        case caller
        case listener
        case rendezvous
    }

    public enum NetworkSrtPbkeylen: String, Sendable, CaseIterable {
        case value0 = "0"
        case value16 = "16"
        case value24 = "24"
        case value32 = "32"
    }

    public enum ObservabilityLogLevel: String, Sendable, CaseIterable {
        case verbose
        case debug
        case info
        case warning
        case error
    }

    public enum PerfProfile: String, Sendable, CaseIterable {
        case auto
        case standard
        case lowMemory = "low_memory"
    }

    public enum PlaybackDisplayRateMatch: String, Sendable, CaseIterable {
        case off
        case seamless
        case always
    }

    public enum PlaybackPath: String, Sendable, CaseIterable {
        case auto
        case pipeline
        case avplayer
    }

    public enum PlaybackSeekDefaultMode: String, Sendable, CaseIterable {
        case accurate
        case fast
    }

    public enum PlaybackSeekFastModeSnap: String, Sendable, CaseIterable {
        case previous
        case nearest
    }

    public enum TextAutoSelect: String, Sendable, CaseIterable {
        case none
        case forced
        case preferredLanguage = "preferred_language"
    }

    public enum TextCea608DefaultChannel: String, Sendable, CaseIterable {
        case cc1
        case cc2
        case cc3
        case cc4
    }

    public enum TextEdge: String, Sendable, CaseIterable {
        case none
        case raised
        case depressed
        case uniform
        case dropShadow = "drop_shadow"
    }

    public enum TextFontFamily: String, Sendable, CaseIterable {
        case `default`
        case monospaceSerif = "monospace_serif"
        case proportionalSerif = "proportional_serif"
        case monospaceSans = "monospace_sans"
        case proportionalSans = "proportional_sans"
        case casual
        case cursive
        case smallCaps = "small_caps"
    }

    public enum TextStyleSource: String, Sendable, CaseIterable {
        case settings
        case platform
    }

    public enum UiControlsIdle: String, Sendable, CaseIterable {
        case hidden
        case progress
    }

    public enum UiControlsRtlLayout: String, Sendable, CaseIterable {
        case mirror
        case menusOnly = "menus-only"
    }

    public enum UiProgressKnob: String, Sendable, CaseIterable {
        case always
        case awake
        case never
    }

    public enum UiProgressPreview: String, Sendable, CaseIterable {
        case none
        case time
        case thumbnail
    }

    public enum UiProgressRest: String, Sendable, CaseIterable {
        case hidden
        case line
        case buffered
    }

    public enum UiProgressSegments: String, Sendable, CaseIterable {
        case none
        case chapters
    }

    public enum UiProgressWake: String, Sendable, CaseIterable {
        case always
        case hover
        case proximity
    }

    public enum UiSizeMode: String, Sendable, CaseIterable {
        case fixed
        case dynamic
    }

    public enum UiThemeSignature: String, Sendable, CaseIterable {
        case optional
        case required
    }

    public enum UiTimeMode: String, Sendable, CaseIterable {
        case elapsedTotal = "elapsed_total"
        case elapsedRemaining = "elapsed_remaining"
        case splitTotal = "split_total"
        case splitRemaining = "split_remaining"
        case remaining
    }

    public enum UiVideoFit: String, Sendable, CaseIterable {
        case contain
        case cover
        case stretch
    }

    public static let abrBandwidthMinSampleBytes = LuxSettingKey<Int>.integer(
        "abr.bandwidth.min_sample_bytes",
        allowedValues: "a byte count from 1024 to 1048576"
    )
    public static let abrCapToViewport = LuxSettingKey<Bool>.boolean(
        "abr.cap_to_viewport",
        allowedValues: "true or false"
    )
    public static let abrDefaultBandwidthBps = LuxSettingKey<Int>.integer(
        "abr.default_bandwidth_bps",
        allowedValues: "an integer from 100000 to 1000000000"
    )
    public static let abrEnabled = LuxSettingKey<Bool>.boolean(
        "abr.enabled",
        allowedValues: "true or false"
    )
    public static let abrEstimatorFastHalfLifeMs = LuxSettingKey<Int>.integer(
        "abr.estimator.fast_half_life_ms",
        allowedValues: "whole milliseconds from 1 to 600000"
    )
    public static let abrEstimatorSlowHalfLifeMs = LuxSettingKey<Int>.integer(
        "abr.estimator.slow_half_life_ms",
        allowedValues: "whole milliseconds from 1 to 600000"
    )
    public static let abrLlBurstGapMs = LuxSettingKey<Int>.integer(
        "abr.ll.burst_gap_ms",
        allowedValues: "whole milliseconds from 5 to 5000"
    )
    public static let abrLlEstimator = LuxSettingKey<LuxSettings.AbrLlEstimator>.enumeration(
        "abr.ll.estimator",
        allowedValues: "one of: auto, chunk_burst, request"
    )
    public static let abrLlMinBurstBytes = LuxSettingKey<Int>.integer(
        "abr.ll.min_burst_bytes",
        allowedValues: "a byte count from 1024 to 1048576"
    )
    public static let abrMaxBitrateBps = LuxSettingKey<Int>.integer(
        "abr.max_bitrate_bps",
        allowedValues: "an integer from 0 to 9223372036854775807"
    )
    public static let abrMaxHeight = LuxSettingKey<Int>.integer(
        "abr.max_height",
        allowedValues: "an integer from 0 to 2147483647"
    )
    public static let abrRenditionExclusionMs = LuxSettingKey<Int>.integer(
        "abr.rendition_exclusion_ms",
        allowedValues: "whole milliseconds from 0 to 9223372036854775807"
    )
    public static let abrSwitchBufferMs = LuxSettingKey<Int>.integer(
        "abr.switch_buffer_ms",
        allowedValues: "whole milliseconds from 0 to 60000"
    )
    public static let adsBeaconTimeoutMs = LuxSettingKey<Int>.integer(
        "ads.beacon.timeout_ms",
        allowedValues: "an integer from 500 to 30000"
    )
    public static let adsClickThroughPauseOnClick = LuxSettingKey<Bool>.boolean(
        "ads.click_through.pause_on_click",
        allowedValues: "true or false"
    )
    public static let adsConsentChildDirectedEnabled = LuxSettingKey<Bool>.boolean(
        "ads.consent.child_directed.enabled",
        allowedValues: "true or false"
    )
    public static let adsConsentGppString = LuxSettingKey<String>.text(
        "ads.consent.gpp_string",
        allowedValues: "any string"
    )
    public static let adsConsentLimitedAdsEnabled = LuxSettingKey<Bool>.boolean(
        "ads.consent.limited_ads.enabled",
        allowedValues: "true or false"
    )
    public static let adsConsentTcfString = LuxSettingKey<String>.text(
        "ads.consent.tcf_string",
        allowedValues: "any string"
    )
    public static let adsDashAlternativeMpdEnabled = LuxSettingKey<Bool>.boolean(
        "ads.dash.alternative_mpd.enabled",
        allowedValues: "true or false"
    )
    public static let adsEnabled = LuxSettingKey<Bool>.boolean(
        "ads.enabled",
        allowedValues: "true or false"
    )
    public static let adsImaDebugEnabled = LuxSettingKey<Bool>.boolean(
        "ads.ima.debug.enabled",
        allowedValues: "true or false"
    )
    public static let adsImaLocale = LuxSettingKey<String>.text(
        "ads.ima.locale",
        allowedValues: "any string"
    )
    public static let adsImaPpid = LuxSettingKey<String>.text(
        "ads.ima.ppid",
        allowedValues: "any string"
    )
    public static let adsInterstitialsAssetListTimeoutMs = LuxSettingKey<Int>.integer(
        "ads.interstitials.asset_list_timeout_ms",
        allowedValues: "an integer from 1000 to 30000"
    )
    public static let adsInterstitialsEnabled = LuxSettingKey<Bool>.boolean(
        "ads.interstitials.enabled",
        allowedValues: "true or false"
    )
    public static let adsInterstitialsLookaheadMs = LuxSettingKey<Int>.integer(
        "ads.interstitials.lookahead_ms",
        allowedValues: "an integer from 0 to 60000"
    )
    public static let adsInterstitialsStrategy = LuxSettingKey<LuxSettings.AdsInterstitialsStrategy>.enumeration(
        "ads.interstitials.strategy",
        allowedValues: "one of: in_place, second_pipeline"
    )
    public static let adsMediaMaxBitrateKbps = LuxSettingKey<Int>.integer(
        "ads.media.max_bitrate_kbps",
        allowedValues: "an integer from 0 to 50000"
    )
    public static let adsMediaPreferredDelivery = LuxSettingKey<LuxSettings.AdsMediaPreferredDelivery>.enumeration(
        "ads.media.preferred_delivery",
        allowedValues: "one of: progressive, streaming, any"
    )
    public static let adsPrefetchLeadMs = LuxSettingKey<Int>.integer(
        "ads.prefetch_lead_ms",
        allowedValues: "whole milliseconds from 0 to 60000"
    )
    public static let adsPreloadEnabled = LuxSettingKey<Bool>.boolean(
        "ads.preload.enabled",
        allowedValues: "true or false"
    )
    public static let adsRequestTimeoutMs = LuxSettingKey<Int>.integer(
        "ads.request_timeout_ms",
        allowedValues: "an integer from 1000 to 30000"
    )
    public static let adsSeekPlaySkippedBreaks = LuxSettingKey<LuxSettings.AdsSeekPlaySkippedBreaks>.enumeration(
        "ads.seek.play_skipped_breaks",
        allowedValues: "one of: last, all, none"
    )
    public static let adsTrackingAppBundle = LuxSettingKey<String>.text(
        "ads.tracking.app_bundle",
        allowedValues: "any string"
    )
    public static let adsTrackingLimitAdTracking = LuxSettingKey<Bool>.boolean(
        "ads.tracking.limit_ad_tracking",
        allowedValues: "true or false"
    )
    public static let adsUiKeyboardShortcutsDuringAds = LuxSettingKey<LuxSettings.AdsUiKeyboardShortcutsDuringAds>.enumeration(
        "ads.ui.keyboard_shortcuts_during_ads",
        allowedValues: "one of: none, media_keys_only, all"
    )
    public static let adsUiShowCountdown = LuxSettingKey<Bool>.boolean(
        "ads.ui.show_countdown",
        allowedValues: "true or false"
    )
    public static let adsUiShowPodPosition = LuxSettingKey<Bool>.boolean(
        "ads.ui.show_pod_position",
        allowedValues: "true or false"
    )
    public static let adsVastMaxResponseBytes = LuxSettingKey<Int>.integer(
        "ads.vast.max_response_bytes",
        allowedValues: "a byte count from 65536 to 8388608"
    )
    public static let adsVastMaxWrapperDepth = LuxSettingKey<Int>.integer(
        "ads.vast.max_wrapper_depth",
        allowedValues: "an integer from 1 to 10"
    )
    public static let adsVastRequestTimeoutMs = LuxSettingKey<Int>.integer(
        "ads.vast.request_timeout_ms",
        allowedValues: "whole milliseconds from 1000 to 30000"
    )
    public static let audioPauseOnRouteLoss = LuxSettingKey<Bool>.boolean(
        "audio.pause_on_route_loss",
        allowedValues: "true or false"
    )
    public static let audioResumeAfterInterruption = LuxSettingKey<Bool>.boolean(
        "audio.resume_after_interruption",
        allowedValues: "true or false"
    )
    public static let audioSessionCategory = LuxSettingKey<LuxSettings.AudioSessionCategory>.enumeration(
        "audio.session.category",
        allowedValues: "one of: playback, ambient"
    )
    public static let audioSessionManage = LuxSettingKey<Bool>.boolean(
        "audio.session.manage",
        allowedValues: "true or false"
    )
    public static let audioSessionMode = LuxSettingKey<LuxSettings.AudioSessionMode>.enumeration(
        "audio.session.mode",
        allowedValues: "one of: movie_playback, default, spoken_audio"
    )
    public static let audioSessionRouteSharingPolicy = LuxSettingKey<LuxSettings.AudioSessionRouteSharingPolicy>.enumeration(
        "audio.session.route_sharing_policy",
        allowedValues: "one of: default, long_form_video"
    )
    public static let bufferAudioMaxBytes = LuxSettingKey<Int>.integer(
        "buffer.audio_max_bytes",
        allowedValues: "a byte count from 1048576 to 8589934592"
    )
    public static let bufferBackGoalMs = LuxSettingKey<Int>.integer(
        "buffer.back_goal_ms",
        allowedValues: "whole milliseconds from 0 to 600000"
    )
    public static let bufferForwardGoalMs = LuxSettingKey<Int>.integer(
        "buffer.forward_goal_ms",
        allowedValues: "whole milliseconds from 1000 to 600000"
    )
    public static let bufferRebufferThresholdMs = LuxSettingKey<Int>.integer(
        "buffer.rebuffer_threshold_ms",
        allowedValues: "whole milliseconds from 0 to 60000"
    )
    public static let bufferStartThresholdMs = LuxSettingKey<Int>.integer(
        "buffer.start_threshold_ms",
        allowedValues: "whole milliseconds from 0 to 60000"
    )
    public static let bufferVideoMaxBytes = LuxSettingKey<Int>.integer(
        "buffer.video_max_bytes",
        allowedValues: "a byte count from 1048576 to 8589934592"
    )
    public static let dashLiveDefaultUtcTimingUrl = LuxSettingKey<String>.text(
        "dash.live.default_utc_timing_url",
        allowedValues: "any string"
    )
    public static let dashLiveStartDelayMs = LuxSettingKey<Int>.integer(
        "dash.live.start_delay_ms",
        allowedValues: "an integer from -1 to 3600000"
    )
    public static let dashLlChunkedAppend = LuxSettingKey<Bool>.boolean(
        "dash.ll.chunked_append",
        allowedValues: "true or false"
    )
    public static let dashLlEnabled = LuxSettingKey<Bool>.boolean(
        "dash.ll.enabled",
        allowedValues: "true or false"
    )
    public static let dashLlResyncEnabled = LuxSettingKey<Bool>.boolean(
        "dash.ll.resync.enabled",
        allowedValues: "true or false"
    )
    public static let dashLlUseServiceDescription = LuxSettingKey<Bool>.boolean(
        "dash.ll.use_service_description",
        allowedValues: "true or false"
    )
    public static let dashMpdMaxBytes = LuxSettingKey<Int>.integer(
        "dash.mpd.max_bytes",
        allowedValues: "a byte count from 65536 to 134217728"
    )
    public static let decodeBlocklistExtraDecoders = LuxSettingKey<[String]>.list(
        "decode.blocklist.extra_decoders",
        allowedValues: "a comma-separated list of strings"
    )
    public static let decodeBlocklistIgnoredEntries = LuxSettingKey<[String]>.list(
        "decode.blocklist.ignored_entries",
        allowedValues: "a comma-separated list of strings"
    )
    public static let decodeDroppedFramesMaxPercent = LuxSettingKey<Int>.integer(
        "decode.dropped_frames.max_percent",
        allowedValues: "an integer from 0 to 100"
    )
    public static let decodeDroppedFramesWindowMs = LuxSettingKey<Int>.integer(
        "decode.dropped_frames.window_ms",
        allowedValues: "whole milliseconds from 1 to 9223372036854775807"
    )
    public static let decodeFallbackEnabled = LuxSettingKey<Bool>.boolean(
        "decode.fallback.enabled",
        allowedValues: "true or false"
    )
    public static let decodePreferHardware = LuxSettingKey<LuxSettings.DecodePreferHardware>.enumeration(
        "decode.prefer_hardware",
        allowedValues: "one of: auto, always, never"
    )
    public static let decodeVideoPreferredDecoders = LuxSettingKey<[String]>.list(
        "decode.video.preferred_decoders",
        allowedValues: "a comma-separated list of strings"
    )
    public static let demuxMp4EditListsEnabled = LuxSettingKey<Bool>.boolean(
        "demux.mp4.edit_lists.enabled",
        allowedValues: "true or false"
    )
    public static let demuxTsProgramNumber = LuxSettingKey<Int>.integer(
        "demux.ts.program_number",
        allowedValues: "an integer from 0 to 65535"
    )
    public static let drmDistinctiveIdentifier = LuxSettingKey<LuxSettings.DrmDistinctiveIdentifier>.enumeration(
        "drm.distinctive_identifier",
        allowedValues: "one of: optional, required, not_allowed"
    )
    public static let drmHdcpMinimumVersion = LuxSettingKey<LuxSettings.DrmHdcpMinimumVersion>.enumeration(
        "drm.hdcp.minimum_version",
        allowedValues: "one of: none, hdcp_1_0, hdcp_1_1, hdcp_1_2, hdcp_1_3, hdcp_1_4, hdcp_2_0, hdcp_2_1, hdcp_2_2, hdcp_2_3"
    )
    public static let drmKeySystemPreference = LuxSettingKey<[String]>.list(
        "drm.key_system.preference",
        allowedValues: "a comma-separated list of strings"
    )
    public static let drmLicenseBodyTemplate = LuxSettingKey<String>.text(
        "drm.license.body_template",
        allowedValues: "any string"
    )
    public static let drmLicenseHeaders = LuxSettingKey<[String]>.list(
        "drm.license.headers",
        allowedValues: "a comma-separated list of strings"
    )
    public static let drmLicenseResponseJsonPath = LuxSettingKey<String>.text(
        "drm.license.response_json_path",
        allowedValues: "any string"
    )
    public static let drmLicenseTimeoutMs = LuxSettingKey<Int>.integer(
        "drm.license.timeout_ms",
        allowedValues: "whole milliseconds from 1000 to 120000"
    )
    public static let drmPersistentState = LuxSettingKey<LuxSettings.DrmPersistentState>.enumeration(
        "drm.persistent_state",
        allowedValues: "one of: optional, required, not_allowed"
    )
    public static let drmRobustnessAllowLower = LuxSettingKey<Bool>.boolean(
        "drm.robustness.allow_lower",
        allowedValues: "true or false"
    )
    public static let drmRobustnessAudio = LuxSettingKey<String>.text(
        "drm.robustness.audio",
        allowedValues: "any string"
    )
    public static let drmRobustnessVideo = LuxSettingKey<String>.text(
        "drm.robustness.video",
        allowedValues: "any string"
    )
    public static let drmServersComAppleFps = LuxSettingKey<String>.text(
        "drm.servers.com_apple_fps",
        allowedValues: "any string"
    )
    public static let drmServersOrgW3Clearkey = LuxSettingKey<String>.text(
        "drm.servers.org_w3_clearkey",
        allowedValues: "any string"
    )
    public static let engineThreadsDecoderMax = LuxSettingKey<Int>.integer(
        "engine.threads.decoder_max",
        allowedValues: "an integer from 0 to 2147483647"
    )
    public static let engineThreadsMaxWorkers = LuxSettingKey<Int>.integer(
        "engine.threads.max_workers",
        allowedValues: "an integer from 0 to 2147483647"
    )
    public static let hlsKeysAllowInsecureKeyUri = LuxSettingKey<Bool>.boolean(
        "hls.keys.allow_insecure_key_uri",
        allowedValues: "true or false"
    )
    public static let hlsLiveStalePlaylistFailover = LuxSettingKey<Bool>.boolean(
        "hls.live.stale_playlist_failover",
        allowedValues: "true or false"
    )
    public static let hlsLiveStartOffsetMs = LuxSettingKey<Int>.integer(
        "hls.live.start_offset_ms",
        allowedValues: "an integer from -1 to 3600000"
    )
    public static let hlsLlBlockingReload = LuxSettingKey<Bool>.boolean(
        "hls.ll.blocking_reload",
        allowedValues: "true or false"
    )
    public static let hlsLlBlockingReloadTimeoutFactor = LuxSettingKey<Double>.number(
        "hls.ll.blocking_reload_timeout_factor",
        allowedValues: "a finite number from 1 to 6"
    )
    public static let hlsLlDeltaUpdates = LuxSettingKey<Bool>.boolean(
        "hls.ll.delta_updates",
        allowedValues: "true or false"
    )
    public static let hlsLlEnabled = LuxSettingKey<Bool>.boolean(
        "hls.ll.enabled",
        allowedValues: "true or false"
    )
    public static let hlsLlPreloadHints = LuxSettingKey<Bool>.boolean(
        "hls.ll.preload_hints",
        allowedValues: "true or false"
    )
    public static let hlsLlUseRenditionReports = LuxSettingKey<Bool>.boolean(
        "hls.ll.use_rendition_reports",
        allowedValues: "true or false"
    )
    public static let hlsParserStrict = LuxSettingKey<Bool>.boolean(
        "hls.parser.strict",
        allowedValues: "true or false"
    )
    public static let liveBehindWindowRecovery = LuxSettingKey<LuxSettings.LiveBehindWindowRecovery>.enumeration(
        "live.behind_window.recovery",
        allowedValues: "one of: seek_to_window_start, seek_to_live, error"
    )
    public static let liveCatchupMaxRatePercent = LuxSettingKey<Int>.integer(
        "live.catchup.max_rate_percent",
        allowedValues: "an integer from 100 to 200"
    )
    public static let liveCatchupMinRatePercent = LuxSettingKey<Int>.integer(
        "live.catchup.min_rate_percent",
        allowedValues: "an integer from 50 to 100"
    )
    public static let liveClockSyncSource = LuxSettingKey<LuxSettings.LiveClockSyncSource>.enumeration(
        "live.clock_sync.source",
        allowedValues: "one of: auto, manifest, http_date, device"
    )
    public static let liveDvrEnabled = LuxSettingKey<Bool>.boolean(
        "live.dvr.enabled",
        allowedValues: "true or false"
    )
    public static let liveLowLatencyEnabled = LuxSettingKey<Bool>.boolean(
        "live.low_latency.enabled",
        allowedValues: "true or false"
    )
    public static let liveMaxLatencyMs = LuxSettingKey<Int>.integer(
        "live.max_latency_ms",
        allowedValues: "whole milliseconds from 500 to 120000"
    )
    public static let liveMinLatencyMs = LuxSettingKey<Int>.integer(
        "live.min_latency_ms",
        allowedValues: "whole milliseconds from 500 to 120000"
    )
    public static let liveSeekToLiveThresholdMs = LuxSettingKey<Int>.integer(
        "live.seek_to_live_threshold_ms",
        allowedValues: "whole milliseconds from 0 to 60000"
    )
    public static let liveTargetLatencyMs = LuxSettingKey<Int>.integer(
        "live.target_latency_ms",
        allowedValues: "whole milliseconds from 500 to 120000"
    )
    public static let networkCmcdContentId = LuxSettingKey<String>.text(
        "network.cmcd.content_id",
        allowedValues: "any string"
    )
    public static let networkCmcdEnabled = LuxSettingKey<Bool>.boolean(
        "network.cmcd.enabled",
        allowedValues: "true or false"
    )
    public static let networkCmcdMode = LuxSettingKey<LuxSettings.NetworkCmcdMode>.enumeration(
        "network.cmcd.mode",
        allowedValues: "one of: header, query"
    )
    public static let networkCmsdEnabled = LuxSettingKey<Bool>.boolean(
        "network.cmsd.enabled",
        allowedValues: "true or false"
    )
    public static let networkHttpAllowHttpsToHttpRedirect = LuxSettingKey<Bool>.boolean(
        "network.http.allow_https_to_http_redirect",
        allowedValues: "true or false"
    )
    public static let networkHttpAllowsConstrainedNetworkAccess = LuxSettingKey<Bool>.boolean(
        "network.http.allows_constrained_network_access",
        allowedValues: "true or false"
    )
    public static let networkHttpAllowsExpensiveNetworkAccess = LuxSettingKey<Bool>.boolean(
        "network.http.allows_expensive_network_access",
        allowedValues: "true or false"
    )
    public static let networkHttpAssumeHttp3Capable = LuxSettingKey<Bool>.boolean(
        "network.http.assume_http3_capable",
        allowedValues: "true or false"
    )
    public static let networkHttpConnectTimeoutMs = LuxSettingKey<Int>.integer(
        "network.http.connect_timeout_ms",
        allowedValues: "whole milliseconds from 1000 to 60000"
    )
    public static let networkHttpMaxRedirects = LuxSettingKey<Int>.integer(
        "network.http.max_redirects",
        allowedValues: "an integer from 0 to 20"
    )
    public static let networkHttpReadTimeoutMs = LuxSettingKey<Int>.integer(
        "network.http.read_timeout_ms",
        allowedValues: "whole milliseconds from 1000 to 120000"
    )
    public static let networkHttpUserAgent = LuxSettingKey<String>.text(
        "network.http.user_agent",
        allowedValues: "any string"
    )
    public static let networkPathwayExclusionMs = LuxSettingKey<Int>.integer(
        "network.pathway_exclusion_ms",
        allowedValues: "whole milliseconds from 0 to 9223372036854775807"
    )
    public static let networkProtocolClockRecovery = LuxSettingKey<LuxSettings.NetworkProtocolClockRecovery>.enumeration(
        "network.protocol.clock_recovery",
        allowedValues: "one of: auto, pcr, rtcp, none"
    )
    public static let networkProtocolJitterBufferMs = LuxSettingKey<Int>.integer(
        "network.protocol.jitter_buffer_ms",
        allowedValues: "whole milliseconds from 0 to 5000"
    )
    public static let networkProtocolReconnectBackoffMs = LuxSettingKey<Int>.integer(
        "network.protocol.reconnect.backoff_ms",
        allowedValues: "whole milliseconds from 100 to 60000"
    )
    public static let networkProtocolReconnectMaxAttempts = LuxSettingKey<Int>.integer(
        "network.protocol.reconnect.max_attempts",
        allowedValues: "an integer from 0 to 100"
    )
    public static let networkRetryInitialBackoffMs = LuxSettingKey<Int>.integer(
        "network.retry.initial_backoff_ms",
        allowedValues: "whole milliseconds from 0 to 9223372036854775807"
    )
    public static let networkRetryMaxAttempts = LuxSettingKey<Int>.integer(
        "network.retry.max_attempts",
        allowedValues: "an integer from 0 to 2147483647"
    )
    public static let networkRetryMaxBackoffMs = LuxSettingKey<Int>.integer(
        "network.retry.max_backoff_ms",
        allowedValues: "whole milliseconds from 0 to 9223372036854775807"
    )
    public static let networkRtmpConnectTimeoutMs = LuxSettingKey<Int>.integer(
        "network.rtmp.connect_timeout_ms",
        allowedValues: "whole milliseconds from 1000 to 60000"
    )
    public static let networkRtspTransport = LuxSettingKey<LuxSettings.NetworkRtspTransport>.enumeration(
        "network.rtsp.transport",
        allowedValues: "one of: auto, udp, tcp"
    )
    public static let networkRtspUdpFallbackTimeoutMs = LuxSettingKey<Int>.integer(
        "network.rtsp.udp_fallback_timeout_ms",
        allowedValues: "whole milliseconds from 500 to 30000"
    )
    public static let networkSrtConnectTimeoutMs = LuxSettingKey<Int>.integer(
        "network.srt.connect_timeout_ms",
        allowedValues: "whole milliseconds from 100 to 60000"
    )
    public static let networkSrtLatencyMs = LuxSettingKey<Int>.integer(
        "network.srt.latency_ms",
        allowedValues: "whole milliseconds from 20 to 8000"
    )
    public static let networkSrtMode = LuxSettingKey<LuxSettings.NetworkSrtMode>.enumeration(
        "network.srt.mode",
        allowedValues: "one of: caller, listener, rendezvous"
    )
    public static let networkSrtPbkeylen = LuxSettingKey<LuxSettings.NetworkSrtPbkeylen>.enumeration(
        "network.srt.pbkeylen",
        allowedValues: "one of: 0, 16, 24, 32"
    )
    public static let networkSrtStreamid = LuxSettingKey<String>.text(
        "network.srt.streamid",
        allowedValues: "a string of up to 512 bytes"
    )
    public static let networkUdpMulticastSourceFilter = LuxSettingKey<String>.text(
        "network.udp.multicast.source_filter",
        allowedValues: "any string"
    )
    public static let networkUdpMulticastInterface = LuxSettingKey<String>.text(
        "network.udp.multicast_interface",
        allowedValues: "any string"
    )
    public static let networkUdpReceiveBufferBytes = LuxSettingKey<Int>.integer(
        "network.udp.receive_buffer_bytes",
        allowedValues: "a byte count from 65536 to 67108864"
    )
    public static let observabilityLogCategories = LuxSettingKey<[String]>.list(
        "observability.log.categories",
        allowedValues: "a comma-separated list of: net, manifest, abr, buffer, demux, decode, render, audio, text, ads, drm, settings, player, port"
    )
    public static let observabilityLogLevel = LuxSettingKey<LuxSettings.ObservabilityLogLevel>.enumeration(
        "observability.log.level",
        allowedValues: "one of: verbose, debug, info, warning, error"
    )
    public static let observabilityTraceCategories = LuxSettingKey<[String]>.list(
        "observability.trace.categories",
        allowedValues: "a comma-separated list of: net, manifest, abr, buffer, demux, decode, render, audio, text, ads, drm, settings, player, port"
    )
    public static let perfLowMemoryMaxVideoHeight = LuxSettingKey<Int>.integer(
        "perf.low_memory.max_video_height",
        allowedValues: "an integer from 240 to 2160"
    )
    public static let perfProfile = LuxSettingKey<LuxSettings.PerfProfile>.enumeration(
        "perf.profile",
        allowedValues: "one of: auto, standard, low_memory"
    )
    public static let playbackDisplayMatchDynamicRange = LuxSettingKey<Bool>.boolean(
        "playback.display.match_dynamic_range",
        allowedValues: "true or false"
    )
    public static let playbackDisplayRateMatch = LuxSettingKey<LuxSettings.PlaybackDisplayRateMatch>.enumeration(
        "playback.display.rate_match",
        allowedValues: "one of: off, seamless, always"
    )
    public static let playbackEnqueueAheadMs = LuxSettingKey<Int>.integer(
        "playback.enqueue_ahead_ms",
        allowedValues: "an integer from 100 to 5000"
    )
    public static let playbackPath = LuxSettingKey<LuxSettings.PlaybackPath>.enumeration(
        "playback.path",
        allowedValues: "one of: auto, pipeline, avplayer"
    )
    public static let playbackPreservesPitch = LuxSettingKey<Bool>.boolean(
        "playback.preserves_pitch",
        allowedValues: "true or false"
    )
    public static let playbackRateMax = LuxSettingKey<Double>.number(
        "playback.rate.max",
        allowedValues: "a finite number from 0.25 to 4"
    )
    public static let playbackRateMin = LuxSettingKey<Double>.number(
        "playback.rate.min",
        allowedValues: "a finite number from 0.25 to 4"
    )
    public static let playbackSeekDefaultMode = LuxSettingKey<LuxSettings.PlaybackSeekDefaultMode>.enumeration(
        "playback.seek.default_mode",
        allowedValues: "one of: accurate, fast"
    )
    public static let playbackSeekFastModeSnap = LuxSettingKey<LuxSettings.PlaybackSeekFastModeSnap>.enumeration(
        "playback.seek.fast_mode_snap",
        allowedValues: "one of: previous, nearest"
    )
    public static let playbackSyncAudioOffsetMs = LuxSettingKey<Int>.integer(
        "playback.sync.audio_offset_ms",
        allowedValues: "an integer from -10000 to 10000"
    )
    public static let playbackSyncFrameDropLatenessPercent = LuxSettingKey<Int>.integer(
        "playback.sync.frame_drop_lateness_percent",
        allowedValues: "an integer from 0 to 1000"
    )
    public static let playbackSyncKeyframeSkipLagMs = LuxSettingKey<Int>.integer(
        "playback.sync.keyframe_skip_lag_ms",
        allowedValues: "whole milliseconds from 1 to 9223372036854775807"
    )
    public static let playerEventsTimeupdateIntervalMs = LuxSettingKey<Int>.integer(
        "player.events.timeupdate_interval_ms",
        allowedValues: "whole milliseconds from 15 to 250"
    )
    public static let qoeEnabled = LuxSettingKey<Bool>.boolean(
        "qoe.enabled",
        allowedValues: "true or false"
    )
    public static let qoeSnapshotIntervalMs = LuxSettingKey<Int>.integer(
        "qoe.snapshot_interval_ms",
        allowedValues: "an integer from 100 to 60000"
    )
    public static let sourceProbeMaxBytes = LuxSettingKey<Int>.integer(
        "source.probe.max_bytes",
        allowedValues: "a byte count from 4096 to 16777216"
    )
    public static let sourceReadAheadBytes = LuxSettingKey<Int>.integer(
        "source.read_ahead_bytes",
        allowedValues: "a byte count from 65536 to 67108864"
    )
    public static let sourceTypeHint = LuxSettingKey<String>.text(
        "source.type_hint",
        allowedValues: "any string"
    )
    public static let streamingContentSteeringEnabled = LuxSettingKey<Bool>.boolean(
        "streaming.content_steering.enabled",
        allowedValues: "true or false"
    )
    public static let streamingFailoverEnabled = LuxSettingKey<Bool>.boolean(
        "streaming.failover.enabled",
        allowedValues: "true or false"
    )
    public static let textAssEnabled = LuxSettingKey<Bool>.boolean(
        "text.ass.enabled",
        allowedValues: "true or false"
    )
    public static let textAutoSelect = LuxSettingKey<LuxSettings.TextAutoSelect>.enumeration(
        "text.auto_select",
        allowedValues: "one of: none, forced, preferred_language"
    )
    public static let textBackgroundColour = LuxSettingKey<String>.text(
        "text.background_colour",
        allowedValues: "a colour in #RRGGBB form"
    )
    public static let textBackgroundOpacityPercent = LuxSettingKey<Int>.integer(
        "text.background_opacity_percent",
        allowedValues: "an integer from 0 to 100"
    )
    public static let textCea608DefaultChannel = LuxSettingKey<LuxSettings.TextCea608DefaultChannel>.enumeration(
        "text.cea608.default_channel",
        allowedValues: "one of: cc1, cc2, cc3, cc4"
    )
    public static let textCea708PreferOver608 = LuxSettingKey<Bool>.boolean(
        "text.cea708.prefer_over_608",
        allowedValues: "true or false"
    )
    public static let textCharsetAutoDetect = LuxSettingKey<Bool>.boolean(
        "text.charset.auto_detect",
        allowedValues: "true or false"
    )
    public static let textCueMemoryBudgetKb = LuxSettingKey<Int>.integer(
        "text.cue_memory_budget_kb",
        allowedValues: "an integer from 64 to 65536"
    )
    public static let textEdge = LuxSettingKey<LuxSettings.TextEdge>.enumeration(
        "text.edge",
        allowedValues: "one of: none, raised, depressed, uniform, drop_shadow"
    )
    public static let textEnabled = LuxSettingKey<Bool>.boolean(
        "text.enabled",
        allowedValues: "true or false"
    )
    public static let textFollowSystemPreference = LuxSettingKey<Bool>.boolean(
        "text.follow_system_preference",
        allowedValues: "true or false"
    )
    public static let textFontFamily = LuxSettingKey<LuxSettings.TextFontFamily>.enumeration(
        "text.font_family",
        allowedValues: "one of: default, monospace_serif, proportional_serif, monospace_sans, proportional_sans, casual, cursive, small_caps"
    )
    public static let textFontSizePercent = LuxSettingKey<Int>.integer(
        "text.font_size_percent",
        allowedValues: "an integer from 25 to 400"
    )
    public static let textLayoutAvoidControls = LuxSettingKey<Bool>.boolean(
        "text.layout.avoid_controls",
        allowedValues: "true or false"
    )
    public static let textLayoutSafeAreaPercent = LuxSettingKey<Int>.integer(
        "text.layout.safe_area_percent",
        allowedValues: "an integer from 80 to 100"
    )
    public static let textPositionOffsetPercent = LuxSettingKey<Int>.integer(
        "text.position_offset_percent",
        allowedValues: "an integer from -50 to 50"
    )
    public static let textSideloadAutoDiscover = LuxSettingKey<Bool>.boolean(
        "text.sideload.auto_discover",
        allowedValues: "true or false"
    )
    public static let textSideloadMaxBytes = LuxSettingKey<Int>.integer(
        "text.sideload.max_bytes",
        allowedValues: "an integer from 65536 to 104857600"
    )
    public static let textSrtFallbackEncoding = LuxSettingKey<String>.text(
        "text.srt.fallback_encoding",
        allowedValues: "any string"
    )
    public static let textStyleSource = LuxSettingKey<LuxSettings.TextStyleSource>.enumeration(
        "text.style_source",
        allowedValues: "one of: settings, platform"
    )
    public static let textTextColour = LuxSettingKey<String>.text(
        "text.text_colour",
        allowedValues: "a colour in #RRGGBB form"
    )
    public static let textTextOpacityPercent = LuxSettingKey<Int>.integer(
        "text.text_opacity_percent",
        allowedValues: "an integer from 0 to 100"
    )
    public static let textTtmlMaxDocumentBytes = LuxSettingKey<Int>.integer(
        "text.ttml.max_document_bytes",
        allowedValues: "an integer from 65536 to 33554432"
    )
    public static let textWebvttEnableStyleBlocks = LuxSettingKey<Bool>.boolean(
        "text.webvtt.enable_style_blocks",
        allowedValues: "true or false"
    )
    public static let textWebvttMaxCueTextBytes = LuxSettingKey<Int>.integer(
        "text.webvtt.max_cue_text_bytes",
        allowedValues: "an integer from 1024 to 1048576"
    )
    public static let textWindowColour = LuxSettingKey<String>.text(
        "text.window_colour",
        allowedValues: "a colour in #RRGGBB form"
    )
    public static let textWindowOpacityPercent = LuxSettingKey<Int>.integer(
        "text.window_opacity_percent",
        allowedValues: "an integer from 0 to 100"
    )
    public static let tracksAudioPreferDescriptions = LuxSettingKey<Bool>.boolean(
        "tracks.audio.prefer_descriptions",
        allowedValues: "true or false"
    )
    public static let tracksAudioPreferredLanguages = LuxSettingKey<[String]>.list(
        "tracks.audio.preferred_languages",
        allowedValues: "a comma-separated list of strings"
    )
    public static let uiControlsAutoHideMs = LuxSettingKey<Int>.integer(
        "ui.controls.auto_hide_ms",
        allowedValues: "whole milliseconds from 1 to 9223372036854775807"
    )
    public static let uiControlsHidden = LuxSettingKey<[String]>.list(
        "ui.controls.hidden",
        allowedValues: "a comma-separated list of strings"
    )
    public static let uiControlsIdle = LuxSettingKey<LuxSettings.UiControlsIdle>.enumeration(
        "ui.controls.idle",
        allowedValues: "one of: hidden, progress"
    )
    public static let uiControlsOrder = LuxSettingKey<[String]>.list(
        "ui.controls.order",
        allowedValues: "a comma-separated list of strings"
    )
    public static let uiControlsRtlLayout = LuxSettingKey<LuxSettings.UiControlsRtlLayout>.enumeration(
        "ui.controls.rtl_layout",
        allowedValues: "one of: mirror, menus-only"
    )
    public static let uiControlsSeekStepMs = LuxSettingKey<Int>.integer(
        "ui.controls.seek_step_ms",
        allowedValues: "whole milliseconds from 1 to 9223372036854775807"
    )
    public static let uiControlsVolumeStep = LuxSettingKey<Double>.number(
        "ui.controls.volume_step",
        allowedValues: "a finite number from 0 to 1"
    )
    public static let uiDoubleTapSeekDevices = LuxSettingKey<[String]>.list(
        "ui.double_tap_seek.devices",
        allowedValues: "a comma-separated list of: touch, phone, tablet, desktop, tv"
    )
    public static let uiDoubleTapSeekEnabled = LuxSettingKey<Bool>.boolean(
        "ui.double_tap_seek.enabled",
        allowedValues: "true or false"
    )
    public static let uiLayoutDesktop = LuxSettingKey<String>.text(
        "ui.layout.desktop",
        allowedValues: "any string"
    )
    public static let uiLayoutMobile = LuxSettingKey<String>.text(
        "ui.layout.mobile",
        allowedValues: "any string"
    )
    public static let uiLayoutTv = LuxSettingKey<String>.text(
        "ui.layout.tv",
        allowedValues: "any string"
    )
    public static let uiNowPlayingEnabled = LuxSettingKey<Bool>.boolean(
        "ui.now_playing.enabled",
        allowedValues: "true or false"
    )
    public static let uiPipAutoEnter = LuxSettingKey<Bool>.boolean(
        "ui.pip.auto_enter",
        allowedValues: "true or false"
    )
    public static let uiPipEnabled = LuxSettingKey<Bool>.boolean(
        "ui.pip.enabled",
        allowedValues: "true or false"
    )
    public static let uiPipMirrorCaptions = LuxSettingKey<Bool>.boolean(
        "ui.pip.mirror_captions",
        allowedValues: "true or false"
    )
    public static let uiProgressKnob = LuxSettingKey<LuxSettings.UiProgressKnob>.enumeration(
        "ui.progress.knob",
        allowedValues: "one of: always, awake, never"
    )
    public static let uiProgressPreview = LuxSettingKey<LuxSettings.UiProgressPreview>.enumeration(
        "ui.progress.preview",
        allowedValues: "one of: none, time, thumbnail"
    )
    public static let uiProgressProximityPx = LuxSettingKey<Int>.integer(
        "ui.progress.proximity_px",
        allowedValues: "an integer from 0 to 512"
    )
    public static let uiProgressRest = LuxSettingKey<LuxSettings.UiProgressRest>.enumeration(
        "ui.progress.rest",
        allowedValues: "one of: hidden, line, buffered"
    )
    public static let uiProgressSegments = LuxSettingKey<LuxSettings.UiProgressSegments>.enumeration(
        "ui.progress.segments",
        allowedValues: "one of: none, chapters"
    )
    public static let uiProgressWake = LuxSettingKey<LuxSettings.UiProgressWake>.enumeration(
        "ui.progress.wake",
        allowedValues: "one of: always, hover, proximity"
    )
    public static let uiSizeAspectRatio = LuxSettingKey<String>.text(
        "ui.size.aspect_ratio",
        allowedValues: "two integers from 1 to 10000 separated by a colon"
    )
    public static let uiSizeDynamicFollowAds = LuxSettingKey<Bool>.boolean(
        "ui.size.dynamic.follow_ads",
        allowedValues: "true or false"
    )
    public static let uiSizeDynamicMaxAspectRatio = LuxSettingKey<String>.text(
        "ui.size.dynamic.max_aspect_ratio",
        allowedValues: "an empty string or two integers from 1 to 10000 separated by a colon"
    )
    public static let uiSizeDynamicMinAspectRatio = LuxSettingKey<String>.text(
        "ui.size.dynamic.min_aspect_ratio",
        allowedValues: "an empty string or two integers from 1 to 10000 separated by a colon"
    )
    public static let uiSizeMode = LuxSettingKey<LuxSettings.UiSizeMode>.enumeration(
        "ui.size.mode",
        allowedValues: "one of: fixed, dynamic"
    )
    public static let uiSpinnerDelayMs = LuxSettingKey<Int>.integer(
        "ui.spinner.delay_ms",
        allowedValues: "whole milliseconds from 0 to 9223372036854775807"
    )
    public static let uiSurfaceGlassEnabled = LuxSettingKey<Bool>.boolean(
        "ui.surface.glass.enabled",
        allowedValues: "true or false"
    )
    public static let uiThemeId = LuxSettingKey<String>.text(
        "ui.theme.id",
        allowedValues: "any string"
    )
    public static let uiThemeOptions = LuxSettingKey<[String]>.list(
        "ui.theme.options",
        allowedValues: "a comma-separated list of strings"
    )
    public static let uiThemePublishers = LuxSettingKey<[String]>.list(
        "ui.theme.publishers",
        allowedValues: "a comma-separated list of strings"
    )
    public static let uiThemeSignature = LuxSettingKey<LuxSettings.UiThemeSignature>.enumeration(
        "ui.theme.signature",
        allowedValues: "one of: optional, required"
    )
    public static let uiThemeTrustMaxAgeDays = LuxSettingKey<Int>.integer(
        "ui.theme.trust.max_age_days",
        allowedValues: "an integer from 0 to 9223372036854775807"
    )
    public static let uiThemeTrustUpdateUrl = LuxSettingKey<String>.text(
        "ui.theme.trust.update_url",
        allowedValues: "any string"
    )
    public static let uiTimeMode = LuxSettingKey<LuxSettings.UiTimeMode>.enumeration(
        "ui.time.mode",
        allowedValues: "one of: elapsed_total, elapsed_remaining, split_total, split_remaining, remaining"
    )
    public static let uiTimeToggle = LuxSettingKey<[String]>.list(
        "ui.time.toggle",
        allowedValues: "a comma-separated list of strings"
    )
    public static let uiTvSeekStepMs = LuxSettingKey<Int>.integer(
        "ui.tv.seek_step_ms",
        allowedValues: "whole milliseconds from 1000 to 60000"
    )
    public static let uiVideoFillColor = LuxSettingKey<String>.text(
        "ui.video.fill.color",
        allowedValues: "any string"
    )
    public static let uiVideoFit = LuxSettingKey<LuxSettings.UiVideoFit>.enumeration(
        "ui.video.fit",
        allowedValues: "one of: contain, cover, stretch"
    )
}
