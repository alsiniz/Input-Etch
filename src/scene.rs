use crate::{
    config::Config,
    keys::{self, MOUSE_FIRST},
    layout,
    state::Visual,
};
use harfrust::font::glyph::outline::{DrawMemory, DrawOptions, PathSink};
use read_fonts::TableProvider;
use resvg::{
    tiny_skia::{Color, Pixmap, PixmapPaint, Transform},
    usvg,
};
use std::fmt::Write;

const MOUSE: &str = include_str!("../assets/mice/minimal.svg");
const REGIONS: [&str; 8] = [
    "shell",
    "left",
    "right",
    "middle",
    "scroll-up",
    "scroll-down",
    "back",
    "forward",
];
const FALLBACK: &[u8] = include_bytes!("../assets/fonts/DejaVuSans.ttf");

struct Part {
    id: Option<u16>,
    rect: keys::Position,
    idle: String,
    active: String,
}

pub struct Scene {
    w: f32,
    h: f32,
    scale: f32,
    opacity: u8,
    fixed_fill: String,
    parts: Vec<Part>,
}

pub fn fonts() -> fontdb::Database {
    let mut db = fontdb::Database::new();
    db.load_system_fonts();
    db
}

impl Scene {
    pub fn new(c: &Config, db: &fontdb::Database) -> Self {
        let style = c.font_style.to_ascii_lowercase();
        let query = fontdb::Query {
            families: &[fontdb::Family::Name(&c.font_family)],
            weight: if style.contains("bold") {
                fontdb::Weight::BOLD
            } else if style.contains("light") {
                fontdb::Weight::LIGHT
            } else if style.contains("medium") {
                fontdb::Weight::MEDIUM
            } else {
                fontdb::Weight::NORMAL
            },
            style: if style.contains("italic") {
                fontdb::Style::Italic
            } else if style.contains("oblique") {
                fontdb::Style::Oblique
            } else {
                fontdb::Style::Normal
            },
            ..Default::default()
        };
        db.query(&query)
            .and_then(|id| {
                db.with_face_data(id, |bytes, index| {
                    Self::build(
                        c,
                        harfrust::Font::new(bytes.to_vec(), index).filter(|font| {
                            // Use font outlines only for installable or editable embedding.
                            font.tables()
                                .os2()
                                .is_ok_and(|os2| matches!(os2.fs_type(), 0 | 8))
                        }),
                    )
                })
            })
            .unwrap_or_else(|| Self::build(c, None))
    }

