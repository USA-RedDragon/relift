use super::{Inst, Proof};
use crate::lower::format::BufferElement;

#[derive(Clone, Copy)]
enum Kind {
    Dwords,
    Short,
    Format(Option<u32>),
}

pub(super) struct Access {
    pub width: usize,
    pub indexed: bool,
    pub offset: bool,
    kind: Kind,
}

impl Access {
    pub fn decode(i: &Inst, extended: bool) -> Proof<Self> {
        let x = i.raw[0];
        let indexed = x & 0x2000 != 0;
        let offset = x & 0x1000 != 0;
        let typed = i.encoding().name == "ENC_MTBUF";
        let (width, kind) = match i.name() {
            "BUFFER_LOAD_DWORD" => (1, Kind::Dwords),
            "BUFFER_LOAD_DWORDX2" => (2, Kind::Dwords),
            "BUFFER_LOAD_DWORDX3" => (3, Kind::Dwords),
            "BUFFER_LOAD_DWORDX4" => (4, Kind::Dwords),
            "BUFFER_LOAD_USHORT" if extended && indexed && !offset => (1, Kind::Short),
            name if extended => {
                let suffix = if typed {
                    name.strip_prefix("TBUFFER_LOAD_FORMAT_")
                } else {
                    name.strip_prefix("BUFFER_LOAD_FORMAT_")
                };
                let width = match suffix {
                    Some("X") => 1,
                    Some("XY") => 2,
                    Some("XYZ") => 3,
                    Some("XYZW") => 4,
                    _ => return Err("NGG OFFEN opcode"),
                };
                if (indexed, offset) != (!typed, typed) {
                    return Err("NGG buffer format addressing");
                }
                let number = if typed {
                    Some(i.field("FORMAT").ok_or("NGG buffer missing format")?)
                } else {
                    None
                };
                (width, Kind::Format(number))
            }
            _ => return Err("NGG OFFEN opcode"),
        };
        let controls = if typed {
            x & 0xc000 != 0
        } else {
            x & 0xfc03c000 != 0xe0000000
        };
        if controls || i.raw[1] >> 21 != 0x400 || (!indexed && !offset) || (indexed && !extended) {
            return Err("NGG OFFEN controls");
        }
        if indexed && offset && i.raw[1] & 255 == 255 {
            return Err("NGG buffer address registers");
        }
        Ok(Self {
            width,
            indexed,
            offset,
            kind,
        })
    }
}

pub(super) struct Window {
    start: u64,
    count: u64,
    stride: u64,
    bytes: u64,
    mode: u32,
    element: Option<BufferElement>,
    short: bool,
}

pub(super) struct Plan {
    pub addresses: [Option<u64>; 4],
    shift: u32,
}

impl Window {
    pub fn linear(
        [lo, hi, count, policy]: [u32; 4],
        access: &Access,
        extended: bool,
    ) -> Proof<Self> {
        let mode = policy >> 28 & 3;
        let stride = u64::from(hi >> 16);
        let allowed = if extended { 0x3107_ffff } else { 0x3007_ffff };
        if hi >> 30 != 0
            || policy & !allowed != 0
            || (!extended && mode != 3)
            || (mode == 3 && stride > 1)
            || (mode != 3 && stride == 0)
        {
            return Err("NGG OFFEN descriptor controls");
        }
        if lo & 3 != 0 {
            return Err("NGG OFFEN alignment");
        }
        let start = u64::from(lo) | (u64::from(hi & 0xffff) << 32);
        let count = u64::from(count);
        let bytes = count * stride.max(1);
        if start + bytes > 1 << 48 {
            return Err("NGG OFFEN address wrap");
        }
        let element = match access.kind {
            Kind::Format(number) => Some(BufferElement::new(
                number.unwrap_or(policy >> 12 & 127),
                policy,
            )?),
            _ => None,
        };
        Ok(Self {
            start,
            count,
            stride,
            bytes,
            mode,
            element,
            short: matches!(access.kind, Kind::Short),
        })
    }

    fn span(&self, index: u64, offset: u64, size: u64) -> Proof<Option<u64>> {
        let at = index * self.stride + offset;
        let valid = match self.mode {
            0 => index < self.count && offset < self.stride,
            1 => index < self.count,
            2 => self.count != 0,
            _ => at + size <= self.bytes,
        };
        if !valid {
            return Ok(None);
        }
        if (at + size).next_multiple_of(4) > self.bytes {
            return Err("NGG buffer unproved word span");
        }
        Ok(Some(self.start + at))
    }

    pub fn plan(&self, index: u32, offset: u32, immediate: u32, width: usize) -> Proof<Plan> {
        let size = self
            .element
            .map_or(if self.short { 2 } else { 4 }, BufferElement::bytes);
        let align = size.min(4);
        let index = u64::from(index);
        if (u64::from(offset | immediate) | (index * self.stride)) & (align - 1) != 0 {
            return Err("NGG OFFEN alignment");
        }
        let delta = u64::from(
            offset
                .checked_add(immediate)
                .ok_or("NGG OFFEN offset overflow")?,
        );
        let mut plan = Plan {
            addresses: [None; 4],
            shift: 0,
        };
        if self.element.is_some() || self.short {
            if let Some(address) = self.span(index, delta, size)? {
                plan.shift = (address as u32 & 3) * 8;
                for (k, slot) in plan
                    .addresses
                    .iter_mut()
                    .take(size.div_ceil(4) as usize)
                    .enumerate()
                {
                    *slot = Some((address & !3) + 4 * k as u64);
                }
            }
        } else {
            for (k, slot) in plan.addresses[..width].iter_mut().enumerate() {
                *slot = self.span(index, delta + 4 * k as u64, 4)?;
            }
        }
        Ok(plan)
    }

    pub fn values(&self, plan: &Plan, mut words: [u32; 4]) -> [u32; 4] {
        if let Some(element) = self.element {
            let data = plan.addresses[0].map(|_| {
                words
                    .into_iter()
                    .rev()
                    .fold(0u128, |acc, w| (acc << 32) | u128::from(w))
                    >> plan.shift
            });
            return element.unpack(data);
        }
        if self.short {
            words[0] = words[0] >> plan.shift & 0xffff;
        }
        words
    }
}
