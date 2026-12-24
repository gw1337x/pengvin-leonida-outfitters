//! Double-buffered 2D overlay renderer bridging `uikit.h` drawing calls onto PengVIn's
//! GPU-composited [`Overlay`] surface.

use std::collections::HashMap;
use std::path::Path;
use std::sync::atomic::{AtomicI32, AtomicU32, Ordering};
use std::sync::{LazyLock, Mutex};
use std::time::{Duration, Instant};

use pengvin_mod::overlay::Overlay;

const MAX_COMMANDS: usize = 4096;
const FRAME_LAPSE: Duration = Duration::from_millis(600);

#[derive(Clone, Debug)]
enum DrawCmd {
    Rect {
        x: f32,
        y: f32,
        w: f32,
        h: f32,
        radius: f32,
        rgba: u32,
    },
    Outline {
        x: f32,
        y: f32,
        w: f32,
        h: f32,
        radius: f32,
        thickness: f32,
        rgba: u32,
    },
    Gradient {
        x: f32,
        y: f32,
        w: f32,
        h: f32,
        from: u32,
        to: u32,
        angle_deg: f32,
    },
    Circle {
        cx: f32,
        cy: f32,
        radius: f32,
        thickness: f32,
        rgba: u32,
    },
    Line {
        x1: f32,
        y1: f32,
        x2: f32,
        y2: f32,
        thickness: f32,
        rgba: u32,
    },
    Text {
        text: String,
        x: f32,
        y: f32,
        size: f32,
        rgba: u32,
        align: i32,
    },
    Image {
        path: String,
        x: f32,
        y: f32,
        w: f32,
        h: f32,
        opacity: f32,
    },
    PushClip {
        x: f32,
        y: f32,
        w: f32,
        h: f32,
    },
    PopClip,
}

struct DrawBuffers {
    staging: Vec<DrawCmd>,
    committed: Vec<DrawCmd>,
    committed_at: Option<Instant>,
}

impl Default for DrawBuffers {
    fn default() -> Self {
        Self {
            staging: Vec::with_capacity(128),
            committed: Vec::with_capacity(128),
            committed_at: None,
        }
    }
}

static BUFFERS: LazyLock<Mutex<DrawBuffers>> = LazyLock::new(|| Mutex::new(DrawBuffers::default()));
static TEXTURES: LazyLock<Mutex<HashMap<i32, String>>> = LazyLock::new(|| Mutex::new(HashMap::new()));
static NEXT_TEX_ID: AtomicI32 = AtomicI32::new(1);
static OVERLAY_W: AtomicU32 = AtomicU32::new(0);
static OVERLAY_H: AtomicU32 = AtomicU32::new(0);
/// Average character width in pixels per unit `size` (where `size` is fraction of window height),
/// calibrated once from `ov.measure`. Stored as `f32::to_bits()`.
static CHAR_PX_PER_SIZE_H: AtomicU32 = AtomicU32::new(0);

#[inline]
fn rgba_f32(c: u32) -> [f32; 4] {
    [
        ((c >> 24) & 0xFF) as f32 / 255.0,
        ((c >> 16) & 0xFF) as f32 / 255.0,
        ((c >> 8) & 0xFF) as f32 / 255.0,
        (c & 0xFF) as f32 / 255.0,
    ]
}

fn push(cmd: DrawCmd) {
    let mut b = BUFFERS.lock().unwrap_or_else(|e| e.into_inner());
    if b.staging.len() < MAX_COMMANDS {
        b.staging.push(cmd);
    }
}

pub fn commit_frame() {
    let mut b = BUFFERS.lock().unwrap_or_else(|e| e.into_inner());
    let mut next = Vec::with_capacity(b.committed.capacity());
    std::mem::swap(&mut b.staging, &mut next);
    b.committed = next;
    b.committed_at = Some(Instant::now());
}

pub fn clear() {
    let mut b = BUFFERS.lock().unwrap_or_else(|e| e.into_inner());
    b.staging.clear();
    b.committed.clear();
    b.committed_at = None;
}

pub fn get_size() -> (i32, i32) {
    (
        OVERLAY_W.load(Ordering::Relaxed) as i32,
        OVERLAY_H.load(Ordering::Relaxed) as i32,
    )
}

pub fn measure_text_norm(text: &str, size: f32) -> f32 {
    if text.is_empty() || !size.is_finite() || size <= 0.0 {
        return 0.0;
    }
    let w = OVERLAY_W.load(Ordering::Relaxed) as f32;
    let h = OVERLAY_H.load(Ordering::Relaxed) as f32;
    if w <= 0.0 || h <= 0.0 {
        return 0.0;
    }
    let cal_bits = CHAR_PX_PER_SIZE_H.load(Ordering::Relaxed);
    let char_ratio = if cal_bits != 0 {
        f32::from_bits(cal_bits)
    } else {
        0.48
    };
    let mut units = 0.0_f32;
    for ch in text.chars() {
        units += match ch {
            ' ' => 0.55,
            'i' | 'l' | 'I' | '!' | '.' | ',' | ':' | ';' | '|' | '\'' => 0.45,
            'f' | 'j' | 'r' | 't' | '(' | ')' | '[' | ']' => 0.65,
            'm' | 'w' | 'M' | 'W' => 1.38,
            'A'..='Z' => 1.22,
            _ => 1.0,
        };
    }
    (units * char_ratio * size * h) / w
}

