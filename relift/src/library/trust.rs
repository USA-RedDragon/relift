//! Offline Authenticode verification for a closed set of PE32+ images.
//! Accept only RSA PKCS#1 v1.5, SHA-2 and explicit trust anchors. Unsupported
//! algorithms, layouts and critical extensions fail closed.
use super::BoxError;
use cms::cert::CertificateChoices;
use cms::content_info::ContentInfo;
use cms::signed_data::{SignedData, SignerIdentifier, SignerInfo};
use der::asn1::{Any, GeneralizedTime, ObjectIdentifier as Oid, OctetString};
use der::{Decode, Encode, Reader, SliceReader, Tag, Tagged};
use rsa::{PublicKey, pkcs8::DecodePublicKey};
use sha2::{Digest, Sha256, Sha384, Sha512};
use std::time::{Duration, SystemTime, UNIX_EPOCH};
use x509_cert::Certificate;
use x509_cert::attr::Attributes;
use x509_cert::ext::pkix::{BasicConstraints, ExtendedKeyUsage, KeyUsage};

const INDIRECT: Oid = Oid::new_unwrap("1.3.6.1.4.1.311.2.1.4");
const STAMP: Oid = Oid::new_unwrap("1.2.840.113549.1.9.16.1.4");
const CODE: Oid = Oid::new_unwrap("1.3.6.1.5.5.7.3.3");
const TSA: Oid = Oid::new_unwrap("1.3.6.1.5.5.7.3.8");
const SHA256: Oid = Oid::new_unwrap("2.16.840.1.101.3.4.2.1");
const RSA: Oid = Oid::new_unwrap("1.2.840.113549.1.1.1");
const RSA256: Oid = Oid::new_unwrap("1.2.840.113549.1.1.11");
const RSA384: Oid = Oid::new_unwrap("1.2.840.113549.1.1.12");
const RSA512: Oid = Oid::new_unwrap("1.2.840.113549.1.1.13");

type Result<T> = std::result::Result<T, BoxError>;

pub(super) fn roots(data: &[u8]) -> Result<Vec<Certificate>> {
    let roots = Certificate::load_pem_chain(data)?;
    if roots.is_empty() {
        return Err("empty Authenticode trust store".into());
    }
    Ok(roots)
}

fn u32_at(b: &[u8], i: usize) -> Result<usize> {
    Ok(u32::from_le_bytes(b.get(i..i + 4).ok_or("short PE")?.try_into()?) as usize)
}

/// The supported linker layout has contiguous raw sections and a final
/// aligned certificate table. Hash the overlay as well as header and sections.
fn image(b: &[u8]) -> Result<(Vec<u8>, SignedData)> {
    let pe = u32_at(b, 60)?;
    let check = pe + 88;
    let directory = pe + 168;
    let start = u32_at(b, directory)?;
    let size = u32_at(b, directory + 4)?;
    let headers = u32_at(b, pe + 84)?;
    let optional = u32_at(b, pe + 20)? & 65535;
    let count = u32_at(b, pe + 6)? & 65535;
    if u32_at(b, pe)? != 0x4550
        || optional < 152
        || u32_at(b, pe + 24)? & 65535 != 0x20b
        || u32_at(b, pe + 132)? < 5
        || headers < pe + 24 + optional + 40 * count
        || headers > start
        || start + size != b.len()
        || size < 8
        || !start.is_multiple_of(8)
        || u32_at(b, start + 4)? != 0x20200
    {
        return Err("invalid or unsigned PE layout".into());
    }
    let mut sections = Vec::new();
    for i in 0..count {
        let s = pe + 24 + optional + i * 40;
        let len = u32_at(b, s + 16)?;
        if len != 0 {
            sections.push((u32_at(b, s + 20)?, len));
        }
    }
    sections.sort_unstable();
    let mut end = headers;
    for (pos, len) in sections {
        if pos != end || pos + len > start {
            return Err("noncontiguous PE sections".into());
        }
        end += len;
    }
    let digest = Sha256::new()
        .chain_update(&b[..check])
        .chain_update(&b[check + 4..directory])
        .chain_update(&b[directory + 8..start])
        .finalize()
        .to_vec();
    let len = u32_at(b, start)?;
    if len < 8 || len.next_multiple_of(8) != size {
        return Err("invalid WIN_CERTIFICATE size".into());
    }
    let mut reader = SliceReader::new(&b[start + 8..start + len])?;
    let ci = ContentInfo::decode(&mut reader)?;
    let pad = reader.remaining_len();
    if pad > der::Length::from(7u8)
        || reader.read_slice(pad)?.iter().any(|x| *x != 0)
        || b[start + len..].iter().any(|x| *x != 0)
    {
        return Err("invalid certificate padding".into());
    }
    Ok((digest, signed(ci)?))
}

