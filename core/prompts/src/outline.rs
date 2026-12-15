//! Glyph outlines: closed contours of lines and cubic curves, filled by the
//! nonzero rule as OpenType fonts are. A contour wound clockwise inside one
//! wound counter-clockwise cuts a hole, which is how the drawn glyphs cut
//! their labels out of a filled shape.

/// A point in font units, y up.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Point {
    /// Horizontal position.
    pub x: f32,
    /// Vertical position.
    pub y: f32,
}

/// Shorthand for a [`Point`].
pub const fn pt(x: f32, y: f32) -> Point {
    Point { x, y }
}

/// One edge of a contour, ending at its last point.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Edge {
    /// A straight line to the point.
    Line(Point),
    /// A cubic curve through two control points to the last.
    Cubic(Point, Point, Point),
}

impl Edge {
    fn end(&self) -> Point {
        match *self {
            Edge::Line(p) | Edge::Cubic(_, _, p) => p,
        }
    }
}

/// A closed contour: from `start` along `edges`, closed back to `start`.
#[derive(Clone, Debug, PartialEq)]
pub struct Contour {
    /// The first point.
    pub start: Point,
    /// The edges in drawing order.
    pub edges: Vec<Edge>,
}

impl Contour {
    /// The same contour drawn the other way round.
    pub fn reversed(&self) -> Contour {
        let mut points = vec![self.start];
        points.extend(self.edges.iter().map(Edge::end));
        let last = *points.last().unwrap_or(&self.start);
        let mut edges = Vec::with_capacity(self.edges.len());
        for (i, e) in self.edges.iter().enumerate().rev() {
            let from = points[i];
            edges.push(match *e {
                Edge::Line(_) => Edge::Line(from),
                Edge::Cubic(c1, c2, _) => Edge::Cubic(c2, c1, from),
            });
        }
        Contour { start: last, edges }
    }

    /// Twice the signed area of the polygon through the contour's points: positive counter-clockwise.
    pub fn signed_area(&self) -> f32 {
        let mut points = vec![self.start];
        for e in &self.edges {
            match *e {
                Edge::Line(p) => points.push(p),
                Edge::Cubic(a, b, p) => points.extend([a, b, p]),
            }
        }
        let n = points.len();
        (0..n)
            .map(|i| {
                let (a, b) = (points[i], points[(i + 1) % n]);
                a.x * b.y - b.x * a.y
            })
            .sum()
    }
}

fn area_of(p: &[Point]) -> f32 {
    let n = p.len();
    (0..n)
        .map(|i| {
            let (a, b) = (p[i], p[(i + 1) % n]);
            a.x * b.y - b.x * a.y
        })
        .sum::<f32>()
        / 2.0
}

fn crossing(a: Point, b: Point, c: Point, d: Point) -> Option<Point> {
    let (rx, ry, sx, sy) = (b.x - a.x, b.y - a.y, d.x - c.x, d.y - c.y);
    let den = rx * sy - ry * sx;
    if den.abs() < 1e-12 {
        return None;
    }
    let t = ((c.x - a.x) * sy - (c.y - a.y) * sx) / den;
    let u = ((c.x - a.x) * ry - (c.y - a.y) * rx) / den;
    let e = 1e-6;
    (t > e && t < 1.0 - e && u > e && u < 1.0 - e).then(|| pt(a.x + t * rx, a.y + t * ry))
}

/// A closed polygon split at its self-crossings into simple loops, keeping those wound with `sign` (the lobes an
/// offset turns inside out wind the other way and are dropped).
fn untangled(poly: Vec<Point>, sign: f32) -> Vec<Vec<Point>> {
    let mut work = vec![poly];
    let mut done = Vec::new();
    while let Some(p) = work.pop() {
        let n = p.len();
        if n < 3 {
            continue;
        }
        let hit = (0..n).find_map(|i| {
            (i + 2..n)
                .filter(|&j| !(i == 0 && j == n - 1))
                .find_map(|j| {
                    crossing(p[i], p[(i + 1) % n], p[j], p[(j + 1) % n]).map(|x| (i, j, x))
                })
        });
        match hit {
            Some((i, j, x)) => {
                let mut inner = vec![x];
                inner.extend_from_slice(&p[i + 1..=j]);
                let mut outer = vec![x];
                outer.extend_from_slice(&p[j + 1..]);
                outer.extend_from_slice(&p[..=i]);
                work.push(inner);
                work.push(outer);
            }
            None => {
                if area_of(&p) * sign > 0.0 {
                    done.push(p);
                }
            }
        }
    }
    done
}

