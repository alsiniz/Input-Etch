use serde::{Deserialize, Serialize};
use std::{
    collections::{BTreeMap, BTreeSet},
    env, fs,
    io::{self, Read, Write},
    os::unix::fs::{OpenOptionsExt, PermissionsExt},
    path::{Path, PathBuf},
};

const MAX_FILE: u64 = 128 * 1024;
pub const MAX_KEYS: usize = 248;
pub const MAX_DEVICES: usize = 24;

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Config {
    pub version: u8,
    pub desktop: bool,
    pub close_to_tray: bool,
    pub obs: bool,
    pub desktop_fps: u16,
    pub obs_fps: u16,
    pub obs_port: u16,
    pub token: String,
    pub keyboard: bool,
    pub mouse: bool,
    pub mouse_actions: u8,
    pub mouse_scale: u16,
    pub key_layout: u8,
    pub physical: bool,
    pub custom_layout: bool,
    pub key_widths: BTreeMap<u16, u16>,
    pub key_positions: BTreeMap<u16, crate::layout::GridPoint>,
    pub arrangement: u8,
    pub align: u8,
    pub selected: BTreeSet<u16>,
    pub labels: BTreeMap<u16, String>,
    pub devices: BTreeSet<String>,
    pub side_back: u16,
    pub side_forward: u16,
    pub key_fade: u16,
    pub mouse_fade: u16,
    pub scroll_hold: u16,
    pub key_size: u16,
    pub key_spacing: u16,
    pub key_radius: u16,
    pub outline: u16,
    pub padding: u16,
    pub opacity: u8,
    pub scale: u16,
    pub font_family: String,
    pub font_style: String,
    pub font_size: u16,
    pub inactive_fill: String,
    pub inactive_stroke: String,
    pub inactive_text: String,
    pub active_fill: String,
    pub active_stroke: String,
    pub active_text: String,
    pub randomize_fill: bool,
    pub active_palette: Vec<String>,
    pub background: String,
    pub monitor: String,
    pub anchor: u8,
    pub offset_x: u16,
    pub offset_y: u16,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            version: 1,
            desktop: true,
            close_to_tray: false,
            obs: false,
            desktop_fps: 60,
            obs_fps: 60,
            obs_port: 18564,
            token: String::new(),
            keyboard: true,
            mouse: true,
            mouse_actions: 127,
            mouse_scale: 100,
            key_layout: 0,
            physical: false,
            custom_layout: false,
            key_widths: BTreeMap::new(),
            key_positions: BTreeMap::new(),
            arrangement: 0,
            align: 1,
            selected: [17, 30, 31, 32, 42, 57].into(),
            labels: BTreeMap::new(),
            devices: BTreeSet::new(),
            side_back: 0,
            side_forward: 0,
            key_fade: 180,
            mouse_fade: 220,
            scroll_hold: 85,
            key_size: 42,
            key_spacing: 6,
            key_radius: 8,
            outline: 2,
            padding: 8,
            opacity: 100,
            scale: 100,
            font_family: String::new(),
            font_style: "Regular".into(),
            font_size: 14,
            inactive_fill: "#282828FF".into(),
            inactive_stroke: "#ebdbb2FF".into(),
            inactive_text: "#ebdbb2FF".into(),
            active_fill: "#d3869bFF".into(),
            active_stroke: "#282828FF".into(),
            active_text: "#282828FF".into(),
            randomize_fill: false,
            active_palette: vec!["#d3869bFF".into(), "#b8bb26FF".into()],
            background: "#00000000".into(),
            monitor: String::new(),
            anchor: 3,
            offset_x: 28,
            offset_y: 28,
        }
    }
}