fn signed(ci: ContentInfo) -> Result<SignedData> {
    if ci.content_type != Oid::new_unwrap("1.2.840.113549.1.7.2") {
        return Err("not SignedData".into());
    }
    // CMS permits a v1 attribute certificate in the optional certificate bag.
    // It is not a public-key certificate and cannot participate in a chain.
    let mut fields: Vec<Any> = ci.content.decode_as()?;
    if let Some(bag) = fields.get_mut(3)
        && bag.tag()
            == (Tag::ContextSpecific {
                constructed: true,
                number: der::TagNumber::N0,
            })
    {
        let mut reader = SliceReader::new(bag.value())?;
        let mut certificates = Vec::new();
        while !reader.is_finished() {
            let item = Any::decode(&mut reader)?;
            if !matches!(
                item.tag(),
                Tag::ContextSpecific {
                    constructed: true,
                    number: der::TagNumber::N1
                }
            ) {
                certificates.extend(item.to_der()?);
            }
        }
        *bag = Any::new(bag.tag(), certificates)?;
    }
    Ok(SignedData::from_der(&fields.to_der()?)?)
}

fn attribute(attrs: &Attributes, oid: Oid) -> Result<&Any> {
    let mut found = attrs.iter().filter(|a| a.oid == oid);
    let a = found.next().ok_or("missing signed attribute")?;
    if found.next().is_some() || a.values.len() != 1 {
        return Err("ambiguous signed attribute".into());
    }
    a.values.get(0).ok_or_else(|| "empty attribute".into())
}

fn verify_rsa(cert: &Certificate, alg: Oid, message: &[u8], signature: &[u8]) -> Result<()> {
    let key =
        PublicKey::from_public_key_der(&cert.tbs_certificate.subject_public_key_info.to_der()?)?;
    match alg {
        RSA256 => key.pkcs1v15_verify::<Sha256>(message, signature)?,
        RSA384 => key.pkcs1v15_verify::<Sha384>(message, signature)?,
        RSA512 => key.pkcs1v15_verify::<Sha512>(message, signature)?,
        _ => return Err("unsupported RSA algorithm".into()),
    }
    Ok(())
}

fn chain(
    leaf: &Certificate,
    pool: &[&Certificate],
    roots: &[Certificate],
    purpose: Oid,
    time: Duration,
) -> Result<u64> {
    let mut expires = u64::MAX;
    let mut cert = leaf;
    for depth in 0..=8 {
        let t = &cert.tbs_certificate;
        expires = expires.min(t.validity.not_after.to_unix_duration().as_secs());
        if time < t.validity.not_before.to_unix_duration()
            || time > t.validity.not_after.to_unix_duration()
        {
            return Err(format!("certificate outside validity: {}", t.subject).into());
        }
        if t.extensions.iter().flatten().any(|e| {
            e.critical
                && !matches!(
                    e.extn_id.to_string().as_str(),
                    "2.5.29.15" | "2.5.29.19" | "2.5.29.37"
                )
        }) {
            return Err("unsupported critical extension".into());
        }
        let usage = t.get::<KeyUsage>()?.map(|(_, u)| u);
        let constraints = t.get::<BasicConstraints>()?.map(|(_, c)| c);
        let eku = t.get::<ExtendedKeyUsage>()?;
        if let Some((critical, usages)) = &eku
            && (!usages.0.contains(&purpose)
                || (depth == 0 && purpose == TSA && (!critical || usages.0.len() != 1)))
        {
            return Err("wrong certificate purpose".into());
        }
        if depth == 0 {
            if usage.is_some_and(|u| !u.digital_signature())
                || eku.is_none()
                || constraints.is_some_and(|c| c.ca)
            {
                return Err("not a signing certificate".into());
            }
        } else {
            if !usage.is_some_and(|u| u.key_cert_sign())
                || !constraints
                    .is_some_and(|c| c.ca && c.path_len_constraint.is_none_or(|n| n >= depth - 1))
            {
                return Err("invalid CA constraints".into());
            }
            if roots.contains(cert) {
                return Ok(expires);
            }
        }
        let issuer = roots
            .iter()
            .chain(pool.iter().copied())
            .find(|i| i.tbs_certificate.subject == t.issuer)
            .ok_or_else(|| format!("untrusted issuer: {}", t.issuer))?;
        if cert.signature_algorithm != t.signature {
            return Err("certificate algorithm mismatch".into());
        }
        verify_rsa(
            issuer,
            t.signature.oid,
            &t.to_der()?,
            cert.signature.as_bytes().ok_or("malformed signature")?,
        )?;
        cert = issuer;
    }
    Err("chain depth exceeded".into())
}

