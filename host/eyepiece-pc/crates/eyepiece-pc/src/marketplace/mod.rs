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
//! - Ed25519 signature over the lowercased sha256 hex string: when the
//!   release public key is configured via the `EYEPIECE_RELEASE_PUBKEY`
//!   env var (hex-encoded 32-byte Ed25519 public key), every install must
//!   carry a signature. When the env var is unset, unsigned bundles are
//!   accepted with only sha256 verification (legacy behaviour; a warning
//!   is logged). **Release builds must set `EYEPIECE_RELEASE_PUBKEY`.**

use std::path::{Path, PathBuf};
use std::time::Duration;

use ed25519_dalek::{Signature, Verifier, VerifyingKey};
use serde::Deserialize;
use sha2::{Digest, Sha256};
use subtle::ConstantTimeEq;
use tokio::fs::{self, File};
use tokio::io::AsyncWriteExt;

/// Hard upper bound on bundle size — a mod bundle is KB-order; 50 MiB is a
/// wild overshoot that still bounds how much disk a bad request can use.
pub const MAX_BUNDLE_BYTES: u64 = 50 * 1024 * 1024;

/// Env var holding the hex-encoded Ed25519 public key that signs releases.
/// A production/release build must set this; an unset value falls back to
/// sha256-only verification (and logs a warning).
pub const PUBKEY_ENV: &str = "EYEPIECE_RELEASE_PUBKEY";

#[derive(Debug, Deserialize)]
pub struct InstallRequest {
    pub url: String,
    pub sha256: String,
    #[serde(default)]
    pub expected_size: Option<u64>,
    /// Hex-encoded 64-byte Ed25519 signature over the lowercased sha256 hex
    /// string (the 64 ASCII characters, not the 32 raw bytes). Optional only
    /// so unsigned requests work when no public key is configured; required
    /// as soon as `EYEPIECE_RELEASE_PUBKEY` is set.
    #[serde(default)]
    pub signature: Option<String>,
}

#[derive(Debug)]
pub struct InstallResult {
    pub path: PathBuf,
    pub bytes: u64,
}

/// Load the release public key from the environment. Returns None when the
/// env var is unset or empty; returns an error only when the value is set
/// but unparseable (never silently fall back if the operator tried to
/// configure a key).
pub fn verify_key() -> Result<Option<VerifyingKey>, String> {
    let raw = match std::env::var(PUBKEY_ENV) {
        Ok(s) if s.trim().is_empty() => return Ok(None),
        Ok(s) => s,
        Err(_) => return Ok(None),
    };
    let bytes =
        hex::decode(raw.trim()).map_err(|e| format!("{PUBKEY_ENV} is not hex: {e}"))?;
    let arr: [u8; 32] = bytes
        .as_slice()
        .try_into()
        .map_err(|_| format!("{PUBKEY_ENV} must decode to 32 bytes"))?;
    VerifyingKey::from_bytes(&arr).map(Some).map_err(|e| format!("{PUBKEY_ENV}: {e}"))
}

/// Parse a hex signature into the dalek type. Must be exactly 128 hex chars
/// (64 bytes).
fn parse_signature(hex_sig: &str) -> Result<Signature, String> {
    if hex_sig.len() != 128 {
        return Err(format!(
            "signature must be 128 hex characters (64 bytes), got {}",
            hex_sig.len()
        ));
    }
    let bytes = hex::decode(hex_sig).map_err(|e| format!("signature hex: {e}"))?;
    let arr: [u8; 64] = bytes
        .as_slice()
        .try_into()
        .map_err(|_| "signature must decode to 64 bytes".to_string())?;
    Ok(Signature::from_bytes(&arr))
}

