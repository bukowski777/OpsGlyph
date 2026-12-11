use axum::Router;
use axum::body::{Body, to_bytes};
use axum::extract::ConnectInfo;
use axum::http::{Method, Request, StatusCode, header};
use axum::response::Response;
use opsglyph_server::{DashboardAccess, demo_routers, paired_demo_routers};
use serde_json::{Value, json};
use std::net::SocketAddr;
use std::path::PathBuf;
use tower::ServiceExt;
use uuid::Uuid;

const LAYOUT: &str = "/api/v1/dashboard/layout";
const INTENT_HEADER: &str = "x-opsglyph-intent";

struct TestDatabase(PathBuf);

impl TestDatabase {
    fn new() -> Self {
        let directory = std::env::temp_dir().join(format!("opsglyph-test-{}", Uuid::new_v4()));
        std::fs::create_dir(&directory).unwrap();
        Self(directory)
    }

    fn routers(&self, access: DashboardAccess) -> (Router, Router) {
        demo_routers(&self.0.join("settings.sqlite3"), access).unwrap()
    }
}

impl Drop for TestDatabase {
    fn drop(&mut self) {
        std::fs::remove_dir_all(&self.0).unwrap();
    }
}

fn request(method: Method, path: &str, body: Body) -> Request<Body> {
    Request::builder()
        .method(method)
        .uri(path)
        .header(header::HOST, "localhost:8099")
        .extension(ConnectInfo(
            "127.0.0.1:43027".parse::<SocketAddr>().unwrap(),
        ))
        .body(body)
        .unwrap()
}

fn save(intent: &str, payload: Value) -> Request<Body> {
    let mut request = request(Method::PUT, LAYOUT, Body::from(payload.to_string()));
    request
        .headers_mut()
        .insert(header::CONTENT_TYPE, "application/json".parse().unwrap());
    request
        .headers_mut()
        .insert(INTENT_HEADER, intent.parse().unwrap());
    request
}

async fn send(app: &Router, request: Request<Body>) -> Response {
    app.clone().oneshot(request).await.unwrap()
}

async fn response_json(response: Response) -> Value {
    assert_eq!(response.status(), StatusCode::OK);
    serde_json::from_slice(&to_bytes(response.into_body(), 12 * 1024).await.unwrap()).unwrap()
}

async fn layout(app: &Router) -> Value {
    response_json(send(app, request(Method::GET, LAYOUT, Body::empty())).await).await
}

async fn intent(app: &Router) -> String {
    let response = send(app, request(Method::GET, "/", Body::empty())).await;
    assert_eq!(response.status(), StatusCode::OK);
    assert_eq!(response.headers()[header::CACHE_CONTROL], "no-store");
    let bytes = to_bytes(response.into_body(), 16 * 1024).await.unwrap();
    let html = std::str::from_utf8(&bytes).unwrap();
    let (_, after) = html
        .split_once("name=\"opsglyph-intent\" content=\"")
        .unwrap();
    after.split_once('"').unwrap().0.to_owned()
}

#[tokio::test]
async fn dashboard_serves_the_localized_brand_assets_under_the_existing_guard() {
    let database = TestDatabase::new();
    let (_, dashboard) = database.routers(DashboardAccess::Loopback);

    let index = send(&dashboard, request(Method::GET, "/", Body::empty())).await;
    assert_eq!(index.status(), StatusCode::OK);
    assert_eq!(
        index.headers()[header::CONTENT_SECURITY_POLICY],
        "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self'; connect-src 'self'; frame-ancestors 'self'; base-uri 'none'; form-action 'none'"
    );
    let html = String::from_utf8(
        to_bytes(index.into_body(), 32 * 1024)
            .await
            .unwrap()
            .to_vec(),
    )
    .unwrap();
    assert!(html.contains("Give your digital world a pulse."));
    assert!(html.contains("src=\"./logo.png\""));
    assert!(html.contains("data-locale=\"en\""));
    assert!(html.contains("data-locale=\"fr\""));

    let locale = send(
        &dashboard,
        request(Method::GET, "/locale.js", Body::empty()),
    )
    .await;
    assert_eq!(locale.status(), StatusCode::OK);
    assert_eq!(
        locale.headers()[header::CONTENT_TYPE],
        "text/javascript; charset=utf-8"
    );
    let locale = String::from_utf8(
        to_bytes(locale.into_body(), 64 * 1024)
            .await
            .unwrap()
            .to_vec(),
    )
    .unwrap();
    assert!(locale.contains("Donnez un pouls à votre univers numérique."));

    let logo = send(&dashboard, request(Method::GET, "/logo.png", Body::empty())).await;
    assert_eq!(logo.status(), StatusCode::OK);
    assert_eq!(logo.headers()[header::CONTENT_TYPE], "image/png");
    let bytes = to_bytes(logo.into_body(), 128 * 1024).await.unwrap();
    assert_eq!(&bytes[..8], b"\x89PNG\r\n\x1a\n");
}

