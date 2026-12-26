# Data sources and the URL resolver

This page documents the layer that [ADR-0026](../adr/0026-network-stack-and-http-transport.md) and
[ADR-0027](../adr/0027-protocol-scope-and-url-resolution.md) decide and #73 builds: how Umbra reads bytes from
anywhere and how a URL becomes a source. The HTTP byte stream (#75), the `file` byte stream (#74) and the
manifest parsers (#76 onward) build on it. `Player::Create` registers the active
port's providers and uses this resolver on every `set_src()`. The port-side interfaces are in the
[port contract](port-contract.md#network-and-stream-providers); everything here is engine-internal, in
`umbra/source/internal_include/umbra/source/` (not installed), as the `umbra::source` target.

Every class here lives on **one sequence**, normally Umbra's network sequence (ADR-0015), and nothing blocks
it. Port callbacks may arrive on any platform thread; the in-tree receiver posts them to that sequence before
they reach any class below, so these classes never see another thread.

## URLs

`UrlReference` implements the RFC 3986 grammar and §5 reference resolution. HLS and DASH parsers resolve
relative references with the same code.

| Function | Behaviour |
|----------|-----------|
| `UrlReference::Parse` | Any URI reference, absolute or relative. The scheme and host are lower-cased; everything else is kept as written. An absent query or fragment is distinct from an empty one. |
| `UrlReference::ParseAbsolute` | The same, but a scheme is required. |
| `ResolveReference(base, reference)` | RFC 3986 §5.2 with the strict rule for a reference that has a scheme. The base must be absolute; its fragment is ignored. |
| `RemoveDotSegments` | RFC 3986 §5.2.4. |
| `ToString` | Serialises a reference. A path that starts with `//` and has no authority is printed as `/.//…`, so the text parses back to the same reference. |
| `Origin`, `PathExtension`, `WithoutUserInfo` | Helpers for credentials and type detection. |

The parser fails fast with `kInvalidArgument` on a control character, a space, a byte above 0x7F or any of
``"<>\^`{|}``, a malformed percent escape, a malformed scheme, host, IP literal or port, and a port above 65535.
Callers percent-encode such characters. The last `@` in the authority ends the user information, as cameras
need. The RFC 3986 §5.4 normal and abnormal examples run as unit tests, and `url_parser_fuzzer` checks that
parsing and printing are stable, that resolution of any base and reference succeeds and leaves no `.` or `..`
segment.

## Scheme registry

`SchemeRegistry` maps each scheme to the provider that the active port registered. `RegisterFrom` reads a port's
`StreamProviderCatalogue`; `RegisterByteStream` and `RegisterElementaryStream` register one provider.
Schemes are lower case and compare case-insensitively. Registration is all or nothing: an empty provider, an
invalid scheme or a scheme that already has a provider fails with `kInvalidArgument` or `kAlreadyExists` and
changes nothing. `http`, `https` and `file` are not special: the HTTP byte stream and the port's `file` provider register like
any other, and the
web port registers only `http` and `https`.

## Resolution

`SourceResolver::Resolve(url, options)` runs once per `load()` and does no I/O:

1. Parse an absolute URL. Failure gives `NetworkUrlInvalid` (1005).
2. Handle user information. By default `user:pass@` is percent-decoded into a `penumbra::Credential` for the
   URL's origin and stripped, so the resolved URL, every log and every error only ever contain the stripped URL.
   With `UserInfoPolicy::kReject`, which the web port uses, the URL fails with `NetworkUrlInvalid` and a message
   that points to the credential callback.
3. Find the scheme's provider. A scheme without one fails with `NetworkSchemeUnsupported` (1004), whose message
   and context name the scheme and the platform (`ResolveOptions::platform`), for example
   `srt://` on desktop before #230 registers a provider.
4. Reject SubRip. `srt://` always selects the SRT provider. A `.srt` path over `http`, `https` or `file`
   is a SubRip subtitle file, valid only as a text track (#134), and fails with `SourceTypeUnsupported` (3002)
   and a message that points to text tracks. An explicit type hint skips this check, because an explicit
   type is authoritative.
5. Extract protocol options (`srt://` only, see [SRT URL options](#srt-url-options)). A parameter that cannot
   become a valid setting fails with `SettingsInvalid` before any provider opens a connection.

The result, `ResolvedSource`, carries the stripped URL, the provider kind (`ByteStream` or `ElementaryStream`),
the provider, the credential, the per-source options and the explicit type. `ParseTypeHint` converts the `source.type_hint` setting
(empty or `auto` to detect, otherwise a type name). All three new codes map to `MEDIA_ERR_SRC_NOT_SUPPORTED` (4) and carry an ADR-0018
`ErrorDetail` that the redactor has already processed.

`CredentialProvider` is the interface for the integrator's credential callback: it receives a
`CredentialChallenge` (origin, authentication scheme, realm) and answers asynchronously with an optional
credential. Credentials live in memory only. The HTTP byte stream answers `401` challenges through it
([HTTP sources](#http-sources)); RTSP challenges belong to #232.

## SRT URL options

An `srt://` URL may carry libsrt's query parameters, as ADR-0027 requires. The resolver reads them only for the
`srt` scheme. The query of an `http`, `https`, `file`, `rtsp` or `udp` URL belongs to the server and is never
interpreted.

| Parameter | Setting | Notes |
|-----------|---------|-------|
| `mode` | `network.srt.mode` | `caller`, `listener` or `rendezvous`. |
| `latency`, `rcvlatency` | `network.srt.latency_ms` | Milliseconds, never microseconds: `latency=120000` is 120,000 ms and fails the range check. |
| `conntimeo` | `network.srt.connect_timeout_ms` | Milliseconds. |
| `pbkeylen` | `network.srt.pbkeylen` | `0`, `16`, `24` or `32`. |
| `streamid` | `network.srt.streamid` | Percent-decoded; the value is redacted in every error. |
| `passphrase` | credential | 10 to 79 bytes; never a setting. |

Each value is parsed and range-checked by the settings parser, exactly as a per-source override would be, so the
error names the setting and the allowed values. Other rules:

- A parameter that is not in the table (`peerlatency`, for example), a parameter without a value and a parameter
  given twice are errors. `latency` and `rcvlatency` name one key, so they may repeat only with equal values.
- The passphrase moves into the `SourceCredential` for the stream's origin, with an empty user name, and leaves
  the URL. It never appears in the resolved URL, a message or an error context. A URL that carries both user
  information and a passphrase is rejected as ambiguous.
- After extraction the URL has no query, and `ResolvedSource::options` lists the settings in URL order as
  `SourceOption` pairs of key and typed value, ready for the source layer of the settings store.
- `CombineSourceOptions(from_url, structured)` merges them with the structured overrides of `load(url, {overrides})`.
  For the same key the structured override wins, because it is the explicit API; the URL parameter beats the
  application's settings, as any per-source value does.

## Source type detection

The resolver decides the type of a source in ADR-0027's order: an explicit type; the scheme (for the
transport only); a sniff of the first bytes of the response that is already being read; and the extension
and `Content-Type`, which only break ties.

`SniffSourceType(bytes, end_of_source, hints)` is a pure function over the bytes from offset zero:

| Result | Meaning |
|--------|---------|
| `kDecided` | A type and the deciding signal: `signature`, `extension` or `content_type`. |
| `kNeedMoreBytes` | The signature cannot be judged yet; `wanted_bytes` is the total the sniffer wants, always more than it has and at most 64 KiB. Never returned at the end of the source. |
| `kUndecided` | Neither signature nor tie-breaker decides. |

Signatures: `#EXTM3U` for HLS, an `MPD` root element for DASH, an ISO base media box (`ftyp`, `styp`, `moov`,
`moof`, `mdat`, `free`, `skip` or `wide`) for MP4, an EBML header with a `webm` or `matroska` DocType, `FLV\x01`,
the `0x47` sync byte at offsets 0, 188 and 376 for MPEG-TS, ADTS frame sync and MP3 frame sync or an ID3 header.
#76 and D-05 own the complete set. A UTF-8 byte-order mark
and leading whitespace are skipped. For XML, the declaration, processing instructions, comments and a
`DOCTYPE` are skipped to reach the root element; a root other than `MPD` is a decisive no, so an HTML error page
is never mistaken for a manifest by its `Content-Type`.

The budget is 4 KiB. It grows, doubling up to 64 KiB, only while an XML or text prologue hides the root element.
Extension and `Content-Type` apply only when no signature matched, and only to a type that fits the bytes: text
bytes can pick HLS or DASH, binary bytes the container types. The extension is consulted first.
Packed audio has separate `adts` and `mp3` source types. The sniffer checks an ADTS sync/header or a valid MPEG
audio Layer III header, and skips a bounded leading ID3v2 tag before checking the first audio frame. The `aac` and
`adts` extensions and `audio/aac` content type select ADTS when the bytes are inconclusive; `mp3` and
`audio/mpeg` select MPEG audio.

`SourceTypeDetector` runs the loop over a `BufferedReader`: it reads 4 KiB at offset zero, sniffs, asks for more
while the sniffer wants more, and finishes with the type or a `SourceTypeUnsupported` error naming how many
bytes it inspected. Because the reader keeps bytes until a later read moves past them, the demuxer's first read
at offset zero is served from the same buffer, so nothing is fetched twice. `container_probe_fuzzer` checks the
need-more contract and that hints never override a signature.

## Data sources

`DataSource` is what #74 and #75 implement over a `ByteStream` provider: it reports `DataSourceInfo` (size if
known, seekability, content type and the final URL after redirects) and reads asynchronously at an offset.

| Rule | Detail |
|------|--------|
| `Read(offset, size, callback)` | Delivers up to `size` bytes. Fewer bytes than asked, or none, means the end of the source. A short read in the middle is a contract violation. Offsets at or past the end of a known-size source deliver an empty result. |
| Asynchronous | The callback never runs inside `Read`. It runs on the source's sequence. |
| Not seekable | Live sources accept only the next sequential offset and fail anything else with `kOutOfRange`. |
| Errors | Canonical `absl::Status` values with ADR-0018 details; the source does not retry. |
| Cancellation | `Read` returns a `ReadRequest`. `Cancel()` is idempotent, destroys the callback and guarantees it never runs, even when a result was already queued. |
| `Close()` | Cancels everything in flight and releases the connection. |

`ReadRequest::Complete` is how a source delivers a result: it returns false, without calling back, once the
request is cancelled or already completed. The fake source test cancels before delivery, after the result is
queued and from a racing thread, under TSan.

## Byte stream data source

`ByteStreamDataSource` implements `DataSource` over any `penumbra::ByteStreamProvider`, so the `file` provider of the
port (#74) and the HTTP provider that Umbra builds on `HttpTransport` (#75) share one read path.
`ByteStreamDataSource::Open` starts the provider's stream, waits for `OnOpen` and then completes an `OpenRequest`
with the data source, whose `DataSourceInfo` comes from `ByteStreamInfo`. Cancelling the `OpenRequest` closes the
stream, and dropping it without a result does the same. A failure before `OnOpen` completes the request with the
error, once.

| Rule | Detail |
|------|--------|
| Receiver | Provider callbacks arrive on any platform thread. `SequencedReceiver` posts each one to the source's sequence and drops what arrives after `Cancel`, so the source only ever runs on one sequence. Every stream has its own receiver, and a seek cancels the old one. |
| Queue | Arriving chunks are queued as `SharedBytes`. A read that fits in one chunk is served as a slice without copying; a read that spans chunks is joined once. |
| Sequential reads | Served from the queue. Bytes before the offset are discarded. |
| Seeks | A seekable source reopens the stream at the new offset when the offset is behind the queue or more than `skip_forward_bytes` (64 KiB) ahead of it. A smaller forward gap is read and discarded instead, so a short seek does not cost a new connection. A source that is not seekable accepts only the next sequential offset. |
| Size | `DataSourceInfo::size` is the size that the most recent stream reported. When a reopened stream reports another size than the stream before it, the new size replaces the old one, because the bytes that follow come from the new response. A reopened stream that reports no size leaves the size as it was. A first response that declares a `Content-Length` shorter than its body therefore stops limiting the source as soon as a later request reports the real size. The seekability, the content type and the final URL stay those of the first stream. |
| Flow control | When the queue holds `pause_threshold_bytes` (256 KiB) and no read waits, the source calls `Pause` on the stream. It calls `Resume` when a read waits or the queue drops below half the threshold. Because the buffered reader stops reading once its window is full, a progressive download pauses at the read-ahead limit. |
| Errors | A stream error fails the waiting read once. The next read that needs data beyond the queue reopens the stream at that offset on a seekable source. An error without an ErrorDetail is mapped by its canonical code: `kNotFound` to `SourceNotFound` (1006), `kPermissionDenied` to `SourceAccessDenied` (1007), `kInvalidArgument` and `kFailedPrecondition` to `SourceNotReadable` (1008), `kDeadlineExceeded` to `NetworkTimeout` (1001) and anything else to `SourceReadFailed` (1009). An error that already carries an ErrorDetail passes through unchanged. |
| Reconnect | A source that is not seekable can reconnect instead of failing. `ByteStreamDataSourceOptions::reconnect` sets the number of attempts, which is 0 by default, and the first backoff, which doubles after every attempt up to 60 seconds. When the stream fails with `kUnavailable`, `kDeadlineExceeded`, `kDataLoss` or `kAborted` after it opened, the source opens the provider again at offset 0 after the backoff and appends what the new stream sends to the queue, so a waiting read carries on. An open that fails during a reconnect counts as an attempt, and the first data from a new stream resets the count. Once the attempts are used up, the error fails the waiting read as above. `SourceRouter` turns reconnect on for `srt`, `udp` and `rtp` addresses from `network.protocol.reconnect.max_attempts` and `network.protocol.reconnect.backoff_ms`. MPEG-TS lets the demuxer pick up the new stream at the next packet; RTMP is left out because a new connection starts a new FLV header. |

## File sources

`file` URLs follow RFC 8089. The desktop port serves them with `FileByteStreamProvider`, the port's `file`
`ByteStreamProvider`, in `penumbra/desktop` (target `penumbra::desktop_file`), so Umbra includes no platform
header and other ports can serve content URIs or sandboxed URLs behind the same interface. Registration is
`SchemeRegistry::RegisterByteStream`, like any other provider.

- The provider accepts `file:///path`, `file://localhost/path` and `file:/path`. It fails any other host, a malformed
  percent escape, a `%00` and a URL without an absolute path with `kInvalidArgument` from `Open`. A query or fragment
  ends the path. Percent-decoded bytes become the path as written, so UTF-8 names open as they are.
- Every file operation runs on a worker thread that belongs to the stream, never on the network sequence: `Open`
  returns at once, and the worker checks the file, reports `OnOpen`, reads 64 KiB chunks with 64-bit offsets,
  honours `Pause` and `Resume`, and ends with `OnEnd`. `Cancel` is idempotent, and destroying the stream joins
  the worker.
- `OnOpen` reports `seekable` true, the size from the file system, no content type and the requested URL as the
  final URL. An offset at or past the end ends the stream without data.
- Failures are canonical codes that `ByteStreamDataSource` maps to the catalogue: a missing file is `kNotFound`
  (`SourceNotFound`), a file that the user cannot read is `kPermissionDenied` (`SourceAccessDenied`), and a
  directory or another file that is not a regular file is `kFailedPrecondition` (`SourceNotReadable`). A read
  error in the middle of a file is `kUnavailable` (`SourceReadFailed`).

`FileUrlFromPath` (`umbra/source/file_url.h`) converts an absolute path to a `file://` URL, percent-encoding every
byte outside the RFC 3986 unreserved set and `/`. The CLI makes a plain path absolute, passes it through this
function and hands the URL to the resolver, so `lux-cli movie.mkv` and `lux-cli file:///…/movie.mkv`
take the same route.

### HLS and DASH from local files

Adaptive loading asks an `HttpTransport` for playlists, keys and segments. When the source itself is a `file` URL,
the source router gives that load a `LocalFileTransport` (`umbra/source/local_file_transport.h`). It serves `GET`
requests for `file` URLs through the port's `file` `ByteStreamProvider` and passes every other request to the
network transport, so a local playlist can still name `http` segments.

| File result | Response |
|-------------|----------|
| Whole file | `200` with `Content-Length` |
| Byte range | `206` with `Content-Range`, cut at the end of the file |
| Range that starts at or past the end | `416` |
| Missing file, or not a regular file | `404` |
| File that the user cannot read | `403` |
| Read failure after the response started | Transport error with the provider's status |

Callbacks arrive on the sequence that runs the load, never on the provider's worker thread. Destroying a request
joins that thread, so a consumer must not be able to do it from the thread itself. A cancelled or destroyed request
delivers nothing further.

A source that is not a `file` URL never gets this transport. A local source can also lead to network playlists, so
the parsers refuse an `http` or `https` HLS playlist that names a `file` URL, and an `http` or `https` MPD that holds
one in any element or attribute.

## HTTP sources

`HttpByteStreamProvider` is the `http` and `https` `ByteStreamProvider`. Umbra builds it on `HttpTransport`, so it
needs no platform code, and registers it with `SchemeRegistry::RegisterByteStream`. `ByteStreamDataSource` sits on
top of it exactly as on the `file` provider. `HttpByteStreamProvider::Create` takes the transport, the network
sequence's task runner, the redactor, an optional `CredentialProvider`, an optional `HttpRequestObserver` and the
`HttpByteStreamOptions`, which `HttpByteStreamOptionsFromSettings` fills from a settings snapshot.

| Setting | Default | Use |
|---------|---------|-----|
| `network.http.connect_timeout_ms` | 10 s (1 to 60 s) | `HttpRequest::connect_timeout`, and `ByteStreamRequest::connect_timeout` for the `http` providers of the ports; the transport enforces it |
| `network.http.read_timeout_ms` | 20 s (1 to 120 s) | The idle-read timer below |
| `network.http.max_redirects` | 20 (0 to 20) | `RedirectPolicy::max_redirects` |
| `network.http.allow_https_to_http_redirect` | false | `RedirectPolicy::allow_https_downgrade` |
| `network.http.user_agent` | `Lux/<version>` | `User-Agent`; the empty setting selects the default |

An adaptive load applies `network.http.connect_timeout_ms` to every request it makes itself: segments and indexes
through `FetchConfig::connect_timeout`, HLS playlist and DASH MPD refreshes through the refreshers' `connect_timeout`,
DASH `UTCTiming` lookups and content steering requests. A request that never starts therefore fails after the
configured connect timeout plus the read timeout, not after the 10 s default plus the read timeout.

The retry keys `network.retry.*` stay with #127. The provider keeps no retry state and never repeats a request on
its own.

**Receiver.** Every request has a `SequencedReceiver` that posts the transport's callbacks to the network sequence
and drops what arrives after `Cancel`, a failure, a completion or the destruction of the stream. Credentials that the
credential callback hands back arrive through a second receiver for the same reason.

**Requests.** A stream is one `GET`:

- Media, init-segment and prefetch requests send `Accept-Encoding: identity`; manifest and licence requests leave
  the encoding to the transport. Custom headers from the integrator follow.
- Media requests always carry a `Range` (`bytes=offset-`), so even the first response tells whether the server
  supports ranges. Other classes carry one only for a non-zero offset or a length.
- A seek is a new request at the new offset, made by `ByteStreamDataSource`. The server's log therefore shows one
  request that starts at byte 0 and then requests that start at each seek target.
- Credentials are not sent until a server asks.

**Responses.**

| Response | Result |
|----------|--------|
| `206` | `Content-Range` must start at the requested offset. `OnOpen` reports `seekable`, the total from `Content-Range` and the `Content-Type`. |
| `200` | The server ignored the range. The first `offset` bytes are skipped, so the data starts at the offset. The size is `Content-Length`, and `seekable` is true only if `Accept-Ranges` lists `bytes`. |
| `416` | If `Content-Range: bytes */total` puts the offset at or past the end, the stream opens with that size and ends at once. Otherwise it fails with `NetworkRangeUnsatisfiable` (1013). |
| `401` | See Credentials below. |
| `404`, `410` | `SourceNotFound` (1006). |
| `403` | `NetworkAccessDenied` (1002). |
| `408`, `429`, `5xx` | `NetworkServerError` (1010), retryable. `Retry-After` is kept as `retry_after` in the error context for #127. |
| Anything else | `NetworkRequestFailed` (1003) with `http_status` in the context. |

A length on the request ends the stream after that many bytes even when the server sent more. The context of every
error carries the redacted request URL.

**Transport errors.** The provider maps a transport's canonical status to the catalogue unless it already carries an
ErrorDetail: `kDeadlineExceeded` to `NetworkTimeout` (1001), `kUnauthenticated`, the TLS verification and handshake
failures, to `NetworkTlsFailed` (1011), which is not retryable, `kFailedPrecondition` to `NetworkRedirectRefused`
(1012) for a limit or a refused downgrade, `kInvalidArgument` to `NetworkUrlInvalid` (1005) and everything else to
`NetworkRequestFailed` (1003).

**Idle-read timer.** The timer starts with the request, at the connect timeout plus the read timeout, and restarts at
the response head and at every chunk. When it fires, Umbra cancels the transport request and fails the stream with
`NetworkTimeout`. A paused stream has no timer, and `Resume` starts a new one.

**Idle-read guard.** The player applies the same timer to every HTTP request it makes, whichever component makes
it. `IdleReadGuard` (`umbra/source/idle_read_guard.h`) wraps the port's `HttpTransport`, which the segment
fetcher, the playlist and MPD refresh, the segment index and content steering use directly, and every
`ByteStreamProvider` in the port's catalogue that serves `http` or `https`, which opens the first playlist, MPD
or progressive file and the text tracks. Streams of other schemes on such a provider are left alone.
`PlayerAccess::CreateWithPort` installs the guard once, on the control sequence, and each load sets its two
durations from `network.http.connect_timeout_ms` and `network.http.read_timeout_ms`, so a change applies to the
requests of the next load.

| Moment | Allowance |
|--------|-----------|
| From the start of the request to the response head | The request's connect timeout plus the read timeout. A guarded byte stream request that carries no `ByteStreamRequest::connect_timeout` is given the setting before it reaches the provider, and a guarded `HttpRequest` without one is given it in the same way |
| From the head, and from every chunk, to the next chunk | The read timeout |
| While the request is paused | None; `Resume` starts a new allowance |

When the allowance runs out the guard cancels the request and ends it with `kDeadlineExceeded` and the message
`no data arrived for <n> ms`. The guard delivers exactly one terminal callback and drops whatever the port sends
afterwards. A segment or a refresh then retries under `network.retry.*` as for any other timeout
([error recovery](error-recovery.md)), and a failed open of the source ends the load with `NetworkTimeout` (1001).
One delayed task per allowance checks the time of the last byte, so a chunk costs the guard no task.

The libcurl transport reports the response head when the header block of the final response ends, before any body
byte. A response that stalls straight after its head is therefore bounded by the read timeout alone.

**Flow control.** `ByteStreamDataSource` calls the stream's `Pause` and `Resume`, which the HTTP stream forwards to
the request handle, so a full read-ahead holds the server back through TCP or HTTP/2 flow control. The stream adds
the paused time to its report so that bandwidth samples exclude it.

**Credentials.** On a `401` that offers `Basic`, the provider cancels the request and looks for a credential once:
the one that Umbra moved out of the URL, then one remembered for the origin, then `CredentialProvider` with the
origin, the scheme and the realm. It retries with `Authorization: Basic ...`. A second `401`, an answer without a
credential, a missing provider or a challenge without `Basic` fails with `NetworkAccessDenied`. A credential that
a server accepted is remembered in memory for that origin and sent first on later requests, so seeks do not ask
again; one that a server rejects is forgotten. Transports must not forward the header to another origin, which
libcurl does not.

**Per-request report.** When a response completes the provider sends `HttpRequestObserver::OnRequestComplete` an
`HttpRequestReport`: the final URL, the request class, the status, the protocol, the body size, the time to first
byte (response start minus request start), the transfer duration (completion minus response start, without the paused
time), the paused duration and `coarse_timing`. #119 consumes it; with `coarse_timing` it samples bandwidth over the
whole transfer.

**Desktop transport.** `CurlHttpTransport` in `penumbra/desktop` (target `penumbra::desktop_http`) is the macOS
and Linux `HttpTransport`; it is the only code that includes `curl/curl.h`. See the
[port contract](port-contract.md#desktop-transport).

## Buffered reader

`BufferedReader` wraps a data source with read-ahead for the demuxers and the sniffer. It keeps at most
`source.read_ahead_bytes` (default 2 MiB, 64 KiB to 64 MiB) beyond the last read position, issues source reads
of `chunk_bytes` (64 KiB), clamps them to a known size and never asks for bytes it already holds. It also stops
asking once the window is full, which is where #75 pauses the transport (ADR-0026).

- One read can be outstanding. A second returns `kFailedPrecondition`; a cancelled one is replaced silently.
- A read behind the buffered window restarts the source at that offset for a seekable source and fails with
  `kOutOfRange` for a live one. A read far ahead of the window restarts a seekable source and otherwise reads
  forward in chunks, discarding.
- `HoldForRewind` keeps what a source that cannot seek would discard, so that a later read can return to it. The
  hold ends at the first read behind the one before it, or once more than the given bound is buffered. It has no
  effect on a seekable source. Until it ends, the reader keeps bytes that it has already delivered.
- `ProgressiveSource` asks for a 64 MiB hold for ISO-BMFF, because a `moov` box after `mdat` is read before the
  samples in front of it. Such a file therefore plays from a server without byte ranges when the whole file fits in
  64 MiB. A larger one fails with `SourceReadFailed` (1009); a seekable source or a `moov` box before `mdat` has no
  such limit.
- The end of the source is the place where a short read ended, or else the size that the data source reports at
  that moment. The reader does not keep a copy of the size from the time it was created, so it follows a size
  that a reopened stream corrects.
- A failure of a read-ahead fetch is held until the next read that needs data, delivered once, and then a retry
  is allowed, so Umbra's recovery ladder (ADR-0018) stays the only retry policy.
- Results are delivered through the task runner, never inline, and the reader holds no references that a queued
  result needs, so destroying it leaves no callback behind.

`ProgressiveSource` shares the reader between type detection and demuxing, so
the initial probe bytes are not fetched twice. Demuxer read requests use their
own byte offsets; this lets the MP4 demuxer seek to a trailing `moov` box and
return to media samples through the same provider. HLS and DASH sources parse
the manifest before `AdaptiveSource` fetches its segments.

## UDP and RTP sources

`UdpByteStreamProvider` in `penumbra/desktop` (target `penumbra::desktop_udp`) is the desktop `ByteStreamProvider`
for `udp://` and `rtp://`. It carries MPEG-TS and nothing else; Umbra sees a non-seekable `ByteStream` of
`video/mp2t`, and `SourceRouter` hands a non-seekable stream on a non-HTTP scheme straight to `ProgressiveSource`,
which sniffs and demuxes it. The TS demuxer already counts continuity errors and marks the next samples
discontinuous, so a lost datagram is a discontinuity event and the pipeline keeps running.

| URL | Meaning |
| --- | --- |
| `udp://@239.0.0.1:1234` | Listen on a multicast group, which the provider joins. The empty user information is VLC's listen marker and the resolver drops it without making a credential. |
| `udp://host:port`, `udp://@:port` | Bind a unicast address, or every address when the host is empty. |
| `rtp://…` | The same forms with RTP (RFC 2250) in front of the transport stream. |
| `udp://@[ff02::1]:1234` | IPv6 hosts are written in brackets. |

Per-URL options override the settings: `interface` (an interface name or an IPv4 address that one of its interfaces
holds), `source` (comma-separated addresses, repeatable) and `buffer_size` (bytes, 65536 to 67108864). Any other
option fails the open with `kInvalidArgument`. The defaults come from `DesktopPortOptions::udp_multicast_interface`,
`udp_multicast_source_filter`, `udp_receive_buffer_bytes` and `udp_jitter_buffer_ms`, which mirror
`network.udp.multicast_interface`, `network.udp.multicast.source_filter`, `network.udp.receive_buffer_bytes` and
`network.protocol.jitter_buffer_ms`. When an integrator, the user or the source sets one of those settings above the
port defaults, Umbra passes it in `ByteStreamRequest::options` and it replaces the port option for that open; the URL
options above still win over it.

- **Joins** use the protocol-independent `MCAST_JOIN_GROUP` and, with a source filter, one
  `MCAST_JOIN_SOURCE_GROUP` per source (RFC 3376 and RFC 4607). Every datagram is also checked against the source list
  in user space, because not every kernel filters per socket. A datagram from another sender counts as
  `datagrams_filtered`.
- **Binding** and joining happen inside `Open`, so a bad address, a busy port or a missing interface fails the load
  with `kUnavailable`, `kNotFound` or `kPermissionDenied` instead of an event later. IPv4 multicast binds the group
  address, IPv6 multicast binds the wildcard address.
- **Flow control.** `Pause` stops reading the socket, so the kernel buffer (`SO_RCVBUF`) is the only queue and
  overflow is packet loss, never unbounded memory. Datagrams that are already queued are delivered as one chunk.
- **RTP.** The provider uses `penumbra::protocol` (see [live protocol sources](live-protocol-sources.md)). `ParseRtpPacket` validates
  version 2, contributing sources, header extensions and padding, and the provider accepts payload type 33 or a
  dynamic type (96 and above) whose payload is a whole number of 188-byte packets. A `JitterBuffer` holds packets that
  arrive ahead of the expected sequence number for `DesktopPortOptions::udp_jitter_buffer_ms` (mirroring
  `network.protocol.jitter_buffer_ms`, 0 to 5000 ms, default 200 ms) or until 4096 packets wait, then skips the gap
  and counts it as lost. Late and duplicate packets are dropped and counted as late, and a jump of more than 3000
  from the highest sequence restarts the sequence. A new SSRC restarts the sequence too. The statistics carry over
  a restart.
- **Statistics.** `UdpByteStream::Statistics` reports received, filtered and malformed datagrams, delivered bytes,
  lost, reordered and late packets, resynchronisations and source changes.
- **Tests.** `lux_cli_udp_playback` plays a paced MPEG-TS stream through `lux-cli` over unicast UDP, RTP with reordered
  and missing packets, and loopback multicast. A fourth run drops five datagrams of a plain UDP stream once playback has
  started, and passes only when playback carries on for 12 s of media past the start, with no `waiting` after `playing`,
  no error and at least 200 presented frames. `lux_cli_udp_ffmpeg_multicast` has FFmpeg remux the fixture in a loop and
  send it at its natural rate to a multicast group, with a time to live of 0, and joins on the interface that the system
  routes the group to. CI first routes the group to the loopback interface. The test passes when playback advances 6 s,
  three times the length of the clip. The scheduled and manually started CI runs on Linux and macOS set
  `LUX_RUN_FFMPEG_MULTICAST=1` and require the test to pass. For a local run, set the same variable and put
  `ffmpeg` on the path.

Not covered yet: the Android `WifiManager.MulticastLock` and the Apple multicast entitlement (the provider only
runs in the desktop port), RTCP, FEC, and the Windows desktop port (Windows builds the engine only). iOS and tvOS
integrators need the `com.apple.developer.networking.multicast` entitlement, which Apple grants on request, and the
local-network privacy prompt applies to unicast LAN sources as well. Android needs the multicast lock while a
multicast source plays. Both belong to the Android and Apple ports.

## SRT sources

`SrtByteStreamProvider` in `penumbra/desktop` (target `penumbra::desktop_srt`) is the desktop `ByteStreamProvider`
for `srt://`. It uses libsrt (MPL-2.0, reviewed under [ADR-0014](../adr/0014-dependency-and-licensing-policy.md) for
version 1.5.7 and linked statically, with its source files unmodified) in live mode, and delivers the MPEG-TS it
receives as a non-seekable `ByteStream` of `video/mp2t`, which `ProgressiveSource` sniffs and demuxes as for UDP.

| URL | Meaning |
| --- | --- |
| `srt://host:port` | Call a listening peer, the default mode. |
| `srt://:port?mode=listener` | Listen for one caller on every address; a host binds one address. |
| `srt://host:port?mode=rendezvous` | Rendezvous with a peer, both sides using the same port. |
| `srt://[::1]:port` | IPv6 hosts are written in brackets. |

The provider reads the same parameters as the resolver, in milliseconds as [SRT URL options](#srt-url-options) lists
(`mode`, `latency` or `rcvlatency`, `conntimeo`, `pbkeylen`, `streamid`), and refuses any other. A `passphrase`
parameter fails the open with `kInvalidArgument`: the passphrase is the request's credential (its password), 10 to 79
bytes, which the resolver fills from the URL or the credential callback. The defaults come from
`DesktopPortOptions::srt`, which mirrors `network.srt.mode`, `network.srt.latency_ms` (120 ms),
`network.srt.connect_timeout_ms` (3 s), `network.srt.pbkeylen` and `network.srt.streamid`. Umbra passes the
`network.srt.*` settings that are set above the port defaults, and the resolver's per-source options, in
`ByteStreamRequest::options`; a per-source option replaces the setting with the same key. The provider applies them over
`DesktopPortOptions::srt`, checks them against the same ranges as the URL parameters and ignores keys it does not own.

`Open` validates the URL and the passphrase and returns at once. The connection, the handshake and the wait for a caller
run on the worker, with libsrt's non-blocking calls polled every 100 ms so a cancel takes effect at once and makes no
callback. `OnOpen` fires when the connection is established.

- **Errors** map libsrt's rejection reasons to distinct status codes, never echoing the passphrase or the stream ID: a
  wrong passphrase is `kPermissionDenied` ("the SRT passphrase was rejected"), a missing or unexpected passphrase is
  `kPermissionDenied` about encryption, a stream ID that the peer refuses (`SRT_REJX_FORBIDDEN` or
  `SRT_REJX_UNAUTHORIZED`) is `kPermissionDenied` about the stream ID, an unknown one (`SRT_REJX_NOTFOUND`) is
  `kNotFound`, a malformed one (`SRT_REJX_BAD_REQUEST`) is `kInvalidArgument`, any other application code is
  `kPermissionDenied` with its number, and the connection timeout is `kDeadlineExceeded`. A connection that breaks after
  playback started is `kUnavailable`, because a live source has no end.
- **Stream ID.** A caller or rendezvous socket sends `streamid` as `SRTO_STREAMID`; a listener ignores it.
- **Flow control.** `Pause` stops reading; libsrt's receive buffer then fills and the peer drops what arrives too late,
  as live mode intends, so memory stays bounded.
- **Statistics.** `SrtByteStream::Statistics` reports whether the connection is up, the bytes delivered, and libsrt's
  received, lost, dropped and retransmitted packets, round-trip time, receive rate and the negotiated latency, sampled
  every half second. `GetTransportStatistics` hands the packet counts, round-trip time and latency to the player, which
  reports them in its unstable debug statistics.

Not covered yet: CI against `srt-live-transmit` and mediamtx, the 5% loss acceptance run under `netem`, the statistics
in the C ABI and the overlay, and the Android and Apple ports.

## RTMP sources

`RtmpByteStreamProvider` in `penumbra/desktop` (target `penumbra::desktop_rtmp`) is the desktop `ByteStreamProvider`
for `rtmp://` and `rtmps://`, playback only. It runs the sans-I/O play client from `penumbra/protocol` (see
[live protocol components](live-protocol-sources.md#rtmp-play-client)) on one worker thread and delivers the FLV that
the client writes as a non-seekable `ByteStream` of `video/x-flv`. `SourceRouter` hands it to `ProgressiveSource`,
which sniffs the FLV signature and picks the demuxer exactly as for a local file.

| URL | Meaning |
| --- | --- |
| `rtmp://host/app/stream` | Play `stream` from application `app` on port 1935. |
| `rtmps://host/app/stream` | The same over TLS on port 443. |
| `rtmp://host:1936/app/a/b?token=1` | Another port. Everything after the application is the stream name, query included. |
| `rtmp://[::1]/app/stream` | IPv6 hosts are written in brackets. |

`Open` validates the URL and returns at once; resolution, connection, TLS and the RTMP handshake all run on the worker,
so a refused connection, a failed certificate check or a missing stream arrives as `OnError`. `OnOpen` fires when the
server confirms `NetStream.Play.Start`, which is also the end of the connect timeout.

- **Timeout.** `DesktopPortOptions::rtmp_connect_timeout_ms` mirrors `network.rtmp.connect_timeout_ms` (default
  10 s). One budget covers address lookup, the TCP connect, the TLS handshake, the RTMP handshake, `connect`,
  `createStream` and `play`; it expires with `kDeadlineExceeded`. Once playback has started there is no timeout, because
  a live stream can be silent. A `network.rtmp.connect_timeout_ms` set above the port default reaches the provider in
  `ByteStreamRequest::options` and replaces the port option for that open.
- **Errors** map to status codes without echoing the URL: an unreachable host or a connection that closes before playback
  is `kUnavailable`, `NetStream.Play.StreamNotFound` and `BadName` are `kNotFound`, `NetConnection.Connect.Rejected`
  and `InvalidApp` are `kPermissionDenied`, and malformed server data is `kDataLoss`.
- **Authentication.** RTMP has no standard credential exchange that the provider implements, so a request that carries a
  credential, including `user:pass@` in the URL, fails with `kInvalidArgument` instead of sending it nowhere. Put a
  token in the stream name's query, which servers such as nginx-rtmp and Wowza read.
- **TLS and connecting.** Both `rtmp` and `rtmps` open their connection with libcurl in connect-only mode, the same
  network stack as the HTTP transport ([ADR-0026](../adr/0026-network-stack-and-http-transport.md)), so address lookup, the TCP connect,
  the TLS handshake, the certificate chain and host name (or IP address) checks, and the trust store behave exactly as for
  `https`, with no TLS code of Lux's own and no new dependency or licence. `CurlTransportOptions::ca_bundle_path`
  (`--ca-bundle`) replaces the bundle. There is no switch that turns verification off, and proxy environment variables are
  ignored. The socket is then read and written through `curl_easy_recv` and `curl_easy_send`. A cancel during the connect
  phase takes effect at libcurl's next progress callback, within about a second.
- **Flow control.** `Pause` stops reading, so TCP back-pressure slows the server and nothing queues in memory. The
  client still sends acknowledgements and ping replies.
- **Statistics.** `RtmpByteStream::Statistics` reports the protocol counters (bytes, chunks, messages, tags,
  acknowledgements), whether playback started and the bytes delivered.

## RTSP sources

`RtspElementaryStreamProvider` in `penumbra/desktop` (target `penumbra::desktop_rtsp`) is the desktop
`ElementaryStreamProvider` for `rtsp://`, playback only. It runs the sans-I/O RTSP client and one RTP track receiver
per track from `penumbra/protocol` (see [live protocol components](live-protocol-sources.md#rtsp)) on one worker
thread, with RTP over UDP or interleaved on the RTSP connection, and delivers each depacketised unit as an
`EncodedSample`.
The desktop port registers it as its only elementary-stream provider. `DesktopPortOptions::rtsp_connect_timeout_ms`
and `rtsp_jitter_buffer_ms` set `RtspProviderOptions`. `SourceRouter` passes `network.protocol.jitter_buffer_ms` and the
`network.rtsp.*` settings in `ElementaryStreamRequest::options` when the player's settings set them, and
`ApplyRtspOptions` applies them to that stream. The jitter buffer must be between 0 and 5000 ms, and
`network.rtsp.udp_fallback_timeout_ms` between 500 and 30000 ms.

| URL | Meaning |
| --- | --- |
| `rtsp://host/path` | Play the session at `path` on port 554. |
| `rtsp://host:8554/live/main?token=1` | Another port. Path and query go to the server unchanged. |
| `rtsp://user:pass@host/path` | Percent-decoded user information becomes the credential and is stripped from every request. |
| `rtsp://[::1]/path` | IPv6 hosts are written in brackets. |

`Open` validates the URL and returns at once. Address lookup, the TCP connect and the RTSP exchange run on the worker,
so a refused connection, a refused credential or a missing stream arrives as `OnError`. The worker opens the TCP
connection through libcurl with the `rtsp` scheme and `CURLOPT_CONNECT_ONLY`, so libcurl resolves the host and
connects but sends nothing; the RTSP client writes every byte. A libcurl built without RTSP fails the connection with
`UNIMPLEMENTED`. `OnStreams` fires once the server answers `PLAY`, with one `StreamInfo` per track it can describe.

- **Streams.** Track IDs are the SDP media order plus one, and every timestamp is in microseconds from the track's
  first RTP timestamp. H.264 and HEVC use Annex B samples. When the SDP carries `sprop-parameter-sets` (or
  `sprop-vps`, `sprop-sps` and `sprop-pps`) the configuration record, codec string and picture size come from them;
  otherwise the parameter sets stay in band and the configuration is empty. AAC needs the `config` parameter and
  delivers raw frames. A track the provider cannot describe, such as MPEG-TS over RTP, is left out, and a session
  with no other track fails with `kUnimplemented`.
- **Samples.** Video samples carry the presentation time and the key-frame flag from the depacketiser and leave the
  decode time unknown, because RTP carries no decode order. Audio samples use the presentation time for both. A unit
  that the depacketiser marks as damaged is dropped, and the next sample of that track is a discontinuity.
- **Connecting.** The connection opens with libcurl in connect-only mode, as for RTMP, so address lookup and the TCP
  connect use the same network stack as the HTTP transport
  ([ADR-0026](../adr/0026-network-stack-and-http-transport.md)) with no new dependency. Proxy environment variables
  are ignored. The socket is then read and written through `curl_easy_recv` and `curl_easy_send`. A cancel during the
  connect phase takes effect at libcurl's next progress callback, within about a second.
- **Timeout.** `RtspProviderOptions::connect_timeout_ms` (default 10 s) bounds the TCP connect and each request
  before playback. A silent server fails with `kDeadlineExceeded`. Once playing, the client sends keep-alives and a
  live stream may stay silent.
- **Errors** map to status codes without echoing the URL or the credential: `401` after the credential is
  `kUnauthenticated`, `403` is `kPermissionDenied`, `404` is `kNotFound`, a server error or a connection that closes
  before `PLAY` is `kUnavailable`, malformed server data is `kDataLoss`, and a server that offers none of the allowed
  transports is `kUnimplemented`. A connection that closes while playing ends the stream with `OnEnd`.
- **Transport.** `RtspProviderOptions::transport` follows `network.rtsp.transport`, `auto` by default. `udp` and
  `auto` reserve four consecutive local ports from the dynamic range, starting on an even port, and ask for RTP on the
  even port and RTCP on the odd one; a track beyond the second binds its pair when it is set up. Datagrams from any
  host other than the RTSP server are dropped. `auto` falls back to TCP interleaving when the ports cannot be bound,
  when the server answers `461 Unsupported Transport`, or when no RTP arrives within
  `RtspProviderOptions::udp_fallback_timeout_ms` (default 3 s) of `PLAY`; the session is torn down and set up again,
  the tracks keep their `StreamInfo` without a second `OnStreams`, and the next sample of each track is a
  discontinuity. `udp` fails the open instead of falling back, and `tcp` never binds a port. Multicast `SETUP`
  answers are not supported; multicast goes through the UDP provider.
- **Authentication.** Basic and Digest come from the client. `ElementaryStreamRequest::credential` wins over user
  information in the URL.
- **Receiver reports.** Each track sends an RTCP receiver report with its reception statistics on its RTCP channel,
  or to the server's RTCP port over UDP, at the RFC 3550 receiver interval.
- **Flow control.** `Pause` stops reading, so TCP back-pressure slows the server; over UDP the socket buffers fill and
  the kernel drops what does not fit. Keep-alives still go out.
  `Cancel` sends `TEARDOWN` and makes no further callback.
- **Statistics.** `RtspElementaryStream::Statistics` reports whether playback started, whether RTP arrives over UDP,
  delivered samples and bytes, RTP and RTCP packets, lost packets and damaged units.

## Elementary-stream sources in Umbra

`pipeline::ElementaryStreamSource` is the `SampleSource` for a scheme whose provider is an
`ElementaryStreamProvider`. `RoutedSource` creates it when the resolved scheme entry has the elementary-stream kind,
so `rtsp://` plays through the same player path as a progressive file. It does not sniff, demux or retry the open.

- **Opening.** The provider's callbacks arrive on its own thread and are posted to the control sequence. `OnStreams`
  completes the open with one `StreamConfig` per audio or video stream. Text streams are left out. A stream list
  with nothing playable, or an end of stream before the list, fails the open. The description has no duration, no
  seekable range and no live timeline.
- **Delivery.** Samples queue per track and leave only against the sink's grants, in arrival order. Each sample
  carries the track's current `StreamInfo` in `config_change`, replaced when the provider sends a new one. After
  `OnEnd`, a track reports end of stream once its queue is empty and the sink has granted samples.
- **Flow control.** The source calls `Pause` when the queued bytes pass `ElementaryStreamSourceOptions::pause_threshold_bytes`
  (8 MiB) and `Resume` when they fall to half of it. It never pauses while a track with a grant has an empty queue, so
  a full video queue cannot starve audio.
- **Seeking.** The stream cannot reposition. `ResolveSeek` returns the requested position, and `Seek` only adopts the
  new ticket and drops the grants. Queued samples stay, so the first frame after a seek is whatever the decoder can
  start from.
- **Errors.** A status without an error detail maps by code: `kNotFound` to `SourceNotFound`, `kUnauthenticated` and
  `kPermissionDenied` to `SourceAccessDenied`, `kDeadlineExceeded` to `NetworkTimeout`, `kInvalidArgument`,
  `kFailedPrecondition`, `kUnimplemented` and `kDataLoss` to `SourceNotReadable`, and anything else to
  `SourceReadFailed`. The URL in the error context goes through the redactor. An error before the open is an open
  failure, and a later one is a source error. Both end the source and cancel the provider's stream.

## Follow-ups

- **#74 and #75** delivered the `file` provider, `ByteStreamDataSource` and the HTTP byte stream.
- **#103** adds concurrency caps and the effect of priority hints, **#127** retries, failover and `Retry-After`
  waits, and **#340** CMCD. None of them is in the transport or the HTTP byte stream today.
- **#76** owns the full signature set and `source.probe.max_bytes`.
- **#229** onward register the live providers and move SRT passphrases out of the URL into the credential.
  **#230** delivers the desktop SRT provider.
  **#233** delivered the desktop UDP and RTP provider.