/// Check the Ed25519 signature on the lowercased sha256 hex. Called after
/// the stream's sha256 has already matched the declared one.
///
/// - No configured key, no signature → warn and succeed (legacy).
/// - No configured key, signature present → warn and succeed; the caller
///   sent a sig we cannot verify. We don't fail here so a server rollout
///   of signatures doesn't break clients that have no key yet.
/// - Configured key, no signature → fail.
/// - Configured key, signature present → verify; fail closed on any error.
fn check_signature(sha256_hex_lower: &str, sig: Option<&str>) -> Result<(), String> {
    let key = verify_key()?;
    match (key, sig) {
        (None, None) => {
            eprintln!(
                "marketplace: {PUBKEY_ENV} unset; accepting unsigned bundle with sha256 only"
            );
            Ok(())
        }
        (None, Some(_)) => {
            eprintln!(
                "marketplace: {PUBKEY_ENV} unset; ignoring provided signature (sha256 only)"
            );
            Ok(())
        }
        (Some(_), None) => Err(format!(
            "release key configured but request carries no signature"
        )),
        (Some(pk), Some(hex_sig)) => {
            let signature = parse_signature(hex_sig)?;
            pk.verify(sha256_hex_lower.as_bytes(), &signature)
                .map_err(|e| format!("signature verification failed: {e}"))
        }
    }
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

    // Signature check runs after sha256 matches and before the atomic rename:
    // a failing sig deletes the tempfile just like a failing hash would.
    if let Err(e) = check_signature(&expected_hex, req.signature.as_deref()) {
        let _ = fs::remove_file(&tmp_path).await;
        return Err(e);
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
    use ed25519_dalek::{Signer, SigningKey};

    fn req(url: &str, sha: &str, size: Option<u64>) -> InstallRequest {
        InstallRequest {
            url: url.to_string(),
            sha256: sha.to_string(),
            expected_size: size,
            signature: None,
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

    // --- signature tests -----------------------------------------------------

    /// Deterministic test key — this is a TEST FIXTURE, not a release key.
    /// Never set EYEPIECE_RELEASE_PUBKEY to this value in production.
    fn test_keys() -> (SigningKey, VerifyingKey) {
        let seed: [u8; 32] = [7u8; 32];
        let sk = SigningKey::from_bytes(&seed);
        let vk = sk.verifying_key();
        (sk, vk)
    }

    /// Save-and-restore the env var so these tests don't leak across each
    /// other or into parallel tests. The pubkey env var is process-global
    /// so we serialize these tests with a mutex.
    use std::sync::Mutex;
    static ENV_LOCK: Mutex<()> = Mutex::new(());

    fn with_env<F: FnOnce()>(key: Option<&str>, f: F) {
        let _guard = ENV_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        let prev = std::env::var(PUBKEY_ENV).ok();
        // SAFETY: tests are serialized on ENV_LOCK; no other code in this
        // crate reads this env var concurrently.
        unsafe {
            match key {
                Some(v) => std::env::set_var(PUBKEY_ENV, v),
                None => std::env::remove_var(PUBKEY_ENV),
            }
        }
        f();
        unsafe {
            match prev {
                Some(v) => std::env::set_var(PUBKEY_ENV, v),
                None => std::env::remove_var(PUBKEY_ENV),
            }
        }
    }

    #[test]
    fn parse_signature_rejects_short_hex() {
        assert!(parse_signature("deadbeef").is_err());
    }

    #[test]
    fn parse_signature_rejects_non_hex() {
        // Right length, bad char
        let bad: String = "zz".repeat(64);
        assert!(parse_signature(&bad).is_err());
    }

    #[test]
    fn parse_signature_accepts_valid_hex() {
        let ok: String = "ab".repeat(64);
        assert!(parse_signature(&ok).is_ok());
    }

    #[test]
    fn verify_key_returns_none_when_unset() {
        with_env(None, || {
            assert!(verify_key().expect("unset is Ok(None)").is_none());
        });
    }

    #[test]
    fn verify_key_returns_none_when_empty() {
        with_env(Some(""), || {
            assert!(verify_key().expect("empty is Ok(None)").is_none());
        });
    }

    #[test]
    fn verify_key_errors_on_bad_hex() {
        with_env(Some("zz"), || {
            assert!(verify_key().is_err());
        });
    }

    #[test]
    fn verify_key_errors_on_wrong_length() {
        // 64 chars = 32 bytes = right length. 62 chars is wrong.
        with_env(Some(&"ab".repeat(31)), || {
            assert!(verify_key().is_err());
        });
    }

    #[test]
    fn check_signature_no_key_no_sig_passes() {
        with_env(None, || {
            assert!(check_signature(H64, None).is_ok());
        });
    }

    #[test]
    fn check_signature_no_key_with_sig_passes_warn_only() {
        with_env(None, || {
            let fake: String = "ab".repeat(64);
            assert!(check_signature(H64, Some(&fake)).is_ok());
        });
    }

    #[test]
    fn check_signature_key_without_sig_errors() {
        let (_sk, vk) = test_keys();
        let hex_pk = hex::encode(vk.to_bytes());
        with_env(Some(&hex_pk), || {
            let r = check_signature(H64, None);
            assert!(r.is_err(), "expected error, got {r:?}");
        });
    }

    #[test]
    fn check_signature_key_with_valid_sig_passes() {
        let (sk, vk) = test_keys();
        let hex_pk = hex::encode(vk.to_bytes());
        let sig = sk.sign(H64.as_bytes());
        let sig_hex = hex::encode(sig.to_bytes());
        with_env(Some(&hex_pk), || {
            let r = check_signature(H64, Some(&sig_hex));
            assert!(r.is_ok(), "expected ok, got {r:?}");
        });
    }

    #[test]
    fn check_signature_key_with_wrong_signer_errors() {
        let (_right_sk, vk) = test_keys();
        // A different signer whose key the server does NOT trust.
        let wrong_sk = SigningKey::from_bytes(&[9u8; 32]);
        let sig = wrong_sk.sign(H64.as_bytes());
        let sig_hex = hex::encode(sig.to_bytes());
        let hex_pk = hex::encode(vk.to_bytes());
        with_env(Some(&hex_pk), || {
            assert!(check_signature(H64, Some(&sig_hex)).is_err());
        });
    }

    #[test]
    fn check_signature_key_with_wrong_message_errors() {
        // A signature for one sha256 must not verify under another sha256.
        let (sk, vk) = test_keys();
        let hex_pk = hex::encode(vk.to_bytes());
        let other_sha = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
        let sig = sk.sign(other_sha.as_bytes());
        let sig_hex = hex::encode(sig.to_bytes());
        with_env(Some(&hex_pk), || {
            assert!(check_signature(H64, Some(&sig_hex)).is_err());
        });
    }

    #[test]
    fn check_signature_key_with_bad_hex_sig_errors() {
        let (_sk, vk) = test_keys();
        let hex_pk = hex::encode(vk.to_bytes());
        with_env(Some(&hex_pk), || {
            assert!(check_signature(H64, Some("deadbeef")).is_err());
        });
    }
}