#[tokio::test]
async fn layout_keeps_selected_blocks_and_order_after_restart() {
    let database = TestDatabase::new();
    let (device, dashboard) = database.routers(DashboardAccess::Loopback);
    assert_eq!(
        layout(&dashboard).await,
        json!({"revision": 0, "blocks": ["health", "sources", "latency", "incidents"]})
    );
    let chosen = json!({"revision": 0, "blocks": ["incidents", "health"]});
    let expected = json!({"revision": 1, "blocks": ["incidents", "health"]});
    let token = intent(&dashboard).await;
    assert_eq!(
        response_json(send(&dashboard, save(&token, chosen.clone())).await).await,
        expected
    );
    assert_eq!(
        response_json(send(&dashboard, save(&token, chosen)).await).await,
        expected
    );
    assert_eq!(
        send(&device, request(Method::GET, LAYOUT, Body::empty()))
            .await
            .status(),
        StatusCode::NOT_FOUND
    );
    drop((device, dashboard));

    let (_, restarted) = database.routers(DashboardAccess::Loopback);
    assert_eq!(layout(&restarted).await, expected);
}

#[tokio::test]
async fn invalid_layouts_leave_the_last_saved_selection_intact() {
    let database = TestDatabase::new();
    let (_, dashboard) = database.routers(DashboardAccess::Loopback);
    let token = intent(&dashboard).await;
    let current = response_json(
        send(
            &dashboard,
            save(&token, json!({"revision": 0, "blocks": ["health"]})),
        )
        .await,
    )
    .await;
    for blocks in [json!([]), json!(["sources", "sources"]), json!(["missing"])] {
        let rejected = send(
            &dashboard,
            save(&token, json!({"revision": 1, "blocks": blocks})),
        )
        .await;
        assert_eq!(rejected.status(), StatusCode::UNPROCESSABLE_ENTITY);
    }
    let oversized = send(
        &dashboard,
        save(&token, json!({"revision": 1, "blocks": ["x".repeat(1024)]})),
    )
    .await;
    assert_eq!(oversized.status(), StatusCode::PAYLOAD_TOO_LARGE);
    assert_eq!(layout(&dashboard).await, current);
}

#[tokio::test]
async fn competing_edits_cannot_overwrite_a_newer_layout() {
    let database = TestDatabase::new();
    let (_, dashboard) = database.routers(DashboardAccess::Loopback);
    let token = intent(&dashboard).await;
    let (first, second) = tokio::join!(
        send(
            &dashboard,
            save(&token, json!({"revision": 0, "blocks": ["latency"]}))
        ),
        send(
            &dashboard,
            save(&token, json!({"revision": 0, "blocks": ["incidents"]}))
        ),
    );
    let winner = if first.status() == StatusCode::OK {
        assert_eq!(second.status(), StatusCode::CONFLICT);
        first
    } else {
        assert_eq!(first.status(), StatusCode::CONFLICT);
        second
    };
    assert_eq!(layout(&dashboard).await, response_json(winner).await);
}

#[tokio::test]
async fn configuration_rejects_cross_site_writes_and_direct_dns_rebinding() {
    let database = TestDatabase::new();
    let (_, dashboard) = database.routers(DashboardAccess::Loopback);
    let token = intent(&dashboard).await;
    let payload = json!({"revision": 0, "blocks": ["health"]});
    let mut no_intent = save(&token, payload.clone());
    no_intent.headers_mut().remove(INTENT_HEADER);
    assert_eq!(
        send(&dashboard, no_intent).await.status(),
        StatusCode::FORBIDDEN
    );

    assert_eq!(
        send(&dashboard, save("invalid", payload.clone()))
            .await
            .status(),
        StatusCode::FORBIDDEN
    );
    let mut cross_site = save(&token, payload);
    cross_site
        .headers_mut()
        .insert("sec-fetch-site", "cross-site".parse().unwrap());
    assert_eq!(
        send(&dashboard, cross_site).await.status(),
        StatusCode::FORBIDDEN
    );

    let mut rebind = request(Method::GET, LAYOUT, Body::empty());
    rebind
        .headers_mut()
        .insert(header::HOST, "example.test:8099".parse().unwrap());
    assert_eq!(
        send(&dashboard, rebind).await.status(),
        StatusCode::FORBIDDEN
    );
    assert_eq!(layout(&dashboard).await["revision"], 0);
}

