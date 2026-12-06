//! End-to-end tests for the download pipeline: an in-process HTTP server
//! serves known payloads, and `fetch_and_verify` / `download_and_verify`
//! go through their real reqwest + sha256 + ed25519 paths.
//!
//! **http vs https.** The production download helper is gated on
//! `https_only(true)`; we take option (a) from the task brief — a cfg(test)
//! seam (`fetch_and_verify_allowing_http`) that disables the https gate and
//! loosens the URL validator. That's one extra bool threaded through two
//! functions, vs. shipping `rcgen` + `rustls` dev-deps and a self-signed
//! cert handler just so tests can hit `https://127.0.0.1:<port>/`. The
//! production path is unchanged.
//!
//! The test server is a minimal axum app bound to `127.0.0.1:0`. axum is
//! already a dep of the crate (the embedded web RPC server), so we need no
//! new dev-deps.

#![cfg(test)]

use std::convert::Infallible;
use std::net::SocketAddr;
use std::sync::Arc;

use axum::body::Body;
use axum::extract::State;
use axum::http::StatusCode;
use axum::response::IntoResponse;
use axum::routing::get;
use axum::Router;
use ed25519_dalek::{Signer, SigningKey};
use futures_util::{stream, StreamExt};
use sha2::{Digest, Sha256};
use tokio::net::TcpListener;
use tokio::sync::oneshot;
use tokio::task::JoinHandle;

use crate::download::{
    fetch_and_verify_allowing_http, VerifiedDownload, MAX_BYTES,
};
use crate::marketplace::{
    download_and_verify_allowing_http, InstallRequest, PUBKEY_ENV,
};

/// What the test server should do on GET /payload.
#[derive(Clone)]
enum ServerBehavior {
    /// Serve exactly these bytes with 200 OK.
    Ok(Vec<u8>),
    /// Serve 404.
    NotFound,
    /// Stream this many bytes of `0xAB`, then hang up mid-response.
    StreamBytesThenHangUp(usize),
    /// Stream this many 1-MiB chunks of `0xCD` (never returns). Used to
    /// trigger the stream cap. Bounded so the test can't run forever if
    /// the cap check regresses.
    StreamUpTo(usize),
}

#[derive(Clone)]
struct ServerState {
    behavior: Arc<ServerBehavior>,
}

async fn handle_payload(State(state): State<ServerState>) -> axum::response::Response {
    match &*state.behavior {
        ServerBehavior::Ok(bytes) => {
            (StatusCode::OK, bytes.clone()).into_response()
        }
        ServerBehavior::NotFound => (StatusCode::NOT_FOUND, "nope").into_response(),
        ServerBehavior::StreamBytesThenHangUp(n) => {
            // Emit n bytes then signal an error on the body stream. The
            // client should see a connection error / stream error.
            let n = *n;
            let good = stream::iter(std::iter::once(Ok::<_, std::io::Error>(vec![0xAB; n])));
            let boom = stream::iter(std::iter::once(Err::<Vec<u8>, _>(
                std::io::Error::new(std::io::ErrorKind::ConnectionReset, "test disconnect"),
            )));
            let s = good.chain(boom);
            (StatusCode::OK, Body::from_stream(s)).into_response()
        }
        ServerBehavior::StreamUpTo(chunks_max) => {
            // Emit up to chunks_max 1-MiB chunks of 0xCD. The client should
            // abort well before we hit chunks_max once the cap kicks in.
            let chunks_max = *chunks_max;
            let s = stream::iter(
                (0..chunks_max).map(|_| Ok::<_, Infallible>(vec![0xCD; 1024 * 1024])),
            );
            (StatusCode::OK, Body::from_stream(s)).into_response()
        }
    }
}

struct TestServer {
    addr: SocketAddr,
    shutdown: Option<oneshot::Sender<()>>,
    handle: JoinHandle<()>,
}

impl TestServer {
    fn url(&self, path: &str) -> String {
        format!("http://{}{}", self.addr, path)
    }
}

impl Drop for TestServer {
    fn drop(&mut self) {
        if let Some(tx) = self.shutdown.take() {
            let _ = tx.send(());
        }
        self.handle.abort();
    }
}

async fn spawn_server(behavior: ServerBehavior) -> TestServer {
    let state = ServerState { behavior: Arc::new(behavior) };
    let app = Router::new()
        .route("/payload", get(handle_payload))
        .with_state(state);
    let listener = TcpListener::bind(SocketAddr::from(([127, 0, 0, 1], 0)))
        .await
        .expect("bind 127.0.0.1:0");
    let addr = listener.local_addr().expect("local_addr");
    let (tx, rx) = oneshot::channel::<()>();
    let handle = tokio::spawn(async move {
        let server = axum::serve(listener, app).with_graceful_shutdown(async move {
            let _ = rx.await;
        });
        let _ = server.await;
    });
    TestServer { addr, shutdown: Some(tx), handle }
}

fn sha256_hex(bytes: &[u8]) -> String {
    let mut h = Sha256::new();
    h.update(bytes);
    hex::encode(h.finalize())
}

