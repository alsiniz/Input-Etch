use super::{Monitor, argb};
use crate::config::Config;
use resvg::tiny_skia::Pixmap;
use std::os::fd::AsRawFd;
use x11rb::{
    connection::Connection as _,
    protocol::{Event, randr, render, shape, xproto::*},
    rust_connection::RustConnection,
};

type Result<T> = std::result::Result<T, String>;

#[derive(Clone)]
struct Output {
    name: String,
    x: i16,
    y: i16,
    w: u16,
    h: u16,
    primary: bool,
}
struct WindowState {
    id: Window,
    gc: Gcontext,
    colormap: Colormap,
    width: u16,
    height: u16,
    mapped: bool,
}
pub struct X11 {
    conn: RustConnection,
    root: Window,
    visual: Visualid,
    manager: Atom,
    outputs: Vec<Output>,
    fallback: Output,
    window: Option<WindowState>,
    bytes: Vec<u8>,
}

fn error(e: impl std::fmt::Display) -> String {
    e.to_string()
}

impl X11 {
    pub fn connect() -> Result<Self> {
        let (conn, index) =
            x11rb::connect(None).map_err(|e| format!("X11 display unavailable: {e}"))?;
        let screen = &conn.setup().roots[index];
        let root = screen.root;
        let manager = atom(&conn, format!("_NET_WM_CM_S{index}").as_bytes())?;
        if conn
            .get_selection_owner(manager)
            .map_err(error)?
            .reply()
            .map_err(error)?
            .owner
            == 0
        {
            return Err("The X11 session needs a compositor for a transparent desktop overlay. OBS output is available.".into());
        }
        shape::query_version(&conn)
            .map_err(error)?
            .reply()
            .map_err(error)?;
        let formats = render::query_pict_formats(&conn)
            .map_err(error)?
            .reply()
            .map_err(error)?;
        let visual = formats
            .screens
            .get(index)
            .and_then(|screen| screen.depths.iter().find(|d| d.depth == 32))
            .and_then(|depth| {
                depth.visuals.iter().find(|vis| {
                    formats.formats.iter().any(|f| {
                        f.id == vis.format
                            && f.direct.alpha_mask == 255
                            && f.direct.alpha_shift == 24
                            && f.direct.red_shift == 16
                            && f.direct.green_shift == 8
                            && f.direct.blue_shift == 0
                    })
                })
            })
            .ok_or("No compatible X11 ARGB visual.")?
            .visual;
        let fallback = Output {
            name: "X11 screen".into(),
            x: 0,
            y: 0,
            w: screen.width_in_pixels,
            h: screen.height_in_pixels,
            primary: true,
        };
        let _ = randr::select_input(
            &conn,
            root,
            randr::NotifyMask::SCREEN_CHANGE | randr::NotifyMask::OUTPUT_CHANGE,
        );
        conn.flush().map_err(error)?;
        let mut overlay = Self {
            conn,
            root,
            visual,
            manager,
            outputs: Vec::new(),
            fallback,
            window: None,
            bytes: Vec::new(),
        };
        overlay.scan();
        Ok(overlay)
    }

    fn scan(&mut self) {
        self.outputs = randr::get_monitors(&self.conn, self.root, true)
            .ok()
            .and_then(|reply| reply.reply().ok())
            .map(|reply| {
                reply
                    .monitors
                    .into_iter()
                    .take(32)
                    .filter_map(|monitor| {
                        let name = self
                            .conn
                            .get_atom_name(monitor.name)
                            .ok()?
                            .reply()
                            .ok()?
                            .name;
                        Some(Output {
                            name: String::from_utf8_lossy(&name).into(),
                            x: monitor.x,
                            y: monitor.y,
                            w: monitor.width,
                            h: monitor.height,
                            primary: monitor.primary,
                        })
                    })
                    .collect()
            })
            .unwrap_or_default();
    }

    pub fn monitor_list(&self) -> Vec<Monitor> {
        self.outputs
            .iter()
            .map(|o| Monitor {
                id: o.name.clone(),
                label: o.name.clone(),
            })
            .collect()
    }
    pub fn fd(&self) -> i32 {
        self.conn.stream().as_raw_fd()
    }

    pub fn dispatch(&mut self) -> Result<bool> {
        let mut changed = false;
        while let Some(event) = self.conn.poll_for_event().map_err(error)? {
            match event {
                Event::RandrNotify(_) | Event::RandrScreenChangeNotify(_) => changed = true,
                Event::Expose(_) => changed = true,
                Event::Error(error) => {
                    return Err(format!("X11 overlay request failed: {error:?}"));
                }
                _ => {}
            }
        }
        if changed {
            self.scan();
        }
        Ok(changed)
    }

