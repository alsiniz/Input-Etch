use crate::{config::Config, keys::MOUSE_FIRST, state::normalize};
use evdev::{EventType, RelativeAxisCode, SynchronizationCode, raw_stream::RawDevice};
use serde::Serialize;
use std::{
    ffi::CString,
    fs::OpenOptions,
    io::{self, Read, Write},
    os::{
        fd::AsRawFd,
        unix::{
            ffi::OsStrExt,
            fs::{MetadataExt, OpenOptionsExt},
            net::UnixStream,
        },
    },
    path::{Path, PathBuf},
    sync::{
        Arc, Mutex, RwLock,
        mpsc::{self, Receiver, SyncSender, TrySendError},
    },
    thread::{self, JoinHandle},
    time::Instant,
};

#[derive(Clone, Serialize)]
pub struct InputDevice {
    pub id: String,
    name: String,
    keyboard: bool,
    mouse: bool,
    readable: bool,
    #[serde(skip)]
    path: PathBuf,
    #[serde(skip)]
    devnum: u64,
}

pub fn discover() -> io::Result<Vec<InputDevice>> {
    let mut scan = udev::Enumerator::new()?;
    scan.match_subsystem("input")?;
    let seat = std::env::var("XDG_SEAT").unwrap_or_else(|_| "seat0".into());
    let mut seen = std::collections::BTreeSet::new();
    let mut result = Vec::new();
    for device in scan.scan_devices()? {
        let Some(path) = device.devnode() else {
            continue;
        };
        if path.parent() != Some(Path::new("/dev/input"))
            || !path
                .file_name()
                .is_some_and(|name| name.as_encoded_bytes().starts_with(b"event"))
        {
            continue;
        }
        let property = |key| device.property_value(key).and_then(|value| value.to_str());
        if property("ID_SEAT").unwrap_or("seat0") != seat {
            continue;
        }
        let keyboard = property("ID_INPUT_KEYBOARD") == Some("1");
        let mouse = (property("ID_INPUT_MOUSE") == Some("1")
            || property("ID_INPUT_TRACKBALL") == Some("1"))
            && property("ID_INPUT_TOUCHPAD") != Some("1");
        if !keyboard && !mouse {
            continue;
        }
        let Some(devnum) = device.devnum() else {
            continue;
        };
        if !seen.insert(devnum) {
            continue;
        }
        let mut links = device
            .property_value("DEVLINKS")
            .and_then(|s| s.to_str())
            .unwrap_or("")
            .split_ascii_whitespace();
        let id = links
            .clone()
            .find(|link| link.starts_with("/dev/input/by-id/"))
            .or_else(|| links.find(|link| link.starts_with("/dev/input/by-path/")))
            .map(str::to_owned)
            .or_else(|| {
                device
                    .syspath()
                    .parent()
                    .and_then(|p| p.parent())
                    .map(|p| format!("{}:{keyboard}:{mouse}", p.to_string_lossy()))
            });
        let Some(id) = id.filter(|id| id.len() <= 350 && !id.chars().any(char::is_control)) else {
            continue;
        };
        let name = device
            .parent()
            .and_then(|parent| {
                parent
                    .attribute_value("name")
                    .map(|value| value.to_string_lossy().into_owned())
            })
            .or_else(|| property("ID_MODEL_FROM_DATABASE").map(str::to_owned))
            .unwrap_or_else(|| path.to_string_lossy().into_owned());
        let readable = CString::new(path.as_os_str().as_bytes()).is_ok_and(|path| {
            // SAFETY: path is a valid NUL-terminated string and access performs no write.
            unsafe { libc::access(path.as_ptr(), libc::R_OK) == 0 }
        });
        if result.len() == 96 {
            break;
        }
        result.push(InputDevice {
            id,
            name,
            keyboard,
            mouse,
            readable,
            path: path.into(),
            devnum,
        });
    }
    result.sort_by(|a, b| a.name.cmp(&b.name).then_with(|| a.id.cmp(&b.id)));
    result.dedup_by(|a, b| a.id == b.id);
    Ok(result)
}

pub fn monitor() -> io::Result<udev::MonitorSocket> {
    udev::MonitorBuilder::new()?
        .match_subsystem("input")?
        .listen()
}

#[derive(Clone)]
pub struct Wake(Arc<UnixStream>);

impl Wake {
    pub fn pair() -> io::Result<(UnixStream, Self)> {
        let (reader, writer) = UnixStream::pair()?;
        reader.set_nonblocking(true)?;
        writer.set_nonblocking(true)?;
        Ok((reader, Self(Arc::new(writer))))
    }

    pub fn notify(&self) {
        // A full socket already guarantees pending wakeup.
        let _ = (&*self.0).write(&[1]);
    }
}

