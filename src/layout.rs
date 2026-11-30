use crate::{
    config::Config,
    keys::{self, Position},
};
use serde::{Deserialize, Serialize};

const MAX_COORDINATE: i16 = 256; // 64U in either direction
const ROW_WIDTH: f32 = 12.;
const SNAP_RADIUS: f32 = 0.36;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct GridPoint {
    pub x: i16,
    pub y: i16,
}

impl GridPoint {
    pub fn valid(self) -> bool {
        (-MAX_COORDINATE..=MAX_COORDINATE).contains(&self.x)
            && (-MAX_COORDINATE..=MAX_COORDINATE).contains(&self.y)
    }

    fn from_units(x: f32, y: f32) -> Self {
        Self {
            x: (x * 4.).round() as i16,
            y: (y * 4.).round() as i16,
        }
    }

    fn units(self) -> (f32, f32) {
        (f32::from(self.x) / 4., f32::from(self.y) / 4.)
    }
}

#[derive(Clone, Copy, Debug, Serialize)]
pub struct Key {
    pub id: u16,
    pub position: Position,
    pub notched: bool,
}

impl Key {
    fn at(mut self, x: f32, y: f32) -> Self {
        self.position.x = x;
        self.position.y = y;
        self
    }

    fn rectangles(self) -> [Position; 2] {
        let Position { x, y, w, h } = self.position;
        let notch = keys::enter_notch(self.id, self.notched, w);
        let first_h = if self.notched { 1. } else { h };
        [
            Position {
                x,
                y,
                w,
                h: first_h,
            },
            Position {
                x: x + notch,
                y: y + first_h,
                w: w - notch,
                h: h - first_h,
            },
        ]
    }

    fn overlaps(self, other: Self) -> bool {
        self.rectangles().into_iter().any(|a| {
            a.h > 0.
                && other.rectangles().into_iter().any(|b| {
                    b.h > 0.
                        && a.x < b.x + b.w
                        && b.x < a.x + a.w
                        && a.y < b.y + b.h
                        && b.y < a.y + a.h
                })
        })
    }
}

pub fn keys(c: &Config) -> Vec<Key> {
    let iso = c.key_layout == 1;
    let board = keys::positions(iso);
    let mut ids: Vec<_> = c.selected.iter().copied().collect();
    ids.sort_by(|a, b| match (board.get(a), board.get(b)) {
        (Some(a), Some(b)) => a.y.total_cmp(&b.y).then_with(|| a.x.total_cmp(&b.x)),
        (Some(_), None) => std::cmp::Ordering::Less,
        (None, Some(_)) => std::cmp::Ordering::Greater,
        (None, None) => a.cmp(b),
    });
    let mut result = Vec::with_capacity(ids.len());
    let mut loose = Vec::new();
    for id in ids {
        let position = board.get(&id);
        let w = f32::from(
            c.key_widths
                .get(&id)
                .copied()
                .unwrap_or_else(|| keys::cap_width_quarters(id, &board)),
        ) / 4.;
        let h = position.map_or(1., |p| p.h);
        let key = Key {
            id,
            notched: iso && id == 28,
            position: Position { x: 0., y: 0., w, h },
        };
        let fixed = if c.custom_layout {
            c.key_positions.get(&id).copied().map(GridPoint::units)
        } else if c.physical {
            position.map(|p| (p.x, p.y))
        } else {
            None
        };
        if let Some((x, y)) = fixed {
            result.push(clear_overlap(key.at(x, y), &result));
        } else {
            loose.push(key);
        }
    }
    // Missing keys start on their own rows so that an existing custom layout stays in place.
    let mut y = result
        .iter()
        .map(|key| key.position.y + key.position.h)
        .fold(0., f32::max)
        .ceil();
    let (mut x, mut row_height) = (0., 1_f32);
    for key in loose {
        if x > 0. && x + key.position.w > ROW_WIDTH {
            x = 0.;
            y += row_height;
            row_height = 1.;
        }
        result.push(key.at(x, y));
        x += key.position.w;
        row_height = row_height.max(key.position.h);
    }
    result
}

fn clear_overlap(mut key: Key, placed: &[Key]) -> Key {
    while let Some(other) = placed.iter().find(|other| key.overlaps(**other)) {
        key.position.x = other.position.x + other.position.w;
    }
    key
}

pub fn grid_keys(config: &Config) -> Vec<Key> {
    if config.custom_layout || config.key_positions.is_empty() {
        keys(config)
    } else {
        keys(&Config {
            custom_layout: true,
            ..config.clone()
        })
    }
}

pub fn positions(c: &Config) -> std::collections::BTreeMap<u16, GridPoint> {
    keys(c)
        .into_iter()
        .filter_map(|key| {
            let point = GridPoint::from_units(key.position.x, key.position.y);
            point.valid().then_some((key.id, point))
        })
        .collect()
}

