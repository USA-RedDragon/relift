#![cfg(not(target_arch = "wasm32"))]

use std::io::{self, Read};
use std::time::Duration;
use ureq::tls::{Certificate, RootCerts, TlsConfig};
use ureq::{Proxy, ProxyProtocol};

pub use ureq::http;
pub use ureq::{Agent, Body, Error};

#[derive(Clone, Copy)]
pub enum Route {
    Direct,
    Environment,
}

#[derive(Clone, Copy)]
pub struct Options {
    pub route: Route,
    pub redirects: u32,
    pub deadline: Option<Duration>,
}

fn proxy_from_environment(https: bool) -> io::Result<Option<Proxy>> {
    let vars = if https {
        ["https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY"]
    } else {
        ["http_proxy", "HTTP_PROXY", "all_proxy", "ALL_PROXY"]
    };
    let Some(url) = vars.into_iter().find_map(|name| {
        if name == "HTTP_PROXY" && std::env::var_os("REQUEST_METHOD").is_some() {
            return None;
        }
        std::env::var(name).ok().filter(|value| !value.is_empty())
    }) else {
        return Ok(None);
    };
    let error = || io::Error::other("Invalid or unsupported HTTP proxy address");
    let proxy = Proxy::new(&url).map_err(|_| error())?;
    if !matches!(proxy.protocol(), ProxyProtocol::Http | ProxyProtocol::Https) {
        return Err(error());
    }
    let mut builder = Proxy::builder(proxy.protocol())
        .host(proxy.host())
        .port(proxy.port());
    if let Some(user) = proxy.username() {
        builder = builder.username(user);
    }
    if let Some(password) = proxy.password() {
        builder = builder.password(password);
    }
    if let Ok(value) = std::env::var("no_proxy").or_else(|_| std::env::var("NO_PROXY")) {
        for entry in value.split(',').map(str::trim) {
            builder = builder.no_proxy(entry);
            if !entry.starts_with(['.', '*']) && entry.bytes().any(|c| c.is_ascii_alphabetic()) {
                builder = builder.no_proxy(&format!(".{entry}"));
            } else if let Some(exact) = entry.strip_prefix('.') {
                builder = builder.no_proxy(exact);
            }
        }
    }
    builder.build().map(Some).map_err(|_| error())
}

#[cfg(target_os = "android")]
fn native_certs() -> Vec<Certificate<'static>> {
    let entries = std::fs::read_dir("/apex/com.android.conscrypt/cacerts")
        .or_else(|_| std::fs::read_dir("/system/etc/security/cacerts"));
    entries
        .into_iter()
        .flatten()
        .filter_map(Result::ok)
        .filter_map(|entry| std::fs::read(entry.path()).ok())
        .filter_map(|pem| Certificate::from_pem(&pem).ok())
        .collect()
}

#[cfg(not(target_os = "android"))]
fn native_certs() -> Vec<Certificate<'static>> {
    rustls_native_certs::load_native_certs()
        .certs
        .iter()
        .map(|cert| Certificate::from_der(cert.as_ref()).to_owned())
        .collect()
}

fn tls_config() -> TlsConfig {
    use std::sync::{Arc, OnceLock};
    static TLS: OnceLock<TlsConfig> = OnceLock::new();
    TLS.get_or_init(|| {
        TlsConfig::builder()
            .root_certs(RootCerts::from(native_certs()))
            .unversioned_rustls_crypto_provider(Arc::new(
                rustls::crypto::aws_lc_rs::default_provider(),
            ))
            .build()
    })
    .clone()
}

/// Creates a streaming client with native certificate verification and bounded socket waits.
///
/// # Errors
/// The URL is not HTTP(S) or the configured proxy address is invalid.
pub fn agent(url: &str, user_agent: &str, options: Options) -> io::Result<Agent> {
    let https = url.starts_with("https://");
    if !https && !url.starts_with("http://") {
        return Err(io::Error::other("Expected an HTTP or HTTPS URL"));
    }
    let proxy = match options.route {
        Route::Direct => None,
        Route::Environment => proxy_from_environment(https)?,
    };
    let config = Agent::config_builder()
        .https_only(https)
        .http_status_as_error(false)
        .max_redirects(options.redirects)
        .proxy(proxy)
        .timeout_global(options.deadline)
        .timeout_resolve(Some(Duration::from_secs(20)))
        .timeout_connect(Some(Duration::from_secs(20)))
        .timeout_recv_response(Some(Duration::from_secs(30)))
        .timeout_per_read(Some(Duration::from_secs(30)))
        .timeout_per_write(Some(Duration::from_secs(30)))
        .tls_config(tls_config())
        .user_agent(user_agent.to_owned())
        .build();
    Ok(config.into())
}

/// Reads at most `limit` bytes, rejecting responses that exceed it.
///
/// # Errors
/// The connection fails or the response body exceeds `limit`.
pub fn limited(body: Body, limit: u64) -> io::Result<Vec<u8>> {
    let mut bytes = Vec::new();
    body.into_reader()
        .take(limit.saturating_add(1))
        .read_to_end(&mut bytes)?;
    if bytes.len() as u64 > limit {
        return Err(io::Error::other("HTTP response body is too large"));
    }
    Ok(bytes)
}

#[cfg(test)]
mod tests {
    #[test]
    fn tls_offers_hybrid_and_classical_key_exchange() {
        let config = super::tls_config();
        let provider = config
            .unversioned_rustls_crypto_provider()
            .as_ref()
            .unwrap();
        for group in [
            rustls::NamedGroup::X25519MLKEM768,
            rustls::NamedGroup::X25519,
        ] {
            assert!(
                provider
                    .kx_groups
                    .iter()
                    .any(|supported| supported.name() == group),
                "missing {group:?}"
            );
        }
    }
}