#[derive(Clone, Copy)]
pub enum Update {
    Started,
    ResetDevice {
        device: usize,
        when: Instant,
    },
    Button {
        device: usize,
        raw: u16,
        down: bool,
        when: Instant,
    },
    Wheel {
        up: bool,
        when: Instant,
    },
}

pub struct Capture {
    pub updates: Receiver<Update>,
    pub filter: Arc<RwLock<Config>>,
    failure: Arc<Mutex<Option<String>>>,
    _stop: UnixStream,
    worker: Option<JoinHandle<()>>,
}

impl Capture {
    pub fn start(devices: &[InputDevice], config: &Config, wake: Wake) -> Result<Self, String> {
        if config.devices.is_empty() {
            return Err("Select at least one keyboard or mouse in Capture first.".into());
        }
        let devices: Vec<_> = devices
            .iter()
            .filter(|d| config.devices.contains(&d.id))
            .cloned()
            .collect();
        if devices.len() != config.devices.len() {
            return Err(
                "A selected device is disconnected. Reconnect it or update the selection.".into(),
            );
        }
        let (cancel, stop) = UnixStream::pair().map_err(|e| e.to_string())?;
        let (send, updates) = mpsc::sync_channel(1024);
        let filter = Arc::new(RwLock::new(config.clone()));
        let failure = Arc::new(Mutex::new(None));
        let thread_filter = filter.clone();
        let thread_failure = failure.clone();
        let worker = thread::Builder::new()
            .name("inputetch-capture".into())
            .spawn(move || {
                if let Err(err) = capture_loop(devices, &cancel, &send, &thread_filter, &wake) {
                    if let Ok(mut failure) = thread_failure.lock() {
                        *failure = Some(err);
                    }
                    wake.notify();
                }
            })
            .map_err(|e| e.to_string())?;
        Ok(Self {
            updates,
            filter,
            failure,
            _stop: stop,
            worker: Some(worker),
        })
    }

    pub fn failure(&self) -> Option<String> {
        self.failure
            .lock()
            .ok()
            .and_then(|mut failure| failure.take())
    }
}

impl Drop for Capture {
    fn drop(&mut self) {
        let _ = self._stop.shutdown(std::net::Shutdown::Both);
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

fn open_device(device: &InputDevice) -> Result<RawDevice, String> {
    let file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NONBLOCK | libc::O_NOFOLLOW)
        .open(&device.path)
        .map_err(|err| {
            format!(
                "Cannot read {} ({}): {err}. See the device-access instructions.",
                device.name,
                device.path.display()
            )
        })?;
    if file.metadata().map_err(|err| err.to_string())?.rdev() != device.devnum {
        return Err(
            "A selected device was replaced. Refresh the device list and start again.".into(),
        );
    }
    RawDevice::from_fd(file.into())
        .map_err(|err| format!("Cannot initialize {}: {err}", device.name))
}

fn capture_loop(
    devices: Vec<InputDevice>,
    cancel: &UnixStream,
    send: &SyncSender<Update>,
    filter: &RwLock<Config>,
    wake: &Wake,
) -> Result<(), String> {
    let mut opened: Vec<_> = devices.iter().map(open_device).collect::<Result<_, _>>()?;
    enqueue(send, Update::Started)?;
    wake.notify();
    let mut scroll = vec![WheelPacket::default(); devices.len()];
    let mut recovering = vec![false; devices.len()];
    let mut fds = Vec::with_capacity(opened.len() + 1);
    fds.push(libc::pollfd {
        fd: cancel.as_raw_fd(),
        events: libc::POLLIN,
        revents: 0,
    });
    fds.extend(opened.iter().map(|dev| libc::pollfd {
        fd: dev.as_raw_fd(),
        events: libc::POLLIN,
        revents: 0,
    }));

    loop {
        // SAFETY: fds points to len initialized pollfd records for the entire call.
        if unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, -1) } < 0 {
            let err = io::Error::last_os_error();
            if err.kind() == io::ErrorKind::Interrupted {
                continue;
            }
            return Err(format!("Input polling failed: {err}"));
        }
        if fds[0].revents != 0 {
            return Ok(());
        }
        let mut notify = false;
        for (i, (device, fd)) in opened.iter_mut().zip(&fds[1..]).enumerate() {
            if fd.revents & (libc::POLLERR | libc::POLLHUP | libc::POLLNVAL) != 0 {
                return Err(format!(
                    "{} disconnected or stopped reporting input.",
                    devices[i].name
                ));
            }
            if fd.revents & libc::POLLIN == 0 {
                continue;
            }
            let events = match device.fetch_events() {
                Ok(events) => events,
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => continue,
                Err(e) => return Err(format!("{} stopped reporting input: {e}", devices[i].name)),
            };
            let config = filter.read().map_err(|_| "Input filter unavailable")?;
            let mut report = false;
            for event in events {
                let now = Instant::now();
                let kind = event.event_type();
                let code = event.code();
                if kind == EventType::SYNCHRONIZATION && code == SynchronizationCode::SYN_DROPPED.0
                {
                    scroll[i] = WheelPacket::default();
                    recovering[i] = true;
                    report = false;
                    enqueue(
                        send,
                        Update::ResetDevice {
                            device: i,
                            when: now,
                        },
                    )?;
                    notify = true;
                } else if recovering[i] {
                    report |= kind == EventType::SYNCHRONIZATION
                        && code == SynchronizationCode::SYN_REPORT.0;
                } else if kind == EventType::KEY
                    && selected(&devices[i], &config, code)
                    && matches!(event.value(), 0 | 1)
                {
                    enqueue(
                        send,
                        Update::Button {
                            device: i,
                            raw: code,
                            down: event.value() == 1,
                            when: now,
                        },
                    )?;
                    notify = true;
                } else if kind == EventType::RELATIVE && devices[i].mouse && config.mouse {
                    scroll[i].push(code, event.value());
                } else if kind == EventType::SYNCHRONIZATION
                    && code == SynchronizationCode::SYN_REPORT.0
                {
                    for up in scroll[i].take() {
                        if config.mouse && config.mouse_actions & (1 << if up { 3 } else { 4 }) != 0
                        {
                            enqueue(send, Update::Wheel { up, when: now })?;
                            notify = true;
                        }
                    }
                }
            }
            if recovering[i] && report {
                let held = device.get_key_state().map_err(|err| {
                    format!("{} could not resynchronize: {err}", devices[i].name,)
                })?;
                let when = Instant::now();
                for code in held
                    .iter()
                    .map(|key| key.0)
                    .filter(|code| selected(&devices[i], &config, *code))
                {
                    enqueue(
                        send,
                        Update::Button {
                            device: i,
                            raw: code,
                            down: true,
                            when,
                        },
                    )?;
                    notify = true;
                }
                recovering[i] = false;
            }
        }
        if notify {
            wake.notify();
        }
    }
}

