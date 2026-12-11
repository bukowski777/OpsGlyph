use axum::body::{Body, to_bytes};
use axum::extract::ConnectInfo;
use axum::http::{Method, Request, StatusCode, header};
use opsglyph_server::{DashboardAccess, demo_routers, live_routers};
use serde_json::{Value, json};
use std::fs;
use std::net::{Ipv4Addr, SocketAddr};
#[cfg(unix)]
use std::os::unix::fs::PermissionsExt;
use std::path::PathBuf;
use std::time::Instant;
use tower::ServiceExt;
use uuid::Uuid;

const PROJECTS: &str = "/api/v1/admin/projects";

struct TestDatabase(PathBuf);

impl TestDatabase {
    fn new() -> Self {
        let directory = std::env::temp_dir().join(format!(
            "opsglyph-projects-test-{}",
            Uuid::new_v4().simple()
        ));
        std::fs::create_dir(&directory).unwrap();
        Self(directory.join("settings.sqlite3"))
    }

    fn dashboard(&self) -> axum::Router {
        demo_routers(&self.0, DashboardAccess::Loopback).unwrap().1
    }
}

impl Drop for TestDatabase {
    fn drop(&mut self) {
        std::fs::remove_dir_all(self.0.parent().unwrap()).unwrap();
    }
}

fn request(method: Method, path: &str, body: Body) -> Request<Body> {
    Request::builder()
        .method(method)
        .uri(path)
        .header("host", "127.0.0.1:8099")
        .extension(ConnectInfo(SocketAddr::from((Ipv4Addr::LOCALHOST, 43027))))
        .body(body)
        .unwrap()
}

async fn get_projects(app: axum::Router) -> Value {
    let response = app
        .oneshot(request(Method::GET, PROJECTS, Body::empty()))
        .await
        .unwrap();
    assert_eq!(response.status(), StatusCode::OK);
    serde_json::from_slice(&to_bytes(response.into_body(), 16 * 1024).await.unwrap()).unwrap()
}

async fn intent(app: axum::Router) -> String {
    let response = app
        .oneshot(request(Method::GET, "/", Body::empty()))
        .await
        .unwrap();
    let html = String::from_utf8(
        to_bytes(response.into_body(), 64 * 1024)
            .await
            .unwrap()
            .to_vec(),
    )
    .unwrap();
    html.split("opsglyph-intent\" content=\"")
        .nth(1)
        .unwrap()
        .split('"')
        .next()
        .unwrap()
        .to_owned()
}

fn save_projects(proof: &str, payload: &Value) -> Request<Body> {
    let mut request = request(Method::PUT, PROJECTS, Body::from(payload.to_string()));
    request
        .headers_mut()
        .insert(header::CONTENT_TYPE, "application/json".parse().unwrap());
    request
        .headers_mut()
        .insert("x-opsglyph-intent", proof.parse().unwrap());
    request
}

async fn json_response(response: axum::response::Response) -> Value {
    assert_eq!(response.status(), StatusCode::OK);
    serde_json::from_slice(&to_bytes(response.into_body(), 16 * 1024).await.unwrap()).unwrap()
}

fn configured_projects(revision: u32) -> Value {
    json!({
        "revision": revision,
        "projects": [
            {
                "id": "api",
                "name": "Public API",
                "glyph": "pulse",
                "sources": []
            },
            {
                "id": "runtime",
                "name": "Runtime",
                "glyph": "grid",
                "sources": []
            },
            {
                "id": "delivery",
                "name": "Delivery",
                "glyph": "focus",
                "sources": []
            }
        ]
    })
}

#[tokio::test]
async fn legacy_database_gets_a_stable_default_project_without_configuration() {
    let database = TestDatabase::new();
    let initial = get_projects(database.dashboard()).await;
    assert_eq!(
        initial,
        json!({
            "revision": 0,
            "projects": [{
                "id": "default",
                "name": "Operations",
                "glyph": "pulse",
                "sources": []
            }],
            "sources": []
        })
    );

    drop(initial);
    assert_eq!(
        get_projects(database.dashboard()).await["projects"][0]["id"],
        "default"
    );
}

