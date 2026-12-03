//! Marketplace: download a mod bundle over HTTPS, verify its sha256,
//! verify an Ed25519 signature over the sha256, stage it on disk.
//!
//! The bytes-on-wire layer (fetch, cap, hash, stage) lives in
//! [`crate::download`] and is shared with the host-app updater. This
//! module layers the bundle-specific signature policy on top.
//!
//! Security model specific to this module:
//! - Ed25519 signature over the lowercased sha256 hex string: when the
//!   release public key is configured via the `EYEPIECE_RELEASE_PUBKEY`
//!   env var (hex-encoded 32-byte Ed25519 public key), every install must
//!   carry a signature. When the env var is unset, unsigned bundles are
//!   accepted with only sha256 verification (legacy behaviour; a warning
//!   is logged). **Release builds must set `EYEPIECE_RELEASE_PUBKEY`.**
//!
//! The tgd commit/finalize side of the install (sending the staged
//! bundle to the goggles over the ControlLink) is a separate concern
//! that belongs in `goggles.rs`.

use std::path::{Path, PathBuf};

use ed25519_dalek::{Signature, Verifier, VerifyingKey};
use serde::Deserialize;
use tokio::fs;

use crate::download::{self, VerifiedDownload};

/// Env var holding the hex-encoded Ed25519 public key that signs releases.
/// A production/release build must set this; an unset value falls back to
/// sha256-only verification (and logs a warning).
pub const PUBKEY_ENV: &str = "EYEPIECE_RELEASE_PUBKEY";

/// Re-exported for backward compatibility with code that still imports
/// `marketplace::MAX_BUNDLE_BYTES`.
pub use crate::download::MAX_BYTES as MAX_BUNDLE_BYTES;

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
        (Some(_), None) => Err(
            "release key configured but request carries no signature".to_string(),
        ),
        (Some(pk), Some(hex_sig)) => {
            let signature = parse_signature(hex_sig)?;
            pk.verify(sha256_hex_lower.as_bytes(), &signature)
                .map_err(|e| format!("signature verification failed: {e}"))
        }
    }
}

/// Download the bundle, verify sha256 (via the shared helper), verify
/// signature, and stage it at `<staging_dir>/<sha256>.zip`. A failed
/// signature check deletes the staged file before returning, so a tempered
/// bundle never survives on disk.
pub async fn download_and_verify(
    req: &InstallRequest,
    staging_dir: &Path,
) -> Result<InstallResult, String> {
    let expected_hex = req.sha256.to_ascii_lowercase();
    let final_name = format!("{expected_hex}.zip");
    let download_req = VerifiedDownload {
        url: req.url.clone(),
        sha256: req.sha256.clone(),
        expected_size: req.expected_size,
    };
    let staged = download::fetch_and_verify(&download_req, staging_dir, &final_name).await?;
    finalize_signature(expected_hex, req.signature.as_deref(), staged).await
}

/// Test seam: allows plain http:// so integration tests can hit an
/// in-process server bound to 127.0.0.1. Production callers must go through
/// `download_and_verify`.
#[cfg(test)]
pub(crate) async fn download_and_verify_allowing_http(
    req: &InstallRequest,
    staging_dir: &Path,
) -> Result<InstallResult, String> {
    let expected_hex = req.sha256.to_ascii_lowercase();
    let final_name = format!("{expected_hex}.zip");
    let download_req = VerifiedDownload {
        url: req.url.clone(),
        sha256: req.sha256.clone(),
        expected_size: req.expected_size,
    };
    let staged =
        download::fetch_and_verify_allowing_http(&download_req, staging_dir, &final_name).await?;
    finalize_signature(expected_hex, req.signature.as_deref(), staged).await
}

async fn finalize_signature(
    expected_hex: String,
    sig: Option<&str>,
    staged: crate::download::StagedFile,
) -> Result<InstallResult, String> {
    // Signature check runs after the shared helper has already verified
    // sha256 and placed the final file. A failing sig deletes the staged
    // file before returning.
    if let Err(e) = check_signature(&expected_hex, sig) {
        let _ = fs::remove_file(&staged.path).await;
        return Err(e);
    }
    Ok(InstallResult { path: staged.path, bytes: staged.bytes })
}

#[cfg(test)]
mod tests {
    use super::*;
    use ed25519_dalek::{Signer, SigningKey};

    const H64: &str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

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
