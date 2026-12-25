//! Network access belongs only to explicit project tooling. A distribution
//! point is untrusted input even when it appears in a valid certificate.
use super::super::Project;
use super::{Certificate, Decode, Encode, KeyUsage, Result, roots, verify, verify_rsa};
use std::fmt::Write;
use std::fs;
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};
use x509_cert::crl::CertificateList;
use x509_cert::ext::pkix::crl::{CrlDistributionPoints, IssuingDistributionPoint};
use x509_cert::ext::pkix::name::{DistributionPointName, GeneralName};

const OFFLINE: u32 = 0x800b010e;
const REVOKED: u32 = 0x800b010c;
fn allowed(url: &str, hosts: &[String]) -> bool {
    let Some((host, path)) = url.strip_prefix("http://").and_then(|s| s.split_once('/')) else {
        return false;
    };
    !path.is_empty()
        && path.len() < 1024
        && path
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"-_.%()/".contains(&b))
        && host.contains('.')
        && host
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"-.".contains(&b))
        && hosts.iter().any(|h| h == host)
}
fn current(
    bytes: &[u8],
    url: &str,
    cert: &Certificate,
    issuer: &Certificate,
    now: u64,
) -> Result<(bool, u64)> {
    let list = CertificateList::from_der(bytes)?;
    let t = &list.tbs_cert_list;
    let end = t
        .next_update
        .ok_or("CRL has no nextUpdate")?
        .to_unix_duration()
        .as_secs();
    if t.issuer != issuer.tbs_certificate.subject
        || t.signature != list.signature_algorithm
        || t.this_update.to_unix_duration().as_secs() > now
        || now >= end
        || !issuer
            .tbs_certificate
            .get::<KeyUsage>()?
            .is_some_and(|(_, u)| u.crl_sign())
    {
        return Err("stale CRL or invalid issuer".into());
    }
    verify_rsa(
        issuer,
        t.signature.oid,
        &t.to_der()?,
        list.signature.as_bytes().ok_or("invalid CRL signature")?,
    )?;
    for e in t.crl_extensions.iter().flatten() {
        if e.extn_id.to_string() == "2.5.29.28" {
            let dp = IssuingDistributionPoint::from_der(e.extn_value.as_bytes())?;
            let Some(DistributionPointName::FullName(names)) = dp.distribution_point else {
                return Err("unsupported issuing point".into());
            };
            if dp.indirect_crl
                || dp.only_contains_ca_certs
                || dp.only_contains_user_certs
                || dp.only_contains_attribute_certs
                || dp.only_some_reasons.is_some()
                || !names.iter().any(
                    |n| matches!(n, GeneralName::UniformResourceIdentifier(u) if u.as_str()==url),
                )
            {
                return Err("restricted CRL scope".into());
            }
        } else if e.critical || e.extn_id.to_string() == "2.5.29.27" {
            return Err("unsupported CRL extension".into());
        }
    }
    let mut revoked = false;
    for item in t.revoked_certificates.iter().flatten() {
        if item
            .crl_entry_extensions
            .iter()
            .flatten()
            .any(|e| e.critical)
        {
            return Err("unsupported revoked entry".into());
        }
        revoked |= item.serial_number == cert.tbs_certificate.serial_number;
    }
    Ok((revoked, end))
}
fn check(
    cert: &Certificate,
    issuer: &Certificate,
    cache: &Path,
    hosts: &[String],
    now: u64,
    offline: bool,
) -> Result<(bool, u64)> {
    let (_, points) = cert
        .tbs_certificate
        .get::<CrlDistributionPoints>()?
        .ok_or("no CRL distribution points")?;
    for dp in points.0 {
        if dp.crl_issuer.is_some() || dp.reasons.is_some() {
            continue;
        }
        let Some(DistributionPointName::FullName(names)) = dp.distribution_point else {
            continue;
        };
        for name in names {
            let GeneralName::UniformResourceIdentifier(uri) = name else {
                continue;
            };
            let url = uri.as_str();
            if !allowed(url, hosts) {
                continue;
            }
            let path = cache.join(format!("{}.crl", relift_stage::sha256_hex(url.as_bytes())));
            if let Ok(bytes) = fs::read(&path)
                && let Ok(v) = current(&bytes, url, cert, issuer, now)
            {
                return Ok(v);
            }
            if offline {
                continue;
            }
            let Ok(bytes) = http_crl(url) else { continue };
            match current(&bytes, url, cert, issuer, now) {
                Ok(v) => {
                    relift_cache::write_if_changed(&path, &bytes)?;
                    return Ok(v);
                }
                Err(e) => eprintln!("rejected CRL {url}: {e}"),
            }
        }
    }
    Err("no current verified CRL".into())
}
#[cfg(not(target_arch = "wasm32"))]
fn http_crl(url: &str) -> Result<Vec<u8>> {
    let agent = relift_http::agent(
        url,
        "relift",
        relift_http::Options {
            route: relift_http::Route::Direct,
            redirects: 0,
            deadline: Some(std::time::Duration::from_secs(8)),
        },
    )?;
    let response = agent.get(url).call()?;
    if !response.status().is_success() {
        return Err(format!("Could not download CRL (HTTP {})", response.status()).into());
    }
    Ok(relift_http::limited(response.into_body(), 16_777_216)?)
}

#[cfg(target_arch = "wasm32")]
fn http_crl(_: &str) -> Result<Vec<u8>> {
    Err("Network CRL fetches are unavailable in the WASI CLI".into())
}

pub(in crate::library) fn refresh(project: &Project, dir: &Path, offline: bool) -> Result<()> {
    let path = project.trust_roots.as_ref().ok_or("trust-roots required")?;
    let roots = roots(&fs::read(path)?)?;
    let cache = dir.join("crls");
    fs::create_dir_all(&cache)?;
    let now = SystemTime::now().duration_since(UNIX_EPOCH)?.as_secs();
    let mut out = String::new();
    for file in std::iter::once(&project.root).chain(&project.peers) {
        let bytes = fs::read(file)?;
        let hash = relift_stage::sha256_hex(&bytes);
        let Ok((_, _, _, chain)) = verify(&bytes, &roots) else {
            writeln!(out, "{hash} 0 {OFFLINE:08x} {now} 0")?;
            continue;
        };
        let mut end = u64::MAX;
        let mut status = 0;
        for pair in chain.windows(2) {
            match check(&pair[0], &pair[1], &cache, &project.crl_hosts, now, offline) {
                Ok((revoked, until)) => {
                    end = end.min(until);
                    if revoked {
                        status = REVOKED;
                        break;
                    }
                }
                Err(e) => {
                    status = OFFLINE;
                    end = 0;
                    if !project.crl_hosts.is_empty() {
                        eprintln!("{}: {e}", file.display());
                    }
                }
            }
        }
        writeln!(out, "{hash} 1 {status:08x} {now} {end}")?;
    }
    let dest = dir.join("trust.verdict");
    let tmp = dir.join("trust.verdict.new");
    relift_cache::write_if_changed(&tmp, out.as_bytes())?;
    fs::rename(tmp, dest)?;
    Ok(())
}