    fn build(c: &Config, face: Option<harfrust::Font>) -> Self {
        let fallback_font = harfrust::Font::new(FALLBACK.to_vec(), 0);
        let face = face.as_ref().map(harfrust::ShaperFont::new);
        let fallback = fallback_font.as_ref().map(harfrust::ShaperFont::new);
        let size = f32::from(c.key_size);
        let gap = f32::from(c.key_spacing);
        let step = size + gap;
        let pad = f32::from(c.padding);
        let mut keyboard = Vec::new();
        if c.keyboard {
            let keys = layout::keys(c);
            let left = keys
                .iter()
                .map(|key| key.position.x)
                .reduce(f32::min)
                .unwrap_or(0.);
            let top = keys
                .iter()
                .map(|key| key.position.y)
                .reduce(f32::min)
                .unwrap_or(0.);
            for key in keys {
                let code = key.id;
                let p = key.position;
                let extent = |u: f32| (u * step - gap).max(u * size * 0.55);
                let rect = keys::Position {
                    x: (p.x - left) * step,
                    y: (p.y - top) * step,
                    w: extent(p.w),
                    h: extent(p.h),
                };
                let notch = if key.notched {
                    (keys::enter_notch(code, true, p.w) * step).min(rect.w / 3.)
                } else {
                    0.
                };
                let label_box = keys::Position {
                    x: notch,
                    w: rect.w - notch,
                    ..rect
                };
                let label = c
                    .labels
                    .get(&code)
                    .cloned()
                    .unwrap_or_else(|| keys::label(code));
                let glyph = |font: &harfrust::ShaperFont<'_, '_>, text| {
                    glyphs(
                        font,
                        text,
                        label_box,
                        f32::from(c.font_size),
                        f32::from(c.outline),
                    )
                };
                let path = face
                    .as_ref()
                    .and_then(|f| glyph(f, &label))
                    .or_else(|| fallback.as_ref().and_then(|f| glyph(f, &label)))
                    .or_else(|| fallback.as_ref().and_then(|f| glyph(f, "?")))
                    .unwrap_or_default();
                keyboard.push(Part {
                    id: Some(code),
                    rect,
                    idle: keycap(
                        rect,
                        notch,
                        &path,
                        [&c.inactive_fill, &c.inactive_stroke, &c.inactive_text],
                        c,
                        false,
                    ),
                    active: keycap(
                        rect,
                        notch,
                        &path,
                        [&c.active_fill, &c.active_stroke, &c.active_text],
                        c,
                        true,
                    ),
                });
            }
        }
        let mut mouse = Vec::new();
        if c.mouse
            && let Ok(doc) = roxmltree::Document::parse(MOUSE)
        {
            let scale = f32::from(c.mouse_scale) * size / 4200.;
            let outline = f32::from(c.outline);
            let margin = (outline / 2. - 6. * scale).max(0.);
            let rect = keys::Position {
                x: 0.,
                y: 0.,
                w: 104. * scale + 2. * margin,
                h: 142. * scale + 2. * margin,
            };
            for (i, region) in REGIONS.iter().enumerate() {
                if i > 0 && c.mouse_actions & (1 << (i - 1)) == 0 {
                    continue;
                }
                let Some(d) = doc
                    .descendants()
                    .find(|n| n.attribute("id") == Some(*region))
                    .and_then(|n| n.attribute("d"))
                else {
                    continue;
                };
                let stroke = if matches!(i, 4 | 5) {
                    0.
                } else {
                    outline / scale
                };
                let paint = |fill: &str, line: &str, active: bool| {
                    format!(
                        r#"<path transform="translate({margin} {margin}) scale({scale})" d="{d}" {} {} stroke-width="{stroke}" stroke-linejoin="round"/>"#,
                        fill_color(fill, active),
                        color("stroke", line),
                    )
                };
                mouse.push(Part {
                    id: i.checked_sub(1).map(|i| MOUSE_FIRST + i as u16),
                    rect,
                    idle: paint(
                        if i == 4 || i == 5 {
                            &c.inactive_stroke
                        } else {
                            &c.inactive_fill
                        },
                        &c.inactive_stroke,
                        false,
                    ),
                    active: if i == 0 {
                        String::new()
                    } else {
                        paint(&c.active_fill, &c.active_stroke, true)
                    },
                });
            }
        }
        let (kw, kh) = extents(&keyboard);
        let (mw, mh) = extents(&mouse);
        let gutter = if kw > 0. && mw > 0. { gap.max(6.) } else { 0. };
        let row = c.arrangement == 0;
        let (width, height) = if row {
            (kw + mw + gutter, kh.max(mh))
        } else {
            (kw.max(mw), kh + mh + gutter)
        };
        let align = f32::from(c.align) / 2.;
        for part in &mut keyboard {
            part.rect.x += pad + if row { 0. } else { (width - kw) * align };
            part.rect.y += pad + if row { (height - kh) * align } else { 0. };
        }
        for part in &mut mouse {
            part.rect.x += pad
                + if row {
                    kw + gutter
                } else {
                    (width - mw) * align
                };
            part.rect.y += pad
                + if row {
                    (height - mh) * align
                } else {
                    kh + gutter
                };
        }
        let (w, h) = ((width + 2. * pad).max(1.), (height + 2. * pad).max(1.));
        let mut parts = Vec::with_capacity(1 + keyboard.len() + mouse.len());
        if !c.background.ends_with("00") {
            parts.push(Part {
                id: None,
                rect: keys::Position { x: 0., y: 0., w, h },
                idle: format!(
                    r#"<rect width="{w}" height="{h}" {}/>"#,
                    color("fill", &c.background)
                ),
                active: String::new(),
            });
        }
        parts.extend(keyboard);
        parts.extend(mouse);
        Self {
            w,
            h,
            scale: (f32::from(c.scale) / 100.).min(3072. / w).min(1728. / h),
            opacity: c.opacity,
            fixed_fill: fill_color(&c.active_fill, true),
            parts,
        }
    }

    pub fn size(&self) -> (u32, u32) {
        (
            (self.w * self.scale).ceil() as u32,
            (self.h * self.scale).ceil() as u32,
        )
    }

