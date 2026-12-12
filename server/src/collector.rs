use reqwest::{Client, StatusCode, Url, redirect};
use std::error::Error;
use std::net::{IpAddr, SocketAddr};
use std::time::Duration;
use tokio::time::Instant;

mod content;
pub(crate) use content::JsonCheck;
pub mod github;
pub mod host;

pub const DEFAULT_HTTP_TIMEOUT_S: u64 = 3;
pub const MIN_HTTP_TIMEOUT_S: u64 = 1;
pub const MAX_HTTP_TIMEOUT_S: u64 = 30;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ProbeResult {
    Healthy { latency_ms: u16 },
    Failed,
    Unknown,
}

pub struct HttpProbe {
    endpoint: Url,
    client: Client,
    expected: StatusCode,
    json_check: Option<JsonCheck>,
}

impl HttpProbe {
    pub fn new(
        url: &str,
        approved: SocketAddr,
        expected: u16,
    ) -> Result<Self, Box<dyn Error + Send + Sync>> {
        Self::with_timeout(url, approved, expected, DEFAULT_HTTP_TIMEOUT_S)
    }

    pub fn with_timeout(
        url: &str,
        approved: SocketAddr,
        expected: u16,
        timeout_s: u64,
    ) -> Result<Self, Box<dyn Error + Send + Sync>> {
        if url.len() > 512
            || !usable_address(approved.ip())
            || !(MIN_HTTP_TIMEOUT_S..=MAX_HTTP_TIMEOUT_S).contains(&timeout_s)
        {
            return Err("HTTP source is outside the configured destination limits".into());
        }
        let endpoint = Url::parse(url)?;
        let expected = StatusCode::from_u16(expected)?;
        if !matches!(endpoint.scheme(), "http" | "https")
            || endpoint.port_or_known_default() != Some(approved.port())
            || !endpoint.username().is_empty()
            || endpoint.password().is_some()
            || endpoint.fragment().is_some()
            || !(expected.is_success() || expected.is_redirection())
        {
            return Err("HTTP source must match the approved origin and expected status".into());
        }
        let host = endpoint.host_str().ok_or("HTTP source needs a host")?;
        let literal_host = host.trim_matches(['[', ']']).parse::<IpAddr>();
        if literal_host.is_ok_and(|literal| literal.to_canonical() != approved.ip().to_canonical())
        {
            return Err("HTTP source address differs from the approved address".into());
        }
        // The workspace enables a single TLS provider for the device and collector.
        #[expect(
            deprecated,
            reason = "the locked ARM64 build shares the ring provider with the device server"
        )]
        let _ = rustls::crypto::ring::default_provider().install_default();
        let client = Client::builder()
            .no_proxy()
            .redirect(redirect::Policy::none())
            .resolve(host, approved)
            .connect_timeout(Duration::from_secs(2))
            .timeout(Duration::from_secs(timeout_s))
            .http1_only()
            .http1_max_headers(32)
            .user_agent("OpsGlyph")
            .build()?;
        Ok(Self {
            endpoint,
            client,
            expected,
            json_check: None,
        })
    }

    pub(crate) fn with_json_check(
        mut self,
        check: Option<JsonCheck>,
    ) -> Result<Self, Box<dyn Error + Send + Sync>> {
        if check.as_ref().is_some_and(|rule| !rule.valid()) {
            return Err("invalid JSON check".into());
        }
        self.json_check = check;
        Ok(self)
    }

    pub async fn collect(&self) -> ProbeResult {
        self.collect_with_status().await.0
    }

    pub(crate) async fn collect_with_status(
        &self,
    ) -> (ProbeResult, Option<u16>, Option<&'static str>) {
        let started = Instant::now();
        match self.client.get(self.endpoint.clone()).send().await {
            Ok(response) => {
                let status = response.status();
                let result = if matches!(
                    status,
                    StatusCode::UNAUTHORIZED
                        | StatusCode::FORBIDDEN
                        | StatusCode::TOO_MANY_REQUESTS
                ) {
                    ProbeResult::Unknown
                } else if status == self.expected {
                    if let Some(check) = &self.json_check {
                        match check.matches(response).await {
                            Some(true) => {}
                            Some(false) => {
                                return (
                                    ProbeResult::Failed,
                                    Some(status.as_u16()),
                                    Some("content_mismatch"),
                                );
                            }
                            None => {
                                return (
                                    ProbeResult::Unknown,
                                    Some(status.as_u16()),
                                    Some("content_unavailable"),
                                );
                            }
                        }
                    }
                    ProbeResult::Healthy {
                        latency_ms: u16::try_from(started.elapsed().as_millis())
                            .unwrap_or(u16::MAX),
                    }
                } else {
                    ProbeResult::Failed
                };
                (result, Some(status.as_u16()), None)
            }
            Err(error)
                if error.is_timeout()
                    || (self.endpoint.scheme() == "http" && error.is_connect()) =>
            {
                (ProbeResult::Failed, None, None)
            }
            Err(_) => (ProbeResult::Unknown, None, None),
        }
    }
}

fn usable_address(address: IpAddr) -> bool {
    match address.to_canonical() {
        IpAddr::V4(ip) => {
            !ip.is_unspecified() && !ip.is_link_local() && !ip.is_multicast() && !ip.is_broadcast()
        }
        IpAddr::V6(ip) => !ip.is_unspecified() && !ip.is_unicast_link_local() && !ip.is_multicast(),
    }
}