    pub fn configure(&mut self, c: &Config, (w, h): (u32, u32)) -> Result<()> {
        if !c.desktop {
            return self.clear();
        }
        if self
            .conn
            .get_selection_owner(self.manager)
            .map_err(error)?
            .reply()
            .map_err(error)?
            .owner
            == 0
        {
            self.clear()?;
            return Err("The X11 compositor is unavailable.".into());
        }
        let screen = self
            .outputs
            .iter()
            .find(|o| o.name == c.monitor)
            .or_else(|| self.outputs.iter().find(|o| o.primary))
            .or_else(|| self.outputs.first())
            .unwrap_or(&self.fallback)
            .clone();
        let dx = c.offset_x.min(screen.w / 2);
        let dy = c.offset_y.min(screen.h / 2);
        let fit = (f32::from(screen.w.saturating_sub(dx)) / w as f32)
            .min(f32::from(screen.h.saturating_sub(dy)) / h as f32)
            .min(1.);
        let w = ((w as f32 * fit).floor() as u16).max(1);
        let h = ((h as f32 * fit).floor() as u16).max(1);
        let x = (i32::from(screen.x)
            + i32::from(if c.anchor.is_multiple_of(2) {
                dx
            } else {
                screen.w.saturating_sub(dx + w)
            }))
        .clamp(i16::MIN.into(), i16::MAX.into()) as i16;
        let y = (i32::from(screen.y)
            + i32::from(if c.anchor < 2 {
                dy
            } else {
                screen.h.saturating_sub(dy + h)
            }))
        .clamp(i16::MIN.into(), i16::MAX.into()) as i16;
        if self.window.is_none() {
            self.window = Some(self.window(x, y, w, h)?);
        } else if let Some(window) = &mut self.window {
            window.width = w;
            window.height = h;
            self.conn
                .configure_window(
                    window.id,
                    &ConfigureWindowAux::new()
                        .x(i32::from(x))
                        .y(i32::from(y))
                        .width(u32::from(w))
                        .height(u32::from(h))
                        .stack_mode(StackMode::ABOVE),
                )
                .map_err(error)?;
        }
        self.conn.flush().map_err(error)
    }

    fn window(&self, x: i16, y: i16, width: u16, height: u16) -> Result<WindowState> {
        let colormap = self.conn.generate_id().map_err(error)?;
        let id = self.conn.generate_id().map_err(error)?;
        let gc = self.conn.generate_id().map_err(error)?;
        let checked = (|| {
            self.conn
                .create_colormap(ColormapAlloc::NONE, colormap, self.root, self.visual)
                .map_err(error)?
                .check()
                .map_err(error)?;
            self.conn
                .create_window(
                    32,
                    id,
                    self.root,
                    x,
                    y,
                    width,
                    height,
                    0,
                    WindowClass::INPUT_OUTPUT,
                    self.visual,
                    &CreateWindowAux::new()
                        .background_pixel(0)
                        .border_pixel(0)
                        .colormap(colormap)
                        .override_redirect(1)
                        .event_mask(EventMask::EXPOSURE),
                )
                .map_err(error)?
                .check()
                .map_err(error)?;
            self.conn
                .create_gc(gc, id, &CreateGCAux::new().graphics_exposures(0))
                .map_err(error)?
                .check()
                .map_err(error)?;
            shape::rectangles(
                &self.conn,
                shape::SO::SET,
                shape::SK::INPUT,
                ClipOrdering::UNSORTED,
                id,
                0,
                0,
                &[],
            )
            .map_err(error)?
            .check()
            .map_err(error)?;
            Ok(WindowState {
                id,
                gc,
                colormap,
                width,
                height,
                mapped: false,
            })
        })();
        if checked.is_err() {
            let _ = self.conn.free_gc(gc);
            let _ = self.conn.destroy_window(id);
            let _ = self.conn.free_colormap(colormap);
            let _ = self.conn.flush();
        }
        checked
    }

    pub fn ready_size(&self) -> Option<(u32, u32)> {
        self.window
            .as_ref()
            .map(|w| (w.width.into(), w.height.into()))
    }

    pub fn present(&mut self, pixmap: &Pixmap) -> Result<()> {
        let Some(w) = &mut self.window else {
            return Ok(());
        };
        if !w.mapped {
            self.conn.map_window(w.id).map_err(error)?;
            w.mapped = true;
        }
        argb(pixmap.data(), &mut self.bytes);
        let stride = usize::from(w.width) * 4;
        let rows = (65504 / stride).max(1);
        for (part, pixels) in self.bytes.chunks(rows * stride).enumerate() {
            self.conn
                .put_image(
                    ImageFormat::Z_PIXMAP,
                    w.id,
                    w.gc,
                    w.width,
                    (pixels.len() / stride) as u16,
                    0,
                    (part * rows) as i16,
                    0,
                    32,
                    pixels,
                )
                .map_err(error)?;
        }
        self.conn.flush().map_err(error)
    }

    pub fn clear(&mut self) -> Result<()> {
        if let Some(w) = self.window.take() {
            self.conn.free_gc(w.gc).map_err(error)?;
            self.conn.destroy_window(w.id).map_err(error)?;
            self.conn.free_colormap(w.colormap).map_err(error)?;
            self.conn.flush().map_err(error)?;
        }
        Ok(())
    }
}

fn atom(conn: &RustConnection, name: &[u8]) -> Result<Atom> {
    Ok(conn
        .intern_atom(false, name)
        .map_err(error)?
        .reply()
        .map_err(error)?
        .atom)
}
