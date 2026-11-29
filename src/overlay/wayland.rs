use super::{Monitor, argb};
use crate::config::Config;
use resvg::tiny_skia::Pixmap;
use std::{
    collections::BTreeMap,
    fs::File,
    io,
    os::{
        fd::{AsRawFd, FromRawFd},
        unix::fs::FileExt,
    },
};
use wayland_client::{
    Connection, Dispatch, EventQueue, Proxy, QueueHandle, WEnum, delegate_noop,
    globals::{GlobalListContents, registry_queue_init},
    protocol::{
        wl_buffer, wl_callback, wl_compositor, wl_output, wl_region, wl_registry, wl_shm,
        wl_shm_pool, wl_surface,
    },
};
use wayland_protocols::{
    wp::fractional_scale::v1::client::{
        wp_fractional_scale_manager_v1 as fractional_manager, wp_fractional_scale_v1 as fractional,
    },
    wp::viewporter::client::{wp_viewport as viewport, wp_viewporter as viewporter},
};
use wayland_protocols_wlr::layer_shell::v1::client::{
    zwlr_layer_shell_v1 as shell, zwlr_layer_surface_v1 as layer,
};

type Result<T> = std::result::Result<T, String>;

struct Screen {
    object: wl_output::WlOutput,
    name: String,
    description: String,
    scale: u32,
    mode: (u32, u32),
    rotated: bool,
}

impl Screen {
    fn logical_size(&self) -> (u32, u32) {
        let (w, h) = if self.rotated {
            (self.mode.1, self.mode.0)
        } else {
            self.mode
        };
        (w / self.scale, h / self.scale)
    }
}

struct Buffer {
    handle: wl_buffer::WlBuffer,
    file: File,
    size: (u32, u32),
    busy: bool,
}

impl Drop for Buffer {
    fn drop(&mut self) {
        self.handle.destroy();
    }
}

struct Surface {
    handle: wl_surface::WlSurface,
    layer: layer::ZwlrLayerSurfaceV1,
    scaling: Option<(fractional::WpFractionalScaleV1, viewport::WpViewport)>,
    chosen: u32,
    requested: (u32, u32),
    configured: Option<(u32, u32)>,
    fractional: Option<u32>,
    callback: Option<wl_callback::WlCallback>,
    slots: Vec<Buffer>,
    closed: bool,
}

impl Drop for Surface {
    fn drop(&mut self) {
        if let Some((fractional, viewport)) = self.scaling.take() {
            fractional.destroy();
            viewport.destroy();
        }
        self.layer.destroy();
        self.handle.destroy();
    }
}

#[derive(Default)]
struct State {
    outputs: BTreeMap<u32, Screen>,
    surface: Option<Surface>,
    topology: bool,
}

impl State {
    fn bind_output(
        &mut self,
        registry: &wl_registry::WlRegistry,
        id: u32,
        version: u32,
        queue: &QueueHandle<Self>,
    ) {
        if version < 2 || self.outputs.len() >= 32 || self.outputs.contains_key(&id) {
            return;
        }
        let object = registry.bind(id, version.min(4), queue, id);
        self.outputs.insert(
            id,
            Screen {
                object,
                name: format!("output-{id}"),
                description: String::new(),
                scale: 1,
                mode: (8192, 4320),
                rotated: false,
            },
        );
        self.topology = true;
    }
}

pub struct Wayland {
    conn: Connection,
    queue: EventQueue<State>,
    compositor: wl_compositor::WlCompositor,
    shm: wl_shm::WlShm,
    shell: shell::ZwlrLayerShellV1,
    fractional: Option<(
        fractional_manager::WpFractionalScaleManagerV1,
        viewporter::WpViewporter,
    )>,
    state: State,
    bytes: Vec<u8>,
}

impl Wayland {
    pub fn connect() -> Result<Self> {
        let conn = Connection::connect_to_env()
            .map_err(|e| format!("Wayland display unavailable: {e}"))?;
        let (globals, mut queue) =
            registry_queue_init::<State>(&conn).map_err(|e| e.to_string())?;
        let qh = queue.handle();
        let shell = globals
            .bind(&qh, 1..=4, ())
            .map_err(|_| "This compositor lacks Wayland layer-shell. OBS output is available.")?;
        let compositor = globals.bind(&qh, 4..=6, ()).map_err(|e| e.to_string())?;
        let shm = globals.bind(&qh, 1..=1, ()).map_err(|e| e.to_string())?;
        let fractional = globals
            .bind(&qh, 1..=1, ())
            .ok()
            .zip(globals.bind(&qh, 1..=1, ()).ok());
        let mut state = State::default();
        for global in globals.contents().clone_list() {
            if global.interface == "wl_output" {
                state.bind_output(globals.registry(), global.name, global.version, &qh);
            }
        }
        queue.roundtrip(&mut state).map_err(|e| e.to_string())?;
        state.topology = false;
        Ok(Self {
            conn,
            queue,
            compositor,
            shm,
            shell,
            fractional,
            state,
            bytes: Vec::new(),
        })
    }