impl Config {
    pub fn validate(&self) -> Result<(), &'static str> {
        if self.version != 1 {
            return Err("Unsupported configuration version");
        }
        if !(1..=240).contains(&self.desktop_fps) || !(1..=240).contains(&self.obs_fps) {
            return Err("Presentation rates must be between 1 and 240 FPS");
        }
        if self.obs_port < 1024 {
            return Err("OBS port must be between 1024 and 65535");
        }
        if self.selected.len() > MAX_KEYS
            || self.labels.len() > MAX_KEYS
            || self
                .selected
                .iter()
                .chain(self.labels.keys())
                .any(|k| !crate::keys::is_key(*k))
            || self
                .labels
                .values()
                .any(|l| l.chars().count() > 16 || l.chars().any(char::is_control))
        {
            return Err("Invalid key selection or label");
        }
        if self.key_widths.len() > MAX_KEYS
            || self.key_positions.len() > MAX_KEYS
            || self
                .key_widths
                .iter()
                .any(|(key, width)| !crate::keys::is_key(*key) || !(1..=48).contains(width))
            || self
                .key_positions
                .iter()
                .any(|(key, point)| !crate::keys::is_key(*key) || !point.valid())
        {
            return Err("Invalid key width or grid position");
        }
        if self.devices.len() > MAX_DEVICES
            || self
                .devices
                .iter()
                .any(|id| id.is_empty() || id.len() > 350 || id.chars().any(char::is_control))
            || self.font_family.len() > 160
            || self.font_style.len() > 80
            || self.monitor.len() > 120
        {
            return Err("Invalid device, monitor or font setting");
        }
        if self.mouse_actions > 127
            || self.key_layout > 1
            || self.arrangement > 1
            || self.align > 2
            || self.anchor > 3
            || self.opacity > 100
            || !(25..=200).contains(&self.scale)
            || !(25..=200).contains(&self.mouse_scale)
            || !(24..=72).contains(&self.key_size)
            || self.key_spacing > 24
            || self.key_radius > 36
            || self.outline > 12
            || self.padding > 64
            || !(8..=42).contains(&self.font_size)
            || self.key_fade > 2000
            || self.mouse_fade > 2000
            || self.scroll_hold > 500
            || self.offset_x > 4096
            || self.offset_y > 4096
            || ![self.side_back, self.side_forward]
                .into_iter()
                .all(|code| code == 0 || (0x113..=0x11f).contains(&code))
            || (self.side_back != 0 && self.side_back == self.side_forward)
        {
            return Err("One or more overlay settings are outside their allowed ranges");
        }
        if !self.token.is_empty()
            && (self.token.len() != 48 || !self.token.bytes().all(|b| b.is_ascii_hexdigit()))
        {
            return Err("Invalid OBS access token");
        }
        if !(2..=5).contains(&self.active_palette.len()) {
            return Err("Use between two and five active palette colors");
        }
        for color in [
            &self.inactive_fill,
            &self.inactive_stroke,
            &self.inactive_text,
            &self.active_fill,
            &self.active_stroke,
            &self.active_text,
            &self.background,
        ]
        .into_iter()
        .chain(&self.active_palette)
        {
            if color.len() != 9
                || !color.starts_with('#')
                || !color.as_bytes()[1..].iter().all(u8::is_ascii_hexdigit)
            {
                return Err("Colors must use #RRGGBBAA");
            }
        }
        Ok(())
    }

    pub fn rotate_token(&mut self) -> Result<(), getrandom::Error> {
        use std::fmt::Write as _;
        let mut bytes = [0_u8; 24];
        getrandom::fill(&mut bytes)?;
        let mut token = String::with_capacity(48);
        for byte in bytes {
            let _ = write!(token, "{byte:02x}");
        }
        self.token = token;
        Ok(())
    }

    pub fn patch(&self, key: &str, value: serde_json::Value) -> Result<Self, String> {
        if matches!(key, "version" | "token") {
            return Err("This setting is managed by Input Etch".into());
        }
        let mut data = serde_json::to_value(self).map_err(|e| e.to_string())?;
        let setting = data.get_mut(key).ok_or("Unknown setting")?;
        *setting = value;
        let updated: Self = serde_json::from_value(data).map_err(|e| e.to_string())?;
        updated.validate()?;
        Ok(updated)
    }
}

