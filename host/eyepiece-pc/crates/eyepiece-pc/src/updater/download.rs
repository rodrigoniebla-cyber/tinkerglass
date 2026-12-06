//! Updater download: fetch + sha256 verify of a host-app update bundle.
//!
//! Delegates the bytes-on-wire work to [`crate::download::fetch_and_verify`].
//! This module layers filename sanitization on top (tag names come from
//! GitHub Releases and must not escape the staging dir).
//!
//! The platform-specific installer handoff (opening a .dmg on macOS,
//! running an .msi on Windows, chmod+run of an .AppImage on Linux) is
//! deliberately NOT here — it's a separate pass. This module's scope stops
//! at a verified, staged file on disk.
//!
//! Ed25519 signature verification for host-app updates is also not here;
//! when that lands it will go next to this file, mirroring the
//! marketplace's pattern.

use std::path::Path;

use serde::Deserialize;

use crate::download::{self, StagedFile, VerifiedDownload};

#[derive(Debug, Deserialize, Clone)]
pub struct UpdateDownloadRequest {
    pub url: String,
    pub sha256: String,
    #[serde(default)]
    pub expected_size: Option<u64>,
    /// Release tag (e.g. "v1.2.3"). Used only to derive the staged
    /// filename; ignored for any verification purpose.
    #[serde(default)]
    pub tag: Option<String>,
}

/// Default staged filename when the caller didn't send a tag.
const DEFAULT_FILENAME: &str = "update.bin";

/// Build the staged filename from a tag. Allowed characters: ascii
/// alphanumerics plus `.`, `-`, `_`. Anything else is stripped. If the
/// tag is None, empty after sanitization, or so pathological it starts
/// with `.`, we fall back to `update.bin`.
pub fn staged_filename(tag: Option<&str>) -> String {
    let Some(raw) = tag else {
        return DEFAULT_FILENAME.into();
    };
    let sanitized: String = raw
        .chars()
        .filter(|c| c.is_ascii_alphanumeric() || matches!(c, '.' | '-' | '_'))
        .collect();
    // Reject empty, leading-dot (would hide the file / clash with the
    // ".download-*.part" tempfile pattern), and trailing-only-dots.
    if sanitized.is_empty() || sanitized.starts_with('.') || sanitized.chars().all(|c| c == '.') {
        return DEFAULT_FILENAME.into();
    }
    format!("update-{sanitized}.bin")
}

pub async fn download_update(
    req: &UpdateDownloadRequest,
    staging_dir: &Path,
) -> Result<StagedFile, String> {
    let final_name = staged_filename(req.tag.as_deref());
    let download_req = VerifiedDownload {
        url: req.url.clone(),
        sha256: req.sha256.clone(),
        expected_size: req.expected_size,
    };
    download::fetch_and_verify(&download_req, staging_dir, &final_name).await
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn plain_tag_is_prefixed_and_suffixed() {
        assert_eq!(staged_filename(Some("v1.2.3")), "update-v1.2.3.bin");
        assert_eq!(staged_filename(Some("1.0.0-rc.1")), "update-1.0.0-rc.1.bin");
        assert_eq!(staged_filename(Some("release_42")), "update-release_42.bin");
    }

    #[test]
    fn path_separators_and_traversal_are_stripped() {
        // Slash stripped → "ab"
        assert_eq!(staged_filename(Some("a/b")), "update-ab.bin");
        // Backslash stripped
        assert_eq!(staged_filename(Some("a\\b")), "update-ab.bin");
        // ".." sanitizes to ".." which triggers the leading-dot guard
        assert_eq!(staged_filename(Some("..")), DEFAULT_FILENAME);
        // "../etc/passwd" → "..etcpasswd" → leading-dot guard
        assert_eq!(staged_filename(Some("../etc/passwd")), DEFAULT_FILENAME);
    }

    #[test]
    fn empty_tag_falls_back() {
        assert_eq!(staged_filename(None), DEFAULT_FILENAME);
        assert_eq!(staged_filename(Some("")), DEFAULT_FILENAME);
        // Nothing but disallowed chars sanitizes to ""
        assert_eq!(staged_filename(Some("@#$%")), DEFAULT_FILENAME);
    }

    #[test]
    fn leading_dot_falls_back() {
        // Hidden-file names would make the staged artifact invisible.
        assert_eq!(staged_filename(Some(".hidden")), DEFAULT_FILENAME);
    }

    #[test]
    fn long_tag_is_preserved() {
        // No length cap on the tag itself (the shared download helper
        // caps bytes, not filename length).
        let long: String = "a".repeat(200);
        let got = staged_filename(Some(&long));
        assert!(got.starts_with("update-"));
        assert!(got.ends_with(".bin"));
    }
}