    pub fn fd(&self) -> i32 {
        self.conn.as_fd().as_raw_fd()
    }

    pub fn monitor_list(&self) -> Vec<Monitor> {
        self.state
            .outputs
            .values()
            .map(|o| Monitor {
                id: o.name.clone(),
                label: if o.description.is_empty() {
                    o.name.clone()
                } else {
                    format!("{} · {}", o.name, o.description)
                },
            })
            .collect()
    }

    pub fn dispatch(&mut self) -> Result<bool> {
        self.queue
            .dispatch_pending(&mut self.state)
            .map_err(|e| e.to_string())?;
        if let Some(read) = self.queue.prepare_read() {
            match read.read() {
                Ok(_) => {}
                Err(wayland_client::backend::WaylandError::Io(e))
                    if e.kind() == io::ErrorKind::WouldBlock => {}
                Err(e) => return Err(e.to_string()),
            }
        }
        self.queue
            .dispatch_pending(&mut self.state)
            .map_err(|e| e.to_string())?;
        if self.state.surface.as_ref().is_some_and(|s| s.closed) {
            self.state.surface = None;
            if !self.state.topology {
                return Err("The compositor closed the overlay surface.".into());
            }
        }
        self.flush()?;
        Ok(std::mem::take(&mut self.state.topology))
    }

    pub fn configure(&mut self, config: &Config, (w, h): (u32, u32)) -> Result<()> {
        if !config.desktop || self.state.outputs.is_empty() {
            return self.clear();
        }
        let selected = self
            .state
            .outputs
            .iter()
            .find(|(_, o)| o.name == config.monitor)
            .or_else(|| self.state.outputs.iter().next());
        let Some((&id, monitor)) = selected else {
            return Ok(());
        };
        let qh = self.queue.handle();
        if self.state.surface.as_ref().is_none_or(|s| s.chosen != id) {
            let handle = self.compositor.create_surface(&qh, ());
            let region = self.compositor.create_region(&qh, ());
            handle.set_input_region(Some(&region));
            region.destroy();
            let layer = self.shell.get_layer_surface(
                &handle,
                Some(&monitor.object),
                shell::Layer::Overlay,
                "inputetch".into(),
                &qh,
                (),
            );
            layer.set_exclusive_zone(0);
            layer.set_keyboard_interactivity(layer::KeyboardInteractivity::None);
            let scaling = self.fractional.as_ref().map(|(fractional, viewport)| {
                (
                    fractional.get_fractional_scale(&handle, &qh, ()),
                    viewport.get_viewport(&handle, &qh, ()),
                )
            });
            self.state.surface = Some(Surface {
                handle,
                layer,
                scaling,
                chosen: id,
                requested: (w, h),
                configured: None,
                fractional: None,
                callback: None,
                slots: Vec::new(),
                closed: false,
            });
        }
        let Some(surface) = &mut self.state.surface else {
            return Ok(());
        };
        let (mw, mh) = monitor.logical_size();
        let x = u32::from(config.offset_x).min(mw / 2);
        let y = u32::from(config.offset_y).min(mh / 2);
        let fit = ((mw.saturating_sub(x).max(1)) as f32 / w as f32)
            .min((mh.saturating_sub(y).max(1)) as f32 / h as f32)
            .min(1.);
        let size = (
            ((w as f32 * fit).floor() as u32).max(1),
            ((h as f32 * fit).floor() as u32).max(1),
        );
        let left = config.anchor.is_multiple_of(2);
        let top = config.anchor < 2;
        surface.requested = size;
        surface.layer.set_size(size.0, size.1);
        surface.layer.set_anchor(
            (if left {
                layer::Anchor::Left
            } else {
                layer::Anchor::Right
            }) | if top {
                layer::Anchor::Top
            } else {
                layer::Anchor::Bottom
            },
        );
        surface.layer.set_margin(
            if top { y as i32 } else { 0 },
            if left { 0 } else { x as i32 },
            if top { 0 } else { y as i32 },
            if left { x as i32 } else { 0 },
        );
        surface.handle.commit();
        self.flush()
    }

