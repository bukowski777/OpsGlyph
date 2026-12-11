use std::error::Error;
use std::fs::File;
use std::io::Read;
use std::path::Path;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use reqwest::header::{
    ACCEPT, AUTHORIZATION, ETAG, HeaderMap, HeaderValue, IF_NONE_MATCH, RETRY_AFTER,
};
use reqwest::{Client, StatusCode, Url, redirect};
use serde::Deserialize;
use time::{OffsetDateTime, format_description::well_known::Rfc3339};

const MAX_RESPONSE_BYTES: usize = 64 * 1024;
const API_VERSION: &str = "2022-11-28";

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GitHubRun {
    pub id: Option<u64>,
    pub status: String,
    pub conclusion: Option<String>,
    pub duration_s: Option<u64>,
    pub updated_at: OffsetDateTime,
    pub branch: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum GitHubResult {
    Updated(GitHubRun),
    Unchanged,
    NoRuns,
    RateLimited { retry_after: Option<Duration> },
    Unavailable { retry_after: Option<Duration> },
}

pub struct GitHubProbe {
    branch: String,
    endpoint: Url,
    repository: String,
    client: Client,
    etag: Option<HeaderValue>,
}

impl GitHubProbe {
    pub fn new(
        owner: &str,
        repo: &str,
        branch: &str,
        token_path: &Path,
    ) -> Result<Self, Box<dyn Error + Send + Sync>> {
        Self::for_workflow(owner, repo, None, branch, token_path)
    }

    pub(crate) fn for_workflow(
        owner: &str,
        repo: &str,
        workflow: Option<&str>,
        branch: &str,
        token_path: &Path,
    ) -> Result<Self, Box<dyn Error + Send + Sync>> {
        let endpoint = workflow_runs_endpoint(owner, repo, workflow, branch)?;
        let token = read_token(token_path)?;

        let mut authorization = HeaderValue::from_str(&format!("Bearer {token}"))?;
        authorization.set_sensitive(true);
        let mut headers = HeaderMap::new();
        headers.insert(AUTHORIZATION, authorization);
        headers.insert(
            ACCEPT,
            HeaderValue::from_static("application/vnd.github+json"),
        );
        headers.insert(
            "x-github-api-version",
            HeaderValue::from_static(API_VERSION),
        );

        #[expect(
            deprecated,
            reason = "the locked server TLS stack consistently installs the ring provider"
        )]
        let _ = rustls::crypto::ring::default_provider().install_default();
        let client = Client::builder()
            .default_headers(headers)
            .no_proxy()
            .redirect(redirect::Policy::none())
            .https_only(true)
            .connect_timeout(Duration::from_secs(2))
            .timeout(Duration::from_secs(5))
            .http1_only()
            .http1_max_headers(32)
            .user_agent("OpsGlyph")
            .build()?;

        Ok(Self {
            branch: branch.to_owned(),
            endpoint,
            repository: format!("{owner}/{repo}"),
            client,
            etag: None,
        })
    }

    pub(crate) fn run_url(&self, id: u64) -> String {
        format!("https://github.com/{}/actions/runs/{id}", self.repository)
    }

    pub async fn poll(&mut self) -> GitHubResult {
        let mut request = self.client.get(self.endpoint.clone());
        if let Some(etag) = &self.etag {
            request = request.header(IF_NONE_MATCH, etag.clone());
        }
        let response = match request.send().await {
            Ok(response) => response,
            Err(_) => return unavailable(),
        };

        if response.status() == StatusCode::NOT_MODIFIED {
            return if self.etag.is_some() {
                GitHubResult::Unchanged
            } else {
                unavailable()
            };
        }
        if response.status() != StatusCode::OK {
            return http_failure(response.status(), response.headers());
        }
        if response
            .content_length()
            .is_some_and(|length| length > MAX_RESPONSE_BYTES as u64)
        {
            return unavailable();
        }

        let response_etag = response.headers().get(ETAG).cloned();
        let body = match bounded_body(response).await {
            Some(body) => body,
            None => return unavailable(),
        };
        let parsed = match parse_runs(&body, &self.branch) {
            Ok(parsed) => parsed,
            Err(_) => return unavailable(),
        };
        self.etag = response_etag;
        match parsed {
            Some(run) => GitHubResult::Updated(run),
            None => GitHubResult::NoRuns,
        }
    }
}

async fn bounded_body(mut response: reqwest::Response) -> Option<Vec<u8>> {
    let mut body = Vec::new();
    while let Some(chunk) = response.chunk().await.ok()? {
        if chunk.len() > MAX_RESPONSE_BYTES.saturating_sub(body.len()) {
            return None;
        }
        body.extend_from_slice(&chunk);
    }
    Some(body)
}

