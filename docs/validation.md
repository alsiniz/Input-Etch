# Bazzite hands-on validation

Primary target is x86_64 Bazzite 45, KDE Plasma 6.8.3, KDE Frameworks 6.32.0, Qt 6.11.2, and Wayland on an NVIDIA RTX 4070 SUPER. Record the OBS version and whether it is native or Flatpak. Use test input and pause before entering private information.

| Check | Expected |
| --- | --- |
| Startup and failure | Startup says capture paused. The preview works. Unreadable devices have a permission diagnostic and capture stays paused. |
| Native Qt | Appearance follows the active Plasma light/dark palette and chosen widget style. Check a nondefault system font and a fractional display scale. |
| Start and Pause | Select only the intended keyboard and mouse. Start, hold a selected key, and pause while held. Both outputs clear promptly. Test logout/switch, lock/unlock and suspend/resume. Start is required after returning. |
| Keys | Test WASD chords, modifiers, function keys, navigation and numpad. Unselected controls remain absent. Hold a key beyond its fade time, release, and press again during the fade. Try the US ANSI and ISO diagrams. |
| Mouse | Check left, right, wheel press, up, down, M4 and M5. Try a high-resolution wheel and side-button remapping if needed. |
| Desktop | Move the overlay between monitors and corners. Click a window through it and continue typing in that window. Try 100%, 125%, 150% and 200% scaling, including mixed scale. Disconnect/reconnect a display and a selected input device. |
| OBS | Add the copied URL as a Browser Source in native OBS and official Flatpak OBS. Set supplied dimensions. Check transparent edges at source rasters appropriate for 720p, 1080p, 1440p and 4K scenes. Close and reopen the source, disable just the desktop overlay, and rotate the OBS token. |
| FPS | Change Desktop and OBS rates independently between 30, 60, 1 and 144 with both outputs enabled. Short taps remain visible and timing follows elapsed milliseconds. Check that fades finish and presentation stops after settling. |
| Recovery | Close the app, confirm outputs clear and relaunch. Style, layout and independent FPS persist. Capture is paused. |

Additional target sessions are a wlroots compositor, composited X11, and GNOME Wayland with an OBS Browser Source. Until these checks run in their target sessions, compatibility remains unverified.

## Synthetic soak

On a test session with a supported compositor, the ignored release test runs one hour by default. It drives the state engine with synthetic keys and wheel events, changes FPS and mouse scale, toggles outputs, and reconnects authenticated clients. It reports RSS, thread and descriptor counts every 30 seconds. Timing is loop processing time.

```sh
cargo test --locked --release app::soak::synthetic_soak -- --ignored --nocapture
```

## Test build results