/// A glyph's contours.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Outline {
    /// The contours; their winding decides what is filled.
    pub contours: Vec<Contour>,
}

/// The 4/3 (sqrt 2 - 1) a quarter circle's cubic control points sit at.
const KAPPA: f32 = 0.552_284_8;

/// A box: left, bottom, right, top.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Bounds {
    /// Left edge.
    pub x0: f32,
    /// Bottom edge.
    pub y0: f32,
    /// Right edge.
    pub x1: f32,
    /// Top edge.
    pub y1: f32,
}

impl Bounds {
    /// Width.
    pub fn width(&self) -> f32 {
        self.x1 - self.x0
    }
    /// Height.
    pub fn height(&self) -> f32 {
        self.y1 - self.y0
    }
}

impl Outline {
    /// No contours.
    pub fn new() -> Outline {
        Outline::default()
    }

    /// Adds every contour of `other`.
    pub fn add(&mut self, other: Outline) -> &mut Outline {
        self.contours.extend(other.contours);
        self
    }

    /// Adds `other` as holes: its contours wound the other way.
    pub fn cut(&mut self, other: &Outline) -> &mut Outline {
        self.contours
            .extend(other.contours.iter().map(Contour::reversed));
        self
    }

    /// The outline with every contour wound the other way.
    pub fn reversed(&self) -> Outline {
        Outline {
            contours: self.contours.iter().map(Contour::reversed).collect(),
        }
    }

    /// A closed polygon through `points`, in their order.
    pub fn polygon(points: &[Point]) -> Outline {
        let Some((&start, rest)) = points.split_first() else {
            return Outline::new();
        };
        Outline {
            contours: vec![Contour {
                start,
                edges: rest.iter().map(|&p| Edge::Line(p)).collect(),
            }],
        }
    }

    /// A circle, counter-clockwise.
    pub fn circle(cx: f32, cy: f32, r: f32) -> Outline {
        Outline::ellipse(cx, cy, r, r)
    }

    /// An ellipse, counter-clockwise.
    pub fn ellipse(cx: f32, cy: f32, rx: f32, ry: f32) -> Outline {
        let (kx, ky) = (rx * KAPPA, ry * KAPPA);
        Outline {
            contours: vec![Contour {
                start: pt(cx + rx, cy),
                edges: vec![
                    Edge::Cubic(pt(cx + rx, cy + ky), pt(cx + kx, cy + ry), pt(cx, cy + ry)),
                    Edge::Cubic(pt(cx - kx, cy + ry), pt(cx - rx, cy + ky), pt(cx - rx, cy)),
                    Edge::Cubic(pt(cx - rx, cy - ky), pt(cx - kx, cy - ry), pt(cx, cy - ry)),
                    Edge::Cubic(pt(cx + kx, cy - ry), pt(cx + rx, cy - ky), pt(cx + rx, cy)),
                ],
            }],
        }
    }

    /// A rectangle with corners rounded by `r` (clamped to half the shorter side), counter-clockwise.
    pub fn rounded_rect(x0: f32, y0: f32, x1: f32, y1: f32, r: f32) -> Outline {
        Outline::rounded_rect4(x0, y0, x1, y1, [r; 4])
    }

    /// A rectangle with its own radius at each corner (bottom-left, bottom-right, top-right, top-left), counter-clockwise.
    pub fn rounded_rect4(x0: f32, y0: f32, x1: f32, y1: f32, r: [f32; 4]) -> Outline {
        let most = ((x1 - x0).min(y1 - y0) / 2.0).max(0.0);
        let [bl, br, tr, tl] = r.map(|v| v.clamp(0.0, most));
        let mut edges = Vec::new();
        let start = pt(x0 + bl, y0);
        edges.push(Edge::Line(pt(x1 - br, y0)));
        if br > 0.0 {
            edges.push(Edge::Cubic(
                pt(x1 - br + br * KAPPA, y0),
                pt(x1, y0 + br - br * KAPPA),
                pt(x1, y0 + br),
            ));
        }
        edges.push(Edge::Line(pt(x1, y1 - tr)));
        if tr > 0.0 {
            edges.push(Edge::Cubic(
                pt(x1, y1 - tr + tr * KAPPA),
                pt(x1 - tr + tr * KAPPA, y1),
                pt(x1 - tr, y1),
            ));
        }
        edges.push(Edge::Line(pt(x0 + tl, y1)));
        if tl > 0.0 {
            edges.push(Edge::Cubic(
                pt(x0 + tl - tl * KAPPA, y1),
                pt(x0, y1 - tl + tl * KAPPA),
                pt(x0, y1 - tl),
            ));
        }
        edges.push(Edge::Line(pt(x0, y0 + bl)));
        if bl > 0.0 {
            edges.push(Edge::Cubic(
                pt(x0, y0 + bl - bl * KAPPA),
                pt(x0 + bl - bl * KAPPA, y0),
                start,
            ));
        }
        Outline {
            contours: vec![Contour { start, edges }],
        }
    }