fn workflow_runs_endpoint(
    owner: &str,
    repository: &str,
    workflow: Option<&str>,
    branch: &str,
) -> Result<Url, Box<dyn Error + Send + Sync>> {
    validate_component(owner, "owner", 100)?;
    validate_component(repository, "repository", 100)?;
    validate_branch(branch)?;
    let mut endpoint = Url::parse("https://api.github.com")?;
    {
        let mut segments = endpoint
            .path_segments_mut()
            .map_err(|_| "GitHub API base URL cannot be a base")?;
        segments.extend(["repos", owner, repository, "actions"]);
        if let Some(workflow) = workflow {
            validate_component(workflow, "workflow", 128)?;
            let numeric_id = workflow.bytes().all(|byte| byte.is_ascii_digit())
                && workflow.parse::<u64>().is_ok_and(|id| id > 0);
            let filename = [".yml", ".yaml"].iter().any(|extension| {
                workflow
                    .strip_suffix(extension)
                    .is_some_and(|stem| !stem.is_empty())
            });
            if !numeric_id && !filename {
                return Err("GitHub workflow needs a positive ID or YAML filename".into());
            }
            segments.extend(["workflows", workflow]);
        }
        segments.push("runs");
    }
    endpoint
        .query_pairs_mut()
        .append_pair("branch", branch)
        .append_pair("per_page", "1")
        .append_pair("exclude_pull_requests", "true");
    Ok(endpoint)
}

fn unavailable() -> GitHubResult {
    GitHubResult::Unavailable { retry_after: None }
}

fn quota_exhausted(headers: &HeaderMap) -> bool {
    headers
        .get("x-ratelimit-remaining")
        .and_then(|value| value.to_str().ok())
        == Some("0")
}

fn http_failure(status: StatusCode, headers: &HeaderMap) -> GitHubResult {
    if status == StatusCode::TOO_MANY_REQUESTS
        || (status == StatusCode::FORBIDDEN
            && (headers.contains_key(RETRY_AFTER) || quota_exhausted(headers)))
    {
        return GitHubResult::RateLimited {
            retry_after: retry_after(headers),
        };
    }
    unavailable()
}

fn retry_after(headers: &HeaderMap) -> Option<Duration> {
    if let Some(seconds) = headers
        .get(RETRY_AFTER)
        .and_then(|value| value.to_str().ok())
        .and_then(|value| value.parse::<u64>().ok())
    {
        return Some(Duration::from_secs(seconds));
    }
    if !quota_exhausted(headers) {
        return None;
    }
    let reset = headers
        .get("x-ratelimit-reset")?
        .to_str()
        .ok()?
        .parse::<u64>()
        .ok()?;
    let now = SystemTime::now().duration_since(UNIX_EPOCH).ok()?.as_secs();
    Some(Duration::from_secs(reset.saturating_sub(now)))
}

#[derive(Deserialize)]
struct RunsResponse {
    workflow_runs: Vec<RawRun>,
}

#[derive(Deserialize)]
struct RawRun {
    id: Option<u64>,
    status: String,
    conclusion: Option<String>,
    run_started_at: Option<String>,
    updated_at: String,
    head_branch: String,
}

fn parse_runs(body: &[u8], expected_branch: &str) -> Result<Option<GitHubRun>, Box<dyn Error>> {
    let mut response: RunsResponse = serde_json::from_slice(body)?;
    let Some(raw) = response.workflow_runs.drain(..).next() else {
        return Ok(None);
    };
    if raw.head_branch != expected_branch
        || raw.status.is_empty()
        || raw.status.len() > 32
        || raw.status.chars().any(char::is_control)
        || raw
            .conclusion
            .as_ref()
            .is_some_and(|value| value.len() > 40 || value.chars().any(char::is_control))
    {
        return Err("GitHub returned an invalid workflow run".into());
    }
    let updated_at = OffsetDateTime::parse(&raw.updated_at, &Rfc3339)?;
    let duration_s = raw
        .run_started_at
        .as_deref()
        .map(|value| OffsetDateTime::parse(value, &Rfc3339))
        .transpose()?
        .and_then(|started| u64::try_from((updated_at - started).whole_seconds()).ok());
    Ok(Some(GitHubRun {
        id: raw.id.filter(|id| *id != 0),
        status: raw.status,
        conclusion: raw.conclusion,
        duration_s,
        updated_at: updated_at.to_offset(time::UtcOffset::UTC),
        branch: raw.head_branch,
    }))
}

