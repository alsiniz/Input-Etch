use crate::{config::Config, keys::MOUSE_FIRST};
use serde::Serialize;
use std::{
    collections::{BTreeMap, HashMap},
    time::{Duration, Instant},
};

#[derive(Clone, Copy, Debug)]
enum Phase {
    Held(u16),
    Released {
        since: Instant,
        wait: Duration,
        fade: Duration,
    },
}

#[derive(Clone, Copy, Debug)]
struct Control {
    phase: Phase,
    press: u64,
    fill: Option<[u8; 4]>,
}

#[derive(Clone, Copy, Debug, Serialize)]
pub struct Visual {
    pub id: u16,
    pub level: f32,
    pub wait_ms: u32,
    pub fade_ms: u32,
    pub flash: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub fill: Option<[u8; 4]>,
}

#[derive(Default)]
pub struct State {
    controls: BTreeMap<u16, Control>,
    // A raw switch stays associated with the normalized control until release.
    held: HashMap<(usize, u16), u16>,
    revision: u64,
}

impl State {
    pub fn revision(&self) -> u64 {
        self.revision
    }

    pub fn clear(&mut self) {
        self.controls.clear();
        self.held.clear();
        self.revision += 1;
    }

    pub fn filter(&mut self, config: &Config) {
        let before = self.controls.len();
        self.controls.retain(|id, _| allowed(config, *id));
        self.held.retain(|_, id| allowed(config, *id));
        if before != self.controls.len() {
            self.revision += 1;
        }
    }

    pub fn button(&mut self, device: usize, raw: u16, down: bool, now: Instant, config: &Config) {
        let key = (device, raw);
        if down {
            let id = normalize(config, raw);
            if !allowed(config, id) || self.held.contains_key(&key) {
                return;
            }
            self.held.insert(key, id);
            self.revision += 1;
            if let Some(control) = self.controls.get_mut(&id)
                && let Phase::Held(count) = &mut control.phase
            {
                *count += 1;
            } else {
                self.controls.insert(
                    id,
                    Control {
                        phase: Phase::Held(1),
                        press: self.revision,
                        fill: activation_fill(config),
                    },
                );
            }
        } else if let Some(id) = self.held.remove(&key) {
            self.release(id, now, config);
        }
    }

    pub fn reset_device(&mut self, device: usize, now: Instant, config: &Config) {
        let switches: Vec<_> = self
            .held
            .keys()
            .filter_map(|&(held_device, raw)| (held_device == device).then_some(raw))
            .collect();
        for raw in switches {
            self.button(device, raw, false, now, config);
        }
    }

    fn release(&mut self, id: u16, now: Instant, config: &Config) {
        let Some(control) = self.controls.get_mut(&id) else {
            return;
        };
        match control.phase {
            Phase::Held(count) if count > 1 => control.phase = Phase::Held(count - 1),
            Phase::Held(_) => {
                self.revision += 1;
                control.phase = released(id, now, 0, config);
            }
            Phase::Released { .. } => {}
        }
    }

    pub fn wheel(&mut self, up: bool, now: Instant, config: &Config) {
        let id = MOUSE_FIRST + if up { 3 } else { 4 };
        if allowed(config, id) {
            self.revision += 1;
            let fill = match self.controls.get(&id) {
                Some(Control {
                    phase: Phase::Released { since, wait, fade },
                    fill,
                    ..
                }) if now.saturating_duration_since(*since) < *wait + *fade => *fill,
                _ => activation_fill(config),
            };
            self.controls.insert(
                id,
                Control {
                    fill,
                    phase: released(id, now, config.scroll_hold, config),
                    press: self.revision,
                },
            );
        }
    }

    pub fn sample(&self, now: Instant, since_revision: u64) -> Vec<Visual> {
        self.controls
            .iter()
            .filter_map(|(&id, control)| {
                let mut visual = Visual {
                    id,
                    level: 1.,
                    wait_ms: 0,
                    fade_ms: 0,
                    flash: false,
                    fill: control.fill,
                };
                if let Phase::Released { since, wait, fade } = control.phase {
                    let elapsed = now.saturating_duration_since(since);
                    let remaining = (wait + fade).saturating_sub(elapsed);
                    if remaining.is_zero() {
                        if control.press <= since_revision {
                            return None;
                        }
                        visual.level = 0.;
                        visual.flash = true;
                    } else {
                        let wait_left = wait.saturating_sub(elapsed);
                        let fade_left = remaining - wait_left;
                        visual.flash = control.press > since_revision
                            && wait_left.is_zero()
                            && fade_left < fade;
                        visual.wait_ms = millis_ceil(wait_left);
                        visual.fade_ms = millis_ceil(fade_left).max(1);
                        if !fade.is_zero() {
                            visual.level = fade_left.as_secs_f32() / fade.as_secs_f32();
                        }
                    }
                }
                Some(visual)
            })
            .collect()
    }

