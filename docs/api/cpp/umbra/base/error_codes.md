\var umbra::base::ErrorCode::kNetworkTimeout
`LUX-1001`: Network request timed out.

Category network, default severity recoverable, retryable, canonical code `Unavailable`, MediaError 2.

\var umbra::base::ErrorCode::kNetworkAccessDenied
`LUX-1002`: Network request denied.

Category network, default severity fatal, not retryable, canonical code `PermissionDenied`, MediaError 2.

\var umbra::base::ErrorCode::kNetworkRequestFailed
`LUX-1003`: Network request failed.

Category network, default severity fatal, not retryable, canonical code `Unavailable`, MediaError 2.

\var umbra::base::ErrorCode::kNetworkSchemeUnsupported
`LUX-1004`: URL scheme is not supported.

Category network, default severity fatal, not retryable, canonical code `Unimplemented`, MediaError 4.

\var umbra::base::ErrorCode::kNetworkUrlInvalid
`LUX-1005`: URL is invalid.

Category network, default severity fatal, not retryable, canonical code `InvalidArgument`, MediaError 4.

\var umbra::base::ErrorCode::kSourceNotFound
`LUX-1006`: Source does not exist.

Category network, default severity fatal, not retryable, canonical code `NotFound`, MediaError 4.

\var umbra::base::ErrorCode::kSourceAccessDenied
`LUX-1007`: Source cannot be read with the available permissions.

Category network, default severity fatal, not retryable, canonical code `PermissionDenied`, MediaError 4.

\var umbra::base::ErrorCode::kSourceNotReadable
`LUX-1008`: Source is not a readable file.

Category network, default severity fatal, not retryable, canonical code `InvalidArgument`, MediaError 4.

\var umbra::base::ErrorCode::kSourceReadFailed
`LUX-1009`: Reading the source failed.

Category network, default severity recoverable, not retryable, canonical code `Unavailable`, MediaError 2.

\var umbra::base::ErrorCode::kNetworkServerError
`LUX-1010`: Server is temporarily unable to serve the request.

Category network, default severity recoverable, retryable, canonical code `Unavailable`, MediaError 2.

\var umbra::base::ErrorCode::kNetworkTlsFailed
`LUX-1011`: TLS connection could not be established or verified.

Category network, default severity fatal, not retryable, canonical code `Unavailable`, MediaError 2.

\var umbra::base::ErrorCode::kNetworkRedirectRefused
`LUX-1012`: Redirect was refused or exceeded the limit.

Category network, default severity fatal, not retryable, canonical code `FailedPrecondition`, MediaError 2.

\var umbra::base::ErrorCode::kNetworkRangeUnsatisfiable
`LUX-1013`: Server cannot satisfy the requested byte range.

Category network, default severity fatal, not retryable, canonical code `OutOfRange`, MediaError 2.

\var umbra::base::ErrorCode::kNetworkTlsPostQuantumRequired
`LUX-1014`: TLS peer cannot negotiate the required post-quantum key exchange.

Category network, default severity fatal, not retryable, canonical code `FailedPrecondition`, MediaError 2.

\var umbra::base::ErrorCode::kManifestInvalid
`LUX-2001`: Manifest is invalid.

Category manifest, default severity fatal, not retryable, canonical code `InvalidArgument`, MediaError 4.

\var umbra::base::ErrorCode::kMediaCorrupt
`LUX-3001`: Media data is corrupt.

Category demux, default severity fatal, not retryable, canonical code `DataLoss`, MediaError 3.

\var umbra::base::ErrorCode::kSourceTypeUnsupported
`LUX-3002`: Source type is not supported.

Category demux, default severity fatal, not retryable, canonical code `Unimplemented`, MediaError 4.

\var umbra::base::ErrorCode::kCodecUnsupported
`LUX-4001`: Codec is unsupported.

Category decode, default severity fatal, not retryable, canonical code `Unimplemented`, MediaError 4.

\var umbra::base::ErrorCode::kDecoderFallback
`LUX-4002`: Decoder requires a fallback.

Category decode, default severity degraded, not retryable, canonical code `FailedPrecondition`, MediaError 3.

\var umbra::base::ErrorCode::kDecoderInitializationFailed
`LUX-4003`: Video decoder failed to initialize.

Category decode, default severity fatal, not retryable, canonical code `Internal`, MediaError 3.

\var umbra::base::ErrorCode::kCapabilityChanged
`LUX-4004`: Decoder or output capability changed during playback.

Category decode, default severity degraded, retryable, canonical code `Unavailable`, MediaError 3.

\var umbra::base::ErrorCode::kDrmLicenseDenied
`LUX-5001`: DRM licence denied.

Category drm, default severity fatal, not retryable, canonical code `PermissionDenied`, MediaError 3.

\var umbra::base::ErrorCode::kDrmConfigurationUnsupported
`LUX-5002`: DRM configuration is unsupported.

Category drm, default severity fatal, not retryable, canonical code `FailedPrecondition`, MediaError 3.

\var umbra::base::ErrorCode::kDrmSessionInvalidState
`LUX-5003`: DRM session operation is invalid in the current state.

Category drm, default severity fatal, not retryable, canonical code `FailedPrecondition`, MediaError 3.

\var umbra::base::ErrorCode::kDrmBackendFailure
`LUX-5004`: DRM backend failed without an error detail.

Category drm, default severity fatal, not retryable, canonical code `Internal`, MediaError 3.

\var umbra::base::ErrorCode::kDrmBackendOperationFailed
`LUX-5005`: DRM backend operation failed.

Category drm, default severity fatal, not retryable, canonical code `Internal`, MediaError 3.

\var umbra::base::ErrorCode::kTextInvalid
`LUX-6001`: Caption data is invalid.

Category text, default severity degraded, not retryable, canonical code `InvalidArgument`, MediaError 3.

\var umbra::base::ErrorCode::kAdsUnavailable
`LUX-7001`: Ad source is unavailable.

Category ads, default severity degraded, not retryable, canonical code `Unavailable`, MediaError 2.

\var umbra::base::ErrorCode::kSettingsInvalid
`LUX-8001`: Setting value is invalid.

Category player, default severity fatal, not retryable, canonical code `InvalidArgument`, MediaError 4.

\var umbra::base::ErrorCode::kPlayerCancelled
`LUX-8002`: Player operation cancelled.

Category player, default severity recoverable, not retryable, canonical code `Cancelled`, MediaError 1.

\var umbra::base::ErrorCode::kPlayerInternal
`LUX-8003`: Player invariant failed.

Category player, default severity fatal, not retryable, canonical code `Internal`, MediaError 3.
