use crate::{
    config::{self, Config},
    input::{self, Capture, InputDevice, Update, Wake},
    keys, layout, obs,
    overlay::Overlay,
    scene::{self, Raster, Scene},
    state::{Presenter, State, Visual, millis_ceil},
};
use serde_json::{Value, json};
use std::{
    ffi::{CStr, CString, c_char, c_int},
    os::{fd::AsRawFd, unix::net::UnixStream},
    panic::{AssertUnwindSafe, catch_unwind},
    path::PathBuf,
    sync::{Arc, Condvar, Mutex},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

const NO_UPDATE: i32 = -1;

pub struct App {
    config: Config,
    config_warning: String,
    capture_message: String,
    overlay_message: String,
    obs_message: String,
    session: u8,
    overlay: Option<Overlay>,
    obs: Option<obs::Server>,
    capture: Option<Capture>,
    capture_ready: bool,
    state: State,
    demo: State,
    desktop_view: Presenter,
    obs_view: Presenter,
    preview_view: Presenter,
    preview_uses_live: bool,
    devices: Vec<InputDevice>,
    monitor: Option<udev::MonitorSocket>,
    wake: UnixStream,
    wake_tx: Wake,
    save: Option<SaveWorker>,
    fonts: fontdb::Database,
    scene: Scene,
    svg: Arc<str>,
    geometry: u64,
    desktop: Option<((u32, u32), Raster)>,
    preview: Option<((u32, u32), Raster)>,
    preview_revision: u64,
    ui_revision: u64,
    ui_buffer: CString,
}

impl App {
    fn new() -> Result<Self, String> {
        Self::with_config_path(config::path())
    }

    fn with_config_path(path: Option<PathBuf>) -> Result<Self, String> {
        let configured = path
            .as_ref()
            .map_or_else(|| Ok(Config::default()), |path| config::load(path));
        let (mut config, mut config_warning) = match configured {
            Ok(c) => (c, String::new()),
            Err(e) => (
                Config::default(),
                format!("Could not load settings: {e}. Defaults are in use."),
            ),
        };
        let fresh = config.token.is_empty();
        if fresh && let Err(e) = config.rotate_token() {
            config_warning = format!("Could not generate an OBS token: {e}");
        }
        let (wake, wake_tx) = Wake::pair().map_err(|e| e.to_string())?;
        let save = path.and_then(|path| SaveWorker::new(path, wake_tx.clone()).ok());
        if fresh
            && config_warning.is_empty()
            && let Some(save) = &save
        {
            save.store(&config);
        }
        let fonts = scene::fonts();
        let scene = Scene::new(&config, &fonts);
        let svg = scene.svg().into();
        let (overlay, overlay_message) = match Overlay::connect() {
            Ok(overlay) => {
                let status = overlay.name().to_string();
                (Some(overlay), status)
            }
            Err(e) => (None, e),
        };
        let devices = input::discover().unwrap_or_default();
        let mut app = Self {
            config,
            config_warning,
            overlay_message,
            capture_message: "Capture paused.".into(),
            obs_message: String::new(),
            session: 0,
            overlay,
            obs: None,
            capture: None,
            capture_ready: false,
            state: State::default(),
            demo: State::default(),
            desktop_view: Presenter::default(),
            obs_view: Presenter::default(),
            preview_view: Presenter::default(),
            preview_uses_live: false,
            devices,
            monitor: input::monitor().ok(),
            wake,
            wake_tx,
            save,
            fonts,
            scene,
            svg,
            geometry: 1,
            desktop: None,
            preview: None,
            preview_revision: 0,
            ui_revision: 1,
            ui_buffer: CString::default(),
        };
        app.place();
        app.start_obs();
        Ok(app)
    }

    fn changed(&mut self) {
        self.ui_revision += 1;
    }

    fn view(&mut self) -> *const c_char {
        let url = self.obs.as_ref().map(|_| {
            format!(
                "http://127.0.0.1:{}/#{}",
                self.config.obs_port, self.config.token
            )
        });
        let data = json!({
            "config": self.config,
            "config_warning": self.config_warning,
            "capture_status": self.capture_message,
            "capture_active": self.capture.is_some(),
            "capture_ready": self.capture_ready,
            "overlay_status": self.overlay_message,
            "overlay_available": self.overlay.is_some(),
            "monitor_list": self.overlay.as_ref().map(Overlay::monitor_list).unwrap_or_default(),
            "obs_status": self.obs_message,
            "obs_url": url,
            "dimensions": self.scene.size(),
            "devices": self.devices,
            "session": self.session,
            "keyboard_catalog": keys::catalog(self.config.key_layout == 1),
            "keyboard_layout": layout::grid_keys(&self.config),
        });
        self.ui_buffer = CString::new(data.to_string()).unwrap_or_default();
        self.ui_buffer.as_ptr()
    }

    fn place(&mut self) {
        let visible = self.capture_ready && self.config.desktop;
        if !visible {
            self.desktop = None;
        }
        if let Some(overlay) = &mut self.overlay {
            let result = if visible {
                overlay.configure(&self.config, self.scene.size())
            } else {
                overlay.clear()
            };
            if let Err(err) = result {
                self.overlay_failed(err);
            }
        }
        self.desktop_view.dirty = visible;
    }

    fn overlay_failed(&mut self, message: String) {
        self.overlay = None;
        self.desktop = None;
        self.overlay_message = message;
        if self.capture.is_some() && self.config.desktop {
            self.pause("Capture paused because the desktop overlay failed.");
        }
        self.changed();
    }

    fn update_overlay(&mut self) {
        match self.overlay.as_mut().map(Overlay::dispatch) {
            Some(Ok(true)) => {
                self.place();
                self.changed();
            }
            Some(Err(e)) => self.overlay_failed(e),
            _ => {}
        }
    }

    fn refresh_devices(&mut self) {
        if let Some(monitor) = &self.monitor {
            // Consume the pending udev notifications before taking a fresh bounded snapshot.
            for _ in monitor.iter().take(256) {}
        }
        match input::discover() {
            Ok(devices) => self.devices = devices,
            Err(e) => self.capture_message = format!("Device discovery failed: {e}"),
        }
        self.changed();
    }

    fn start_obs(&mut self) {
        self.obs = None;
        if self.config.obs {
            self.obs_view.reset(self.state.revision());
            let frame = self.obs_frame(self.state.sample(Instant::now(), self.state.revision()));
            match obs::Server::start(self.config.obs_port, &self.config.token, frame) {
                Ok(server) => {
                    self.obs = Some(server);
                    self.obs_view.dirty = false;
                    self.obs_message = format!("Listening on 127.0.0.1:{}", self.config.obs_port);
                }
                Err(e) => self.obs_message = format!("Could not start OBS output: {e}"),
            }
        } else {
            self.obs_message = "OBS output disabled.".into();
        }
        self.changed();
    }

    fn obs_frame(&self, states: Vec<Visual>) -> obs::Frame {
        obs::Frame {
            stamped: Some(Instant::now()),
            geometry: self.geometry,
            svg: self.svg.clone(),
            fps: self.config.obs_fps,
            capturing: self.capture_ready,
            states,
        }
    }

    fn notify_obs(&self) {
        if let Some(obs) = &self.obs {
            obs.publish(self.obs_frame(self.state.sample(Instant::now(), self.state.revision())));
        }
    }

    fn start_capture(&mut self) {
        if self.capture.is_some() {
            return;
        }
        if self.config.devices.is_empty() {
            self.capture_message = "No input devices selected. Select at least one keyboard or mouse in the Capture tab before starting.".into();
        } else if self.session == 2 || self.session == 3 {
            self.capture_message =
                "Capture unavailable while the session is locked, inactive or being checked."
                    .into();
        } else if !(self.config.desktop && self.overlay.is_some() || self.obs.is_some()) {
            self.capture_message = "Enable an available desktop or OBS output first.".into();
        } else {
            self.refresh_devices();
            match Capture::start(&self.devices, &self.config, self.wake_tx.clone()) {
                Ok(capture) => {
                    self.demo.clear();
                    self.preview_view.dirty = true;
                    self.capture = Some(capture);
                    self.capture_message = "Opening selected input devices…".into();
                }
                Err(err) => self.capture_message = err,
            }
        }
        self.changed();
    }

    fn pause(&mut self, message: &str) {
        self.capture_ready = false;
        let capture = self.capture.take();
        self.place();
        drop(capture);
        self.demo.clear();
        self.state.clear();
        self.capture_message = message.into();
        self.obs_view.reset(self.state.revision());
        self.obs_view.dirty = false;
        self.desktop_view.reset(self.state.revision());
        self.preview_view.dirty = true;
        self.notify_obs();
        self.changed();
    }

    fn wakeup(&mut self) {
        input::drain(&mut self.wake);
        if let Some(error) = self.save.as_ref().and_then(SaveWorker::error) {
            self.config_warning = error;
            self.changed();
        }
        if let Some(err) = self.capture.as_ref().and_then(Capture::failure) {
            self.pause(&err);
            return;
        }
        if let Some(capture) = self.capture.as_ref() {
            let mut opened = false;
            for event in capture.updates.try_iter().take(1024) {
                match event {
                    Update::Started => opened = true,
                    Update::ResetDevice { device, when } => {
                        self.state.reset_device(device, when, &self.config)
                    }
                    Update::Button {
                        device,
                        raw,
                        down,
                        when,
                    } => self.state.button(device, raw, down, when, &self.config),
                    Update::Wheel { up, when } => self.state.wheel(up, when, &self.config),
                }
            }
            if opened {
                self.capture_ready = true;
                self.place();
                if !self.capture_ready {
                    return;
                }
                self.capture_message =
                    "Capture active · selected keyboard and mouse controls".into();
                self.notify_obs();
                self.changed();
            }
        }
    }

    fn update(&mut self, key: &str, value: Value) {
        let updated = match key {
            "rotate" => {
                let mut updated = self.config.clone();
                updated
                    .rotate_token()
                    .map(|()| updated)
                    .map_err(|err| err.to_string())
            }
            "layout_mode" => {
                let mut updated = self.config.clone();
                match value.as_u64() {
                    Some(mode @ 0..=2) => {
                        if mode == 2 && updated.key_positions.is_empty() {
                            updated.key_positions = layout::positions(&self.config);
                        }
                        updated.custom_layout = mode == 2;
                        if mode != 2 {
                            updated.physical = mode == 1;
                        }
                        Ok(updated)
                    }
                    _ => Err("Invalid keyboard layout mode".into()),
                }
            }
            "reset_layout" => {
                let mut updated = self.config.clone();
                updated.custom_layout = false;
                updated.key_positions = layout::positions(&updated);
                updated.custom_layout = self.config.custom_layout;
                Ok(updated)
            }
            "reset" => Ok(Config {
                token: self.config.token.clone(),
                ..Config::default()
            }),
            _ => self.config.patch(key, value),
        };
        let updated = match updated {
            Ok(updated) if updated != self.config || key == "reset" => updated,
            Ok(_) => return,
            Err(err) => {
                self.config_warning = err;
                self.changed();
                return;
            }
        };
        self.config_warning.clear();
        let old = std::mem::replace(&mut self.config, updated);
        let old_geometry = self.geometry;

        if let Some(save) = &self.save {
            save.store(&self.config);
        } else {
            self.config_warning = "Settings directory unavailable. Changes are in memory.".into();
        }
        if let Some(capture) = &self.capture
            && let Ok(mut filter) = capture.filter.write()
        {
            *filter = self.config.clone();
        }
        self.state.filter(&self.config);
        self.demo.filter(&self.config);
        if !matches!(
            key,
            "obs"
                | "desktop"
                | "obs_port"
                | "obs_fps"
                | "desktop_fps"
                | "monitor"
                | "anchor"
                | "offset_x"
                | "offset_y"
                | "key_fade"
                | "mouse_fade"
                | "scroll_hold"
                | "devices"
                | "side_back"
                | "side_forward"
                | "rotate"
                | "close_to_tray"
                | "randomize_fill"
                | "active_palette"
        ) {
            self.scene = Scene::new(&self.config, &self.fonts);
            self.svg = self.scene.svg().into();
            self.geometry += 1;
            self.desktop = None;
            self.preview = None;
            self.preview_view.dirty = true;
        }
        if old.desktop != self.config.desktop
            || old.monitor != self.config.monitor
            || old.anchor != self.config.anchor
            || old.offset_x != self.config.offset_x
            || old.offset_y != self.config.offset_y
            || old_geometry != self.geometry
        {
            if !self.config.desktop {
                self.desktop_view.reset(self.state.revision());
                self.desktop = None;
            } else if !old.desktop {
                self.desktop_view.reset(self.state.revision());
            }
            self.place();
        }
        if old.obs != self.config.obs
            || old.obs_port != self.config.obs_port
            || old.token != self.config.token
        {
            self.start_obs();
        } else if self.obs.is_some()
            && (old.obs_fps != self.config.obs_fps || old_geometry != self.geometry)
        {
            self.notify_obs();
        }
        let device_changed = old.devices != self.config.devices
            || old.side_back != self.config.side_back
            || old.side_forward != self.config.side_forward;
        if self.capture.is_some()
            && (device_changed
                || !(self.config.desktop && self.overlay.is_some() || self.obs.is_some()))
        {
            self.pause(if device_changed {
                "Capture paused. Start again to use the new device settings."
            } else {
                "Capture paused because there is no active output."
            });
        }
        self.changed();
    }

    fn session(&mut self, session: u8) {
        if self.session != session {
            self.session = session;
            if session == 2 && self.capture.is_some() {
                self.pause("Capture paused because the session was locked, suspended or inactive. Start to resume.");
            }
            self.changed();
        }
    }

    fn paint_desktop(&mut self, states: &[Visual]) {
        let Some(overlay) = &mut self.overlay else {
            return;
        };
        let Some((w, h)) = overlay.ready_size() else {
            return;
        };
        if self.desktop.as_ref().is_none_or(|(old, _)| *old != (w, h)) {
            self.desktop = self.scene.raster(w, h).map(|raster| ((w, h), raster));
        }
        let result = self
            .desktop
            .as_mut()
            .ok_or_else(|| "Desktop scene exceeds the raster size limit.".to_string())
            .and_then(|(_, raster)| overlay.present(raster.frame(states)));
        if let Err(e) = result {
            self.overlay_failed(e);
        }
    }

    fn tick(&mut self, view_w: u32, view_h: u32) -> i32 {
        let now = Instant::now();
        let current_size = self.overlay.as_ref().and_then(Overlay::current_size);
        self.desktop_view.dirty |=
            current_size.is_some() && self.desktop.as_ref().map(|d| d.0) != current_size;
        let mut next = None;
        if self
            .overlay
            .as_ref()
            .and_then(Overlay::ready_size)
            .is_some()
        {
            let fps = self.config.desktop_fps;
            if self.desktop_view.due(now, fps, self.state.revision()) == Some(Duration::ZERO) {
                let states = self.desktop_view.present(&self.state, now, true);
                self.paint_desktop(&states);
            }
            if self
                .overlay
                .as_ref()
                .and_then(Overlay::ready_size)
                .is_some()
            {
                earlier(
                    &mut next,
                    self.desktop_view.due(now, fps, self.state.revision()),
                );
            }
        }
        if self.obs.is_some() {
            let fps = self.config.obs_fps;
            if self.obs_view.due(now, fps, self.state.revision()) == Some(Duration::ZERO) {
                let states = self.obs_view.present(&self.state, now, false);
                if let Some(obs) = &self.obs {
                    obs.publish(self.obs_frame(states));
                }
            }
            earlier(
                &mut next,
                self.obs_view.due(now, fps, self.state.revision()),
            );
        }
        let (w, h) = self.scene.size();
        let scale = (view_w.min(1600) as f32 / w as f32)
            .min(view_h.min(900) as f32 / h as f32)
            .min(2.);
        if view_w > 0 && view_h > 0 {
            let size = (
                ((w as f32 * scale).floor() as u32).max(1),
                ((h as f32 * scale).floor() as u32).max(1),
            );
            if self.preview.as_ref().is_none_or(|(old, _)| *old != size) {
                self.preview = self
                    .scene
                    .raster(size.0, size.1)
                    .map(|raster| (size, raster));
                self.preview_view.dirty = true;
            }
            let drawn = if self.capture_ready {
                &self.state
            } else {
                &self.demo
            };
            if self.preview_uses_live != self.capture_ready {
                self.preview_uses_live = self.capture_ready;
                self.preview_view.reset(drawn.revision());
            }
            if let Some((_, raster)) = &mut self.preview {
                if self.preview_view.due(now, 60, drawn.revision()) == Some(Duration::ZERO) {
                    let states = self.preview_view.present(drawn, now, true);
                    raster.frame(&states);
                    self.preview_revision += 1;
                }
                earlier(&mut next, self.preview_view.due(now, 60, drawn.revision()));
            }
        }

        let mut revision = self.state.revision();
        if self.capture_ready && self.config.desktop && self.overlay.is_some() {
            revision = revision.min(self.desktop_view.revision);
        }
        if self.obs.is_some() {
            revision = revision.min(self.obs_view.revision);
        }
        if view_w > 0 && self.capture_ready {
            revision = revision.min(self.preview_view.revision);
        }
        self.state.prune(now, revision);
        self.demo.prune(now, self.preview_view.revision);
        next.map_or(NO_UPDATE, |time| millis_ceil(time) as i32)
    }

    fn demo(&mut self, code: u16, down: bool) {
        if code == 0 {
            self.demo.clear();
            return;
        }
        if self.capture.is_some() {
            return;
        }
        match code {
            1003 | 1004 if down => self.demo.wheel(code == 1003, Instant::now(), &self.config),
            1000..=1002 | 1005..=1006 => {
                let raw = match code {
                    1000 => 0x110,
                    1001 => 0x111,
                    1002 => 0x112,
                    1005 => {
                        if self.config.side_back == 0 {
                            0x113
                        } else {
                            self.config.side_back
                        }
                    }
                    _ => {
                        if self.config.side_forward == 0 {
                            0x114
                        } else {
                            self.config.side_forward
                        }
                    }
                };
                self.demo.button(0, raw, down, Instant::now(), &self.config);
            }
            1..=248 => self
                .demo
                .button(0, code, down, Instant::now(), &self.config),
            _ => {}
        }
    }
}

impl Drop for App {
    fn drop(&mut self) {
        if let Some(overlay) = &mut self.overlay {
            let _ = overlay.clear();
        }
        self.capture = None;
    }
}

fn earlier(next: &mut Option<Duration>, candidate: Option<Duration>) {
    if let Some(candidate) = candidate {
        *next = Some(next.map_or(candidate, |current| current.min(candidate)));
    }
}

type SaveState = (Option<Config>, Option<String>, bool);
struct SaveWorker {
    state: Arc<(Mutex<SaveState>, Condvar)>,
    worker: Option<JoinHandle<()>>,
}

impl SaveWorker {
    fn new(path: PathBuf, wake: Wake) -> std::io::Result<Self> {
        let state = Arc::new((Mutex::new((None::<Config>, None, false)), Condvar::new()));
        let shared = state.clone();
        let worker = thread::Builder::new()
            .name("inputetch-settings".into())
            .spawn(move || {
                let (mutex, condvar) = &*shared;
                loop {
                    let Ok(state) = mutex.lock() else {
                        break;
                    };
                    let Ok(mut state) =
                        condvar.wait_while(state, |(pending, _, stop)| pending.is_none() && !*stop)
                    else {
                        break;
                    };
                    let pending = state.0.take();
                    let stop = state.2;
                    drop(state);
                    if let Some(config) = pending
                        && let Err(error) = config::save(&path, &config)
                        && let Ok(mut state) = mutex.lock()
                    {
                        state.1 = Some(format!("Could not save preferences: {error}"));
                        wake.notify();
                    }
                    if stop {
                        break;
                    }
                }
            })?;
        Ok(Self {
            state,
            worker: Some(worker),
        })
    }
    fn store(&self, config: &Config) {
        let (mutex, condvar) = &*self.state;
        if let Ok(mut state) = mutex.lock() {
            state.0 = Some(config.clone());
            condvar.notify_one();
        }
    }
    fn error(&self) -> Option<String> {
        self.state
            .0
            .lock()
            .ok()
            .and_then(|mut state| state.1.take())
    }
}
impl Drop for SaveWorker {
    fn drop(&mut self) {
        if let Ok(mut state) = self.state.0.lock() {
            state.2 = true;
            self.state.1.notify_one();
        }
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

// Qt creates, owns and destroys each App on its GUI thread. Every call borrows it
// for the duration of the call. Qt only copies returned strings and pixels.
fn app_call<T>(app: *mut App, default: T, run: impl FnOnce(&mut App) -> T) -> T {
    if app.is_null() {
        return default;
    }
    let result = catch_unwind(AssertUnwindSafe(|| {
        // SAFETY: Qt owns the valid pointer and calls the bridge only on its GUI thread.
        run(unsafe { &mut *app })
    }));
    match result {
        Ok(result) => result,
        Err(_) => {
            eprintln!("Input Etch stopped after an unexpected internal error.");
            std::process::abort();
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn inputetch_create() -> *mut App {
    match catch_unwind(App::new) {
        Ok(Ok(app)) => Box::into_raw(Box::new(app)),
        Ok(Err(error)) => {
            eprintln!("Input Etch initialization failed: {error}");
            std::ptr::null_mut()
        }
        Err(_) => std::ptr::null_mut(),
    }
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_destroy(app: *mut App) {
    if !app.is_null() {
        // SAFETY: QApplication guarantees a single final call after all callbacks stop.
        let _ = catch_unwind(AssertUnwindSafe(|| drop(unsafe { Box::from_raw(app) })));
    }
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_fd(app: *mut App, which: u8) -> c_int {
    app_call(app, -1, |a| match which {
        0 => a.wake.as_raw_fd(),
        1 => a.monitor.as_ref().map_or(-1, AsRawFd::as_raw_fd),
        2 => a.overlay.as_ref().map_or(-1, Overlay::fd),
        _ => -1,
    })
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_event(app: *mut App, which: u8) {
    app_call(app, (), |a| match which {
        0 => a.wakeup(),
        1 => a.refresh_devices(),
        2 => a.update_overlay(),
        _ => {}
    });
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_toggle(app: *mut App, start: bool) {
    app_call(app, (), |a| {
        if start {
            a.start_capture();
        } else {
            a.pause("Capture paused.");
        }
    });
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_set(app: *mut App, key: *const c_char, value: *const c_char) {
    if key.is_null() || value.is_null() {
        return;
    }
    app_call(app, (), |app| {
        // SAFETY: Qt passes NUL-terminated UTF-8/JSON backed by live QByteArrays.
        if let (Ok(key), Ok(value)) =
            unsafe { (CStr::from_ptr(key).to_str(), CStr::from_ptr(value).to_str()) }
            && let Ok([value]) = serde_json::from_str::<[Value; 1]>(value)
        {
            app.update(key, value);
        }
    });
}
#[repr(C)]
pub struct SnapPoint {
    x: i32,
    y: i32,
    valid: bool,
}

#[unsafe(no_mangle)]
extern "C" fn inputetch_snap(app: *mut App, key: u16, x: f32, y: f32) -> SnapPoint {
    let empty = || SnapPoint {
        x: 0,
        y: 0,
        valid: false,
    };
    app_call(app, empty(), |app| {
        layout::snap(&layout::grid_keys(&app.config), key, x, y).map_or_else(empty, |point| {
            SnapPoint {
                x: i32::from(point.x),
                y: i32::from(point.y),
                valid: true,
            }
        })
    })
}

#[unsafe(no_mangle)]
extern "C" fn inputetch_session(app: *mut App, session: u8) {
    app_call(app, (), |a| a.session(session));
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_tick(app: *mut App, w: u32, h: u32) -> i32 {
    app_call(app, NO_UPDATE, |a| a.tick(w, h))
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_icon(pixels: *mut u8, side: u32) -> bool {
    use resvg::{
        tiny_skia::{PixmapMut, Transform},
        usvg,
    };
    if pixels.is_null() || !(16..=256).contains(&side) {
        return false;
    }
    // Qt owns a premultiplied RGBA image with a tightly packed 4-byte stride.
    let storage =
        unsafe { std::slice::from_raw_parts_mut(pixels, side as usize * side as usize * 4) };
    storage.fill(0);
    let logo = include_str!("../assets/input-etch-logo.svg");
    let Ok(tree) = usvg::Tree::from_str(logo, &usvg::Options::default()) else {
        return false;
    };
    let Some(mut image) = PixmapMut::from_bytes(storage, side, side) else {
        return false;
    };
    let scale = side as f32 / tree.size().width();
    resvg::render(&tree, Transform::from_scale(scale, scale), &mut image);
    true
}

#[unsafe(no_mangle)]
extern "C" fn inputetch_demo(app: *mut App, code: u16, down: bool) {
    app_call(app, (), |a| a.demo(code, down));
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_ui_revision(app: *mut App) -> u64 {
    app_call(app, 0, |a| a.ui_revision)
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_view(app: *mut App) -> *const c_char {
    app_call(app, std::ptr::null(), App::view)
}
#[repr(C)]
pub struct PreviewFrame {
    pixels: *const u8,
    width: u32,
    height: u32,
    revision: u64,
}
#[unsafe(no_mangle)]
extern "C" fn inputetch_preview(app: *mut App) -> PreviewFrame {
    let empty = || PreviewFrame {
        pixels: std::ptr::null(),
        width: 0,
        height: 0,
        revision: 0,
    };
    app_call(app, empty(), |a| {
        a.preview.as_ref().map_or_else(empty, |(_, frame)| {
            let pixels = frame.pixels();
            PreviewFrame {
                pixels: pixels.data().as_ptr(),
                width: pixels.width(),
                height: pixels.height(),
                revision: a.preview_revision,
            }
        })
    })
}

#[cfg(test)]
#[path = "soak.rs"]
mod soak;