    /// Every point mapped through `f`.
    pub fn map(&self, f: impl Fn(Point) -> Point) -> Outline {
        let edge = |e: &Edge| match *e {
            Edge::Line(p) => Edge::Line(f(p)),
            Edge::Cubic(a, b, p) => Edge::Cubic(f(a), f(b), f(p)),
        };
        Outline {
            contours: self
                .contours
                .iter()
                .map(|c| Contour {
                    start: f(c.start),
                    edges: c.edges.iter().map(edge).collect(),
                })
                .collect(),
        }
    }

    /// Scaled by `s` about the origin, then moved by (dx, dy).
    pub fn transformed(&self, s: f32, dx: f32, dy: f32) -> Outline {
        self.map(|p| pt(p.x * s + dx, p.y * s + dy))
    }

    /// Rotated by `deg` degrees counter-clockwise about (cx, cy).
    pub fn rotated(&self, deg: f32, cx: f32, cy: f32) -> Outline {
        let (s, c) = deg.to_radians().sin_cos();
        self.map(|p| {
            let (x, y) = (p.x - cx, p.y - cy);
            pt(cx + x * c - y * s, cy + x * s + y * c)
        })
    }

    /// The box around every point, control points included; None when empty.
    pub fn bounds(&self) -> Option<Bounds> {
        let mut b: Option<Bounds> = None;
        let mut add = |p: Point| {
            b = Some(match b {
                None => Bounds {
                    x0: p.x,
                    y0: p.y,
                    x1: p.x,
                    y1: p.y,
                },
                Some(o) => Bounds {
                    x0: o.x0.min(p.x),
                    y0: o.y0.min(p.y),
                    x1: o.x1.max(p.x),
                    y1: o.y1.max(p.y),
                },
            });
        };
        for c in &self.contours {
            add(c.start);
            for e in &c.edges {
                match *e {
                    Edge::Line(p) => add(p),
                    Edge::Cubic(a, d, p) => {
                        add(a);
                        add(d);
                        add(p);
                    }
                }
            }
        }
        b
    }

    /// The box around the ink: each curve's extent found by sampling it, not its control points.
    pub fn ink_bounds(&self) -> Option<Bounds> {
        let mut b: Option<Bounds> = None;
        let mut add = |p: Point| {
            let o = b.unwrap_or(Bounds {
                x0: p.x,
                y0: p.y,
                x1: p.x,
                y1: p.y,
            });
            b = Some(Bounds {
                x0: o.x0.min(p.x),
                y0: o.y0.min(p.y),
                x1: o.x1.max(p.x),
                y1: o.y1.max(p.y),
            });
        };
        for c in &self.contours {
            let mut at = c.start;
            add(at);
            for e in &c.edges {
                match *e {
                    Edge::Line(p) => add(p),
                    Edge::Cubic(a, d, p) => {
                        for k in 1..=32 {
                            let t = k as f32 / 32.0;
                            let u = 1.0 - t;
                            let w = [u * u * u, 3.0 * u * u * t, 3.0 * u * t * t, t * t * t];
                            add(pt(
                                w[0] * at.x + w[1] * a.x + w[2] * d.x + w[3] * p.x,
                                w[0] * at.y + w[1] * a.y + w[2] * d.y + w[3] * p.y,
                            ));
                        }
                    }
                }
                at = e.end();
            }
        }
        b
    }

