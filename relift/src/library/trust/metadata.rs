//! Serialize Windows x64 signer structures with relocatable guest pointers.
use super::{
    Attributes, Certificate, CertificateChoices, Encode, Oid, Result, SignedData, SignerIdentifier,
    signer,
};
use std::fmt::Write;

struct Buffer {
    data: Vec<u8>,
    pointers: Vec<usize>,
}
impl Buffer {
    fn new(n: usize) -> Self {
        Self {
            data: vec![0; n],
            pointers: Vec::new(),
        }
    }
    fn number(&mut self, at: usize, x: usize) -> Result<()> {
        self.data[at..at + 4].copy_from_slice(&u32::try_from(x)?.to_le_bytes());
        Ok(())
    }
    fn add(&mut self, at: usize, bytes: &[u8]) -> Result<usize> {
        let pos = self.data.len().next_multiple_of(8);
        self.data.resize(pos, 0);
        self.data.extend_from_slice(bytes);
        self.number(at, pos)?;
        self.pointers.push(at);
        Ok(pos)
    }
    fn blob(&mut self, at: usize, bytes: &[u8]) -> Result<()> {
        self.number(at, bytes.len())?;
        if !bytes.is_empty() {
            self.add(at + 8, bytes)?;
        }
        Ok(())
    }
    fn oid(&mut self, at: usize, id: Oid) -> Result<()> {
        self.add(at, format!("{id}\0").as_bytes())?;
        Ok(())
    }
    fn attrs(&mut self, at: usize, attrs: Option<&Attributes>) -> Result<()> {
        let Some(attrs) = attrs else { return Ok(()) };
        self.number(at, attrs.len())?;
        let start = self.add(at + 8, &vec![0; 24 * attrs.len()])?;
        for (i, attr) in attrs.iter().enumerate() {
            let row = start + i * 24;
            self.oid(row, attr.oid)?;
            self.number(row + 8, attr.values.len())?;
            let values = self.add(row + 16, &vec![0; 16 * attr.values.len()])?;
            for (j, v) in attr.values.iter().enumerate() {
                self.blob(values + 16 * j, &v.to_der()?)?;
            }
        }
        Ok(())
    }
    fn render(&self) -> Result<String> {
        let mut s = format!("{{{},(const unsigned char[]){{", self.data.len());
        for b in &self.data {
            write!(s, "{b},")?;
        }
        s.push_str("},(const unsigned[]) {");
        for p in &self.pointers {
            write!(s, "{p},")?;
        }
        s.push_str("0xffffffffu}}");
        Ok(s)
    }
}
fn common_name(cert: &Certificate) -> Result<String> {
    for rdn in &cert.tbs_certificate.subject.0 {
        for attr in rdn.0.iter() {
            if attr.oid == Oid::new_unwrap("2.5.4.3") {
                let bytes = attr.value.value();
                if bytes.iter().all(|b| b.is_ascii_graphic() || *b == 32) {
                    let mut out = String::new();
                    for b in bytes {
                        write!(out, "\\{b:03o}")?;
                    }
                    return Ok(out);
                }
            }
        }
    }
    Ok(String::new())
}
pub(super) fn render(
    data: &SignedData,
    roots: &[Certificate],
) -> Result<(String, Vec<Certificate>)> {
    let mut chain = Vec::new();
    let si = signer(data)?;
    let SignerIdentifier::IssuerAndSerialNumber(id) = &si.sid else {
        return Err("missing issuer".into());
    };
    let mut s = Buffer::new(136);
    s.number(0, si.version as usize)?;
    s.blob(8, &id.issuer.to_der()?)?;
    let mut serial = id.serial_number.as_bytes().to_vec();
    serial.reverse();
    s.blob(24, &serial)?;
    s.oid(40, si.digest_alg.oid)?;
    s.oid(64, si.signature_algorithm.oid)?;
    s.blob(88, si.signature.as_bytes())?;
    s.attrs(104, si.signed_attrs.as_ref())?;
    s.attrs(120, si.unsigned_attrs.as_ref())?;
    let pool: Vec<_> = data
        .certificates
        .as_ref()
        .ok_or("no certificates")?
        .0
        .iter()
        .filter_map(|v| match v {
            CertificateChoices::Certificate(c) => Some(c),
            _ => None,
        })
        .collect();
    let mut cert = pool
        .iter()
        .copied()
        .find(|c| {
            c.tbs_certificate.serial_number == id.serial_number
                && c.tbs_certificate.issuer == id.issuer
        })
        .ok_or("missing signer")?;
    let mut out = format!("{},(const struct win_cert[]){{", s.render()?);
    for _ in 0..=8 {
        chain.push(cert.clone());
        let t = &cert.tbs_certificate;
        let mut ctx = Buffer::new(40 + 208);
        ctx.number(0, 0x10001)?;
        let encoded = cert.to_der()?;
        ctx.add(8, &encoded)?;
        ctx.number(16, encoded.len())?;
        ctx.number(24, 40)?;
        ctx.pointers.push(24);
        ctx.number(40, t.version as usize)?;
        let mut serial = t.serial_number.as_bytes().to_vec();
        serial.reverse();
        ctx.blob(48, &serial)?;
        ctx.oid(64, t.signature.oid)?;
        ctx.blob(88, &t.issuer.to_der()?)?;
        ctx.blob(120, &t.subject.to_der()?)?;
        for (off, when) in [(104, t.validity.not_before), (112, t.validity.not_after)] {
            let ticks = (when.to_unix_duration().as_secs() + 11644473600) * 10000000;
            ctx.data[off..off + 8].copy_from_slice(&ticks.to_le_bytes());
        }
        write!(out, "{{\"{}\",{}}},", common_name(cert)?, ctx.render()?)?;
        if roots.contains(cert) {
            break;
        }
        cert = roots
            .iter()
            .chain(pool.iter().copied())
            .find(|c| c.tbs_certificate.subject == t.issuer)
            .ok_or("issuer missing")?;
    }
    out.push_str("{0}}");
    Ok((out, chain))
}
