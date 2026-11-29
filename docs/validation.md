# Bazzite hands-on validation

Primary target is x86_64 Bazzite 45, KDE Plasma 6.8.3, KDE Frameworks 6.32.0, Qt 6.11.2, and Wayland on an NVIDIA RTX 4070 SUPER. Record the OBS version and whether it is native or Flatpak. Use test input and pause before entering private information.

| Check | Expected |
| --- | --- |
| Startup and failure | Startup says capture paused. The preview works. Unreadable devices have a permission diagnostic and capture stays paused. |
| Native Qt | Appearance follows the active Plasma light/dark palette and chosen widget style. Check a nondefault system font and a fractional display scale. |
| Start and Pause | Select only the intended keyboard and mouse. Start, hold a selected key, and pause while held. Both outputs clear promptly. Test logout/switch, lock/unlock and suspend/resume. Start is required after returning. |
| Keys | Test WASD chords, modifiers, function keys, navigation and numpad. Unselected controls remain absent. Hold a key beyond its fade time, release, and press again during the fade. Try the US ANSI and ISO diagrams. |
| Mouse | In each design, check left, right, wheel press, up, down, M4 and M5. Try a high-resolution wheel and side-button remapping if needed. |
| Desktop | Move the overlay between monitors and corners. Click a window through it and continue typing in that window. Try 100%, 125%, 150% and 200% scaling, including mixed scale. Disconnect/reconnect a display and a selected input device. |
| OBS | Add the copied URL as a Browser Source in native OBS and official Flatpak OBS. Set supplied dimensions. Check transparent edges at source rasters appropriate for 720p, 1080p, 1440p and 4K scenes. Close and reopen the source, disable just the desktop overlay, and rotate the OBS token. |
| FPS | Change Desktop and OBS rates independently between 30, 60, 1 and 144 with both outputs enabled. Short taps remain visible and timing follows elapsed milliseconds. Check that fades finish and presentation stops after settling. |
| Recovery | Close the app, confirm outputs clear and relaunch. Style, layout and independent FPS persist. Capture is paused. |

Additional target sessions are a wlroots compositor, composited X11, and GNOME Wayland with an OBS Browser Source. Until these checks run in their target sessions, compatibility remains unverified.

## Synthetic soak

On a test session with a supported compositor, the ignored release test runs one hour by default. It drives the state engine with synthetic keys and wheel events, changes FPS and mouse style, toggles outputs, and reconnects authenticated clients. It reports RSS, thread and descriptor counts every 30 seconds. Timing is loop processing time.

```sh
cargo test --locked --release app::soak::synthetic_soak -- --ignored --nocapture
```