    pub fn current_size(&self) -> Option<(u32, u32)> {
        let surface = self.state.surface.as_ref()?;
        let (w, h) = surface.configured?;
        let output = self.state.outputs.get(&surface.chosen)?;
        let scale = surface.fractional.unwrap_or(output.scale * 120);
        Some(((w * scale).div_ceil(120), (h * scale).div_ceil(120)))
    }

    pub fn ready_size(&self) -> Option<(u32, u32)> {
        let surface = self.state.surface.as_ref()?;
        let size = self.current_size()?;
        (surface.callback.is_none()
            && (surface.slots.len() < 2
                || surface
                    .slots
                    .iter()
                    .any(|slot| !slot.busy || slot.size != size)))
        .then_some(size)
    }

    pub fn present(&mut self, pixmap: &Pixmap, safety: bool) -> Result<()> {
        let Some(surface) = &mut self.state.surface else {
            return Ok(());
        };
        let Some((w, h)) = surface.configured else {
            return Ok(());
        };
        let size = (pixmap.width(), pixmap.height());
        surface.slots.retain(|slot| slot.size == size);
        let free = surface.slots.iter().position(|slot| !slot.busy);
        let qh = self.queue.handle();
        let i = match free {
            Some(i) => i,
            None if surface.slots.len() < 2 || safety => {
                if surface.slots.len() >= 2 {
                    surface.slots.remove(0);
                }
                surface.slots.push(new_buffer(&self.shm, size, &qh)?);
                surface.slots.len() - 1
            }
            None => return Ok(()),
        };
        let slot = &mut surface.slots[i];
        argb(pixmap.data(), &mut self.bytes);
        slot.file
            .write_all_at(&self.bytes, 0)
            .map_err(|e| e.to_string())?;
        slot.busy = true;
        if let Some((_, viewport)) = &surface.scaling {
            viewport.set_destination(w as i32, h as i32);
        } else if let Some(screen) = self.state.outputs.get(&surface.chosen) {
            surface.handle.set_buffer_scale(screen.scale as i32);
        }
        surface.handle.attach(Some(&slot.handle), 0, 0);
        surface
            .handle
            .damage_buffer(0, 0, size.0 as i32, size.1 as i32);
        if surface.callback.is_none() {
            surface.callback = Some(surface.handle.frame(&qh, ()));
        }
        surface.handle.commit();
        self.flush()
    }

    pub fn clear(&mut self) -> Result<()> {
        self.state.surface = None;
        self.flush()
    }

    fn flush(&self) -> Result<()> {
        self.conn.flush().map_err(|e| e.to_string())
    }
}

use std::os::fd::AsFd;

fn new_buffer(shm: &wl_shm::WlShm, (w, h): (u32, u32), qh: &QueueHandle<State>) -> Result<Buffer> {
    // SAFETY: the name is a static C string, and ownership transfers once on success.
    let fd = unsafe { libc::memfd_create(c"inputetch-layer".as_ptr(), libc::MFD_CLOEXEC) };
    if fd < 0 {
        return Err(io::Error::last_os_error().to_string());
    }
    let file = unsafe { File::from_raw_fd(fd) };
    let stride = w.checked_mul(4).ok_or("Invalid Wayland stride")?;
    let size = stride
        .checked_mul(h)
        .and_then(|s| i32::try_from(s).ok())
        .ok_or("Invalid Wayland buffer size")?;
    file.set_len(size as u64).map_err(|e| e.to_string())?;
    let pool = shm.create_pool(file.as_fd(), size, qh, ());
    let handle = pool.create_buffer(
        0,
        w as i32,
        h as i32,
        stride as i32,
        wl_shm::Format::Argb8888,
        qh,
        (),
    );
    pool.destroy();
    Ok(Buffer {
        handle,
        file,
        size: (w, h),
        busy: false,
    })
}

