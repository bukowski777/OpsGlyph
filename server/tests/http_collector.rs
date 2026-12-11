use axum::Router;
use axum::http::{StatusCode, header};
use axum::routing::get;
use opsglyph_server::collector::{HttpProbe, ProbeResult};
use std::net::SocketAddr;
use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};

#[test]
fn rejects_targets_outside_the_approved_socket() {
    let allowed: SocketAddr = "127.0.0.1:8080".parse().unwrap();
    for rejected in [
        "file:///etc/hosts",
        "http://127.0.0.2:8080/health",
        "http://127.0.0.1:8081/health",
        "http://user:password@127.0.0.1:8080/health",
    ] {
        assert!(HttpProbe::new(rejected, allowed, 200).is_err());
    }
    for blocked in [
        "169.254.169.254:8080",
        "[::ffff:169.254.169.254]:8080",
        "[fe80::1]:8080",
    ] {
        assert!(
            HttpProbe::new(
                "http://opsglyph-fixture.invalid:8080",
                blocked.parse().unwrap(),
                200
            )
            .is_err()
        );
    }
}

#[tokio::test]
async fn polls_the_pinned_endpoint_without_following_redirects() {
    let hits = Arc::new(AtomicUsize::new(0));
    let counted = hits.clone();
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let destination = listener.local_addr().unwrap();
    let router = Router::new()
        .route("/ok", get(|| async { StatusCode::OK }))
        .route(
            "/unavailable",
            get(|| async { StatusCode::SERVICE_UNAVAILABLE }),
        )
        .route("/auth", get(|| async { StatusCode::UNAUTHORIZED }))
        .route(
            "/redirect",
            get(|| async {
                (
                    StatusCode::TEMPORARY_REDIRECT,
                    [(header::LOCATION, "/forbidden")],
                )
            }),
        )
        .route(
            "/forbidden",
            get(move || async move {
                counted.fetch_add(1, Ordering::Relaxed);
                StatusCode::OK
            }),
        );
    let task = tokio::spawn(async move { axum::serve(listener, router).await.unwrap() });
    for (path, expected) in [
        ("/ok", "healthy"),
        ("/unavailable", "failed"),
        ("/auth", "unknown"),
        ("/redirect", "failed"),
    ] {
        let url = format!(
            "http://opsglyph-fixture.invalid:{}{path}",
            destination.port()
        );
        let result = HttpProbe::new(&url, destination, 200)
            .unwrap()
            .collect()
            .await;
        let actual = match result {
            ProbeResult::Healthy { .. } => "healthy",
            ProbeResult::Failed => "failed",
            ProbeResult::Unknown => "unknown",
        };
        assert_eq!(actual, expected);
    }
    assert_eq!(hits.load(Ordering::Relaxed), 0);
    task.abort();
}
