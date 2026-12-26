\file lux/desktop_ui/desktop_window.h
Desktop window and UI host for a player on desktop builds.

\namespace lux::desktop_ui
Desktop window and control hosts for desktop builds.

\namespace lux::desktop_ui::internal
Internal desktop window integration helpers.

\struct lux::desktop_ui::DesktopWindowOptions
Typed options for the host-owned desktop window.

\var lux::desktop_ui::DesktopWindowOptions::title
Window title.

\var lux::desktop_ui::DesktopWindowOptions::width
Initial window width in pixels. Must be positive.

\var lux::desktop_ui::DesktopWindowOptions::height
Initial window height in pixels. Must be positive.

\var lux::desktop_ui::DesktopWindowOptions::fullscreen
Whether the newly created window starts in fullscreen mode.

\struct lux::desktop_ui::VideoEffectParameter
One parameter that a registered video effect declares. It is experimental.

\var lux::desktop_ui::VideoEffectParameter::name
The name a theme uses for the parameter: a lower-case letter followed by up to 31 lower-case letters, digits or
underscores.

\var lux::desktop_ui::VideoEffectParameter::value
The value the shader receives when a theme does not set the parameter; zero by default. It must be finite.

\struct lux::desktop_ui::VideoEffect
A native effect that a theme's filter stack can name with `{"op": "effect"}`, as ADR-0083 defines it. It is
experimental. The effect is a fragment shader that draws the final pass of the ambient fill in place of the stack's
built-in operations. The
[desktop video page](https://github.com/LuisAhumadaMartens/Lux/blob/main/docs/architecture/desktop-video.md#registered-effects)
describes what the shader receives.

\var lux::desktop_ui::VideoEffect::name
The name themes use, in reverse-DNS form with three to eight labels and at most 128 characters, such as
`com.example.effect.refraction`.

\var lux::desktop_ui::VideoEffect::parameters
The parameters the shader reads, in the order of their slots; at most sixteen, with unique names. A stack that sets a
parameter missing from this list draws its fallback.

\var lux::desktop_ui::VideoEffect::blur
Whether the shader reads the picture after the leading blur of the stack, which is the blur at the head of the effect's
fallback; false by default.

\var lux::desktop_ui::VideoEffect::passes
How many final passes the effect needs; one by default. The renderer draws an effect in one pass only and refuses
any other count.

\var lux::desktop_ui::VideoEffect::spirv
The fragment shader as SPIR-V with the entry point `main`, for the Vulkan backend. May be empty when `msl` is not.

\var lux::desktop_ui::VideoEffect::msl
The fragment shader as Metal Shading Language source with the entry point `main0`, for the Metal backends. May be
empty when `spirv` is not. A backend whose code is missing draws the fallback.

\enum lux::desktop_ui::VideoEffectStatus
The outcome of DesktopWindow::RegisterVideoEffect(). It is experimental.

\var lux::desktop_ui::VideoEffectStatus::kRegistered
The effect is registered.

\var lux::desktop_ui::VideoEffectStatus::kInvalidName
The name is not a reverse-DNS name of the theme format.

\var lux::desktop_ui::VideoEffectStatus::kInvalidParameters
There are more than sixteen parameters, or one has a malformed or repeated name or a value that is not finite.

\var lux::desktop_ui::VideoEffectStatus::kUnsupportedPasses
The effect asks for a number of final passes other than one.

\var lux::desktop_ui::VideoEffectStatus::kMissingShader
Both shader fields are empty.

\class lux::desktop_ui::DesktopWindow
Owns the desktop window, platform event loop and UI wiring for one player. SDL and presenter types remain internal.

\fn static std::unique_ptr<DesktopWindow> lux::desktop_ui::DesktopWindow::Create(umbra::player::Player& player, const DesktopWindowOptions& options)
Creates a desktop host and attaches its owned window to the player's desktop port. Returns null when the window,
or port attachment cannot be created, including when a window is already attached. UI renderer creation occurs
when a video sink is created.

Create, use and destroy the window on the player's control sequence, which must also be the SDL main thread.
The player must remain alive while the window is used. Either may be destroyed first; destroying the window
detaches it, and an existing video sink retains its underlying SDL window until its GPU resources are released.

\fn bool lux::desktop_ui::DesktopWindow::PumpEvents()
Pumps platform events and returns false when the host should stop running. It waits for at most eight milliseconds for an
event. On a platform whose presenter is driven by the display, the refreshes of the window run inside that wait.

\fn bool lux::desktop_ui::DesktopWindow::RenderFrame()
Builds the UI frame when the presenter and UI are ready. With a presenter that blocks in its present call, the frame is
also presented. With a presenter driven by the display, the call sets how many refreshes the window needs and the
presenter presents them from the next display updates; a paused player with an unchanged UI asks for none. Returns
whether the UI is still animating, and false when the presenter or UI is not ready.

\fn bool lux::desktop_ui::DesktopWindow::PlayVast(std::string_view response, std::function<void(std::string_view)> on_error)
Submits an inline VAST response for a linear ad break. Call this on the player's control sequence and continue calling
\c PumpEvents or \c RenderFrame while the creative loads and plays. The window presents it on the content surface.
Content resumes when the break completes, the viewer skips it or an ad fails. The optional callback receives
the provider error code. Copy the code during the callback to keep it. The window releases the callback when
the break ends.

The response can also be a VMAP playlist with inline VAST. The window then keeps the schedule, starts each break
as the content reaches it, gives Player::ad_breaks() and the seek bar their markers and keeps the callback until the
schedule ends, which is when every break has played or the player loads another source. The content's duration must be
known and finite. A break that names an ad tag or a wrapper reports 900 and the content plays on.

Returns true when the scheduler accepts the pod or the playlist. Selection and playback errors go to the callback,
which can run before the call returns. Returns false for malformed XML, an unresolved wrapper, an empty pod, a
playlist without a usable linear break, an active break or schedule, or disabled desktop ads. A later request can start
after the break or schedule finishes.

\fn void lux::desktop_ui::DesktopWindow::ResumeAd()
Call this on the player's control sequence to resume the creative after an explicit pause, such as a click
through to the advertiser.

\fn VideoEffectStatus lux::desktop_ui::DesktopWindow::RegisterVideoEffect(const VideoEffect& effect)
Registers a native effect with this window's renderer, or replaces the effect registered under the same name. It is
experimental. The window copies the shader code. The ambient fill draws the effect from its next sample, also while the
picture is paused, for a stack that names it. The stack's built-in fallback draws instead when the call returns anything
but VideoEffectStatus::kRegistered, when the stack sets a parameter the effect does not declare, and when the shader does
not build on the presenter's backend. Call this on the player's control sequence. Other windows are not affected.

\fn ThemeReport lux::desktop_ui::DesktopWindow::RegisterTheme(const ThemeRegistration& registration)
Adds a \c .lux bundle to the themes of this window and returns what happened. The window copies what it keeps, so the
bundle and the digest may be released when the call returns. When the theme settings select the registered identifier,
the window tries to apply the bundle with the current options as part of the call. The report records whether that
selection succeeded. A refused bundle leaves the current theme in place. Call this on the player's control sequence.

A build without the runtime theme loader registers nothing and reports the rule \c theme.registry.unavailable.

\fn ThemeReport lux::desktop_ui::DesktopWindow::LatestThemeReport()
Applies a pending change of the theme settings and returns the report of the latest registration or selection,
including the selection that the window made when it was created. Call this on the player's control sequence.

\struct lux::desktop_ui::ThemeRegistration
One theme bundle to register with a window.

\var lux::desktop_ui::ThemeRegistration::bundle
The bytes of the \c .lux bundle.

\var lux::desktop_ui::ThemeRegistration::expected_digest
The SHA-256 digest the bundle must have, as hexadecimal text, or empty to skip the check.

\var lux::desktop_ui::ThemeRegistration::allow_downgrade
Whether a version lower than the registered one may replace it.

\var lux::desktop_ui::ThemeRegistration::allow_publisher_change
Whether another publisher may replace a registered theme of the same identifier.

\enum lux::desktop_ui::ThemeOperation
What a theme report describes.

\var lux::desktop_ui::ThemeOperation::kSelection
The window selected a theme from the settings.

\var lux::desktop_ui::ThemeOperation::kRegistration
The app registered a bundle.

\enum lux::desktop_ui::ThemeSeverity
How serious a theme diagnostic is.

\var lux::desktop_ui::ThemeSeverity::kWarning
The theme is usable.

\var lux::desktop_ui::ThemeSeverity::kError
The operation that reports it failed or fell back.

\struct lux::desktop_ui::ThemeDiagnostic
One finding about a theme.

\var lux::desktop_ui::ThemeDiagnostic::severity
Whether the finding is a warning or an error.

\var lux::desktop_ui::ThemeDiagnostic::rule
The stable name of the rule, such as \c theme.contrast.error.

\var lux::desktop_ui::ThemeDiagnostic::file
The file of the theme the finding is in, or empty.

\var lux::desktop_ui::ThemeDiagnostic::member
The member of that file, as a JSON pointer, or empty.

\var lux::desktop_ui::ThemeDiagnostic::message
What is wrong, in English.

\struct lux::desktop_ui::ThemeReport
The outcome of the latest registration or selection of a window.

\var lux::desktop_ui::ThemeReport::operation
Whether this describes a selection or a registration.

\var lux::desktop_ui::ThemeReport::registered
Whether the window holds the bundle. Always false for a selection.

\var lux::desktop_ui::ThemeReport::applied
Whether this operation attached the registered bundle or the theme named by \c id. A refused registration, a
registration whose identifier the settings do not select and a failed selection all report false and leave the drawn
theme in place. The selection made at creation reports false when the window falls back to the default theme or
omits the options. A live change to required signatures can apply the build's default theme instead. In that case,
\c applied is true, \c id names the default theme and diagnostics explain the original refusal.

\var lux::desktop_ui::ThemeReport::id
The identifier of the bundle or of the selected theme, empty for a bundle whose manifest was not read. When \c applied
is false, the window does not have to draw this theme: after the selection made at creation it draws the theme it fell
back to, and after any later operation it draws what it drew before.

\var lux::desktop_ui::ThemeReport::version
The version of the bundle of a registration, empty when it was not read and for a selection. A bundle that is refused
for its version or its publisher still gives its identifier and version. A bundle that is refused earlier, for example
on a digest mismatch or a contrast error, gives neither.

\var lux::desktop_ui::ThemeReport::diagnostics
Every finding of the operation.
