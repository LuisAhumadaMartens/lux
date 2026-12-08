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