fn signer(data: &SignedData) -> Result<&SignerInfo> {
    if data.signer_infos.0.len() != 1 {
        return Err("expected a single signer".into());
    }
    data.signer_infos
        .0
        .get(0)
        .ok_or_else(|| "missing signer".into())
}

fn authenticate(
    data: &SignedData,
    roots: &[Certificate],
    time: Duration,
    content: Oid,
) -> Result<u64> {
    let si = signer(data)?;
    let info = &data.encap_content_info;
    if info.econtent_type != content
        || si.digest_alg.oid != SHA256
        || !matches!(si.signature_algorithm.oid, RSA | RSA256)
    {
        return Err("unsupported SignedData algorithm or type".into());
    }
    let value = info.econtent.as_ref().ok_or("missing content")?;
    let attrs = si
        .signed_attrs
        .as_ref()
        .ok_or("missing signed attributes")?;
    let kind: Oid = attribute(attrs, Oid::new_unwrap("1.2.840.113549.1.9.3"))?.decode_as()?;
    let digest: OctetString =
        attribute(attrs, Oid::new_unwrap("1.2.840.113549.1.9.4"))?.decode_as()?;
    if kind != content || digest.as_bytes() != &Sha256::digest(value.value())[..] {
        return Err("content digest mismatch".into());
    }
    let SignerIdentifier::IssuerAndSerialNumber(id) = &si.sid else {
        return Err("unknown signer identifier".into());
    };
    let pool: Vec<_> = data
        .certificates
        .as_ref()
        .ok_or("missing certificates")?
        .0
        .iter()
        .filter_map(|v| match v {
            CertificateChoices::Certificate(c) => Some(c),
            _ => None,
        })
        .collect();
    let leaf = pool
        .iter()
        .copied()
        .find(|c| {
            c.tbs_certificate.issuer == id.issuer
                && c.tbs_certificate.serial_number == id.serial_number
        })
        .ok_or("no matching signer")?;
    verify_rsa(leaf, RSA256, &attrs.to_der()?, si.signature.as_bytes())?;
    chain(
        leaf,
        &pool,
        roots,
        if content == STAMP { TSA } else { CODE },
        time,
    )
}

fn check_digest(info: &Any, expected: &[u8]) -> Result<()> {
    let fields: Vec<Any> = info.decode_as()?;
    let [alg, hash] = fields.as_slice() else {
        return Err("invalid digest info".into());
    };
    let alg: x509_cert::spki::AlgorithmIdentifierOwned = alg.decode_as()?;
    if alg.oid != SHA256 || hash.tag() != Tag::OctetString || hash.value() != expected {
        return Err("digest mismatch".into());
    }
    Ok(())
}