#[tokio::test]
async fn saved_projects_survive_restart_and_a_retried_write_is_idempotent() {
    let database = TestDatabase::new();
    let dashboard = database.dashboard();
    let proof = intent(dashboard.clone()).await;
    let desired = configured_projects(0);

    let saved = json_response(
        dashboard
            .clone()
            .oneshot(save_projects(&proof, &desired))
            .await
            .unwrap(),
    )
    .await;
    assert_eq!(saved["revision"], 1);
    assert_eq!(saved["projects"], desired["projects"]);

    let retry = json_response(
        dashboard
            .oneshot(save_projects(&proof, &desired))
            .await
            .unwrap(),
    )
    .await;
    assert_eq!(retry["revision"], 1);
    assert_eq!(retry["projects"], desired["projects"]);

    let restarted = get_projects(database.dashboard()).await;
    assert_eq!(restarted["revision"], 1);
    assert_eq!(restarted["projects"], desired["projects"]);
}

#[tokio::test]
async fn invalid_projects_are_rejected_without_changing_the_saved_configuration() {
    let database = TestDatabase::new();
    let dashboard = database.dashboard();
    let proof = intent(dashboard.clone()).await;
    let original = get_projects(dashboard.clone()).await;
    let default = original["projects"][0].clone();
    let invalid = [
        json!({"revision": 0, "projects": []}),
        json!({"revision": 0, "projects": [default.clone(), default.clone()]}),
        json!({"revision": 0, "projects": [
            default.clone(),
            {"id":"second","name":"Second","glyph":"pulse","sources":[]}
        ]}),
        json!({"revision": 0, "projects": [
            {"id":"bad id","name":"Invalid ID","glyph":"grid","sources":[]}
        ]}),
        json!({"revision": 0, "projects": [
            {"id":"empty-name","name":"","glyph":"grid","sources":[]}
        ]}),
        json!({"revision": 0, "projects": [
            {"id":"unknown-source","name":"Unknown source","glyph":"focus","sources":[
                {"id":"not-configured","required":true}
            ]}
        ]}),
        json!({"revision": 0, "projects": [
            {"id":"one","name":"One","glyph":"pulse","sources":[{"id":"web-1","required":true}]},
            {"id":"two","name":"Two","glyph":"grid","sources":[{"id":"web-1","required":false}]}
        ]}),
        json!({"revision": 0, "projects": [
            {"id":"one","name":"One","glyph":"pulse","sources":[]},
            {"id":"two","name":"Two","glyph":"grid","sources":[]},
            {"id":"three","name":"Three","glyph":"focus","sources":[]},
            {"id":"four","name":"Four","glyph":"grid","sources":[]}
        ]}),
    ];

    for payload in invalid {
        let response = dashboard
            .clone()
            .oneshot(save_projects(&proof, &payload))
            .await
            .unwrap();
        assert_eq!(
            response.status(),
            StatusCode::UNPROCESSABLE_ENTITY,
            "{payload}"
        );
    }
    assert_eq!(get_projects(dashboard).await, original);
}

