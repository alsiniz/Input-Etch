# InputEtch
A lightweight, vector-based keyboard and mouse input visualizer for Linux, built with Rust and Qt. Features customizable desktop overlays, seamless OBS Browser Source integration, scalable graphics, custom palettes, fonts, input filtering and configurable animations. Licensed under GPLv3.

## Try InputEtch

Run the x86_64 AppImage as your regular desktop user. If the host cannot mount AppImages with FUSE, use the extraction mode.

```sh
chmod +x InputEtch-0.2.0-x86_64.AppImage
./InputEtch-0.2.0-x86_64.AppImage
APPIMAGE_EXTRACT_AND_RUN=1 ./InputEtch-0.2.0-x86_64.AppImage
```

1. Open **Capture** and select your keyboard and mouse. The preview works with capture paused. Click the preview and press a selected key, or use the mouse preview buttons.
2. Use **Keyboard** and **Appearance** to select controls, choose a layout, and adjust the overlay. The default selection is WASD, left Shift and Space.
3. Choose the desktop overlay, OBS Browser Source, or both in **Outputs**. Adjust the desktop monitor, corner and offsets there.
4. Click **Start capture** when you are ready. Click **Pause capture** before typing secrets. Every launch begins paused, and a detected lock, suspend or inactive session requires an explicit Start to resume.

### Keyboard layout

**Compact** packs the selected keys into rows. **Physical positions** keeps the ANSI or ISO board layout. Both use proportional keycaps, including 2.25U for ANSI Left Shift and 6.25U for Space. ISO uses a 1.25U Left Shift and a stepped Enter. To resize a key, select it from the keyboard list or the grid and change its width in 0.25U steps. **Reset width** restores the selected board’s size. [QMK layout reference](https://docs.qmk.fm/reference_info_json) · [QMK Keychron Q6 ANSI](https://github.com/qmk/qmk_firmware/blob/master/keyboards/keychron/q6/ansi/keyboard.json) · [Keyboard Layout Editor ISO geometry](https://github.com/ijprest/keyboard-layout-editor/blob/master/keys.json)

Select **Custom grid** to move the visible keys. Drag a key close to another key to snap along its edges. Leave 1U to 4U empty between keys by dragging near a gap of that size. Farther away, the key snaps to the 1U grid. Overlapping drops leave the key in its previous slot. **Key spacing** in Appearance adds visual separation, including between keys whose slots touch. The custom editor and both outputs use the same layout.

### OBS Browser Source

Enable OBS output, copy the Browser Source URL, and paste it into a new **Browser Source** in OBS. Set the source width and height from InputEtch. For sharper rendering at a larger size, use larger source dimensions with the same aspect ratio. The source raster dimensions and the OBS stream resolution are independent.

Enable **Use custom frame rate** on the source and match the InputEtch OBS value. OBS **Settings → Video** also affects how many distinct frames can be visible. InputEtch's two FPS controls cap presentation in each output. Input is processed immediately and fades use elapsed time. Desktop presentation also follows the compositor's frame callbacks.

The OBS URL works on the same machine as InputEtch. Its fragment is an access token. Treat the full URL as private, and use **Rotate access token** in InputEtch if it is shared. Update the Browser Source URL after rotation. OBS Flatpak needs network access and an available Browser Source plugin.

### Device access

The AppImage uses the current user's read permissions on the selected Linux event devices. On **Capture**, **permission needed** indicates the session cannot currently read that device. Opening an event device grants visibility into events from that device to the account, and to other processes running as that account. InputEtch excludes unselected controls from presentation and keeps no keystroke history.

On hosts with POSIX ACLs, a system administrator can temporarily grant the signed-in user read access to an individual device. Match the device in the Capture tab to its stable path and verify the resolved event node before changing it. For example, select the appropriate existing path from `/dev/input/by-id/` or `/dev/input/by-path/`.

```sh
device=$(realpath /dev/input/by-id/YOUR-SELECTED-DEVICE-event-kbd)
getfacl -- "$device"
sudo setfacl -m "u:$(id -un):r--" -- "$device"
```

Use **Refresh devices** in InputEtch. After pausing capture, remove the ACL entry you added. If the account already had an explicit entry, restore its previous permissions.

```sh
sudo setfacl -x "u:$(id -un)" -- "$device"
```

Repeat for the selected mouse if needed. Device ACLs may reset on reconnect or reboot. Administrators who need persistent access can configure distribution-specific rules for the exact devices and the intended seat. Membership in a broad input group exposes other keyboards and mice to the account's applications and should be treated as broad access.

### Desktop behavior

- Wayland desktop placement uses layer-shell when advertised. On compositors such as GNOME Wayland that lack the protocol, use OBS output. On X11, a compositor and an ARGB visual are required.
- Wayland layout follows the selected output. Fractional rendering uses the compositor's preferred scale when it exposes fractional-scale and viewporter. X11 offsets use root-window pixels.
- On Plasma, the AppImage uses the host Qt libraries when available and compatible. This keeps the host's platform theme, styles and fonts together. The bundled Qt runtime is the fallback. `INPUTETCH_BUNDLED_QT=1` lets you exercise it explicitly.
- The input device reports physical codes. Compositor remaps, compose sequences and IME text can differ. Installed fonts with unsuitable embedding permissions or missing glyphs fall back to DejaVu Sans.

## Build and test

Use Rust 1.88 or newer, a C++17 compiler, pkg-config, Qt 6 Widgets and D-Bus development files, and libudev development files. Build the AppImage against Debian 12 or use the provided baseline build container. See [Build and packaging](docs/build.md).

```sh
cargo fmt --all --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
cargo build --locked --release
./packaging/appimage.sh
```

For hands-on testing on the primary Bazzite/Plasma target, see [the test checklist](docs/validation.md). See [architecture](docs/architecture.md) for ownership, data flow and backend behavior.

## License

InputEtch source and original graphics use GPL-3.0-only. The DejaVu fallback font uses its [own license](assets/fonts/LICENSE-DejaVu.txt). AppImage bundles include dependency notices and a corresponding Debian source package manifest. See [LICENSE](LICENSE) and [packaging notices](packaging/NOTICE.txt).
