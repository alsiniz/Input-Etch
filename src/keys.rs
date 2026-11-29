use evdev::KeyCode;
use serde::Serialize;

pub const MOUSE_FIRST: u16 = 1000;
const ROWS: &[&[(u16, f32)]] = &[
    &[
        (1, 1.),
        (0, 0.5),
        (59, 1.),
        (60, 1.),
        (61, 1.),
        (62, 1.),
        (0, 0.5),
        (63, 1.),
        (64, 1.),
        (65, 1.),
        (66, 1.),
        (0, 0.5),
        (67, 1.),
        (68, 1.),
        (87, 1.),
        (88, 1.),
        (0, 0.5),
        (99, 1.),
        (70, 1.),
        (119, 1.),
    ],
    &[],
    &[
        (41, 1.),
        (2, 1.),
        (3, 1.),
        (4, 1.),
        (5, 1.),
        (6, 1.),
        (7, 1.),
        (8, 1.),
        (9, 1.),
        (10, 1.),
        (11, 1.),
        (12, 1.),
        (13, 1.),
        (14, 2.),
        (0, 0.5),
        (110, 1.),
        (102, 1.),
        (104, 1.),
        (0, 0.5),
        (69, 1.),
        (98, 1.),
        (55, 1.),
        (74, 1.),
    ],
    &[
        (15, 1.5),
        (16, 1.),
        (17, 1.),
        (18, 1.),
        (19, 1.),
        (20, 1.),
        (21, 1.),
        (22, 1.),
        (23, 1.),
        (24, 1.),
        (25, 1.),
        (26, 1.),
        (27, 1.),
        (43, 1.5),
        (0, 0.5),
        (111, 1.),
        (107, 1.),
        (109, 1.),
        (0, 0.5),
        (71, 1.),
        (72, 1.),
        (73, 1.),
        (78, 1.),
    ],
    &[
        (58, 1.75),
        (30, 1.),
        (31, 1.),
        (32, 1.),
        (33, 1.),
        (34, 1.),
        (35, 1.),
        (36, 1.),
        (37, 1.),
        (38, 1.),
        (39, 1.),
        (40, 1.),
        (28, 2.25),
        (0, 4.),
        (75, 1.),
        (76, 1.),
        (77, 1.),
    ],
    &[
        (42, 2.25),
        (44, 1.),
        (45, 1.),
        (46, 1.),
        (47, 1.),
        (48, 1.),
        (49, 1.),
        (50, 1.),
        (51, 1.),
        (52, 1.),
        (53, 1.),
        (54, 2.75),
        (0, 1.5),
        (103, 1.),
        (0, 1.5),
        (79, 1.),
        (80, 1.),
        (81, 1.),
        (96, 1.),
    ],
    &[
        (29, 1.25),
        (125, 1.25),
        (56, 1.25),
        (57, 6.25),
        (100, 1.25),
        (126, 1.25),
        (127, 1.25),
        (97, 1.25),
        (0, 0.5),
        (105, 1.),
        (108, 1.),
        (106, 1.),
        (0, 0.5),
        (82, 2.),
        (83, 1.),
    ],
];

