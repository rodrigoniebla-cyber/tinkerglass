//! Shared HTTPS download + sha256 verify core.
//!
//! Used by both the marketplace (mod bundles) and the updater (host-app
//! updates). This module is the bytes-on-wire layer: fetch, cap, hash,
//! stage. Bundle-specific policy (Ed25519 signature verification for the
//! marketplace, filename shaping for the updater) lives in the caller.
//!
//! Security model, identical to the original marketplace implementation:
//! - https-only URLs; no http, file://, or anything else.
//! - sha256 digest is 64 hex characters (32 bytes).
//! - Running size cap: if the caller sent `expected_size`, the stream is
//!   aborted the moment the running total exceeds 2× that figure.
//! - Absolute cap: 50 MiB.
//! - sha256 comparison is constant-time via `subtle::ConstantTimeEq`.
//! - Tempfile inside `staging_dir` so the final `fs::rename` is a
//!   same-filesystem atomic move; the tempfile is deleted on every error
//!   path.
//!
//! The caller controls the final filename. The helper only validates that
//! `final_name` is not empty and contains no path separators — callers
//! are expected to have sanitized it themselves (marketplace uses the
//! sha256 hex, updater sanitizes a tag).

use std::path::{Path, PathBuf};
use std::time::Duration;

use serde::Deserialize;
use sha2::{Digest, Sha256};
use subtle::ConstantTimeEq;
use tokio::fs::{self, File};
use tokio::io::AsyncWriteExt;

/// Hard upper bound on any downloaded artifact. 50 MiB is a wild overshoot
/// that still bounds how much disk a bad request can use.
pub const MAX_BYTES: u64 = 50 * 1024 * 1024;

#[derive(Debug, Deserialize, Clone)]
pub struct VerifiedDownload {
    pub url: String,
    pub sha256: String,
    #[serde(default)]
    pub expected_size: Option<u64>,
}

#[derive(Debug)]
pub struct StagedFile {
    pub path: PathBuf,
    pub bytes: u64,
}

/// Validate URL, sha256 and size without touching the network. Returns the
/// normalized lowercase sha256 hex on success.
pub fn validate(d: &VerifiedDownload) -> Result<String, String> {
    validate_impl(d, false)
}

fn validate_impl(d: &VerifiedDownload, allow_http: bool) -> Result<String, String> {
    let url = d.url.trim();
    if url.is_empty() {
        return Err("url is empty".into());
    }
    let after_scheme = if let Some(rest) = url.strip_prefix("https://") {
        rest
    } else if allow_http {
        url.strip_prefix("http://")
            .ok_or_else(|| "url must be http(s)://".to_string())?
    } else {
        return Err("url must be https://".into());
    };
    if after_scheme.contains('@') {
        return Err("url must not carry embedded credentials".into());
    }
    if d.sha256.len() != 64 {
        return Err("sha256 must be 64 hex characters".into());
    }
    if !d.sha256.chars().all(|c| c.is_ascii_hexdigit()) {
        return Err("sha256 must be hex".into());
    }
    if let Some(sz) = d.expected_size {
        if sz == 0 {
            return Err("expected_size must be > 0 when set".into());
        }
        if sz > MAX_BYTES {
            return Err(format!(
                "expected_size exceeds the hard cap ({sz} > {MAX_BYTES} bytes)"
            ));
        }
    }
    Ok(d.sha256.to_ascii_lowercase())
}

/// Running stream cap: 2× expected_size if declared, clamped to MAX_BYTES;
/// otherwise MAX_BYTES.
pub fn stream_cap(expected_size: Option<u64>) -> u64 {
    match expected_size {
        Some(sz) => sz.saturating_mul(2).min(MAX_BYTES),
        None => MAX_BYTES,
    }
}

/// Reject obviously-bad final names. The caller should have validated these
/// already; this is a last-line guard.
fn check_final_name(name: &str) -> Result<(), String> {
    if name.is_empty() {
        return Err("final_name is empty".into());
    }
    if name.contains('/') || name.contains('\\') {
        return Err("final_name must not contain path separators".into());
    }
    if name == "." || name == ".." {
        return Err("final_name must not be . or ..".into());
    }
    Ok(())
}

/// Download `d.url` over HTTPS, stream it into a tempfile inside
/// `staging_dir`, verify its sha256, and atomically rename to
/// `staging_dir/final_name`. Returns the staged path and the total bytes
/// written.
pub async fn fetch_and_verify(
    d: &VerifiedDownload,
    staging_dir: &Path,
    final_name: &str,
) -> Result<StagedFile, String> {
    fetch_and_verify_impl(d, staging_dir, final_name, false).await
}

/// Test seam: allows plain http:// URLs so integration tests can hit an
/// in-process server bound to 127.0.0.1. Production callers must go through
/// `fetch_and_verify`, which gates the client on `https_only(true)`.
#[cfg(test)]
pub(crate) async fn fetch_and_verify_allowing_http(
    d: &VerifiedDownload,
    staging_dir: &Path,
    final_name: &str,
) -> Result<StagedFile, String> {
    fetch_and_verify_impl(d, staging_dir, final_name, true).await
}