pub fn path() -> Option<PathBuf> {
    let root = env::var_os("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .filter(|path| path.is_absolute())
        .or_else(|| env::var_os("HOME").map(|path| PathBuf::from(path).join(".config")))?;
    Some(root.join("inputetch").join("settings.json"))
}

pub fn load(path: &Path) -> Result<Config, String> {
    let file = match fs::File::open(path) {
        Ok(file) => file,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(Config::default()),
        Err(e) => return Err(e.to_string()),
    };
    let mut data = Vec::new();
    file.take(MAX_FILE + 1)
        .read_to_end(&mut data)
        .map_err(|e| e.to_string())?;
    if data.len() as u64 > MAX_FILE {
        return Err("Settings file exceeds 128 KiB".into());
    }
    parse(&data)
}

fn parse(data: &[u8]) -> Result<Config, String> {
    let value: serde_json::Value = serde_json::from_slice(data).map_err(|e| e.to_string())?;
    if !value.is_object() {
        return Err("Settings must be a JSON object".into());
    }
    let config: Config = serde_json::from_value(value).map_err(|e| e.to_string())?;
    config.validate()?;
    Ok(config)
}

pub fn save(path: &Path, config: &Config) -> io::Result<()> {
    let parent = path
        .parent()
        .ok_or(io::Error::other("No settings directory"))?;
    if !parent.is_dir() {
        let mut builder = fs::DirBuilder::new();
        use std::os::unix::fs::DirBuilderExt;
        builder.recursive(true).mode(0o700).create(parent)?;
    }
    let mut id = [0_u8; 8];
    getrandom::fill(&mut id).map_err(|e| io::Error::other(e.to_string()))?;
    let tmp = parent.join(format!(".settings-{:016x}", u64::from_ne_bytes(id)));
    let result = (|| {
        let mut file = fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .mode(0o600)
            .open(&tmp)?;
        file.set_permissions(fs::Permissions::from_mode(0o600))?;
        serde_json::to_writer_pretty(&mut file, config)?;
        file.write_all(b"\n")?;
        file.sync_all()?;
        fs::rename(&tmp, path)?;
        fs::File::open(parent)?.sync_all()
    })();
    if result.is_err() {
        let _ = fs::remove_file(tmp);
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn defaults_and_grid_validation() {
        let config = Config::default();
        assert_eq!(config.inactive_fill, "#282828FF");
        assert_eq!(config.inactive_stroke, "#ebdbb2FF");
        assert_eq!(config.inactive_text, "#ebdbb2FF");
        assert_eq!(config.active_fill, "#d3869bFF");
        assert_eq!(config.active_stroke, "#282828FF");
        assert_eq!(config.active_text, "#282828FF");
        assert!(!config.randomize_fill);
        assert!(
            config
                .patch("active_palette", serde_json::json!(["#123456FF"]))
                .is_err()
        );
        assert!(
            config
                .patch("key_widths", serde_json::json!({"57": 0}))
                .is_err()
        );
        assert!(
            config
                .patch("key_positions", serde_json::json!({"57":{"x":257,"y":0}}))
                .is_err()
        );
    }

    #[test]
    fn rates_and_invalid_preferences() {
        let defaults = Config::default();
        for fps in [1, 30, 60, 144, 240] {
            let config = defaults.patch("obs_fps", fps.into()).unwrap();
            assert_eq!(config.desktop_fps, 60);
            assert_eq!(config.obs_fps, fps);
        }
        for value in [0.into(), 241.into(), (-1).into(), "144".into(), 1.5.into()] {
            assert!(defaults.patch("desktop_fps", value).is_err());
        }
        assert!(defaults.patch("inactive_fill", "#🙂ABC".into()).is_err());
        assert!(defaults.patch("token", "injected".into()).is_err());
    }

    #[test]
    fn arbitrary_config_bytes_and_numbers_are_bounded() {
        let mut seed = 0x920e_6ea5_u32;
        for size in 0..512 {
            let bytes: Vec<_> = (0..size)
                .map(|_| {
                    seed ^= seed << 13;
                    seed ^= seed >> 17;
                    seed ^= seed << 5;
                    seed as u8
                })
                .collect();
            if let Ok(config) = parse(&bytes) {
                config.validate().unwrap();
            }
        }
        for rate in -1000..=1000 {
            let result = Config::default().patch("obs_fps", rate.into());
            assert_eq!(result.is_ok(), (1..=240).contains(&rate));
        }
    }

    #[test]
    fn malformed_json_never_loads_as_preferences() {
        for input in [
            "{",
            "[]",
            r#"{"version":2}"#,
            r#"{"desktop_fps":1.2}"#,
            r#"{"token":"f"}"#,
        ] {
            assert!(parse(input.as_bytes()).is_err());
        }
        assert_eq!(
            serde_json::from_str::<Config>("{}").unwrap(),
            Config::default()
        );
    }
}