    /// Whether (x, y) is filled under the nonzero rule (curves taken as their control polygons' chords, enough for
    /// tests on points away from curved edges).
    pub fn filled_at(&self, x: f32, y: f32) -> bool {
        let mut winding = 0i32;
        for c in &self.contours {
            let mut from = c.start;
            let mut ends: Vec<Point> = c.edges.iter().map(Edge::end).collect();
            ends.push(c.start);
            for to in ends {
                if (from.y <= y) != (to.y <= y) {
                    let t = (y - from.y) / (to.y - from.y);
                    if from.x + t * (to.x - from.x) > x {
                        winding += if to.y > from.y { 1 } else { -1 };
                    }
                }
                from = to;
            }
        }
        winding != 0
    }

    /// The outline with its holes filled: only the contours wound as its largest one.
    pub fn silhouette(&self) -> Outline {
        let outer = self
            .contours
            .iter()
            .map(Contour::signed_area)
            .max_by(|a, b| a.abs().total_cmp(&b.abs()))
            .unwrap_or(0.0);
        Outline {
            contours: self
                .contours
                .iter()
                .filter(|c| c.signed_area() * outer > 0.0)
                .cloned()
                .collect(),
        }
    }

    /// Every contour as a closed polyline, curves split into chords under a fortieth of a unit from the curve.
    pub fn polylines(&self) -> Vec<Vec<Point>> {
        self.contours
            .iter()
            .map(|c| {
                let mut at = c.start;
                let mut line = vec![at];
                for e in &c.edges {
                    match *e {
                        Edge::Line(p) => line.push(p),
                        Edge::Cubic(a, d, p) => {
                            let dd = (at.x - 2.0 * a.x + d.x)
                                .hypot(at.y - 2.0 * a.y + d.y)
                                .max((a.x - 2.0 * d.x + p.x).hypot(a.y - 2.0 * d.y + p.y));
                            let n = ((dd * 0.75 * 40.0).sqrt().ceil() as usize).clamp(1, 512);
                            for k in 1..=n {
                                let t = k as f32 / n as f32;
                                let u = 1.0 - t;
                                let w = [u * u * u, 3.0 * u * u * t, 3.0 * u * t * t, t * t * t];
                                line.push(pt(
                                    w[0] * at.x + w[1] * a.x + w[2] * d.x + w[3] * p.x,
                                    w[0] * at.y + w[1] * a.y + w[2] * d.y + w[3] * p.y,
                                ));
                            }
                        }
                    }
                    at = e.end();
                }
                line
            })
            .collect()
    }

    /// The stretches of the line at height `y` the outline fills (nonzero rule), left to right, as (from, to).
    pub fn runs_at(&self, y: f32) -> Vec<(f32, f32)> {
        let mut hits: Vec<(f32, i32)> = Vec::new();
        for l in self.polylines() {
            for i in 0..l.len() {
                let (a, b) = (l[i], l[(i + 1) % l.len()]);
                if (a.y <= y) != (b.y <= y) {
                    let t = (y - a.y) / (b.y - a.y);
                    hits.push((a.x + t * (b.x - a.x), if b.y > a.y { 1 } else { -1 }));
                }
            }
        }
        hits.sort_by(|p, q| p.0.total_cmp(&q.0));
        let mut runs = Vec::new();
        let (mut winding, mut from) = (0, 0.0);
        for (x, w) in hits {
            let was = winding;
            winding += w;
            if was == 0 && winding != 0 {
                from = x;
            } else if was != 0 && winding == 0 && x > from {
                runs.push((from, x));
            }
        }
        runs
    }

