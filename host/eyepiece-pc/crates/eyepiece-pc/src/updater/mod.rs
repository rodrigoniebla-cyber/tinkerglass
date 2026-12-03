//! Updater: polls a GitHub Releases manifest for the latest version.
//!
//! Signature verification is a separate concern (needs a baked-in public key),
//! not handled here. This module only fetches and parses the manifest.
//!
//! The URL is configurable via `EYEPIECE_UPDATER_URL`. An empty value disables
//! the check (returns `Ok(None)` without hitting the network).
//!
//! HTTP 404 is treated as `Ok(None)` because the real repository has no
//! releases yet; in that case the UI should show "no update", not an error.

pub mod download;

use serde::Deserialize;
use std::time::Duration;

#[derive(Debug, Deserialize, serde::Serialize, Clone)]
pub struct ReleaseManifest {
    pub tag_name: String,
    pub name: Option<String>,
    pub body: Option<String>,
    pub published_at: Option<String>,
}

pub const DEFAULT_URL: &str =
    "https://api.github.com/repos/rodrigoniebla-cyber/eyepiece-pc/releases/latest";

/// Resolve the manifest URL from the environment. Empty string disables the check.
pub fn configured_url() -> Option<String> {
    match std::env::var("EYEPIECE_UPDATER_URL") {
        Ok(v) if v.is_empty() => None,
        Ok(v) => Some(v),
        Err(_) => Some(DEFAULT_URL.to_string()),
    }
}

/// Fetch the latest release manifest. See the module-level docs for the error model.
pub async fn check_latest(url: &str) -> Result<Option<ReleaseManifest>, String> {
    if url.is_empty() {
        return Ok(None);
    }
    let user_agent = concat!("eyepiece-pc/", env!("CARGO_PKG_VERSION"));
    let client = reqwest::Client::builder()
        .timeout(Duration::from_secs(10))
        .user_agent(user_agent)
        .build()
        .map_err(|e| format!("http client build: {e}"))?;

    let resp = client
        .get(url)
        .header("Accept", "application/vnd.github+json")
        .send()
        .await
        .map_err(|e| format!("request: {e}"))?;

    let status = resp.status();
    if status.as_u16() == 404 {
        return Ok(None);
    }
    if !status.is_success() {
        return Err(format!("http {}", status.as_u16()));
    }
    let manifest: ReleaseManifest = resp
        .json()
        .await
        .map_err(|e| format!("parse: {e}"))?;
    Ok(Some(manifest))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[tokio::test]
    async fn empty_url_is_disabled() {
        // No network call: empty URL short-circuits to Ok(None).
        let r = check_latest("").await;
        assert!(matches!(r, Ok(None)));
    }

    #[test]
    fn configured_url_env_empty_disables() {
        // Save and restore so we don't leak into other tests.
        let prev = std::env::var("EYEPIECE_UPDATER_URL").ok();
        // SAFETY: tests here are single-threaded per #[test]; this crate's tests
        // don't share env state with other threads.
        unsafe {
            std::env::set_var("EYEPIECE_UPDATER_URL", "");
        }
        assert!(configured_url().is_none());
        unsafe {
            match prev {
                Some(v) => std::env::set_var("EYEPIECE_UPDATER_URL", v),
                None => std::env::remove_var("EYEPIECE_UPDATER_URL"),
            }
        }
    }

    #[test]
    fn configured_url_default_when_unset() {
        let prev = std::env::var("EYEPIECE_UPDATER_URL").ok();
        unsafe {
            std::env::remove_var("EYEPIECE_UPDATER_URL");
        }
        assert_eq!(configured_url().as_deref(), Some(DEFAULT_URL));
        unsafe {
            if let Some(v) = prev {
                std::env::set_var("EYEPIECE_UPDATER_URL", v);
            }
        }
    }
}
