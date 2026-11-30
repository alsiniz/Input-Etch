mod wayland;
mod x11;

use crate::config::Config;
use resvg::tiny_skia::Pixmap;
use serde::Serialize;
use std::os::fd::RawFd;

#[derive(Clone, Debug, PartialEq, Eq, Serialize)]
pub struct Monitor {
    pub id: String,
    pub label: String,
}

pub enum Overlay {
    Wayland(Box<wayland::Wayland>),
    X11(Box<x11::X11>),
}

impl Overlay {
    pub fn connect() -> Result<Self, String> {
        let session = std::env::var("XDG_SESSION_TYPE").unwrap_or_default();
        if session == "wayland" || std::env::var_os("WAYLAND_DISPLAY").is_some() {
            return wayland::Wayland::connect().map(|o| Self::Wayland(Box::new(o)));
        }
        x11::X11::connect().map(|o| Self::X11(Box::new(o)))
    }

    pub fn name(&self) -> &'static str {
        match self {
            Self::Wayland(_) => "Wayland layer-shell",
            Self::X11(_) => "X11 composited overlay",
        }
    }

    pub fn monitor_list(&self) -> Vec<Monitor> {
        match self {
            Self::Wayland(o) => o.monitor_list(),
            Self::X11(o) => o.monitor_list(),
        }
    }

    pub fn fd(&self) -> RawFd {
        match self {
            Self::Wayland(o) => o.fd(),
            Self::X11(o) => o.fd(),
        }
    }

    pub fn dispatch(&mut self) -> Result<bool, String> {
        match self {
            Self::Wayland(o) => o.dispatch(),
            Self::X11(o) => o.dispatch(),
        }
    }

    pub fn configure(&mut self, config: &Config, size: (u32, u32)) -> Result<(), String> {
        match self {
            Self::Wayland(o) => o.configure(config, size),
            Self::X11(o) => o.configure(config, size),
        }
    }

    pub fn clear(&mut self) -> Result<(), String> {
        match self {
            Self::Wayland(o) => o.clear(),
            Self::X11(o) => o.clear(),
        }
    }

    pub fn ready_size(&self) -> Option<(u32, u32)> {
        match self {
            Self::Wayland(o) => o.ready_size(),
            Self::X11(o) => o.ready_size(),
        }
    }

    pub fn present(&mut self, pixmap: &Pixmap) -> Result<(), String> {
        match self {
            Self::Wayland(o) => o.present(pixmap),
            Self::X11(o) => o.present(pixmap),
        }
    }

    pub fn current_size(&self) -> Option<(u32, u32)> {
        match self {
            Self::Wayland(o) => o.current_size(),
            Self::X11(o) => o.ready_size(),
        }
    }
}

fn argb(pixels: &[u8], buffer: &mut Vec<u8>) {
    buffer.resize(pixels.len(), 0);
    for (src, dst) in pixels.chunks_exact(4).zip(buffer.chunks_exact_mut(4)) {
        // Both supported x86-64 protocols use native little-endian ARGB words.
        dst.copy_from_slice(&[src[2], src[1], src[0], src[3]]);
    }
}