#[tokio::test]
async fn ingress_requires_both_the_supervisor_peer_and_an_admin_group() {
    let database = TestDatabase::new();
    let (_, dashboard) = database.routers(DashboardAccess::HomeAssistantIngress);
    for (peer, groups, expected) in [
        (
            "172.30.32.2:30000",
            Some("system-users"),
            StatusCode::FORBIDDEN,
        ),
        ("172.30.32.2:30000", None, StatusCode::FORBIDDEN),
        (
            "172.30.32.3:30000",
            Some("system-admin"),
            StatusCode::FORBIDDEN,
        ),
        (
            "172.30.32.2:30000",
            Some("system-users,system-admin"),
            StatusCode::OK,
        ),
    ] {
        let mut request = request(Method::GET, LAYOUT, Body::empty());
        request
            .extensions_mut()
            .insert(ConnectInfo(peer.parse::<SocketAddr>().unwrap()));
        request
            .headers_mut()
            .insert("x-remote-user-id", "demo-user".parse().unwrap());
        if let Some(groups) = groups {
            request
                .headers_mut()
                .insert("x-remote-user-groups", groups.parse().unwrap());
        }
        assert_eq!(send(&dashboard, request).await.status(), expected);
    }
}

#[tokio::test]
async fn pairing_returns_a_token_once_and_revocation_precedes_cache_revalidation() {
    let database = TestDatabase::new();
    let (device, dashboard) = paired_demo_routers(
        &database.0.join("settings.sqlite3"),
        DashboardAccess::Loopback,
    )
    .unwrap();
    let snapshot = "/api/v1/device/snapshot";
    let devices = "/api/v1/admin/devices";
    assert_eq!(
        send(&device, request(Method::GET, snapshot, Body::empty()))
            .await
            .status(),
        StatusCode::UNAUTHORIZED
    );

    let proof = intent(&dashboard).await;
    let mut enroll = request(
        Method::POST,
        devices,
        Body::from(r#"{"name":"Test terminal"}"#),
    );
    enroll
        .headers_mut()
        .insert(header::CONTENT_TYPE, "application/json".parse().unwrap());
    enroll
        .headers_mut()
        .insert(INTENT_HEADER, proof.parse().unwrap());
    let created = send(&dashboard, enroll).await;
    assert_eq!(created.status(), StatusCode::CREATED);
    let paired: Value =
        serde_json::from_slice(&to_bytes(created.into_body(), 1024).await.unwrap()).unwrap();
    let token = paired["token"].as_str().unwrap();
    let id = paired["id"].as_str().unwrap();
    assert_eq!(token.len(), 64);
    assert_eq!(
        response_json(send(&dashboard, request(Method::GET, devices, Body::empty())).await).await,
        json!([{"id": id,"name":"Test terminal"}])
    );

    let device_request = || {
        let mut request = request(Method::GET, snapshot, Body::empty());
        request.headers_mut().insert(
            header::AUTHORIZATION,
            format!("Bearer {token}").parse().unwrap(),
        );
        request
            .headers_mut()
            .insert("x-opsglyph-device", id.parse().unwrap());
        request
    };
    let response = send(&device, device_request()).await;
    assert_eq!(response.status(), StatusCode::OK);
    let etag = response.headers()[header::ETAG].clone();
    let before = response_json(response).await;
    assert_eq!(
        before["layout"],
        json!(["health", "sources", "latency", "incidents"])
    );

    let choice = json!({"revision": 0, "blocks": ["incidents", "delivery"]});
    assert_eq!(
        send(&dashboard, save(&proof, choice)).await.status(),
        StatusCode::OK
    );
    let mut old_layout = device_request();
    old_layout
        .headers_mut()
        .insert(header::IF_NONE_MATCH, etag.clone());
    let after = send(&device, old_layout).await;
    assert_eq!(after.status(), StatusCode::OK);
    let updated_etag = after.headers()[header::ETAG].clone();
    assert_ne!(etag, updated_etag);
    let after = response_json(after).await;
    assert_eq!(after["layout"], json!(["incidents", "delivery"]));
    assert_eq!(after["sequence"], before["sequence"]);
    let mut cached = device_request();
    cached
        .headers_mut()
        .insert(header::IF_NONE_MATCH, updated_etag.clone());
    assert_eq!(
        send(&device, cached).await.status(),
        StatusCode::NOT_MODIFIED
    );

    let mut revoke = request(Method::DELETE, &format!("{devices}/{id}"), Body::empty());
    revoke
        .headers_mut()
        .insert(INTENT_HEADER, proof.parse().unwrap());
    assert_eq!(
        send(&dashboard, revoke).await.status(),
        StatusCode::NO_CONTENT
    );
    let mut revalidate = device_request();
    revalidate
        .headers_mut()
        .insert(header::IF_NONE_MATCH, updated_etag);
    assert_eq!(
        send(&device, revalidate).await.status(),
        StatusCode::UNAUTHORIZED
    );
}