#[tokio::test]
async fn unavailable_source_assignments_can_be_edited_or_removed_but_not_introduced() {
    let directory = std::env::temp_dir().join(format!(
        "opsglyph-projects-live-{}",
        Uuid::new_v4().simple()
    ));
    fs::create_dir(&directory).unwrap();
    let config = directory.join("sources.json");
    let database = directory.join("settings.sqlite3");
    fs::write(
        &config,
        json!({"host":{"id":"local","name":"Local runtime","mount":"/"}}).to_string(),
    )
    .unwrap();
    let (device, dashboard) =
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let dashboard = dashboard.unwrap();
    assert_eq!(
        get_projects(dashboard.clone()).await["projects"][0]["sources"],
        json!([
            {"id":"local","required":true}
        ])
    );
    drop((device, dashboard));

    fs::write(&config, "{}").unwrap();
    let (device, dashboard) =
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let dashboard = dashboard.unwrap();
    let listed = get_projects(dashboard.clone()).await;
    assert_eq!(listed["sources"], json!([]));
    assert_eq!(listed["projects"][0]["sources"][0]["id"], "local");
    let proof = intent(dashboard.clone()).await;

    let retained = json!({"revision":0,"projects":[{
        "id":"default","name":"Operations","glyph":"pulse",
        "sources":[{"id":"local","required":false}]
    }]});
    let saved = dashboard
        .clone()
        .oneshot(save_projects(&proof, &retained))
        .await
        .unwrap();
    assert_eq!(saved.status(), StatusCode::OK);

    let introduced = json!({"revision":1,"projects":[{
        "id":"default","name":"Operations","glyph":"pulse",
        "sources":[{"id":"never-configured","required":true}]
    }]});
    let rejected = dashboard
        .clone()
        .oneshot(save_projects(&proof, &introduced))
        .await
        .unwrap();
    assert_eq!(rejected.status(), StatusCode::UNPROCESSABLE_ENTITY);

    let removed = json!({"revision":1,"projects":[{
        "id":"default","name":"Operations","glyph":"pulse","sources":[]
    }]});
    assert_eq!(
        dashboard
            .oneshot(save_projects(&proof, &removed))
            .await
            .unwrap()
            .status(),
        StatusCode::OK
    );
    drop(device);
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn max_catalog_is_safe_with_a_dedicated_body_limit_and_fast_warm_reads() {
    let directory =
        std::env::temp_dir().join(format!("opsglyph-projects-max-{}", Uuid::new_v4().simple()));
    fs::create_dir(&directory).unwrap();
    let config = directory.join("sources.json");
    let database = directory.join("settings.sqlite3");
    let address = "127.0.0.1:9";
    let sources: Vec<_> = (0..32)
        .map(|index| {
            json!({
                "id": format!("source-{index:02}"),
                "name": format!("Source {index:02}"),
                "url": format!("http://localhost:9/health/{index}"),
                "approved_address": address,
                "expected_status": 204,
                "interval_s": 300
            })
        })
        .collect();
    fs::write(
        &config,
        json!({"approved_http_addresses":[address],"http":sources}).to_string(),
    )
    .unwrap();
    let (device, dashboard) =
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let dashboard = dashboard.unwrap();
    let listed = get_projects(dashboard.clone()).await;
    assert_eq!(listed["sources"].as_array().unwrap().len(), 32);
    let encoded = listed.to_string();
    assert!(!encoded.contains("url"));
    assert!(!encoded.contains("approved_address"));

    let assignments = |start: usize, end: usize| {
        (start..end)
            .map(|index| json!({"id":format!("source-{index:02}"),"required":index % 2 == 0}))
            .collect::<Vec<_>>()
    };
    let payload = json!({"revision":0,"projects":[
        {"id":"api","name":"Public API","glyph":"pulse","sources":assignments(0,11)},
        {"id":"runtime","name":"Runtime","glyph":"grid","sources":assignments(11,22)},
        {"id":"delivery","name":"Delivery","glyph":"focus","sources":assignments(22,32)}
    ]});
    assert!(payload.to_string().len() > 1024);
    let proof = intent(dashboard.clone()).await;
    let saved = dashboard
        .clone()
        .oneshot(save_projects(&proof, &payload))
        .await
        .unwrap();
    assert_eq!(saved.status(), StatusCode::OK);

    let mut samples = Vec::with_capacity(40);
    for _ in 0..40 {
        let started = Instant::now();
        let response = dashboard
            .clone()
            .oneshot(request(Method::GET, PROJECTS, Body::empty()))
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::OK);
        samples.push(started.elapsed().as_secs_f64() * 1000.0);
    }
    samples.sort_by(f64::total_cmp);
    let p95 = samples[37];
    println!("projects admin: 40 warm local samples, p95 {p95:.3} ms");
    assert!(
        p95 <= 100.0,
        "projects admin exceeded its 100 ms local p95 budget"
    );

    drop((device, dashboard));
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn live_catalog_exposes_all_source_kinds_without_connection_details() {
    let directory = std::env::temp_dir().join(format!(
        "opsglyph-projects-catalog-{}",
        Uuid::new_v4().simple()
    ));
    fs::create_dir(&directory).unwrap();
    let config = directory.join("sources.json");
    let token = directory.join("github.token");
    let database = directory.join("settings.sqlite3");
    fs::write(&token, "test-token").unwrap();
    #[cfg(unix)]
    fs::set_permissions(&token, fs::Permissions::from_mode(0o600)).unwrap();
    fs::write(
        &config,
        json!({
            "approved_http_addresses":["127.0.0.1:9"],
            "http":[{
                "id":"web","name":"Web API","url":"http://localhost:9/health",
                "approved_address":"127.0.0.1:9","expected_status":204,"interval_s":300
            }],
            "host":{"id":"host","name":"Local runtime","mount":"/"},
            "github":[{
                "id":"ci","name":"Release workflow","owner":"example",
                "repository":"private-repository","branch":"main","token_file":token
            }]
        })
        .to_string(),
    )
    .unwrap();
    let (device, dashboard) =
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let dashboard = dashboard.unwrap();
    let listed = get_projects(dashboard.clone()).await;
    assert_eq!(
        listed["sources"],
        json!([
            {"id":"ci","name":"Release workflow","kind":"github"},
            {"id":"host","name":"Local runtime","kind":"host"},
            {"id":"web","name":"Web API","kind":"http"}
        ])
    );
    let encoded = listed.to_string();
    for secret in [
        "url",
        "approved_address",
        "owner",
        "repository",
        "branch",
        "token_file",
        "private-repository",
        "test-token",
    ] {
        assert!(!encoded.contains(secret), "catalog leaked {secret}");
    }
    drop((device, dashboard));
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn competing_project_edits_do_not_overwrite_the_winner() {
    let database = TestDatabase::new();
    let dashboard = database.dashboard();
    let proof = intent(dashboard.clone()).await;
    let first = configured_projects(0);
    let second = json!({"revision":0,"projects":[{
        "id":"single","name":"Single project","glyph":"focus","sources":[]
    }]});
    let (left, right) = tokio::join!(
        dashboard.clone().oneshot(save_projects(&proof, &first)),
        dashboard.clone().oneshot(save_projects(&proof, &second)),
    );
    let left = left.unwrap();
    let right = right.unwrap();
    let winner = if left.status() == StatusCode::OK {
        assert_eq!(right.status(), StatusCode::CONFLICT);
        json_response(left).await
    } else {
        assert_eq!(left.status(), StatusCode::CONFLICT);
        json_response(right).await
    };
    assert_eq!(
        get_projects(dashboard).await["projects"],
        winner["projects"]
    );
}

#[tokio::test]
async fn project_writes_use_the_admin_guard_and_do_not_change_device_etags() {
    let database = TestDatabase::new();
    let (device, dashboard) = demo_routers(&database.0, DashboardAccess::Loopback).unwrap();
    let desired = configured_projects(0);
    assert_eq!(
        dashboard
            .clone()
            .oneshot(save_projects("", &desired))
            .await
            .unwrap()
            .status(),
        StatusCode::FORBIDDEN
    );

    let snapshot = "/api/v1/device/snapshot";
    let initial = device
        .clone()
        .oneshot(request(Method::GET, snapshot, Body::empty()))
        .await
        .unwrap();
    assert_eq!(initial.status(), StatusCode::OK);
    let etag = initial.headers()[header::ETAG].clone();
    let proof = intent(dashboard.clone()).await;
    assert_eq!(
        dashboard
            .oneshot(save_projects(&proof, &desired))
            .await
            .unwrap()
            .status(),
        StatusCode::OK
    );

    let mut revalidate = request(Method::GET, snapshot, Body::empty());
    revalidate.headers_mut().insert(header::IF_NONE_MATCH, etag);
    assert_eq!(
        device.oneshot(revalidate).await.unwrap().status(),
        StatusCode::NOT_MODIFIED
    );
}

#[tokio::test]
async fn dashboard_serves_a_navigable_project_editor() {
    let database = TestDatabase::new();
    let dashboard = database.dashboard();
    let page = dashboard
        .clone()
        .oneshot(request(Method::GET, "/", Body::empty()))
        .await
        .unwrap();
    assert_eq!(page.status(), StatusCode::OK);
    let html = String::from_utf8(
        to_bytes(page.into_body(), 64 * 1024)
            .await
            .unwrap()
            .to_vec(),
    )
    .unwrap();
    for marker in [
        "data-view-link=\"projects\"",
        "id=\"projects-view\"",
        "id=\"project-list\"",
        "id=\"project-source-list\"",
        "id=\"add-project\"",
        "id=\"save-projects\"",
        "src=\"./projects.js\"",
    ] {
        assert!(
            html.contains(marker),
            "missing project editor marker {marker}"
        );
    }

    let script = dashboard
        .oneshot(request(Method::GET, "/projects.js", Body::empty()))
        .await
        .unwrap();
    assert_eq!(script.status(), StatusCode::OK);
    assert_eq!(
        script.headers()[header::CONTENT_TYPE],
        "text/javascript; charset=utf-8"
    );
}

#[tokio::test]
async fn first_live_snapshot_uses_the_same_target_order_as_a_restart() {
    let database = TestDatabase::new();
    drop(database.dashboard());
    let config = database.0.with_file_name("sources.json");
    let sources: Vec<_> = ["z", "a", "b", "c", "d", "e", "f", "g", "h"]
        .into_iter()
        .map(|id| {
            json!({
                "id": id, "name": id, "url": format!("http://127.0.0.1:9/{id}"),
                "approved_address": "127.0.0.1:9", "interval_s": 300,
            })
        })
        .collect();
    fs::write(&config, json!({"http": sources}).to_string()).unwrap();

    for _ in 0..2 {
        let (device, dashboard) = live_routers(
            &config,
            Some((&database.0, DashboardAccess::Loopback, false)),
        )
        .unwrap();
        let response = device
            .oneshot(request(
                Method::GET,
                "/api/v1/device/snapshot",
                Body::empty(),
            ))
            .await
            .unwrap();
        let snapshot = json_response(response).await;
        let ids: Vec<_> = snapshot["targets"]
            .as_array()
            .unwrap()
            .iter()
            .map(|target| target["id"].as_str().unwrap())
            .collect();
        assert_eq!(ids, ["a", "b", "c", "d", "e", "f", "g", "h"]);
        assert_eq!(snapshot["truncated"], true);
        drop(dashboard);
    }
}

#[tokio::test]
async fn first_live_start_after_demo_bootstraps_sources_and_the_default_project() {
    let directory = std::env::temp_dir().join(format!(
        "opsglyph-projects-demo-live-{}",
        Uuid::new_v4().simple()
    ));
    fs::create_dir(&directory).unwrap();
    let config = directory.join("sources.json");
    let database = directory.join("settings.sqlite3");
    let (_, demo) = demo_routers(&database, DashboardAccess::Loopback).unwrap();
    let demo_projects = get_projects(demo.clone()).await;
    assert_eq!(demo_projects["projects"][0]["sources"], json!([]));
    drop(demo);

    let address = "127.0.0.1:9";
    let configured = [
        ("api", "Public API", "http://localhost:9/api"),
        ("site", "Public site", "http://localhost:9/site"),
    ];
    let sources: Vec<_> = configured
        .iter()
        .map(|(id, name, url)| {
            json!({
                "id":id,"name":name,"url":url,"approved_address":address,
                "expected_status":204,"interval_s":300
            })
        })
        .collect();
    fs::write(
        &config,
        json!({"approved_http_addresses":[address],"http":sources}).to_string(),
    )
    .unwrap();
    let (device, live) =
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let live = live.unwrap();

    let source_response = live
        .clone()
        .oneshot(request(Method::GET, "/api/v1/admin/sources", Body::empty()))
        .await
        .unwrap();
    assert_eq!(source_response.status(), StatusCode::OK);
    let source_body: Value = serde_json::from_slice(
        &to_bytes(source_response.into_body(), 16 * 1024)
            .await
            .unwrap(),
    )
    .unwrap();
    assert_eq!(source_body["sources"].as_array().unwrap().len(), 2);

    let live_projects = get_projects(live.clone()).await;
    assert_eq!(live_projects["sources"].as_array().unwrap().len(), 2);
    assert_eq!(
        live_projects["projects"][0]["sources"],
        json!([
            {"id":"api","required":true},
            {"id":"site","required":true}
        ])
    );
    let proof = intent(live.clone()).await;
    let cleared_projects = json!({"revision":0,"projects":[{
        "id":"default","name":"Operations","glyph":"pulse","sources":[]
    }]});
    assert_eq!(
        live.clone()
            .oneshot(save_projects(&proof, &cleared_projects))
            .await
            .unwrap()
            .status(),
        StatusCode::OK
    );
    for id in ["api", "site"] {
        let mut remove = request(
            Method::DELETE,
            &format!("/api/v1/admin/sources/{id}"),
            Body::empty(),
        );
        remove
            .headers_mut()
            .insert("x-opsglyph-intent", proof.parse().unwrap());
        assert_eq!(
            live.clone().oneshot(remove).await.unwrap().status(),
            StatusCode::NO_CONTENT
        );
    }
    drop((device, live));

    let (device, restarted) =
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let restarted = restarted.unwrap();
    let source_response = restarted
        .clone()
        .oneshot(request(Method::GET, "/api/v1/admin/sources", Body::empty()))
        .await
        .unwrap();
    let source_body: Value = serde_json::from_slice(
        &to_bytes(source_response.into_body(), 16 * 1024)
            .await
            .unwrap(),
    )
    .unwrap();
    assert_eq!(source_body["sources"], json!([]));
    assert_eq!(
        get_projects(restarted.clone()).await["projects"][0]["sources"],
        json!([])
    );
    drop((device, restarted));
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn invalid_initial_http_source_is_not_persisted_before_live_validation() {
    let directory = std::env::temp_dir().join(format!(
        "opsglyph-projects-invalid-bootstrap-{}",
        Uuid::new_v4().simple()
    ));
    fs::create_dir(&directory).unwrap();
    let config = directory.join("sources.json");
    let database = directory.join("settings.sqlite3");
    let (_, dashboard) = demo_routers(&database, DashboardAccess::Loopback).unwrap();
    drop(dashboard);

    let address = "127.0.0.1:9";
    fs::write(
        &config,
        json!({
            "approved_http_addresses":[address],
            "http":[{
                "id":"bad id","name":"Invalid","url":"http://localhost:9/health",
                "approved_address":address,"expected_status":204,"interval_s":300
            }]
        })
        .to_string(),
    )
    .unwrap();
    assert!(live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).is_err());

    fs::write(
        &config,
        json!({
            "approved_http_addresses":[address],
            "http":[{
                "id":"good-id","name":"Valid","url":"http://localhost:9/health",
                "approved_address":address,"expected_status":204,"interval_s":300
            }]
        })
        .to_string(),
    )
    .unwrap();
    let (device, dashboard) =
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let dashboard = dashboard.unwrap();
    let listed = get_projects(dashboard.clone()).await;
    assert_eq!(listed["sources"][0]["id"], "good-id");
    drop((device, dashboard));
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn provider_id_collision_is_not_persisted_before_live_validation() {
    let directory = std::env::temp_dir().join(format!(
        "opsglyph-projects-collision-bootstrap-{}",
        Uuid::new_v4().simple()
    ));
    fs::create_dir(&directory).unwrap();
    let config = directory.join("sources.json");
    let database = directory.join("settings.sqlite3");
    let (_, dashboard) = demo_routers(&database, DashboardAccess::Loopback).unwrap();
    drop(dashboard);
    let address = "127.0.0.1:9";
    let colliding_http = json!({
        "id":"shared","name":"Web","url":"http://localhost:9/health",
        "approved_address":address,"expected_status":204,"interval_s":300
    });
    fs::write(
        &config,
        json!({
            "approved_http_addresses":[address], "http":[colliding_http],
            "host":{"id":"shared","name":"Host","mount":"/"}
        })
        .to_string(),
    )
    .unwrap();
    assert!(live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).is_err());

    fs::write(
        &config,
        json!({
            "approved_http_addresses":[address], "http":[{
                "id":"good-http","name":"Web","url":"http://localhost:9/health",
                "approved_address":address,"expected_status":204,"interval_s":300
            }],
            "host":{"id":"host","name":"Host","mount":"/"}
        })
        .to_string(),
    )
    .unwrap();
    let (device, dashboard) =
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let dashboard = dashboard.unwrap();
    let listed = get_projects(dashboard.clone()).await;
    assert_eq!(
        listed["sources"],
        json!([
            {"id":"good-http","name":"Web","kind":"http"},
            {"id":"host","name":"Host","kind":"host"}
        ])
    );
    drop((device, dashboard));
    // Removing address approval pauses collection but preserves the saved HTTP identity.
    fs::write(
        &config,
        json!({"host":{"id":"good-http","name":"Host","mount":"/"}}).to_string(),
    )
    .unwrap();
    assert!(
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).is_err(),
        "a new provider took over a saved HTTP source ID and its incident history"
    );
    fs::remove_dir_all(directory).unwrap();
}

#[tokio::test]
async fn deleting_an_http_source_detaches_it_before_the_id_can_be_reused() {
    let directory = std::env::temp_dir().join(format!(
        "opsglyph-projects-detach-source-{}",
        Uuid::new_v4().simple()
    ));
    fs::create_dir(&directory).unwrap();
    let config = directory.join("sources.json");
    let database = directory.join("settings.sqlite3");
    let address = "127.0.0.1:9";
    let source = json!({
        "id":"api","name":"Public API","url":"http://localhost:9/health",
        "approved_address":address,"expected_status":204,"interval_s":300
    });
    fs::write(
        &config,
        json!({"approved_http_addresses":[address],"http":[source.clone()]}).to_string(),
    )
    .unwrap();
    let (device, dashboard) =
        live_routers(&config, Some((&database, DashboardAccess::Loopback, false))).unwrap();
    let dashboard = dashboard.unwrap();
    let prior = get_projects(dashboard.clone()).await;
    assert_eq!(
        prior["projects"][0]["sources"],
        json!([{"id":"api","required":true}])
    );
    let proof = intent(dashboard.clone()).await;

    let mut remove = request(Method::DELETE, "/api/v1/admin/sources/api", Body::empty());
    remove
        .headers_mut()
        .insert("x-opsglyph-intent", proof.parse().unwrap());
    assert_eq!(
        dashboard.clone().oneshot(remove).await.unwrap().status(),
        StatusCode::NO_CONTENT
    );
    let detached = get_projects(dashboard.clone()).await;
    assert_eq!(detached["revision"], 1);
    assert_eq!(detached["projects"][0]["sources"], json!([]));

    let stale = json!({
        "revision": prior["revision"],
        "projects": prior["projects"].clone()
    });
    assert_eq!(
        dashboard
            .clone()
            .oneshot(save_projects(&proof, &stale))
            .await
            .unwrap()
            .status(),
        StatusCode::CONFLICT
    );

    let mut create = request(
        Method::POST,
        "/api/v1/admin/sources",
        Body::from(source.to_string()),
    );
    create
        .headers_mut()
        .insert(header::CONTENT_TYPE, "application/json".parse().unwrap());
    create
        .headers_mut()
        .insert("x-opsglyph-intent", proof.parse().unwrap());
    assert_eq!(
        dashboard.clone().oneshot(create).await.unwrap().status(),
        StatusCode::CREATED
    );
    let recreated = get_projects(dashboard.clone()).await;
    assert_eq!(recreated["revision"], 1);
    assert_eq!(recreated["projects"][0]["sources"], json!([]));

    drop((device, dashboard));
    fs::remove_dir_all(directory).unwrap();
}
#[tokio::test]
async fn project_view_preserves_legacy_cache_and_does_not_infer_health() {
    let database = TestDatabase::new();
    let config = database.0.with_file_name("sources.json");
    // Reserve an address without accepting connections to keep this controlled
    // scenario unverified until we receive an actual observation.
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let address = listener.local_addr().unwrap();
    let sources: Vec<_> = (0..32)
        .map(|index| {
            let id = format!("source-{index:02}");
            json!({
                "id": id, "name": id, "url": format!("http://{address}/{index}"),
                "approved_address": address.to_string(), "interval_s": 300
            })
        })
        .collect();
    fs::write(&config, json!({"http": sources}).to_string()).unwrap();
    let (device, dashboard) = live_routers(
        &config,
        Some((&database.0, DashboardAccess::Loopback, false)),
    )
    .unwrap();
    let dashboard = dashboard.unwrap();
    let proof = intent(dashboard.clone()).await;
    let legacy = device
        .clone()
        .oneshot(projected_snapshot(None, false))
        .await
        .unwrap();
    let original_etag = legacy.headers()[header::ETAG].clone();
    assert!(json_response(legacy).await.get("projects").is_none());

    let projected = device
        .clone()
        .oneshot(projected_snapshot(None, true))
        .await
        .unwrap();
    let projects_etag = projected.headers()[header::ETAG].clone();
    assert_ne!(original_etag, projects_etag);
    let initial = json_response(projected).await;
    assert_eq!(initial["projects"]["items"][0]["required"], 32);
    assert_eq!(initial["projects"]["items"][0]["verified_required"], 0);
    assert_eq!(initial["projects"]["items"][0]["health"], "unknown");
    assert_eq!(initial["projects"]["items"][0]["source"], "source-00");
    assert_eq!(
        initial["projects"]["items"][0]["details"]["http"]["id"],
        "source-00"
    );
    assert_eq!(
        device
            .clone()
            .oneshot(projected_snapshot(Some(projects_etag.clone()), true))
            .await
            .unwrap()
            .status(),
        StatusCode::NOT_MODIFIED,
    );
    let mut changed = configured_projects(0);
    changed["projects"][0]["sources"] = json!([{"id":"source-09","required":true}]);
    changed["projects"][1]["sources"] = json!([{"id":"source-15","required":false}]);
    assert_eq!(
        dashboard
            .oneshot(save_projects(&proof, &changed))
            .await
            .unwrap()
            .status(),
        StatusCode::OK
    );
    assert_eq!(
        device
            .clone()
            .oneshot(projected_snapshot(Some(original_etag), false))
            .await
            .unwrap()
            .status(),
        StatusCode::NOT_MODIFIED,
    );
    let updated = device
        .oneshot(projected_snapshot(Some(projects_etag), true))
        .await
        .unwrap();
    let updated = json_response(updated).await;
    assert_eq!(updated["sequence"], initial["sequence"]);
    assert_eq!(updated["projects"]["revision"], 1);
    assert_eq!(updated["projects"]["items"][0]["source"], "source-09");
    assert_eq!(updated["projects"]["items"][1]["health"], "unknown");
    assert!(
        updated["targets"]
            .as_array()
            .unwrap()
            .iter()
            .all(|target| target["id"] != "source-09")
    );
    assert_eq!(
        updated["projects"]["items"][0]["details"]["http"]["id"],
        "source-09"
    );
    assert_eq!(
        updated["projects"]["items"][1]["details"]["http"]["id"],
        "source-15"
    );
    assert!(updated["projects"]["items"][2]["details"]["http"].is_null());
    assert_eq!(updated["projects"]["items"].as_array().unwrap().len(), 3);
}
fn projected_snapshot(etag: Option<axum::http::HeaderValue>, with_projects: bool) -> Request<Body> {
    let mut req = request(Method::GET, "/api/v1/device/snapshot", Body::empty());
    if with_projects {
        req.headers_mut()
            .insert("x-opsglyph-view", "projects".parse().unwrap());
    }
    if let Some(etag) = etag {
        req.headers_mut().insert(header::IF_NONE_MATCH, etag);
    }
    req
}