pub fn create_texture(path: &str) -> i32 {
    if path.is_empty() || !Path::new(path).is_file() {
        return -1;
    }
    let id = NEXT_TEX_ID.fetch_add(1, Ordering::Relaxed);
    let mut map = TEXTURES.lock().unwrap_or_else(|e| e.into_inner());
    map.insert(id, path.to_owned());
    id
}

pub fn free_texture(id: i32) {
    let mut map = TEXTURES.lock().unwrap_or_else(|e| e.into_inner());
    map.remove(&id);
}

pub fn draw_rect(x: f32, y: f32, w: f32, h: f32, radius: f32, rgba: u32) {
    if (rgba & 0xFF) == 0 || w <= 0.0 || h <= 0.0 {
        return;
    }
    push(DrawCmd::Rect {
        x,
        y,
        w,
        h,
        radius: radius.max(0.0),
        rgba,
    });
}

pub fn draw_outline(x: f32, y: f32, w: f32, h: f32, radius: f32, thickness: f32, rgba: u32) {
    if (rgba & 0xFF) == 0 || w <= 0.0 || h <= 0.0 || thickness <= 0.0 {
        return;
    }
    push(DrawCmd::Outline {
        x,
        y,
        w,
        h,
        radius: radius.max(0.0),
        thickness,
        rgba,
    });
}

pub fn draw_gradient(x: f32, y: f32, w: f32, h: f32, from: u32, to: u32, angle_deg: f32) {
    if ((from & 0xFF) == 0 && (to & 0xFF) == 0) || w <= 0.0 || h <= 0.0 {
        return;
    }
    push(DrawCmd::Gradient {
        x,
        y,
        w,
        h,
        from,
        to,
        angle_deg,
    });
}

pub fn draw_circle(cx: f32, cy: f32, radius: f32, thickness: f32, rgba: u32) {
    if (rgba & 0xFF) == 0 || radius <= 0.0 {
        return;
    }
    push(DrawCmd::Circle {
        cx,
        cy,
        radius,
        thickness: thickness.max(0.0),
        rgba,
    });
}

pub fn draw_line(x1: f32, y1: f32, x2: f32, y2: f32, thickness: f32, rgba: u32) {
    if (rgba & 0xFF) == 0 || thickness <= 0.0 {
        return;
    }
    push(DrawCmd::Line {
        x1,
        y1,
        x2,
        y2,
        thickness,
        rgba,
    });
}

pub fn draw_text(text: &str, x: f32, y: f32, size: f32, rgba: u32, align: i32) {
    if (rgba & 0xFF) == 0 || text.is_empty() || size <= 0.0 {
        return;
    }
    push(DrawCmd::Text {
        text: text.to_owned(),
        x,
        y,
        size,
        rgba,
        align: if matches!(align, 1 | 2) { align } else { 0 },
    });
}

pub fn draw_image(tex: i32, x: f32, y: f32, w: f32, h: f32, opacity: f32) {
    if tex <= 0 || opacity <= 0.0 || w <= 0.0 {
        return;
    }
    let path = {
        let map = TEXTURES.lock().unwrap_or_else(|e| e.into_inner());
        map.get(&tex).cloned()
    };
    let Some(path) = path else { return };
    push(DrawCmd::Image {
        path,
        x,
        y,
        w,
        h,
        opacity: opacity.clamp(0.0, 1.0),
    });
}

pub fn push_clip(x: f32, y: f32, w: f32, h: f32) {
    push(DrawCmd::PushClip { x, y, w, h });
}

pub fn pop_clip() {
    push(DrawCmd::PopClip);
}

fn gradient_corners(from: [f32; 4], to: [f32; 4], angle_deg: f32) -> [[f32; 4]; 4] {
    let rad = angle_deg.to_radians();
    let dx = rad.cos();
    let dy = rad.sin();
    // Corners in [tl, tr, br, bl] order over unit square [-0.5, 0.5]^2.
    let pts = [(-0.5_f32, -0.5_f32), (0.5, -0.5), (0.5, 0.5), (-0.5, 0.5)];
    let mut out = [[0.0_f32; 4]; 4];
    for (i, (px, py)) in pts.iter().enumerate() {
        let t = (0.5 + px * dx + py * dy).clamp(0.0, 1.0);
        for c in 0..4 {
            out[i][c] = from[c] + (to[c] - from[c]) * t;
        }
    }
    out
}

