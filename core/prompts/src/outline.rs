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
    fn reversing_twice_gives_the_contour_back() {
        let r = Outline::rounded_rect(0.0, 0.0, 300.0, 200.0, 40.0);
        assert_eq!(r.reversed().reversed(), r);
        assert!(r.contours[0].signed_area() > 0.0);
        let b = r.bounds().expect("bounds");
        assert_eq!((b.x0, b.y0, b.x1, b.y1), (0.0, 0.0, 300.0, 200.0));
    }
}
