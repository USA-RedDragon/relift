//! Sector order detection for 16-sector images: which of DOS order and
//! ProDOS order shows a valid DOS 3.3 VTOC and catalog or a ProDOS volume
//! directory header.

use crate::sector::{Order, SectorImage};
use crate::{dos33, prodos};

/// The result of probing an image in both orders.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Detection {
    /// The order chosen.
    pub order: Order,
    /// Whether the evidence does not decide between the orders.
    pub ambiguous: bool,
    /// Where the order came from: `probe`, `default`, `extension`,
    /// `header` or `override`.
    pub source: &'static str,
    /// The evidence for each order, lines of text.
    pub reasons: Vec<String>,
    /// Evidence score of DOS order.
    pub dos_score: u32,
    /// Evidence score of ProDOS order.
    pub prodos_score: u32,
}

fn score(data: &[u8], order: Order, reasons: &mut Vec<String>) -> u32 {
    let Ok(img) = SectorImage::new(data.to_vec(), order) else {
        return 0;
    };
    let d = dos33::probe(&img);
    let (p, pr) = prodos::probe(&img);
    let dos_ok = d.score >= 6;
    let pro_ok = p >= 5;
    let mut total = 0;
    if dos_ok {
        total += d.score;
        reasons.push(format!(
            "{} order: DOS 3.3 volume (score {})",
            order.name(),
            d.score
        ));
        reasons.extend(d.reasons.iter().map(|r| format!("  {r}")));
    }
    if pro_ok {
        total += p;
        reasons.push(format!(
            "{} order: ProDOS volume directory (score {p})",
            order.name()
        ));
        reasons.extend(pr.iter().map(|r| format!("  {r}")));
    }
    if !dos_ok && !pro_ok {
        reasons.push(format!(
            "{} order: no DOS 3.3 or ProDOS structure found",
            order.name()
        ));
    }
    total
}

/// Probe the 16-sector image `data` in both orders. `hint` is the order the
/// file name suggests; it wins a tie.
#[must_use]
pub fn detect(data: &[u8], hint: Order) -> Detection {
    let mut reasons = Vec::new();
    let dos_score = score(data, Order::Dos, &mut reasons);
    let prodos_score = score(data, Order::Prodos, &mut reasons);
    let (order, ambiguous) = match dos_score.cmp(&prodos_score) {
        std::cmp::Ordering::Greater => (Order::Dos, false),
        std::cmp::Ordering::Less => (Order::Prodos, false),
        std::cmp::Ordering::Equal => {
            reasons.push(format!(
                "the evidence does not decide; using {} order from the file name",
                hint.name()
            ));
            (hint, true)
        }
    };
    Detection {
        order,
        ambiguous,
        source: if ambiguous { "default" } else { "probe" },
        reasons,
        dos_score,
        prodos_score,
    }
}

/// A detection that is a caller's or a header's choice, kept with the
/// evidence found for both orders.
#[must_use]
pub fn chosen(data: &[u8], order: Order, source: &'static str) -> Detection {
    let mut d = detect(data, order);
    let probed = d.order;
    d.order = order;
    d.ambiguous = false;
    d.source = source;
    d.reasons
        .push(format!("{} order chosen by {source}", order.name()));
    if d.dos_score != d.prodos_score && probed != order {
        d.reasons.push(format!(
            "warning: the structures read better in {} order",
            probed.name()
        ));
    }
    d
}