    pub fn prune(&mut self, now: Instant, presented: u64) {
        self.controls.retain(|_, control| match control.phase {
            Phase::Held(_) => true,
            Phase::Released { since, wait, fade } => {
                control.press > presented || now.saturating_duration_since(since) < wait + fade
            }
        });
    }
}

fn activation_fill(config: &Config) -> Option<[u8; 4]> {
    if !config.randomize_fill {
        return None;
    }
    let mut bytes = [0_u8; 8];
    getrandom::fill(&mut bytes).ok()?;
    let index = (u64::from_ne_bytes(bytes) % config.active_palette.len() as u64) as usize;
    let color = &config.active_palette[index];
    Some(std::array::from_fn(|i| {
        u8::from_str_radix(&color[1 + 2 * i..3 + 2 * i], 16).unwrap_or(255)
    }))
}

pub fn millis_ceil(duration: Duration) -> u32 {
    duration.as_micros().div_ceil(1_000).min(u32::MAX.into()) as u32
}

fn allowed(config: &Config, id: u16) -> bool {
    if (MOUSE_FIRST..MOUSE_FIRST + 7).contains(&id) {
        config.mouse && config.mouse_actions & (1 << (id - MOUSE_FIRST)) != 0
    } else {
        config.keyboard && config.selected.contains(&id)
    }
}

pub fn normalize(config: &Config, raw: u16) -> u16 {
    if raw != 0 && raw == config.side_back {
        return MOUSE_FIRST + 5;
    }
    if raw != 0 && raw == config.side_forward {
        return MOUSE_FIRST + 6;
    }
    match raw {
        0x110 => MOUSE_FIRST,
        0x111 => MOUSE_FIRST + 1,
        0x112 => MOUSE_FIRST + 2,
        0x113 | 0x116 if config.side_back == 0 => MOUSE_FIRST + 5,
        0x114 | 0x115 if config.side_forward == 0 => MOUSE_FIRST + 6,
        _ => raw,
    }
}

fn released(id: u16, since: Instant, wait: u16, config: &Config) -> Phase {
    let fade = if id >= MOUSE_FIRST {
        config.mouse_fade
    } else {
        config.key_fade
    };
    Phase::Released {
        since,
        wait: Duration::from_millis(wait.into()),
        fade: Duration::from_millis(fade.into()),
    }
}

#[derive(Default)]
pub struct Presenter {
    last: Option<Instant>,
    pub revision: u64,
    pub dirty: bool,
    animating: bool,
}

impl Presenter {
    pub fn due(&self, now: Instant, fps: u16, revision: u64) -> Option<Duration> {
        if !(self.dirty || self.animating || revision != self.revision) {
            return None;
        }
        let step = Duration::from_nanos(1_000_000_000_u64.div_ceil(u64::from(fps)));
        Some(self.last.map_or(Duration::ZERO, |last| {
            (last + step).saturating_duration_since(now)
        }))
    }

    pub fn present(&mut self, state: &State, now: Instant, animate_locally: bool) -> Vec<Visual> {
        let frame = state.sample(now, self.revision);
        self.last = Some(now);
        self.revision = state.revision();
        self.dirty = false;
        self.animating = animate_locally
            && frame
                .iter()
                .any(|v| v.flash || v.wait_ms > 0 || v.fade_ms > 0);
        frame
    }

    #[cfg(test)]
    pub(crate) fn last_presentation(&self) -> Option<Instant> {
        self.last
    }