fn tempdir(tag: &str) -> std::path::PathBuf {
    let base = std::env::temp_dir().join(format!(
        "eyepiece-pc-it-{}-{}",
        tag,
        std::process::id()
    ));
    let _ = std::fs::remove_dir_all(&base);
    std::fs::create_dir_all(&base).unwrap();
    base
}

// --- download::fetch_and_verify ----------------------------------------------

#[tokio::test]
async fn fetch_and_verify_happy_path() {
    let payload: Vec<u8> = (0u8..=200).cycle().take(4096).collect();
    let digest = sha256_hex(&payload);
    let server = spawn_server(ServerBehavior::Ok(payload.clone())).await;
    let dir = tempdir("happy");
    let req = VerifiedDownload {
        url: server.url("/payload"),
        sha256: digest.clone(),
        expected_size: Some(payload.len() as u64),
    };
    let staged = fetch_and_verify_allowing_http(&req, &dir, "artifact.bin")
        .await
        .expect("happy path should succeed");
    assert_eq!(staged.path, dir.join("artifact.bin"));
    assert_eq!(staged.bytes, payload.len() as u64);
    let on_disk = tokio::fs::read(&staged.path).await.unwrap();
    assert_eq!(on_disk, payload);
    assert_eq!(sha256_hex(&on_disk), digest);
}

#[tokio::test]
async fn fetch_and_verify_404_cleans_up() {
    let server = spawn_server(ServerBehavior::NotFound).await;
    let dir = tempdir("nf");
    let req = VerifiedDownload {
        url: server.url("/payload"),
        sha256: "0".repeat(64),
        expected_size: None,
    };
    let err = fetch_and_verify_allowing_http(&req, &dir, "artifact.bin")
        .await
        .expect_err("404 must error");
    assert!(err.contains("http 404"), "error should mention 404: {err}");
    // The tempfile pattern is .download-<prefix>.part; nothing should remain.
    let left = std::fs::read_dir(&dir)
        .unwrap()
        .flatten()
        .filter(|e| {
            e.file_name()
                .to_string_lossy()
                .starts_with(".download-")
        })
        .count();
    assert_eq!(left, 0, "tempfile must be cleaned up on 404");
    assert!(
        !dir.join("artifact.bin").exists(),
        "final file must not exist on 404"
    );
}

#[tokio::test]
async fn fetch_and_verify_cap_enforced_by_expected_size() {
    // expected_size=1 MiB → cap=2 MiB. Server offers 10 MiB; client must abort
    // within a chunk of 2 MiB.
    let server = spawn_server(ServerBehavior::StreamUpTo(10)).await;
    let dir = tempdir("cap");
    let req = VerifiedDownload {
        url: server.url("/payload"),
        sha256: "0".repeat(64),
        expected_size: Some(1024 * 1024),
    };
    let err = fetch_and_verify_allowing_http(&req, &dir, "artifact.bin")
        .await
        .expect_err("cap must trigger");
    assert!(
        err.contains("exceeded cap") || err.contains("content-length"),
        "error should name the cap: {err}"
    );
    let left = std::fs::read_dir(&dir)
        .unwrap()
        .flatten()
        .filter(|e| {
            e.file_name()
                .to_string_lossy()
                .starts_with(".download-")
        })
        .count();
    assert_eq!(left, 0, "tempfile must be cleaned up when cap trips");
    assert!(!dir.join("artifact.bin").exists());
}

#[tokio::test]
async fn fetch_and_verify_mid_stream_disconnect_cleans_up() {
    let server = spawn_server(ServerBehavior::StreamBytesThenHangUp(128)).await;
    let dir = tempdir("drop");
    let req = VerifiedDownload {
        url: server.url("/payload"),
        sha256: sha256_hex(&[0xAB; 128]),
        expected_size: None,
    };
    let err = fetch_and_verify_allowing_http(&req, &dir, "artifact.bin")
        .await
        .expect_err("mid-stream disconnect must error");
    // Error wording comes from reqwest; the download module tags it "read:".
    assert!(
        err.starts_with("read:") || err.contains("error"),
        "error should come from the read path: {err}"
    );
    let left = std::fs::read_dir(&dir)
        .unwrap()
        .flatten()
        .filter(|e| {
            e.file_name()
                .to_string_lossy()
                .starts_with(".download-")
        })
        .count();
    assert_eq!(left, 0, "tempfile must be cleaned up on disconnect");
    assert!(!dir.join("artifact.bin").exists());
}