impl Dispatch<wl_registry::WlRegistry, GlobalListContents> for State {
    fn event(
        state: &mut Self,
        proxy: &wl_registry::WlRegistry,
        event: wl_registry::Event,
        _: &GlobalListContents,
        _: &Connection,
        qh: &QueueHandle<Self>,
    ) {
        match event {
            wl_registry::Event::Global {
                name,
                interface,
                version,
            } if interface == "wl_output" => state.bind_output(proxy, name, version, qh),
            wl_registry::Event::GlobalRemove { name } => {
                if let Some(output) = state.outputs.remove(&name) {
                    if output.object.version() >= 3 {
                        output.object.release();
                    }
                    state.topology = true;
                }
            }
            _ => {}
        }
    }
}
impl Dispatch<wl_output::WlOutput, u32> for State {
    fn event(
        state: &mut Self,
        _: &wl_output::WlOutput,
        event: wl_output::Event,
        id: &u32,
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        let Some(output) = state.outputs.get_mut(id) else {
            return;
        };
        match event {
            wl_output::Event::Name { name } => output.name = name,
            wl_output::Event::Description { description } => output.description = description,
            wl_output::Event::Scale { factor } => output.scale = (factor as u32).clamp(1, 8),
            wl_output::Event::Mode {
                flags: WEnum::Value(flags),
                width,
                height,
                ..
            } if flags.contains(wl_output::Mode::Current) => {
                output.mode = (width.max(1) as u32, height.max(1) as u32);
            }
            wl_output::Event::Geometry {
                transform: WEnum::Value(transform),
                ..
            } => {
                output.rotated = matches!(
                    transform,
                    wl_output::Transform::_90
                        | wl_output::Transform::_270
                        | wl_output::Transform::Flipped90
                        | wl_output::Transform::Flipped270
                );
            }
            wl_output::Event::Done => state.topology = true,
            _ => {}
        }
    }
}
impl Dispatch<layer::ZwlrLayerSurfaceV1, ()> for State {
    fn event(
        state: &mut Self,
        target: &layer::ZwlrLayerSurfaceV1,
        event: layer::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        let Some(surface) = state.surface.as_mut().filter(|s| s.layer == *target) else {
            return;
        };
        match event {
            layer::Event::Configure {
                serial,
                width,
                height,
            } => {
                target.ack_configure(serial);
                surface.configured = Some((
                    if width == 0 {
                        surface.requested.0
                    } else {
                        width
                    },
                    if height == 0 {
                        surface.requested.1
                    } else {
                        height
                    },
                ));
            }
            layer::Event::Closed => surface.closed = true,
            _ => {}
        }
    }
}
impl Dispatch<wl_buffer::WlBuffer, ()> for State {
    fn event(
        state: &mut Self,
        buffer: &wl_buffer::WlBuffer,
        event: wl_buffer::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        if matches!(event, wl_buffer::Event::Release)
            && let Some(slot) = state
                .surface
                .as_mut()
                .and_then(|s| s.slots.iter_mut().find(|b| b.handle == *buffer))
        {
            slot.busy = false;
        }
    }
}
impl Dispatch<wl_callback::WlCallback, ()> for State {
    fn event(
        state: &mut Self,
        callback: &wl_callback::WlCallback,
        _: wl_callback::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        if let Some(surface) = state
            .surface
            .as_mut()
            .filter(|s| s.callback.as_ref() == Some(callback))
        {
            surface.callback = None;
        }
    }
}
impl Dispatch<fractional::WpFractionalScaleV1, ()> for State {
    fn event(
        state: &mut Self,
        proxy: &fractional::WpFractionalScaleV1,
        event: fractional::Event,
        _: &(),
        _: &Connection,
        _: &QueueHandle<Self>,
    ) {
        if let fractional::Event::PreferredScale { scale } = event
            && let Some(surface) = state
                .surface
                .as_mut()
                .filter(|s| s.scaling.as_ref().is_some_and(|(f, _)| f == proxy))
        {
            surface.fractional = Some(scale.clamp(120, 960));
        }
    }
}
delegate_noop!(State: ignore wl_compositor::WlCompositor);
delegate_noop!(State: ignore wl_surface::WlSurface);
delegate_noop!(State: ignore wl_region::WlRegion);
delegate_noop!(State: ignore wl_shm::WlShm);
delegate_noop!(State: ignore wl_shm_pool::WlShmPool);
delegate_noop!(State: ignore shell::ZwlrLayerShellV1);
delegate_noop!(State: ignore fractional_manager::WpFractionalScaleManagerV1);
delegate_noop!(State: ignore viewport::WpViewport);
delegate_noop!(State: ignore viewporter::WpViewporter);
