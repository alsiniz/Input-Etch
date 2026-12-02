# Build and packaging

The x86_64 packaging baseline is Debian 12 with Qt 6.4 and glibc 2.36. Qt on Plasma can be newer. The AppImage contains the fallback Qt libraries and Wayland/X11 plugins. It uses host display drivers, glibc, libudev, libdbus and the C++ runtime.

Build in a clean checkout with the provided container recipe.

```sh
docker build -t inputetch-build -f packaging/Dockerfile .
docker run --rm --user "$(id -u):$(id -g)" \
  -v "$PWD:/src" -e CARGO_HOME=/tmp/inputetch-cargo inputetch-build \
  sh -c 'cargo build --locked --release && ./packaging/appimage.sh'
```

The script takes an optional destination directory and writes the AppImage, corresponding Git source archive, source package manifest and SHA-256 sums there. The Git source archive reflects HEAD, so use a clean committed checkout. The AppImage tooling is checksum-verified, and the runtime asset is verified independently. Build environments need network access to retrieve the pinned Rust crates and AppImage tooling. See the bundled source manifest and notices for the corresponding library versions and source retrieval. Preserve those notices when distributing the binary.

```sh
cd dist
sha256sum -c SHA256SUMS
profile=$(mktemp -d)
XDG_CONFIG_HOME="$profile" QT_QPA_PLATFORM=offscreen APPIMAGE_EXTRACT_AND_RUN=1 \
  ./Input-Etch-1.2.0-x86_64.AppImage --smoke-test
```

The smoke mode exercises the settings UI and simulated inputs, then exits. It keeps capture paused. For packaged functionality tests, launch in a graphical session with the configuration isolated from normal use.

The bundled and system Qt launch paths use separate program locations so the bundled plugin lookup configuration stays local to the fallback path. On Plasma, AppRun checks the system link before selecting host Qt. A clean Bazzite installation is needed to verify the host path, theme compatibility and fallback behavior.

## License and dependency checks

The lock file pins Rust dependencies. CI checks formatting, warnings, tests, RustSec advisories, license expressions and the AppImage smoke test. To reproduce the license and advisory check with cargo-deny installed, run `cargo deny check advisories licenses`. Runtime dependencies bundled from Debian retain their packaged copyright notices and exact source package versions in the manifest.