pub fn render(ov: &Overlay) {
    let w = ov.width;
    let h = ov.height;
    if w > 0.0 && h > 0.0 {
        OVERLAY_W.store(w as u32, Ordering::Relaxed);
        OVERLAY_H.store(h as u32, Ordering::Relaxed);
        if CHAR_PX_PER_SIZE_H.load(Ordering::Relaxed) == 0 {
            const SAMPLE: &str = "The quick brown fox jumps over the lazy dog";
            let scale = ov.text_scale(0.02);
            let (measured_w, _) = ov.measure(SAMPLE, scale);
            if measured_w.is_finite() && measured_w > 0.0 {
                let ratio = measured_w / (SAMPLE.len() as f32 * 0.02 * h);
                if ratio.is_finite() && ratio > 0.1 && ratio < 2.0 {
                    CHAR_PX_PER_SIZE_H.store(ratio.to_bits(), Ordering::Relaxed);
                }
            }
        }
    }

    let cmds = {
        let b = BUFFERS.lock().unwrap_or_else(|e| e.into_inner());
        let Some(ts) = b.committed_at else { return };
        if ts.elapsed() > FRAME_LAPSE || b.committed.is_empty() {
            return;
        }
        b.committed.clone()
    };

    let mut clip_depth = 0u32;
    for cmd in &cmds {
        match cmd {
            DrawCmd::Rect {
                x,
                y,
                w: rw,
                h: rh,
                radius,
                rgba,
            } => ov.rect(x * w, y * h, rw * w, rh * h, rgba_f32(*rgba), radius * h),
            DrawCmd::Outline {
                x,
                y,
                w: rw,
                h: rh,
                radius,
                thickness,
                rgba,
            } => ov.outline(
                x * w,
                y * h,
                rw * w,
                rh * h,
                rgba_f32(*rgba),
                radius * h,
                (thickness * h).max(1.0),
            ),
            DrawCmd::Gradient {
                x,
                y,
                w: rw,
                h: rh,
                from,
                to,
                angle_deg,
            } => {
                let corners = gradient_corners(rgba_f32(*from), rgba_f32(*to), *angle_deg);
                unsafe {
                    (ov.rect_gradient)(
                        ov.ctx,
                        x * w,
                        y * h,
                        rw * w,
                        rh * h,
                        corners.as_ptr(),
                    );
                }
            }
            DrawCmd::Circle {
                cx,
                cy,
                radius,
                thickness,
                rgba,
            } => {
                let c = rgba_f32(*rgba);
                unsafe {
                    (ov.circle)(
                        ov.ctx,
                        cx * w,
                        cy * h,
                        radius * h,
                        c[0],
                        c[1],
                        c[2],
                        c[3],
                        thickness * h,
                    );
                }
            }
            DrawCmd::Line {
                x1,
                y1,
                x2,
                y2,
                thickness,
                rgba,
            } => ov.line(
                x1 * w,
                y1 * h,
                x2 * w,
                y2 * h,
                rgba_f32(*rgba),
                (thickness * h).max(1.0),
            ),
            DrawCmd::Text {
                text,
                x,
                y,
                size,
                rgba,
                align,
            } => {
                let scale = ov.text_scale(*size);
                ov.text(x * w, y * h, text, scale, rgba_f32(*rgba), *align);
            }
            DrawCmd::Image {
                path,
                x,
                y,
                w: rw,
                h: rh,
                opacity,
            } => {
                let px_w = rw * w;
                let px_h = if *rh > 0.0 { rh * h } else { px_w };
                let _ = ov.image(path, x * w, y * h, px_w, px_h, [1.0, 1.0, 1.0, *opacity]);
            }
            DrawCmd::PushClip { x, y, w: cw, h: ch } => {
                ov.push_clip(x * w, y * h, cw * w, ch * h);
                clip_depth += 1;
            }
            DrawCmd::PopClip => {
                if clip_depth > 0 {
                    ov.pop_clip();
                    clip_depth -= 1;
                }
            }
        }
    }
    while clip_depth > 0 {
        ov.pop_clip();
        clip_depth -= 1;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn gradient_corners_horizontal_and_vertical() {
        let from = [1.0, 0.0, 0.0, 1.0];
        let to = [0.0, 0.0, 1.0, 1.0];
        let horiz = gradient_corners(from, to, 0.0);
        assert_eq!(horiz[0], from);
        assert_eq!(horiz[1], to);
        assert_eq!(horiz[2], to);
        assert_eq!(horiz[3], from);

        let vert = gradient_corners(from, to, 90.0);
        assert!((vert[0][0] - 1.0).abs() < 1e-5);
        assert!((vert[1][0] - 1.0).abs() < 1e-5);
        assert!((vert[2][2] - 1.0).abs() < 1e-5);
        assert!((vert[3][2] - 1.0).abs() < 1e-5);
    }

    #[test]
    fn measure_text_norm_scales_with_length_and_size() {
        OVERLAY_W.store(1920, Ordering::Relaxed);
        OVERLAY_H.store(1080, Ordering::Relaxed);
        let a = measure_text_norm("Wardrobe", 0.02);
        let b = measure_text_norm("Wardrobe Studio", 0.02);
        assert!(a > 0.0 && b > a);
        assert!((measure_text_norm("Test", 0.04) - 2.0 * measure_text_norm("Test", 0.02)).abs() < 1e-5);
    }
}
