//! Marketplace: download a mod bundle over HTTPS, verify its sha256, stage it
//! on disk. The tgd commit/finalize side of the install (sending the staged
//! bundle to the goggles over the ControlLink) is a separate concern that
//! belongs in `goggles.rs`.
//!
//! Security model for this module:
//! - https-only URLs; no http, file://, or anything else.
//! - sha256 digest is 64 hex characters (32 bytes).
//! - Running size cap: if the caller sent `expected_size`, the stream is
//!   aborted the moment the running total exceeds 2× that figure. This
//!   prevents a malicious server (or TLS proxy) from making us buffer
//!   unbounded data.
//! - Absolute cap: 50 MiB. Mod bundles are kilobytes to low-megabytes; a
//!   bundle bigger than this smells wrong and is refused outright.
//! - sha256 comparison is constant-time via `subtle::ConstantTimeEq`.
//!
//! TODO: ed25519 signature verification over the manifest is a follow-up;
//! it needs a baked-in public key and a signing pipeline for releases.

use std::path::{Path, PathBuf};
use std::time::Duration;

use serde::Deserialize;
use sha2::{Digest, Sha256};
use subtle::ConstantTimeEq;
use tokio::fs::{self, File};
use tokio::io::AsyncWriteExt;

/// Hard upper bound on bundle size — a mod bundle is KB-order; 50 MiB is a
/// wild overshoot that still bounds how much disk a bad request can use.
pub const MAX_BUNDLE_BYTES: u64 = 50 * 1024 * 1024;

#[derive(Debug, Deserialize)]
pub struct InstallRequest {
    pub url: String,
    pub sha256: String,
    #[serde(default)]
    pub expected_size: Option<u64>,
}

#[derive(Debug)]
pub struct InstallResult {
    pub path: PathBuf,
    pub bytes: u64,
}

/// Validate the request without touching the network. Returns the normalized
/// lowercase sha256 hex on success.
fn validate_request(req: &InstallRequest) -> Result<String, String> {
    // URL scheme: https only. We do a text-level check (startswith) because
    // reqwest will accept e.g. file:// paths and we never want that.
    let url = req.url.trim();
    if url.is_empty() {
        return Err("url is empty".into());
    }
    if !url.starts_with("https://") {
        return Err("url must be https://".into());
    }
    // Reject obvious embedded credentials; the manifest carries the sha256,
    // we never need HTTP auth.
    if url[8..].contains('@') {
        return Err("url must not carry embedded credentials".into());
    }

    // sha256: 64 lower- or upper-case hex chars.
    if req.sha256.len() != 64 {
        return Err("sha256 must be 64 hex characters".into());
    }
    if !req.sha256.chars().all(|c| c.is_ascii_hexdigit()) {
        return Err("sha256 must be hex".into());
    }

    // size cap (if caller declared one).
    if let Some(sz) = req.expected_size {
        if sz == 0 {
            return Err("expected_size must be > 0 when set".into());
        }
        if sz > MAX_BUNDLE_BYTES {
            return Err(format!(
                "expected_size exceeds the hard cap ({} > {} bytes)",
                sz, MAX_BUNDLE_BYTES
            ));
        }
    }

    Ok(req.sha256.to_ascii_lowercase())
}

/// Running limit: the stream is cut off when the partial download exceeds
/// this. If an expected_size was declared we use 2× that; otherwise the
/// global cap applies.
fn stream_cap(expected_size: Option<u64>) -> u64 {
    match expected_size {
        Some(sz) => sz.saturating_mul(2).min(MAX_BUNDLE_BYTES),
        None => MAX_BUNDLE_BYTES,
    }
}