fn selected(device: &InputDevice, config: &Config, raw: u16) -> bool {
    let id = normalize(config, raw);
    if (MOUSE_FIRST..MOUSE_FIRST + 7).contains(&id) {
        device.mouse && config.mouse && config.mouse_actions & (1 << (id - MOUSE_FIRST)) != 0
    } else {
        device.keyboard && config.keyboard && config.selected.contains(&raw)
    }
}

fn enqueue(send: &SyncSender<Update>, event: Update) -> Result<(), String> {
    send.try_send(event).map_err(|error| match error {
        TrySendError::Full(_) => {
            "Input event queue overflowed. Capture paused to clear held controls.".into()
        }
        TrySendError::Disconnected(_) => "Input receiver closed.".into(),
    })
}

pub fn drain(wake: &mut UnixStream) {
    let mut buffer = [0_u8; 1024];
    while wake.read(&mut buffer).is_ok_and(|size| size > 0) {}
}

#[derive(Clone, Copy, Default)]
struct WheelPacket {
    legacy: u8,
    high: u8,
}

impl WheelPacket {
    fn push(&mut self, code: u16, value: i32) {
        let bits = match RelativeAxisCode(code) {
            RelativeAxisCode::REL_WHEEL => &mut self.legacy,
            RelativeAxisCode::REL_WHEEL_HI_RES => &mut self.high,
            _ => return,
        };
        *bits |= match value.cmp(&0) {
            std::cmp::Ordering::Greater => 1,
            std::cmp::Ordering::Less => 2,
            std::cmp::Ordering::Equal => 0,
        };
    }

    fn take(&mut self) -> impl Iterator<Item = bool> {
        let packet = std::mem::take(self);
        let bits = if packet.high != 0 {
            packet.high
        } else {
            packet.legacy
        };
        [true, false]
            .into_iter()
            .enumerate()
            .filter_map(move |(i, up)| (bits & (1 << i) != 0).then_some(up))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn high_resolution_takes_precedence_over_legacy_scroll() {
        let mut wheel = WheelPacket::default();
        wheel.push(RelativeAxisCode::REL_WHEEL.0, -1);
        wheel.push(RelativeAxisCode::REL_WHEEL_HI_RES.0, 15);
        wheel.push(RelativeAxisCode::REL_X.0, -9);
        assert_eq!(wheel.take().collect::<Vec<_>>(), [true]);
        assert_eq!(wheel.take().count(), 0);
        wheel.push(RelativeAxisCode::REL_WHEEL.0, -1);
        assert_eq!(wheel.take().collect::<Vec<_>>(), [false]);
    }
}