    pub fn reset(&mut self, revision: u64) {
        *self = Self {
            revision,
            dirty: true,
            ..Self::default()
        };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn activation_colors_survive_repeat_overlap_and_wheel_transients() {
        let now = Instant::now();
        let mut config = Config {
            randomize_fill: true,
            active_palette: vec!["#123456FF".into(); 2],
            ..Config::default()
        };
        let color_a = Some([0x12, 0x34, 0x56, 255]);
        let color_b = Some([0x65, 0x43, 0x21, 128]);
        let mut state = State::default();
        state.button(0, 17, true, now, &config);
        state.wheel(true, now, &config);
        assert!(state.sample(now, 0).iter().all(|v| v.fill == color_a));
        config.active_palette.fill("#65432180".into());
        state.button(0, 17, true, now, &config);
        state.button(1, 17, true, now, &config);
        state.button(0, 17, false, now, &config);
        state.wheel(true, now + Duration::from_millis(15), &config);
        assert!(state.sample(now, 0).iter().all(|v| v.fill == color_a));
        state.button(1, 17, false, now, &config);
        assert_eq!(state.sample(now, 0)[0].fill, color_a);
        let later = now + Duration::from_secs(1);
        state.button(0, 17, true, later, &config);
        state.wheel(true, later, &config);
        assert!(state.sample(later, 0).iter().all(|v| v.fill == color_b));
        state.clear();
        config.randomize_fill = false;
        state.button(0, 17, true, later, &config);
        assert_eq!(state.sample(later, 0)[0].fill, None);
    }

    #[test]
    fn held_aggregation_filtering_and_fade() {
        let now = Instant::now();
        let mut config = Config::default();
        let mut state = State::default();
        state.button(0, 16, true, now, &config);
        assert!(state.sample(now, 0).is_empty());
        state.button(0, 17, true, now, &config);
        state.button(0, 17, true, now, &config);
        state.button(1, 17, true, now, &config);
        state.button(0, 17, false, now, &config);
        assert_eq!(state.sample(now + Duration::from_secs(5), 0)[0].level, 1.);
        state.button(1, 17, false, now, &config);
        let mid = now + Duration::from_millis(90);
        assert!((state.sample(mid, 2)[0].level - 0.5).abs() < 0.001);
        state.button(0, 17, true, mid, &config);
        assert_eq!(state.sample(mid, 2)[0].level, 1.);
        config.selected.remove(&17);
        state.filter(&config);
        assert!(state.sample(now, 0).is_empty());
    }

    #[test]
    fn dropped_device_state_reconciles_without_clearing_other_devices() {
        let now = Instant::now();
        let config = Config {
            key_fade: 0,
            ..Config::default()
        };
        let mut state = State::default();
        for (device, key) in [(0, 17), (0, 30), (1, 17), (1, 31)] {
            state.button(device, key, true, now, &config);
        }
        state.reset_device(0, now, &config);
        assert_eq!(
            state
                .sample(now, state.revision())
                .iter()
                .map(|v| v.id)
                .collect::<Vec<_>>(),
            [17, 31]
        );
        state.button(0, 32, true, now, &config);
        assert_eq!(
            state
                .sample(now, state.revision())
                .iter()
                .map(|v| v.id)
                .collect::<Vec<_>>(),
            [17, 31, 32]
        );
    }

    #[test]
    fn slow_output_keeps_one_frame_for_short_taps_and_scroll() {
        let now = Instant::now();
        let config = Config {
            key_fade: 0,
            mouse_fade: 0,
            scroll_hold: 0,
            ..Config::default()
        };
        let mut state = State::default();
        let mut fast = Presenter::default();
        let mut slow = Presenter::default();
        fast.present(&state, now, true);
        slow.present(&state, now, true);
        state.button(0, 17, true, now, &config);
        state.button(0, 17, false, now, &config);
        state.wheel(true, now, &config);
        assert_eq!(
            fast.due(now, 60, state.revision()),
            Some(Duration::from_nanos(16_666_667))
        );
        assert_eq!(
            slow.due(now, 1, state.revision()),
            Some(Duration::from_secs(1))
        );
        assert_eq!(fast.present(&state, now, true).len(), 2);
        state.prune(now + Duration::from_secs(1), slow.revision);
        assert_eq!(
            slow.present(&state, now + Duration::from_secs(1), false)
                .len(),
            2
        );
        assert!(
            fast.present(&state, now + Duration::from_secs(1), true)
                .is_empty()
        );
        state.clear();
        assert!(slow.present(&state, now, false).is_empty());
    }

    #[test]
    fn fps_is_live_and_idle_does_not_schedule() {
        let now = Instant::now();
        let mut state = State::default();
        let mut output = Presenter::default();
        output.present(&state, now, true);
        assert_eq!(output.due(now, 60, state.revision()), None);
        state.wheel(false, now, &Config::default());
        for fps in [30, 60, 144] {
            let step = Duration::from_nanos(1_000_000_000_u64.div_ceil(fps));
            assert_eq!(output.due(now, fps as u16, state.revision()), Some(step));
            assert_eq!(
                output.due(now + step, fps as u16, state.revision()),
                Some(Duration::ZERO)
            );
        }
    }
}