pub fn snap(layout: &[Key], id: u16, x: f32, y: f32) -> Option<GridPoint> {
    if !x.is_finite() || !y.is_finite() || x.abs() > 64.5 || y.abs() > 64.5 {
        return None;
    }
    let key = *layout.iter().find(|key| key.id == id)?;
    let available = |point: GridPoint| {
        let (x, y) = point.units();
        point.valid()
            && !layout
                .iter()
                .any(|other| other.id != id && key.at(x, y).overlaps(*other))
    };
    let mut best = None;
    let mut distance = SNAP_RADIUS * SNAP_RADIUS;
    let mut consider = |cx: f32, cy: f32| {
        let d = (x - cx).powi(2) + (y - cy).powi(2);
        let point = GridPoint::from_units(cx, cy);
        if d < distance && available(point) {
            best = Some(point);
            distance = d;
        }
    };
    for other in layout.iter().filter(|other| other.id != id) {
        for p in other.rectangles().into_iter().filter(|rect| rect.h > 0.) {
            for own in key
                .at(0., 0.)
                .rectangles()
                .into_iter()
                .filter(|rect| rect.h > 0.)
            {
                for gap in 0..=4 {
                    let g = gap as f32;
                    for cy in [p.y - own.y, p.y + p.h - own.y - own.h] {
                        consider(p.x + p.w + g - own.x, cy);
                        consider(p.x - own.x - own.w - g, cy);
                    }
                    for cx in [p.x - own.x, p.x + p.w - own.x - own.w] {
                        consider(cx, p.y + p.h + g - own.y);
                        consider(cx, p.y - own.y - own.h - g);
                    }
                }
            }
        }
    }
    best.or_else(|| {
        let point = GridPoint::from_units(x.round(), y.round());
        available(point).then_some(point)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn standard_and_custom_widths_in_compact_mode() {
        let mut c = Config {
            selected: [17, 42, 54, 57].into(),
            ..Config::default()
        };
        let width = |c: &Config, id| keys(c).into_iter().find(|k| k.id == id).unwrap().position.w;
        assert_eq!(width(&c, 17), 1.);
        assert_eq!(width(&c, 42), 2.25);
        assert_eq!(width(&c, 54), 2.75);
        assert_eq!(width(&c, 57), 6.25);
        c.key_layout = 1;
        assert_eq!(width(&c, 42), 1.25);
        c.key_widths.insert(57, 28);
        assert_eq!(width(&c, 57), 7.);
    }

    #[test]
    fn magnetic_edges_and_whole_unit_grid() {
        let mut c = Config {
            selected: [42, 17].into(),
            key_layout: 1,
            custom_layout: true,
            ..Config::default()
        };
        c.key_positions.insert(42, GridPoint { x: 0, y: 0 });
        c.key_positions.insert(17, GridPoint { x: 12, y: 8 });
        let layout = keys(&c);
        assert_eq!(
            snap(&layout, 17, 1.17, 0.12),
            Some(GridPoint { x: 5, y: 0 })
        );
        for gap in 1..=4 {
            assert_eq!(
                snap(&layout, 17, 1.3 + gap as f32, 0.05),
                Some(GridPoint {
                    x: 5 + gap * 4,
                    y: 0
                })
            );
        }
        assert_eq!(
            snap(&layout, 17, 9.22, -3.18),
            Some(GridPoint { x: 36, y: -12 })
        );
        assert_eq!(snap(&layout, 17, 0.55, 0.3), None);
    }

    #[test]
    fn magnetic_snap_uses_the_stepped_enter_footprint() {
        let c = Config {
            selected: [17, 28].into(),
            key_layout: 1,
            custom_layout: true,
            key_positions: [
                (17, GridPoint { x: -12, y: 4 }),
                (28, GridPoint { x: 0, y: 0 }),
            ]
            .into(),
            ..Config::default()
        };
        let grid = keys(&c);
        assert_eq!(
            snap(&grid, 17, -0.74, 1.02),
            Some(GridPoint { x: -3, y: 4 })
        );
        assert_eq!(
            snap(&grid, 17, -0.98, 0.02),
            Some(GridPoint { x: -4, y: 0 })
        );
        assert_eq!(snap(&grid, 17, -0.45, 0.55), None);
    }

    #[test]
    fn full_physical_board_has_no_overlaps() {
        for iso in [false, true] {
            let c = Config {
                key_layout: u8::from(iso),
                physical: true,
                selected: keys::positions(iso).into_keys().collect(),
                ..Config::default()
            };
            let board = keys::positions(iso);
            for key in keys(&c) {
                assert_eq!(key.position, board[&key.id], "key {}", key.id);
            }
        }
    }
}