    /// The outline with every edge moved `d` away from what it fills (into it when `d` is negative), as a polygon:
    /// each contour's corners on the bisector of their edges' normals, so straight stems grow by `2 d` and curves stay
    /// round; a corner sharper than about 80 degrees between its normals is cut by a bevel, which the nonzero rule
    /// fills exactly where the edges cross. Which side is filled is the side of the largest contour's inside.
    pub fn emboldened(&self, d: f32) -> Outline {
        let outer = self
            .contours
            .iter()
            .map(Contour::signed_area)
            .max_by(|a, b| a.abs().total_cmp(&b.abs()))
            .unwrap_or(0.0);
        let side = if outer < 0.0 { -1.0 } else { 1.0 };
        let normal = |a: Point, b: Point| {
            let (dx, dy) = (b.x - a.x, b.y - a.y);
            let len = dx.hypot(dy);
            pt(side * dy / len, -side * dx / len)
        };
        let mut out = Outline::new();
        for mut line in self.polylines() {
            line.dedup_by(|a, b| (a.x - b.x).hypot(a.y - b.y) < 1e-6);
            while line.len() > 1 && {
                let (f, l) = (line[0], line[line.len() - 1]);
                (f.x - l.x).hypot(f.y - l.y) < 1e-6
            } {
                line.pop();
            }
            let n = line.len();
            if n < 3 {
                continue;
            }
            let mut moved = Vec::with_capacity(n + 4);
            for i in 0..n {
                let (p, v, q) = (line[(i + n - 1) % n], line[i], line[(i + 1) % n]);
                let (a, b) = (normal(p, v), normal(v, q));
                let c = 1.0 + a.x * b.x + a.y * b.y;
                if c < 0.25 {
                    moved.push(pt(v.x + a.x * d, v.y + a.y * d));
                    moved.push(pt(v.x + b.x * d, v.y + b.y * d));
                } else {
                    let k = d / c;
                    moved.push(pt(v.x + (a.x + b.x) * k, v.y + (a.y + b.y) * k));
                }
            }
            let sign = area_of(&line).signum();
            for piece in untangled(moved, sign) {
                out.add(Outline::polygon(&piece));
            }
        }
        out
    }