fn validate_component(
    value: &str,
    name: &str,
    maximum: usize,
) -> Result<(), Box<dyn Error + Send + Sync>> {
    if value.is_empty()
        || matches!(value, "." | "..")
        || value.len() > maximum
        || !value
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'-' | b'_' | b'.'))
    {
        return Err(format!("invalid GitHub {name}").into());
    }
    Ok(())
}

fn validate_branch(branch: &str) -> Result<(), Box<dyn Error + Send + Sync>> {
    if branch.is_empty()
        || branch.len() > 255
        || branch.chars().any(|character| character.is_control())
    {
        return Err("invalid GitHub branch".into());
    }
    Ok(())
}

fn read_token(path: &Path) -> Result<String, Box<dyn Error + Send + Sync>> {
    let file = File::open(path)?;
    let metadata = file.metadata()?;
    if !metadata.is_file() || metadata.len() == 0 || metadata.len() > 1_024 {
        return Err("GitHub token file is invalid".into());
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if metadata.permissions().mode() & 0o777 != 0o600 {
            return Err("GitHub token file must have mode 0600".into());
        }
    }
    let mut token = String::new();
    file.take(1_025).read_to_string(&mut token)?;
    let token = token.trim_end_matches(['\r', '\n']);
    if token.is_empty()
        || token.len() > 1_024
        || token.chars().any(char::is_whitespace)
        || token.chars().any(char::is_control)
    {
        return Err("GitHub token file is invalid".into());
    }
    Ok(token.to_owned())
}

#[cfg(test)]
mod tests {
    use std::time::Duration;

    use reqwest::header::{HeaderMap, HeaderValue};

    use super::{parse_runs, read_token, retry_after, validate_branch, validate_component};

    #[test]
    fn parses_latest_run_without_conflating_status_and_conclusion() {
        let body = br#"{"workflow_runs":[{"status":"completed","conclusion":"success","run_started_at":"2026-12-04T10:00:00Z","updated_at":"2026-12-04T10:02:03Z","head_branch":"main"}]}"#;
        let run = parse_runs(body, "main").unwrap().unwrap();
        assert_eq!(run.status, "completed");
        assert_eq!(run.conclusion.as_deref(), Some("success"));
        assert_eq!(run.duration_s, Some(123));
        assert_eq!(run.branch, "main");
    }

    #[test]
    fn rejects_an_unexpected_branch_and_unsafe_coordinates() {
        let body = br#"{"workflow_runs":[{"status":"queued","conclusion":null,"run_started_at":null,"updated_at":"2026-12-04T10:02:03Z","head_branch":"other"}]}"#;
        assert!(parse_runs(body, "main").is_err());
        assert!(validate_component("owner/name", "owner", 100).is_err());
        assert!(validate_branch("main\nAuthorization: bad").is_err());
    }

    #[test]
    fn selects_one_workflow_and_preserves_a_branch_with_slashes() {
        let url = super::workflow_runs_endpoint(
            "example",
            "repository",
            Some("build.yml"),
            "feature/branch",
        )
        .unwrap();
        assert_eq!(
            url.path(),
            "/repos/example/repository/actions/workflows/build.yml/runs"
        );
        assert!(
            url.query_pairs()
                .any(|(key, value)| key == "branch" && value == "feature/branch")
        );
        let legacy = super::workflow_runs_endpoint("example", "repository", None, "main").unwrap();
        assert_eq!(legacy.path(), "/repos/example/repository/actions/runs");
        assert!(super::workflow_runs_endpoint("example", "repository", Some("23"), "main").is_ok());
        for selector in ["0", "../build.yml", "build.yml?redirect=1", "build", ".yml"] {
            assert!(
                super::workflow_runs_endpoint("example", "repository", Some(selector), "main")
                    .is_err()
            );
        }
    }

    #[test]
    fn identifies_rate_limits_without_calling_a_permission_error_a_limit() {
        use reqwest::StatusCode;
        let mut headers = HeaderMap::new();
        assert!(matches!(
            super::http_failure(StatusCode::TOO_MANY_REQUESTS, &headers),
            super::GitHubResult::RateLimited { retry_after: None }
        ));
        assert_eq!(
            super::http_failure(StatusCode::FORBIDDEN, &headers),
            super::GitHubResult::Unavailable { retry_after: None }
        );
        headers.insert("retry-after", HeaderValue::from_static("71"));
        assert_eq!(
            super::http_failure(StatusCode::FORBIDDEN, &headers),
            super::GitHubResult::RateLimited {
                retry_after: Some(Duration::from_secs(71))
            }
        );
        headers.remove("retry-after");
        headers.insert("x-ratelimit-remaining", HeaderValue::from_static("0"));
        assert!(matches!(
            super::http_failure(StatusCode::FORBIDDEN, &headers),
            super::GitHubResult::RateLimited { .. }
        ));
    }