    pub fn svg(&self) -> String {
        let mut svg = svg_open(self.w, self.h);
        let _ = write!(
            svg,
            r#"<g opacity="{:.2}">"#,
            f32::from(self.opacity) / 100.
        );
        for part in &self.parts {
            let _ = write!(
                svg,
                r#"<g transform="translate({:.4} {:.4})">"#,
                part.rect.x, part.rect.y
            );
            if let Some(id) = part.id {
                let _ = write!(
                    svg,
                    r#"<g id="i{id}">{}</g><g id="a{id}" opacity="0">{}</g>"#,
                    part.idle, part.active
                );
            } else {
                svg.push_str(&part.idle);
            }
            svg.push_str("</g>");
        }
        svg.push_str("</g></svg>");
        svg
    }

    pub fn raster(&self, width: u32, height: u32) -> Option<Raster> {
        if width == 0 || height == 0 || u64::from(width) * u64::from(height) > 8_294_400 {
            return None;
        }
        let scale = (width as f32 / self.w).min(height as f32 / self.h);
        let mut layers = Vec::with_capacity(self.parts.len());
        for part in &self.parts {
            let keys::Position { x, y, w, h } = part.rect;
            let px = (x * scale).floor();
            let py = (y * scale).floor();
            let tx = x * scale - px;
            let ty = y * scale - py;
            let region = Region {
                w,
                h,
                width: (w * scale + tx).ceil() as u32,
                height: (h * scale + ty).ceil() as u32,
                transform: Transform::from_row(scale, 0., 0., scale, tx, ty),
            };
            layers.push(Layer {
                id: part.id,
                x: px as i32,
                y: py as i32,
                idle: region.render(&part.idle)?,
                active: if part.id.is_some() {
                    Some(region.render(&part.active)?)
                } else {
                    None
                },
                region,
                markup: part.active.clone(),
                tinted: None,
            });
        }
        Some(Raster {
            layers,
            canvas: Pixmap::new(width, height)?,
            opacity: self.opacity,
            fixed_fill: self.fixed_fill.clone(),
        })
    }
}