const LABELS: &[(u16, &str)] = &[
    (1, "Esc"),
    (12, "-"),
    (13, "="),
    (14, "Backspace"),
    (15, "Tab"),
    (26, "["),
    (27, "]"),
    (28, "Enter"),
    (29, "L Ctrl"),
    (39, ";"),
    (40, "'"),
    (41, "`"),
    (42, "L Shift"),
    (43, "\\"),
    (51, ","),
    (52, "."),
    (53, "/"),
    (54, "R Shift"),
    (55, "Num *"),
    (56, "L Alt"),
    (57, "Space"),
    (58, "Caps"),
    (69, "Num Lock"),
    (70, "Scrl Lock"),
    (71, "Num 7"),
    (72, "Num 8"),
    (73, "Num 9"),
    (74, "Num −"),
    (75, "Num 4"),
    (76, "Num 5"),
    (77, "Num 6"),
    (78, "Num +"),
    (79, "Num 1"),
    (80, "Num 2"),
    (81, "Num 3"),
    (82, "Num 0"),
    (83, "Num ."),
    (86, "ISO <"),
    (96, "Num Enter"),
    (97, "R Ctrl"),
    (98, "Num /"),
    (99, "PrtSc"),
    (100, "R Alt"),
    (102, "Home"),
    (103, "↑"),
    (104, "PgUp"),
    (105, "←"),
    (106, "→"),
    (107, "End"),
    (108, "↓"),
    (109, "PgDn"),
    (110, "Ins"),
    (111, "Del"),
    (119, "Pause"),
    (125, "L Super"),
    (126, "R Super"),
    (127, "Menu"),
];

pub fn is_key(code: u16) -> bool {
    (1..=248).contains(&code)
        && !matches!(code, 84 | 195..=199 | 240)
        && format!("{:?}", KeyCode(code)).starts_with("KEY_")
}

pub fn label(code: u16) -> String {
    if let Some((_, label)) = LABELS.iter().find(|(id, _)| *id == code) {
        return (*label).into();
    }
    let kernel_name = format!("{:?}", KeyCode(code));
    kernel_name
        .strip_prefix("KEY_")
        .unwrap_or(&kernel_name)
        .replace('_', " ")
}

#[derive(Clone, Copy, Debug, PartialEq, Serialize)]
pub struct Position {
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
}

pub fn positions(iso: bool) -> std::collections::BTreeMap<u16, Position> {
    let mut entries = std::collections::BTreeMap::new();
    for (row, keys) in ROWS.iter().enumerate() {
        let y = if row == 0 { 0. } else { row as f32 - 0.5 };
        let mut x = 0.;
        for &(key, w) in *keys {
            let width = match (iso, key) {
                (true, 42) => 1.25,
                (true, 43) => 1.25,
                (true, 28) => 1.25,
                _ => w,
            };
            if key != 0 {
                let h = if matches!(key, 78 | 96) { 2. } else { 1. };
                entries.insert(key, Position { x, y, w: width, h });
            }
            if iso && key == 42 {
                entries.insert(
                    86,
                    Position {
                        x: x + width,
                        y,
                        w: 1.,
                        h: 1.,
                    },
                );
            }
            x += w;
        }
    }
    if iso {
        if let Some(key) = entries.get_mut(&28) {
            key.x += 0.75;
            key.y -= 1.;
            key.w = 1.5;
            key.h = 2.;
        }
        if let Some(key) = entries.get_mut(&43) {
            key.y += 1.;
            key.x -= 0.75;
            key.w = 1.;
        }
    }
    entries
}

pub fn cap_width_quarters(code: u16, positions: &std::collections::BTreeMap<u16, Position>) -> u16 {
    positions.get(&code).map_or(4, |key| (key.w * 4.) as u16)
}

pub fn enter_notch(code: u16, iso: bool, width: f32) -> f32 {
    if iso && code == 28 {
        0.25_f32.min(width / 3.)
    } else {
        0.
    }
}

pub fn catalog(iso: bool) -> serde_json::Value {
    let positions = positions(iso);
    (1..=248)
        .filter(|code| is_key(*code))
        .map(|id| serde_json::json!({"id":id, "name":label(id), "position":positions.get(&id), "width":cap_width_quarters(id, &positions), "notched":iso && id == 28}))
        .collect::<Vec<_>>()
        .into()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn catalog_covers_physical_board() {
        assert!(positions(true).keys().all(|id| is_key(*id)));
        assert!(positions(true).contains_key(&86));
        assert!(!positions(false).contains_key(&86));
        assert_eq!(label(17), "W");
        assert!((1..=248).filter(|id| is_key(*id)).count() <= crate::config::MAX_KEYS);
    }
}