    /// The share of each pixel of a `w` x `h` image the outline fills (nonzero rule), 0 to 255, rows top first:
    /// a unit is a pixel, pixel (x, row) covers x..x+1 and h-1-row..h-row. Exact across each of 64 lines a pixel.
    pub fn coverage(&self, w: usize, h: usize) -> Vec<u8> {
        const SUB: usize = 64;
        let lines = self.polylines();
        let mut acc = vec![0f32; w * h];
        let mut hits: Vec<(f32, i32)> = Vec::new();
        for row in 0..h {
            let y0 = (h - 1 - row) as f32;
            for s in 0..SUB {
                let y = y0 + (s as f32 + 0.5) / SUB as f32;
                hits.clear();
                for l in &lines {
                    for i in 0..l.len() {
                        let (a, b) = (l[i], l[(i + 1) % l.len()]);
                        if (a.y <= y) != (b.y <= y) {
                            let t = (y - a.y) / (b.y - a.y);
                            hits.push((a.x + t * (b.x - a.x), if b.y > a.y { 1 } else { -1 }));
                        }
                    }
                }
                hits.sort_by(|p, q| p.0.total_cmp(&q.0));
                let mut winding = 0;
                for k in 0..hits.len() {
                    winding += hits[k].1;
                    if winding == 0 || k + 1 == hits.len() {
                        continue;
                    }
                    let (x0, x1) = (hits[k].0.max(0.0), hits[k + 1].0.min(w as f32));
                    if x1 <= x0 {
                        continue;
                    }
                    let cells = &mut acc[row * w..(row + 1) * w];
                    let (c0, c1) = (x0 as usize, (x1.ceil() as usize).min(w));
                    for (c, v) in cells.iter_mut().enumerate().take(c1).skip(c0) {
                        let (l, r) = (x0.max(c as f32), x1.min(c as f32 + 1.0));
                        if r > l {
                            *v += r - l;
                        }
                    }
                }
            }
        }
        acc.iter()
            .map(|v| (v / SUB as f32 * 255.0).round().clamp(0.0, 255.0) as u8)
            .collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn shapes_wind_counter_clockwise_and_reverse_cuts_a_hole() {
        let disc = Outline::circle(0.0, 0.0, 100.0);
        assert!(disc.contours[0].signed_area() > 0.0);
        let mut ring = disc.clone();
        ring.cut(&Outline::circle(0.0, 0.0, 50.0));
        assert!(ring.contours[1].signed_area() < 0.0);
        assert!(!ring.filled_at(0.0, 0.0));
        assert!(ring.filled_at(75.0, 0.0));
        assert!(!ring.filled_at(150.0, 0.0));
    }

    #[test]
    fn coverage_fills_whole_pixels_and_shares_cut_ones() {
        let c = Outline::polygon(&[pt(1.0, 1.0), pt(3.5, 1.0), pt(3.5, 3.0), pt(1.0, 3.0)])
            .coverage(4, 4);
        assert_eq!(
            c,
            vec![
                0, 0, 0, 0, //
                0, 255, 255, 128, //
                0, 255, 255, 128, //
                0, 0, 0, 0,
            ]
        );
    }

    #[test]
    fn coverage_of_a_circle_follows_its_curve() {
        let (cx, cy, r) = (12.0f32, 12.0f32, 10.0f32);
        let c = Outline::circle(cx, cy, r).coverage(24, 24);
        let n = 64;
        for row in 0..24 {
            for x in 0..24 {
                let y = 23 - row;
                let mut inside = 0;
                for sy in 0..n {
                    for sx in 0..n {
                        let px = x as f32 + (sx as f32 + 0.5) / n as f32;
                        let py = y as f32 + (sy as f32 + 0.5) / n as f32;
                        inside += usize::from((px - cx).hypot(py - cy) <= r);
                    }
                }
                let want = (inside * 255 + n * n / 2) / (n * n);
                let got = usize::from(c[row * 24 + x]);
                assert!(
                    got.abs_diff(want) <= 12,
                    "pixel ({x}, row {row}): {got}, the circle {want}"
                );
            }
        }
    }

    #[test]
    fn a_silhouette_fills_the_cut_holes() {
        let mut ring = Outline::circle(8.0, 8.0, 7.0);
        ring.cut(&Outline::circle(8.0, 8.0, 4.0));
        ring.add(Outline::circle(8.0, 8.0, 2.0));
        let s = ring.silhouette();
        assert_eq!(s.contours.len(), 2);
        assert!(s.filled_at(8.0, 8.0));
        assert!(s.filled_at(8.0, 11.0));
        assert!(!s.filled_at(8.0, 16.0));
        assert!(ring.reversed().silhouette().filled_at(8.0, 11.0));
    }

    #[test]
    fn coverage_leaves_a_cut_hole_empty() {
        let mut ring = Outline::circle(8.0, 8.0, 7.0);
        ring.cut(&Outline::circle(8.0, 8.0, 4.0));
        let c = ring.coverage(16, 16);
        assert_eq!(c[8 * 16 + 8], 0);
        assert_eq!(c[8 * 16 + 2], 255);
        assert_eq!(c[0], 0);
    }

    #[test]
    fn runs_are_the_filled_stretches_of_a_line() {
        let mut o = Outline::polygon(&[pt(0.0, 0.0), pt(10.0, 0.0), pt(10.0, 10.0), pt(0.0, 10.0)]);
        o.cut(&Outline::polygon(&[
            pt(3.0, 3.0),
            pt(7.0, 3.0),
            pt(7.0, 7.0),
            pt(3.0, 7.0),
        ]));
        o.add(Outline::polygon(&[
            pt(8.0, 4.0),
            pt(14.0, 4.0),
            pt(14.0, 6.0),
            pt(8.0, 6.0),
        ]));
        assert_eq!(o.runs_at(5.0), vec![(0.0, 3.0), (7.0, 14.0)]);
        assert_eq!(o.runs_at(1.0), vec![(0.0, 10.0)]);
        assert!(o.runs_at(12.0).is_empty());
    }

    #[test]
    fn emboldening_moves_every_edge_out_by_the_amount() {
        let square =
            Outline::polygon(&[pt(0.0, 0.0), pt(10.0, 0.0), pt(10.0, 10.0), pt(0.0, 10.0)]);
        for o in [square.clone(), square.reversed()] {
            let b = o.emboldened(1.5).ink_bounds().expect("bounds");
            assert_eq!((b.x0, b.y0, b.x1, b.y1), (-1.5, -1.5, 11.5, 11.5));
        }
        let mut ring = square.clone();
        ring.cut(&Outline::polygon(&[
            pt(3.0, 3.0),
            pt(7.0, 3.0),
            pt(7.0, 7.0),
            pt(3.0, 7.0),
        ]));
        let runs = ring.emboldened(1.0).runs_at(5.0);
        assert_eq!(runs.len(), 2);
        for ((a0, a1), (b0, b1)) in runs.iter().zip([(-1.0, 4.0), (6.0, 11.0)]) {
            assert!((a0 - b0).abs() < 1e-4 && (a1 - b1).abs() < 1e-4, "{runs:?}");
        }
        let thin = ring.emboldened(-0.5).runs_at(5.0);
        assert_eq!(thin.len(), 2);
        assert!((thin[0].1 - thin[0].0 - 2.0).abs() < 1e-4, "{thin:?}");
    }

    #[test]
    fn emboldening_closes_a_sharp_counter_from_its_apex() {
        let mut o = Outline::polygon(&[pt(0.0, 0.0), pt(40.0, 0.0), pt(40.0, 60.0), pt(0.0, 60.0)]);
        let half = 10f32.to_radians().tan() * 40.0;
        o.cut(&Outline::polygon(&[
            pt(20.0 - half, 10.0),
            pt(20.0 + half, 10.0),
            pt(20.0, 50.0),
        ]));
        let d = 1.0;
        let apex = 50.0 - d / 10f32.to_radians().sin();
        let bold = o.emboldened(d);
        assert_eq!(
            bold.runs_at(apex + 0.3).len(),
            1,
            "{:?}",
            bold.runs_at(apex + 0.3)
        );
        assert_eq!(bold.runs_at(apex - 2.0).len(), 2);
    }

    #[test]
    fn emboldening_closes_a_counter_whose_flat_top_is_narrower_than_the_move() {
        let mut o = Outline::polygon(&[pt(0.0, 0.0), pt(40.0, 0.0), pt(40.0, 60.0), pt(0.0, 60.0)]);
        o.cut(&Outline::polygon(&[
            pt(10.0, 10.0),
            pt(30.0, 10.0),
            pt(20.25, 50.0),
            pt(19.75, 50.0),
        ]));
        let bold = o.emboldened(1.0);
        let tip = 10.0 + 40.0 * 10.0 / 9.75;
        let apex = tip - 1.0 / (10.0f32 / (tip - 10.0)).atan().sin();
        for y in [apex + 0.3, apex + 1.5, 49.5] {
            assert_eq!(bold.runs_at(y).len(), 1, "y {y}: {:?}", bold.runs_at(y));
        }
        assert_eq!(bold.runs_at(apex - 2.0).len(), 2);
    }

    #[test]
    fn an_emboldened_counter_leaves_no_inverted_lobe_to_cut_back() {
        let mut letter = Outline::polygon(&[
            pt(100.0, 200.0),
            pt(620.0, 200.0),
            pt(620.0, 800.0),
            pt(100.0, 800.0),
        ]);
        letter.add(Outline {
            contours: vec![Contour {
                start: pt(262.0, 328.0),
                edges: vec![
                    Edge::Cubic(pt(262.0, 328.0), pt(347.0, 563.0), pt(357.0, 634.0)),
                    Edge::Line(pt(365.0, 634.0)),
                    Edge::Cubic(pt(376.0, 563.0), pt(463.0, 328.0), pt(463.0, 328.0)),
                ],
            }],
        });
        let s = 19.25 / 628.0;
        let mut board = Outline::rounded_rect(0.0, 0.0, 720.0, 1000.0, 0.0);
        board.cut(
            &letter
                .transformed(s, 0.0, 0.0)
                .emboldened((6.0 - 152.0 * s) / 2.0)
                .transformed(1.0 / s, 0.0, 0.0),
        );
        let open: Vec<bool> = (0..320)
            .map(|k| {
                let y = 330.5 + k as f32;
                board
                    .runs_at(y)
                    .iter()
                    .any(|&(a, b)| a > 100.0 && b < 620.0 && a <= 360.0 && b >= 360.0)
            })
            .collect();
        let top = open.iter().rposition(|&o| o).expect("a counter");
        let bottom = open.iter().position(|&o| o).expect("a counter");
        let gaps = open[bottom..=top].iter().filter(|&&o| !o).count();
        assert!(gaps <= 2, "the counter breaks into islands: {open:?}");
        assert!(top > 200, "the counter reaches near its apex: {top}");
    }

    #[test]
    fn emboldening_a_curve_keeps_it_round() {
        let disc = Outline::circle(0.0, 0.0, 10.0).emboldened(2.0);
        for line in disc.polylines() {
            for p in line {
                assert!((p.x.hypot(p.y) - 12.0).abs() < 0.05, "{p:?}");
            }
        }
    }

    #[test]
    fn reversing_twice_gives_the_contour_back() {
        let r = Outline::rounded_rect(0.0, 0.0, 300.0, 200.0, 40.0);
        assert_eq!(r.reversed().reversed(), r);
        assert!(r.contours[0].signed_area() > 0.0);
        let b = r.bounds().expect("bounds");
        assert_eq!((b.x0, b.y0, b.x1, b.y1), (0.0, 0.0, 300.0, 200.0));
    }
}