#[tokio::test]
async fn fetch_and_verify_sha256_mismatch_deletes_before_rename() {
    let payload = b"hello world".to_vec();
    // Wrong expected hash — all zeros.
    let wrong = "0".repeat(64);
    let server = spawn_server(ServerBehavior::Ok(payload)).await;
    let dir = tempdir("mismatch");
    let req = VerifiedDownload {
        url: server.url("/payload"),
        sha256: wrong,
        expected_size: None,
    };
    let err = fetch_and_verify_allowing_http(&req, &dir, "artifact.bin")
        .await
        .expect_err("hash mismatch must error");
    assert!(
        err.contains("sha256 mismatch"),
        "error should name sha256 mismatch: {err}"
    );
    assert!(
        !dir.join("artifact.bin").exists(),
        "final file must be absent when the hash doesn't match"
    );
    let left = std::fs::read_dir(&dir)
        .unwrap()
        .flatten()
        .filter(|e| {
            e.file_name()
                .to_string_lossy()
                .starts_with(".download-")
        })
        .count();
    assert_eq!(left, 0, "tempfile must be deleted on hash mismatch");
}

// --- marketplace::download_and_verify ----------------------------------------

/// Serialize marketplace tests because they mutate the process-global
/// `EYEPIECE_RELEASE_PUBKEY` env var and the lock must be held across
/// `.await`, so we need an async-aware mutex.
static MARKET_ENV_LOCK: tokio::sync::Mutex<()> = tokio::sync::Mutex::const_new(());

struct EnvGuard<'a> {
    _permit: tokio::sync::MutexGuard<'a, ()>,
    prev: Option<String>,
}

impl Drop for EnvGuard<'_> {
    fn drop(&mut self) {
        // SAFETY: the mutex serializes every test that touches PUBKEY_ENV.
        unsafe {
            match self.prev.take() {
                Some(v) => std::env::set_var(PUBKEY_ENV, v),
                None => std::env::remove_var(PUBKEY_ENV),
            }
        }
    }
}

async fn acquire_env_guard<'a>(key: Option<&str>) -> EnvGuard<'a> {
    let permit = MARKET_ENV_LOCK.lock().await;
    let prev = std::env::var(PUBKEY_ENV).ok();
    // SAFETY: serialized by MARKET_ENV_LOCK.
    unsafe {
        match key {
            Some(v) => std::env::set_var(PUBKEY_ENV, v),
            None => std::env::remove_var(PUBKEY_ENV),
        }
    }
    EnvGuard { _permit: permit, prev }
}

#[tokio::test]
async fn marketplace_ed25519_happy_path_end_to_end() {
    let sk = SigningKey::from_bytes(&[7u8; 32]);
    let vk = sk.verifying_key();
    let hex_pk = hex::encode(vk.to_bytes());

    let payload: Vec<u8> = b"marketplace-bundle-bytes".to_vec();
    let digest = sha256_hex(&payload);
    let sig_hex = hex::encode(sk.sign(digest.as_bytes()).to_bytes());

    let server = spawn_server(ServerBehavior::Ok(payload.clone())).await;
    let dir = tempdir("mk-happy");
    let req = InstallRequest {
        url: server.url("/payload"),
        sha256: digest.clone(),
        expected_size: Some(payload.len() as u64),
        signature: Some(sig_hex),
    };

    let _env = acquire_env_guard(Some(&hex_pk)).await;
    let r = download_and_verify_allowing_http(&req, &dir)
        .await
        .expect("signed happy path should succeed");
    let staged_path = dir.join(format!("{digest}.zip"));
    assert_eq!(r.path, staged_path);
    assert!(staged_path.exists(), "signed bundle must be on disk");
    assert_eq!(tokio::fs::read(&staged_path).await.unwrap(), payload);
}

#[tokio::test]
async fn marketplace_ed25519_wrong_signer_rejected_file_gone() {
    let trusted_sk = SigningKey::from_bytes(&[7u8; 32]);
    let trusted_vk = trusted_sk.verifying_key();
    let hex_pk = hex::encode(trusted_vk.to_bytes());

    let payload: Vec<u8> = b"marketplace-bundle-bytes".to_vec();
    let digest = sha256_hex(&payload);
    let bad_sk = SigningKey::from_bytes(&[9u8; 32]);
    let wrong_sig_hex = hex::encode(bad_sk.sign(digest.as_bytes()).to_bytes());

    let server = spawn_server(ServerBehavior::Ok(payload.clone())).await;
    let dir = tempdir("mk-reject");
    let req = InstallRequest {
        url: server.url("/payload"),
        sha256: digest.clone(),
        expected_size: Some(payload.len() as u64),
        signature: Some(wrong_sig_hex),
    };

    let _env = acquire_env_guard(Some(&hex_pk)).await;
    let err = download_and_verify_allowing_http(&req, &dir)
        .await
        .expect_err("wrong signer must be rejected");
    assert!(
        err.contains("signature verification failed"),
        "error should name the signature check: {err}"
    );
    let staged_path = dir.join(format!("{digest}.zip"));
    assert!(
        !staged_path.exists(),
        "staged bundle must be deleted when the signature doesn't verify"
    );
}

// Tripwire: if MAX_BYTES ever drops below 2 MiB, the cap test above
// would stop exercising "expected_size trips first" and would need
// a rewrite. Compile-time assertion so a regression fails `cargo check`,
// not just `cargo test`.
const _: () = assert!(MAX_BYTES >= 2 * 1024 * 1024);