async fn fetch_and_verify_impl(
    d: &VerifiedDownload,
    staging_dir: &Path,
    final_name: &str,
    allow_http: bool,
) -> Result<StagedFile, String> {
    let expected_hex = validate_impl(d, allow_http)?;
    check_final_name(final_name)?;
    let cap = stream_cap(d.expected_size);

    fs::create_dir_all(staging_dir)
        .await
        .map_err(|e| format!("mkdir {staging_dir:?}: {e}"))?;

    let user_agent = concat!("eyepiece-pc/", env!("CARGO_PKG_VERSION"));
    let client = reqwest::Client::builder()
        .timeout(Duration::from_secs(60))
        .user_agent(user_agent)
        .https_only(!allow_http)
        .build()
        .map_err(|e| format!("http client build: {e}"))?;

    let resp = client
        .get(&d.url)
        .send()
        .await
        .map_err(|e| format!("request: {e}"))?;

    let status = resp.status();
    if !status.is_success() {
        return Err(format!("http {}", status.as_u16()));
    }

    if let Some(cl) = resp.content_length() {
        if cl > cap {
            return Err(format!(
                "server reported content-length {cl} > cap {cap}"
            ));
        }
    }

    // Tempfile inside staging_dir so the atomic rename at the end stays on
    // the same filesystem. The name is derived from a prefix of the final
    // name to avoid collisions between concurrent downloads of different
    // artifacts.
    let tmp_name = {
        let prefix: String = final_name
            .chars()
            .filter(|c| c.is_ascii_alphanumeric() || matches!(c, '.' | '-' | '_'))
            .take(16)
            .collect();
        format!(".download-{prefix}.part")
    };
    let tmp_path = staging_dir.join(tmp_name);
    let mut tmp = File::create(&tmp_path)
        .await
        .map_err(|e| format!("create {tmp_path:?}: {e}"))?;

    let mut hasher = Sha256::new();
    let mut total: u64 = 0;
    use futures_util::StreamExt;
    let mut stream = resp.bytes_stream();

    while let Some(chunk) = stream.next().await {
        let chunk = match chunk {
            Ok(c) => c,
            Err(e) => {
                let _ = fs::remove_file(&tmp_path).await;
                return Err(format!("read: {e}"));
            }
        };
        total = total.saturating_add(chunk.len() as u64);
        if total > cap {
            let _ = fs::remove_file(&tmp_path).await;
            return Err(format!("body exceeded cap of {cap} bytes"));
        }
        hasher.update(&chunk);
        if let Err(e) = tmp.write_all(&chunk).await {
            let _ = fs::remove_file(&tmp_path).await;
            return Err(format!("write: {e}"));
        }
    }

    if let Err(e) = tmp.flush().await {
        let _ = fs::remove_file(&tmp_path).await;
        return Err(format!("flush: {e}"));
    }
    drop(tmp);

    let got = hasher.finalize();
    let got_hex = hex::encode(got);
    let expected_bytes = hex::decode(&expected_hex)
        .map_err(|e| format!("expected sha256 decode: {e}"))?;
    if got.as_slice().ct_eq(&expected_bytes).unwrap_u8() != 1 {
        let _ = fs::remove_file(&tmp_path).await;
        return Err(format!(
            "sha256 mismatch: expected {expected_hex}, got {got_hex}"
        ));
    }

    let final_path = staging_dir.join(final_name);
    fs::rename(&tmp_path, &final_path)
        .await
        .map_err(|e| format!("rename {tmp_path:?} -> {final_path:?}: {e}"))?;

    Ok(StagedFile { path: final_path, bytes: total })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn d(url: &str, sha: &str, size: Option<u64>) -> VerifiedDownload {
        VerifiedDownload {
            url: url.to_string(),
            sha256: sha.to_string(),
            expected_size: size,
        }
    }
    const H64: &str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    #[test]
    fn rejects_non_https_urls() {
        assert!(validate(&d("http://example.com/x", H64, None)).is_err());
        assert!(validate(&d("file:///etc/passwd", H64, None)).is_err());
        assert!(validate(&d("javascript:alert(1)", H64, None)).is_err());
        assert!(validate(&d("", H64, None)).is_err());
        assert!(validate(&d("   ", H64, None)).is_err());
        assert!(validate(&d("ftp://example.com/x", H64, None)).is_err());
    }

    #[test]
    fn rejects_embedded_credentials() {
        assert!(validate(&d("https://user:pass@example.com/x", H64, None)).is_err());
    }

    #[test]
    fn accepts_a_well_formed_request() {
        assert!(validate(&d("https://example.com/x.zip", H64, None)).is_ok());
        let hup = H64.to_ascii_uppercase();
        assert!(validate(&d("https://example.com/x.zip", &hup, None)).is_ok());
    }

    #[test]
    fn rejects_bad_sha256() {
        assert!(validate(&d("https://example.com/x", "abc", None)).is_err());
        let long = format!("{H64}00");
        assert!(validate(&d("https://example.com/x", &long, None)).is_err());
        let bad = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeZ";
        assert!(validate(&d("https://example.com/x", bad, None)).is_err());
    }

    #[test]
    fn rejects_oversized_expected_size() {
        assert!(validate(&d("https://example.com/x", H64, Some(MAX_BYTES + 1))).is_err());
        assert!(validate(&d("https://example.com/x", H64, Some(0))).is_err());
    }

    #[test]
    fn stream_cap_is_bounded_by_the_global_cap() {
        let thirty_mib: u64 = 30 * 1024 * 1024;
        assert_eq!(stream_cap(Some(thirty_mib)), MAX_BYTES);
        assert_eq!(stream_cap(None), MAX_BYTES);
        let one_mib: u64 = 1024 * 1024;
        assert_eq!(stream_cap(Some(one_mib)), 2 * one_mib);
    }

    #[test]
    fn check_final_name_accepts_simple_names() {
        assert!(check_final_name("x.zip").is_ok());
        assert!(check_final_name("update-v1.2.3.bin").is_ok());
        assert!(check_final_name("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef.zip").is_ok());
    }

    #[test]
    fn check_final_name_rejects_bad_names() {
        assert!(check_final_name("").is_err());
        assert!(check_final_name("a/b.zip").is_err());
        assert!(check_final_name("..\\b.zip").is_err());
        assert!(check_final_name(".").is_err());
        assert!(check_final_name("..").is_err());
    }
}