Code revision `21a166f` produced the x86_64 AppImage in [CI](https://github.com/alsiniz/Input-Etch/actions/runs/46267184458). Formatting, Clippy with warnings denied, 13 automated tests, RustSec advisories, dependency licenses, and the packaged startup smoke passed. The uploaded application, source archive, and Debian source manifest matched the published SHA-256 sums. [Download the test build](https://github.com/alsiniz/Input-Etch/actions/runs/46267184458/artifacts/15311759134)

| Environment | Observed behavior |
| --- | --- |
| Debian 12 minimal runtime | The AppImage started under its bundled Qt with no system Qt installed. |
| Debian 13 runtime with host Qt 6.8.2 | The AppImage selected host Qt with the KDE desktop environment flag and opened offscreen. |
| Headless Sway 1.7 | The packaged Qt settings and OBS endpoint opened. The Wayland layer used an empty input region and disabled keyboard interaction. Selecting the 2× output created an 816 × 316 buffer for the 408 × 158 logical scene. |
| Composited X11 under Xvfb | The overlay mapped at its expected anchor and size. A click within its bounds reached the test window under it, and that window retained focus. |
| Headless Mutter 43.8 | The compositor advertised no layer-shell. Packaged settings opened and the OBS endpoint served its page. |
| Chromium with the packaged loopback server | Authentication loaded the transparent SVG. Idle sent one initial snapshot. Reload reauthenticated. A simulated 1 FPS highlight cleared immediately on a pause message. |
| Packaged Qt controls under X11 | Changed Desktop to 144 FPS and OBS to 30 FPS. The desktop overlay kept its window ID, both values persisted on restart, and startup stayed paused. |
| Packaged Qt with a mock logind service | Lock, suspend and inactivity disabled Start. Unlock, wake and reactivation left capture paused. |
| Valgrind Memcheck on Qt startup, simulated preview and exit | Zero reported errors and zero definitely, indirectly or possibly lost blocks. |

The Linux cloud test environment used an x86_64 Intel Xeon Platinum 8573C host, a two-CPU quota, Linux 6.18.57, Debian 12 userspace, Qt 6.4.2 and a 1920 × 1080 Xvfb screen with xcompmgr. These measurements use the default 408 × 158 logical scene and the release build. Bazzite hardware measurements are pending.

| Paused GUI configuration | RSS | Threads | File descriptors |
| --- | ---: | ---: | ---: |
| Both outputs disabled | 41.0 MiB | 7 | 14 |
| Desktop only | 42.3 MiB | 7 | 14 |
| Desktop and OBS | 42.5 MiB | 8 | 18 |

Each paused sample used process counters after two seconds of warm-up. The next four seconds showed zero CPU ticks in each configuration. The process measurements exclude the compositor and OBS.

The release cadence test submitted synthetic state transitions roughly every 2 ms under composited X11. Over about 2.4 seconds per setting, presentation counters showed the following rates.

| Configured limit | Desktop frames/s | OBS snapshots/s |
| ---: | ---: | ---: |
| 1 | 0.82 | 0.82 |
| 30 | 29.15 | 29.15 |
| 60 | 55.82 | 55.82 |
| 144 | 90.83 | 90.83 |

The cadence counters measure app output. Physical event-to-visible latency, actual OBS render rate, Plasma theme selection, real device permission and hotplug behavior, fractional-scale display changes, and session lock and suspend on the Bazzite target remain hands-on checks. Native and Flatpak OBS Browser Source checks are also pending.

The user ended the initial synthetic soak after about 17 minutes to move to the next build. The last sample recorded 2,625 OBS reconnects, 4 threads and 15 file descriptors. After warm-up the test process used 15,560–17,092 kB RSS. The full one-hour run remains pending.

The Chromium raster check also covered 1280 × 720, 1920 × 1080, 2560 × 1440 and 3840 × 2160 viewports with transparent edges.

## Keyboard and scaling regression checks

The 0.2.0 UI matrix runs the Qt settings under Xvfb. It opens all settings tabs and checks that the physical keyboard’s legends fit and the window stays within the screen. The same test runs against the packaged AppImage in CI.

| Screen | Scale | Qt font | Qt style | Keyboard |
| --- | ---: | --- | --- | --- |
| 1920 × 1080 | 100% | DejaVu Sans 10 pt | Fusion | ANSI |
| 1600 × 900 | 125% | DejaVu Serif 13 pt | Windows | ISO |
| 1920 × 1080 | 150% | DejaVu Sans Mono 12 pt | Fusion | ANSI |
| 3840 × 2160 | 175% | DejaVu Serif 16 pt | Windows | ISO |
| 1280 × 720 | 200% | DejaVu Sans 14 pt | Fusion | ISO |

Run the matrix with `tests/ui_matrix.sh target/release/inputetch`. Rust tests also exercise the standard widths, a legacy preferences file, the ISO notch and physical layout, a 0.25U cap at large font and spacing settings, edge snapping, whole-unit gaps, and both SVG and native raster sizing.


## Input Etch 0.3.0

| Feedback | Change |
| --- | --- |
| FB-001–003 | Responsive groups, a dedicated Custom Grid tab, and contrast-aware canvas, key and drag colors derived from the Qt palette |
| FB-004, FB-013 | Focused local preview while stopped, Start and Stop, a native no-device dialog, and desktop surface lifecycle tied to capture |
| FB-005, FB-008–010 | Six-digit hex entry, a shared default palette, and optional per-activation random fills |
| FB-006–007 | Refined Minimal mouse geometry and scale-independent stroke weight |
| FB-011 | Persistent close-to-tray preference with Qt restore, Quit and no-host fallback |
| FB-012 | Rounded ISO Enter with two-row geometry for collision and edge snapping |

The display matrix covers all five tabs and the color and font dialogs at 100–200% scaling on 720p, 900p, 1080p and 4K virtual screens. It uses Fusion and Windows Qt styles with three DejaVu font families, ANSI and ISO keyboards, representative Breeze Light, Breeze Dark and Gruvbox palette roles, and palette changes while the app is open.

X11 checks exercised local key, mouse and wheel preview with focus transfer, the no-device dialog, live hex edits, and repeated hide, restore and Quit through an XEmbed tray host. A headless Sway session with a test StatusNotifierWatcher exercised registration, activation, the exported menu and Quit. Native Plasma on Bazzite, other desktop shells, physical evdev devices and the OBS application remain hands-on checks.

Short synthetic X11 and Wayland runs exercised scene rebuilds, randomized activations, repeated stops and OBS reconnects. The X11 app process registered zero CPU ticks during the four-second idle samples after warm-up. These measurements cover the app process in a virtual desktop and exclude GPU and OBS overhead.


### Native input permission request (real desktop)

On Bazzite/Plasma as an ordinary user with a Polkit agent and host acl tools:

- Select one inaccessible keyboard and mouse; Start should switch to Capture without capturing. Verify the permissions button is enabled only while stopped and a selected device needs access.
- Cancel the initial warning, then cancel the native authentication dialog. Neither action should start capture or grant additional permissions.
- Approve a request. Inspect the selected nodes with getfacl -n; only a read-only named-user entry should be added. Verify unselected devices are unchanged and both OBS and desktop capture work after explicit Start.
- Stop, revoke, and verify the added entry disappears. Existing unrelated entries and mask restrictions must be preserved. Repeat with a pre-existing restrictive mask or named-user entry; the app should refuse to change it.
- Disconnect or replace a selected input device during authentication. The pinned inode must not be replaced by the newly assigned event node; a refreshed request is necessary.
- Verify a missing Polkit agent, host tools, a denied grant, and a partial multi-device request produce useful status text. Verify the UI remains responsive and capture stays stopped.
- Check GNOME, Cinnamon and XFCE with their native agents where available. GUI auth is not exercised by the headless AppImage matrix.