    #[test]
    fn retry_after_has_priority_over_rate_limit_reset() {
        let mut headers = HeaderMap::new();
        headers.insert("retry-after", HeaderValue::from_static("42"));
        headers.insert("x-ratelimit-remaining", HeaderValue::from_static("0"));
        headers.insert("x-ratelimit-reset", HeaderValue::from_static("9999999999"));
        assert_eq!(retry_after(&headers), Some(Duration::from_secs(42)));
    }

    #[tokio::test]
    async fn polling_distinguishes_cached_run_no_runs_quota_and_denial() {
        use super::GitHubResult;
        use axum::{Router, response::IntoResponse, routing::get};
        use reqwest::{Client, StatusCode, header};
        use std::sync::Arc;
        use std::sync::atomic::{AtomicUsize, Ordering};

        let sequence = Arc::new(AtomicUsize::new(0));
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = listener.local_addr().unwrap();
        let app = Router::new().route(
            "/repos/example/repository/actions/workflows/build.yml/runs",
            get(move |headers: HeaderMap| {
                let step = sequence.fetch_add(1, Ordering::Relaxed);
                async move {
                    if step >= 2 {
                        assert_eq!(headers.get(header::IF_NONE_MATCH).unwrap(), r#""a""#);
                    }
                    match step {
                        0 | 2 => StatusCode::NOT_MODIFIED.into_response(),
                        1 => (StatusCode::OK, [(header::ETAG, r#""a""#)], r#"{"workflow_runs":[{"id":123,"status":"completed","conclusion":"cancelled","head_branch":"main","updated_at":"2026-12-04T10:02:03Z"}]}"#).into_response(),
                        3 => (StatusCode::TOO_MANY_REQUESTS, [(header::RETRY_AFTER, "70")]).into_response(),
                        4 => StatusCode::FORBIDDEN.into_response(),
                        5 => (StatusCode::OK, r#"{"workflow_runs":[]}"#).into_response(),
                        _ => panic!("unexpected mock request"),
                    }
                }
            }),
        );
        let server = tokio::spawn(async move { axum::serve(listener, app).await.unwrap() });
        let mut endpoint =
            super::workflow_runs_endpoint("example", "repository", Some("build.yml"), "main")
                .unwrap();
        endpoint.set_scheme("http").unwrap();
        endpoint.set_host(Some("127.0.0.1")).unwrap();
        endpoint.set_port(Some(address.port())).unwrap();
        #[expect(deprecated, reason = "use the same provider as the service")]
        let _ = rustls::crypto::ring::default_provider().install_default();
        let mut probe = super::GitHubProbe {
            branch: "main".into(),
            endpoint,
            repository: "example/repository".into(),
            client: Client::builder().no_proxy().build().unwrap(),
            etag: None,
        };
        assert_eq!(
            probe.poll().await,
            GitHubResult::Unavailable { retry_after: None }
        );
        let GitHubResult::Updated(run) = probe.poll().await else {
            panic!("expected a verified run");
        };
        assert_eq!(run.conclusion.as_deref(), Some("cancelled"));
        assert_eq!(
            probe.run_url(run.id.unwrap()),
            "https://github.com/example/repository/actions/runs/123"
        );
        assert_eq!(probe.poll().await, GitHubResult::Unchanged);
        assert_eq!(
            probe.poll().await,
            GitHubResult::RateLimited {
                retry_after: Some(Duration::from_secs(70))
            }
        );
        assert_eq!(
            probe.poll().await,
            GitHubResult::Unavailable { retry_after: None }
        );
        assert_eq!(probe.poll().await, GitHubResult::NoRuns);
        server.abort();
    }

    #[cfg(unix)]
    #[test]
    fn token_file_must_be_private() {
        use std::fs;
        use std::os::unix::fs::PermissionsExt;

        let path = std::env::temp_dir().join(format!("opsglyph-token-{}", std::process::id()));
        fs::write(&path, "github_pat_test\n").unwrap();
        fs::set_permissions(&path, fs::Permissions::from_mode(0o644)).unwrap();
        assert!(read_token(&path).is_err());
        fs::set_permissions(&path, fs::Permissions::from_mode(0o600)).unwrap();
        assert_eq!(read_token(&path).unwrap(), "github_pat_test");
        fs::remove_file(path).unwrap();
    }
}