/// RFC 3161 allows fractional seconds, which der::GeneralizedTime omits.
fn stamp_time(t: &Any) -> Result<Duration> {
    if t.tag() != Tag::GeneralizedTime {
        return Err("not GeneralizedTime".into());
    }
    let s = t.value();
    if s.len() == 15 {
        return Ok(t.decode_as::<GeneralizedTime>()?.to_unix_duration());
    }
    if !(17..=25).contains(&s.len())
        || s[14] != b'.'
        || s.last() != Some(&b'Z')
        || s[s.len() - 2] == b'0'
    {
        return Err("invalid fractional timestamp".into());
    }
    let part = &s[15..s.len() - 1];
    if !part.iter().all(u8::is_ascii_digit) {
        return Err("invalid timestamp digits".into());
    }
    let mut whole = s[..14].to_vec();
    whole.push(b'Z');
    let seconds = Any::new(Tag::GeneralizedTime, whole)?
        .decode_as::<GeneralizedTime>()?
        .to_unix_duration();
    Ok(seconds
        + Duration::from_nanos(
            std::str::from_utf8(part)?.parse::<u64>()? * 10_u64.pow(9 - u32::try_from(part.len())?),
        ))
}

fn timestamp(si: &SignerInfo, roots: &[Certificate], now: Duration) -> Result<Option<Duration>> {
    let oid = Oid::new_unwrap("1.3.6.1.4.1.311.3.3.1");
    let Some(attrs) = si
        .unsigned_attrs
        .as_ref()
        .filter(|a| a.iter().any(|v| v.oid == oid))
    else {
        return Ok(None);
    };
    let token = signed(attribute(attrs, oid)?.decode_as()?)?;
    let bytes: OctetString = token
        .encap_content_info
        .econtent
        .as_ref()
        .ok_or("missing timestamp")?
        .decode_as()?;
    let fields = Vec::<Any>::from_der(bytes.as_bytes())?;
    let [version, _, imprint, _, time, ..] = fields.as_slice() else {
        return Err("invalid timestamp".into());
    };
    if version.decode_as::<u8>()? != 1 {
        return Err("invalid timestamp version".into());
    }
    check_digest(imprint, &Sha256::digest(si.signature.as_bytes()))?;
    let when = stamp_time(time)?;
    if when > now {
        return Err("future timestamp".into());
    }
    authenticate(&token, roots, when, STAMP)?;
    Ok(Some(when))
}

mod metadata;
mod revocation;
pub(super) use revocation::refresh;
pub(super) fn verify(
    bytes: &[u8],
    roots: &[Certificate],
) -> Result<(u64, u64, String, Vec<Certificate>)> {
    let (digest, data) = image(bytes)?;
    let primary = match check_signature(&digest, &data, roots) {
        Ok((start, end)) => {
            let (metadata, chain) = metadata::render(&data, roots)?;
            return Ok((start, end, metadata, chain));
        }
        Err(e) => e,
    };
    let nested = Oid::new_unwrap("1.3.6.1.4.1.311.2.4.1");
    let Some(attrs) = signer(&data)?
        .unsigned_attrs
        .as_ref()
        .filter(|a| a.iter().any(|v| v.oid == nested))
    else {
        return Err(primary);
    };
    let other = signed(attribute(attrs, nested)?.decode_as()?)?;
    let (start, end) = check_signature(&digest, &other, roots)?;
    let (metadata, chain) = metadata::render(&other, roots)?;
    Ok((start, end, metadata, chain))
}

fn check_signature(digest: &[u8], data: &SignedData, roots: &[Certificate]) -> Result<(u64, u64)> {
    let fields: Vec<Any> = data
        .encap_content_info
        .econtent
        .as_ref()
        .ok_or("missing indirect data")?
        .decode_as()?;
    let [obj, hash] = fields.as_slice() else {
        return Err("invalid indirect data".into());
    };
    let obj: Vec<Any> = obj.decode_as()?;
    if obj
        .first()
        .ok_or("missing object type")?
        .decode_as::<Oid>()?
        != Oid::new_unwrap("1.3.6.1.4.1.311.2.1.15")
    {
        return Err("not PE image data".into());
    }
    check_digest(hash, digest)?;
    let now = SystemTime::now().duration_since(UNIX_EPOCH)?;
    let stamp = timestamp(signer(data)?, roots, now)?;
    let at = stamp.unwrap_or(now);
    let expires = authenticate(data, roots, at, INDIRECT)?;
    Ok((
        at.as_secs(),
        if stamp.is_some() { u64::MAX } else { expires },
    ))
}