pub async fn download_and_verify(
    req: &InstallRequest,
    staging_dir: &Path,
) -> Result<InstallResult, String> {
    let expected_hex = validate_request(req)?;
    let cap = stream_cap(req.expected_size);

    fs::create_dir_all(staging_dir)
        .await
        .map_err(|e| format!("mkdir {staging_dir:?}: {e}"))?;

    let user_agent = concat!("eyepiece-pc/", env!("CARGO_PKG_VERSION"));
    let client = reqwest::Client::builder()
        .timeout(Duration::from_secs(60))
        .user_agent(user_agent)
        .https_only(true)
        .build()
        .map_err(|e| format!("http client build: {e}"))?;

    let resp = client
        .get(&req.url)
        .send()
        .await
        .map_err(|e| format!("request: {e}"))?;

    let status = resp.status();
    if !status.is_success() {
        return Err(format!("http {}", status.as_u16()));
    }

    // Optional Content-Length early-reject (saves a doomed streaming session).
    if let Some(cl) = resp.content_length() {
        if cl > cap {
            return Err(format!(
                "server reported content-length {cl} > cap {cap}"
            ));
        }
    }

    // Tempfile inside staging_dir so the atomic rename at the end stays on
    // the same filesystem.
    let tmp_path = staging_dir.join(format!(".download-{}.part", &expected_hex[..16]));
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
    // constant-time compare on the raw bytes (not the hex strings)
    let expected_bytes = hex::decode(&expected_hex)
        .map_err(|e| format!("expected sha256 decode: {e}"))?;
    if got.as_slice().ct_eq(&expected_bytes).unwrap_u8() != 1 {
        let _ = fs::remove_file(&tmp_path).await;
        return Err(format!(
            "sha256 mismatch: expected {expected_hex}, got {got_hex}"
        ));
    }

    let final_path = staging_dir.join(format!("{expected_hex}.zip"));
    fs::rename(&tmp_path, &final_path)
        .await
        .map_err(|e| format!("rename {tmp_path:?} -> {final_path:?}: {e}"))?;

    Ok(InstallResult { path: final_path, bytes: total })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn req(url: &str, sha: &str, size: Option<u64>) -> InstallRequest {
        InstallRequest {
            url: url.to_string(),
            sha256: sha.to_string(),
            expected_size: size,
        }
    }
    const H64: &str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    #[test]
    fn rejects_non_https_urls() {
        assert!(validate_request(&req("http://example.com/x", H64, None)).is_err());
        assert!(validate_request(&req("file:///etc/passwd", H64, None)).is_err());
        assert!(validate_request(&req("javascript:alert(1)", H64, None)).is_err());
        assert!(validate_request(&req("", H64, None)).is_err());
        assert!(validate_request(&req("   ", H64, None)).is_err());
        assert!(validate_request(&req("ftp://example.com/x", H64, None)).is_err());
    }

    #[test]
    fn rejects_embedded_credentials() {
        assert!(
            validate_request(&req("https://user:pass@example.com/x", H64, None)).is_err()
        );
    }

    #[test]
    fn accepts_a_well_formed_request() {
        assert!(validate_request(&req("https://example.com/x.zip", H64, None)).is_ok());
        // uppercase hex also fine
        let hup = H64.to_ascii_uppercase();
        assert!(validate_request(&req("https://example.com/x.zip", &hup, None)).is_ok());
    }

    #[test]
    fn rejects_bad_sha256() {
        // too short
        assert!(validate_request(&req("https://example.com/x", "abc", None)).is_err());
        // too long
        let long = format!("{H64}00");
        assert!(validate_request(&req("https://example.com/x", &long, None)).is_err());
        // non-hex char
        let bad = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeZ";
        assert!(validate_request(&req("https://example.com/x", bad, None)).is_err());
    }

    #[test]
    fn rejects_oversized_expected_size() {
        // 50 MiB + 1
        assert!(
            validate_request(&req("https://example.com/x", H64, Some(MAX_BUNDLE_BYTES + 1)))
                .is_err()
        );
        // zero
        assert!(validate_request(&req("https://example.com/x", H64, Some(0))).is_err());
    }

    #[test]
    fn stream_cap_is_bounded_by_the_global_cap() {
        // 2× 30 MiB = 60 MiB, clamped to 50 MiB.
        let thirty_mib: u64 = 30 * 1024 * 1024;
        assert_eq!(stream_cap(Some(thirty_mib)), MAX_BUNDLE_BYTES);
        // no expected_size → global cap.
        assert_eq!(stream_cap(None), MAX_BUNDLE_BYTES);
        // 2× 1 MiB fits.
        let one_mib: u64 = 1024 * 1024;
        assert_eq!(stream_cap(Some(one_mib)), 2 * one_mib);
    }
}