fn extents(parts: &[Part]) -> (f32, f32) {
    parts.iter().fold((0_f32, 0_f32), |(w, h), p| {
        (w.max(p.rect.x + p.rect.w), h.max(p.rect.y + p.rect.h))
    })
}
fn svg_open(w: f32, h: f32) -> String {
    format!(
        r#"<svg xmlns="http://www.w3.org/2000/svg" width="{w:.5}" height="{h:.5}" viewBox="0 0 {w:.5} {h:.5}">"#
    )
}
fn color(prop: &str, rgba: &str) -> String {
    let a = f32::from(u8::from_str_radix(&rgba[7..], 16).unwrap_or(255)) / 255.;
    format!(r#"{prop}="{}" {prop}-opacity="{a:.5}""#, &rgba[..7])
}
fn fill_color(rgba: &str, active: bool) -> String {
    let fill = color("fill", rgba);
    if active {
        format!(r#"data-active-fill="1" {fill}"#)
    } else {
        fill
    }
}

fn keycap(
    rect: keys::Position,
    notch: f32,
    glyph: &str,
    colors: [&str; 3],
    c: &Config,
    active: bool,
) -> String {
    let border = f32::from(c.outline).min(rect.w.min(rect.h) / 2.);
    let radius = f32::from(c.key_radius).min(rect.w.min(rect.h) / 2.);
    let paint = format!(
        "{} {} stroke-width=\"{border}\"",
        fill_color(colors[0], active),
        color("stroke", colors[1])
    );
    let inset = border / 2.;
    let shape = if notch > 0. {
        let (right, bottom, middle) = (
            rect.w - inset,
            rect.h - inset,
            f32::from(c.key_size) - inset,
        );
        let path = rounded_polygon(
            &[
                (inset, inset),
                (right, inset),
                (right, bottom),
                (notch + inset, bottom),
                (notch + inset, middle),
                (inset, middle),
            ],
            radius,
        );
        format!(r#"<path d="{path}" {paint}/>"#)
    } else {
        format!(
            r#"<rect x="{inset}" y="{inset}" width="{}" height="{}" rx="{radius}" {paint}/>"#,
            rect.w - border,
            rect.h - border,
        )
    };
    format!(r#"{shape}<path {glyph} {}/>"#, color("fill", colors[2]))
}

fn rounded_polygon(points: &[(f32, f32)], radius: f32) -> String {
    let mut path = String::new();
    for (i, &(x, y)) in points.iter().enumerate() {
        let prev = points[(i + points.len() - 1) % points.len()];
        let next = points[(i + 1) % points.len()];
        let length = |(a, b): (f32, f32)| (a - x).abs() + (b - y).abs();
        let r = radius.min(length(prev) / 2.).min(length(next) / 2.);
        let offset = |(a, b): (f32, f32)| {
            let fraction = r / length((a, b)).max(f32::EPSILON);
            (x + (a - x) * fraction, y + (b - y) * fraction)
        };
        let (ax, ay) = offset(prev);
        let (bx, by) = offset(next);
        let sweep = u8::from((x - prev.0) * (next.1 - y) - (y - prev.1) * (next.0 - x) > 0.);
        let command = if i == 0 { 'M' } else { 'L' };
        let _ = write!(path, "{command}{ax:.3} {ay:.3}");
        if r > 0. {
            let _ = write!(path, "A{r:.3} {r:.3} 0 0 {sweep} {bx:.3} {by:.3}");
        }
    }
    path.push('Z');
    path
}

fn glyphs(
    shaper: &harfrust::ShaperFont<'_, '_>,
    text: &str,
    rect: keys::Position,
    size: f32,
    border: f32,
) -> Option<String> {
    let mut glyphs = harfrust::Buffer::new();
    glyphs.push_str(text);
    glyphs.guess_segment_properties();
    harfrust::shape(shaper, &mut glyphs, harfrust::ShapeOptions::default()).ok()?;
    if glyphs.glyph_infos().iter().any(|g| g.glyph_id == 0) {
        return None;
    }
    let outlines = shaper.outline_glyphs();
    let options = DrawOptions::default();
    let mut path = GlyphPath {
        value: String::new(),
        x: 0.,
        y: 0.,
        bounds: [
            f32::INFINITY,
            f32::INFINITY,
            f32::NEG_INFINITY,
            f32::NEG_INFINITY,
        ],
    };
    for (glyph, pos) in glyphs.glyph_infos().iter().zip(glyphs.glyph_positions()) {
        let dx = pos.x_offset as f32;
        let dy = pos.y_offset as f32;
        path.x += dx;
        path.y -= dy;
        if let Some(outline) = outlines.get(harfrust::GlyphId::new(glyph.glyph_id)) {
            outline
                .draw(&options, DrawMemory::Scratch, &mut path)
                .ok()?;
        }
        path.x += pos.x_advance as f32 - dx;
        path.y += dy - pos.y_advance as f32;
    }
    if path.value.is_empty() {
        return text.trim().is_empty().then(|| String::from(r#"d="""#));
    }
    let [left, top, right, bottom] = path.bounds;
    let (w, h) = ((right - left).max(1.), (bottom - top).max(1.));
    let pad = (border + 2.).min(rect.w.min(rect.h) * 0.2);
    let scale = (size / f32::from(shaper.units_per_em()))
        .min((rect.w - 2. * pad) / w)
        .min((rect.h - 2. * pad) / h);
    let x = rect.x + (rect.w - w * scale) / 2. - left * scale;
    let y = (rect.h - h * scale) / 2. - top * scale;
    Some(format!(
        r#"d="{}" transform="translate({x:.4} {y:.4}) scale({scale:.8})""#,
        path.value
    ))
}
struct GlyphPath {
    value: String,
    x: f32,
    y: f32,
    bounds: [f32; 4],
}
impl GlyphPath {
    fn point(&mut self, x: f32, y: f32) {
        let (x, y) = (self.x + x, self.y - y);
        self.bounds[0] = self.bounds[0].min(x);
        self.bounds[1] = self.bounds[1].min(y);
        self.bounds[2] = self.bounds[2].max(x);
        self.bounds[3] = self.bounds[3].max(y);
        let _ = write!(self.value, "{x:.3} {y:.3} ");
    }
}
impl PathSink for GlyphPath {
    fn move_to(&mut self, x: f32, y: f32) {
        self.value.push('M');
        self.point(x, y);
    }
    fn line_to(&mut self, x: f32, y: f32) {
        self.value.push('L');
        self.point(x, y);
    }
    fn quad_to(&mut self, a: f32, b: f32, x: f32, y: f32) {
        self.value.push('Q');
        self.point(a, b);
        self.point(x, y);
    }
    fn curve_to(&mut self, a: f32, b: f32, c: f32, d: f32, x: f32, y: f32) {
        self.value.push('C');
        self.point(a, b);
        self.point(c, d);
        self.point(x, y);
    }
    fn close(&mut self) {
        self.value.push('Z');
    }
}

struct Region {
    w: f32,
    h: f32,
    width: u32,
    height: u32,
    transform: Transform,
}

impl Region {
    fn render(&self, body: &str) -> Option<Pixmap> {
        let svg = format!("{}{body}</svg>", svg_open(self.w, self.h));
        let tree = usvg::Tree::from_str(&svg, &usvg::Options::default()).ok()?;
        let mut pixmap = Pixmap::new(self.width, self.height)?;
        resvg::render(&tree, self.transform, &mut pixmap.as_mut());
        Some(pixmap)
    }
}

struct Layer {
    id: Option<u16>,
    x: i32,
    y: i32,
    idle: Pixmap,
    active: Option<Pixmap>,
    region: Region,
    markup: String,
    tinted: Option<([u8; 4], Pixmap)>,
}
pub struct Raster {
    layers: Vec<Layer>,
    canvas: Pixmap,
    opacity: u8,
    fixed_fill: String,
}
impl Raster {
    pub fn pixels(&self) -> &Pixmap {
        &self.canvas
    }
    pub fn frame(&mut self, states: &[Visual]) -> &Pixmap {
        self.canvas.fill(Color::TRANSPARENT);
        for layer in &mut self.layers {
            let state = layer
                .id
                .and_then(|id| states.binary_search_by_key(&id, |v| v.id).ok())
                .map(|i| states[i]);
            let level = state.map_or(0., |v| if v.flash { 1. } else { v.level });
            if level < 1. {
                self.canvas.draw_pixmap(
                    layer.x,
                    layer.y,
                    layer.idle.as_ref(),
                    &PixmapPaint {
                        opacity: 1. - level,
                        ..Default::default()
                    },
                    Transform::identity(),
                    None,
                );
            }
            let tint = state.and_then(|v| v.fill);
            if let Some(fill @ [r, g, b, a]) = tint
                && level > 0.
                && layer
                    .tinted
                    .as_ref()
                    .is_none_or(|(previous, _)| *previous != fill)
            {
                let rgba = format!("#{r:02x}{g:02x}{b:02x}{a:02x}");
                let markup = layer
                    .markup
                    .replacen(&self.fixed_fill, &fill_color(&rgba, true), 1);
                layer.tinted = layer.region.render(&markup).map(|pixmap| (fill, pixmap));
            }
            let active = layer
                .tinted
                .as_ref()
                .filter(|(fill, _)| Some(*fill) == tint)
                .map(|(_, pixmap)| pixmap)
                .or(layer.active.as_ref());
            if let Some(active) = active
                && level > 0.
            {
                self.canvas.draw_pixmap(
                    layer.x,
                    layer.y,
                    active.as_ref(),
                    &PixmapPaint {
                        opacity: level,
                        ..Default::default()
                    },
                    Transform::identity(),
                    None,
                );
            }
        }
        if self.opacity < 100 {
            for channel in self.canvas.data_mut() {
                *channel = (u16::from(*channel) * u16::from(self.opacity) / 100) as u8;
            }
        }
        &self.canvas
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn mouse_scale_preserves_strokes_and_active_fill_uses_the_same_svg() {
        for mouse_scale in [25, 50, 100, 200] {
            let config = Config {
                mouse_scale,
                ..Config::default()
            };
            let scene = Scene::new(&config, &fontdb::Database::new());
            let svg = scene.svg();
            let doc = roxmltree::Document::parse(&svg).unwrap();
            let path = |id| {
                doc.descendants()
                    .find(|node| node.attribute("id") == Some(id))
                    .unwrap()
                    .first_element_child()
                    .unwrap()
            };
            let key = path("a17");
            let mouse = path("a1000");
            assert_eq!(key.attribute("fill"), mouse.attribute("fill"));
            assert_eq!(key.attribute("data-active-fill"), Some("1"));
            assert_eq!(mouse.attribute("data-active-fill"), Some("1"));
            let weight: f32 = mouse.attribute("stroke-width").unwrap().parse().unwrap();
            assert!(
                (weight * f32::from(mouse_scale) / 100. - f32::from(config.outline)).abs() < 0.0001
            );
            let mut raster = scene.raster(scene.size().0, scene.size().1).unwrap();
            let state = |id| Visual {
                id,
                level: 1.,
                wait_ms: 0,
                fade_ms: 0,
                flash: false,
                fill: Some([9, 23, 201, 255]),
            };
            raster.frame(&[state(17), state(1000)]);
            for part in [17, 1000] {
                let layer = raster
                    .layers
                    .iter()
                    .find(|layer| layer.id == Some(part))
                    .unwrap();
                let (_, tinted) = layer.tinted.as_ref().unwrap();
                assert!(
                    tinted
                        .data()
                        .chunks_exact(4)
                        .any(|pixel| pixel == [9, 23, 201, 255])
                );
            }
        }
    }

    #[test]
    fn bundled_font_draws_vector_key_labels() {
        let scene = Scene::new(&Config::default(), &fontdb::Database::new());
        let svg = scene.svg();
        let doc = roxmltree::Document::parse(&svg).unwrap();
        let key = doc
            .descendants()
            .find(|element| element.attribute("id") == Some("i17"))
            .unwrap();
        let outline = key
            .children()
            .find_map(|element| element.attribute("d"))
            .unwrap();
        assert!(!outline.is_empty());
        assert!(outline.starts_with('M'));
    }

    #[test]
    fn layout_width_and_spacing_are_used_for_svg_and_raster() {
        use crate::layout::GridPoint;
        let mut config = Config {
            mouse: false,
            padding: 0,
            selected: [17, 42, 57].into(),
            ..Config::default()
        };
        let db = fontdb::Database::new();
        let rect = |scene: &Scene, id| {
            scene
                .parts
                .iter()
                .find(|part| part.id == Some(id))
                .unwrap()
                .rect
        };
        let compact = Scene::new(&config, &db);
        assert_eq!(rect(&compact, 17).w, 42.);
        assert_eq!(rect(&compact, 42).w, 102.);
        assert_eq!(rect(&compact, 57).w, 294.);
        config.custom_layout = true;
        config.key_widths = [(17, 5)].into();
        config.key_positions = [
            (17, GridPoint { x: -4, y: 0 }),
            (42, GridPoint { x: 1, y: 0 }),
            (57, GridPoint { x: 14, y: 0 }),
        ]
        .into();
        let custom = Scene::new(&config, &db);
        let (w, h) = custom.size();
        let first = rect(&custom, 17);
        let shift = rect(&custom, 42);
        let space = rect(&custom, 57);
        assert_eq!(first.w, 54.);
        assert_eq!(shift.x - first.x - first.w, 6.);
        assert_eq!(space.x - shift.x - shift.w, 54.);
        let json_svg = custom.svg();
        assert!(json_svg.contains("translate(216.0000 0.0000)"));
        let mut raster = custom.raster(w, h).unwrap();
        assert_eq!(raster.frame(&[]).width(), w);
    }

    #[test]
    fn narrow_caps_fit_ink_at_large_font_and_spacing() {
        let config = Config {
            selected: [17].into(),
            mouse: false,
            padding: 0,
            key_size: 24,
            key_spacing: 24,
            key_widths: [(17, 1)].into(),
            labels: [(17, "Wavy typography".into())].into(),
            font_size: 42,
            font_family: "DejaVu Serif".into(),
            font_style: "Italic".into(),
            ..Config::default()
        };
        let db = fonts();
        let scene = Scene::new(&config, &db);
        let (w, h) = scene.size();
        let svg = scene.svg();
        let tree = usvg::Tree::from_str(&svg, &usvg::Options::default()).unwrap();
        let bounds = tree.root().abs_bounding_box();
        assert!(bounds.x() >= 0. && bounds.right() <= w as f32 + 0.1);
        assert!(bounds.y() >= 0. && bounds.bottom() <= h as f32 + 0.1);
        assert!(scene.raster(w * 2, h * 2).is_some());
    }

    #[test]
    fn all_mouse_regions_change_pixels_at_two_scales() {
        {
            let c = Config::default();
            let scene = Scene::new(&c, &fontdb::Database::new());
            let (w, h) = scene.size();
            for scale in [1, 2] {
                let mut raster = scene.raster(w * scale, h * scale).unwrap();
                let idle = raster.frame(&[]).data().to_vec();
                assert_eq!(idle[3], 0);
                for id in MOUSE_FIRST..MOUSE_FIRST + 7 {
                    let frame = raster.frame(&[Visual {
                        id,
                        level: 1.,
                        wait_ms: 0,
                        fade_ms: 0,
                        flash: false,
                        fill: None,
                    }]);
                    assert_ne!(idle, frame.data());
                    assert!(
                        frame
                            .data()
                            .chunks_exact(4)
                            .all(|p| p[..3].iter().all(|v| *v <= p[3]))
                    );
                }
            }
        }
    }
}
