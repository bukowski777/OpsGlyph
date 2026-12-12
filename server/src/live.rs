use crate::collector::github::{GitHubProbe, GitHubResult};
use crate::collector::host::HostProbe;
use crate::collector::{DEFAULT_HTTP_TIMEOUT_S, HttpProbe, JsonCheck, ProbeResult};
use crate::{Snapshot, history};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::{HashSet, VecDeque};
use std::error::Error;
use std::fs::File;
use std::io::Read;
use std::net::SocketAddr;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, RwLock};
use std::time::Duration;
use time::{OffsetDateTime, format_description::well_known::Rfc3339};
use tokio::sync::Semaphore;
use tokio::task::JoinHandle;
use tokio::time::{Instant, sleep};
use uuid::Uuid;

type LiveResult<T> = Result<T, Box<dyn Error + Send + Sync>>;
const MAX_CONFIG_BYTES: u64 = 32 * 1024;
const HISTORY_LIMIT: usize = 24;

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Config {
    #[serde(default)]
    approved_http_addresses: Vec<SocketAddr>,
    #[serde(default)]
    http: Vec<HttpSource>,
    host: Option<HostSource>,
    #[serde(default)]
    github: Vec<GitHubSource>,
}

#[derive(Clone, Eq, PartialEq, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(super) struct HttpSource {
    pub(super) id: String,
    pub(super) name: String,
    pub(super) url: String,
    pub(super) approved_address: SocketAddr,
    #[serde(default = "default_status")]
    pub(super) expected_status: u16,
    #[serde(default = "default_interval")]
    pub(super) interval_s: u64,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub(super) fast_confirmation: bool,
    #[serde(default = "default_timeout")]
    pub(super) timeout_s: u64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(super) json_check: Option<JsonCheck>,
}

impl HttpSource {
    fn probe(&self) -> LiveResult<HttpProbe> {
        HttpProbe::with_timeout(
            &self.url,
            self.approved_address,
            self.expected_status,
            self.timeout_s,
        )?
        .with_json_check(self.json_check.clone())
    }
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct HostSource {
    id: String,
    name: String,
    mount: PathBuf,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct GitHubSource {
    id: String,
    name: String,
    owner: String,
    repository: String,
    branch: String,
    workflow: Option<String>,
    token_file: PathBuf,
}

const fn default_status() -> u16 {
    200
}
const fn default_interval() -> u64 {
    15
}
const fn default_timeout() -> u64 {
    DEFAULT_HTTP_TIMEOUT_S
}

#[derive(Clone, Copy, Eq, PartialEq)]
enum Health {
    Ok,
    Warning,
    Critical,
    Unknown,
}

impl Health {
    fn label(self) -> &'static str {
        match self {
            Self::Ok => "ok",
            Self::Warning => "warning",
            Self::Critical => "critical",
            Self::Unknown => "unknown",
        }
    }
}

#[derive(Clone, Copy)]
enum Verdict {
    Good,
    Bad,
    Warn,
    Unknown,
}

enum Check {
    Observed { verdict: Verdict, metrics: Value },
    Unavailable,
    RateLimited,
    Unchanged,
}

enum Probe {
    Http {
        probe: HttpProbe,
        fast_confirmation: bool,
    },
    Host(Arc<Mutex<HostProbe>>),
    GitHub(GitHubProbe),
}

impl Probe {
    fn kind(&self) -> &'static str {
        match self {
            Self::Http { .. } => "http",
            Self::Host(_) => "host",
            Self::GitHub(_) => "github",
        }
    }

    async fn collect(&mut self, interval: Duration) -> (Check, Duration) {
        let next = match self {
            Self::Http { probe, .. } => {
                let (result, status, reason) = probe.collect_with_status().await;
                let (verdict, latency) = match result {
                    ProbeResult::Healthy { latency_ms } => (Verdict::Good, Some(latency_ms)),
                    ProbeResult::Failed => (Verdict::Bad, None),
                    ProbeResult::Unknown if reason.is_some() => (Verdict::Unknown, None),
                    ProbeResult::Unknown => return (Check::Unavailable, interval),
                };
                let mut metrics = json!({"latency_ms": latency, "http_status": status});
                if let Some(reason) = reason {
                    metrics["reason"] = json!(reason);
                }
                Check::Observed { verdict, metrics }
            }
            Self::Host(probe) => {
                let probe = probe.clone();
                let sample = tokio::task::spawn_blocking(move || probe.lock().ok()?.sample()).await;
                match sample {
                    Ok(Some(sample)) => {
                        let verdict = match sample.disk_pct {
                            Some(value) if value >= 90.0 => Verdict::Bad,
                            Some(value) if value >= 80.0 => Verdict::Warn,
                            Some(_) => Verdict::Good,
                            None => Verdict::Unknown,
                        };
                        Check::Observed {
                            verdict,
                            metrics: json!({
                                "cpu_pct": sample.cpu_pct, "ram_pct": sample.ram_pct,
                                "disk_pct": sample.disk_pct, "uptime_s": sample.uptime_s,
                            }),
                        }
                    }
                    _ => Check::Unavailable,
                }
            }
            Self::GitHub(probe) => match probe.poll().await {
                GitHubResult::Updated(run) => {
                    let verdict = match (run.status.as_str(), run.conclusion.as_deref()) {
                        ("completed", Some("success")) => Verdict::Good,
                        ("completed", Some("failure" | "timed_out")) => Verdict::Warn,
                        _ => Verdict::Unknown,
                    };
                    Check::Observed {
                        verdict,
                        metrics: json!({"workflow": {
                            "status": run.status, "conclusion": run.conclusion,
                            "duration_s": run.duration_s, "updated_at": run.updated_at.format(&Rfc3339).ok(),
                            "branch": run.branch, "url": run.id.map(|id| probe.run_url(id)),
                        }}),
                    }
                }
                GitHubResult::NoRuns => Check::Observed {
                    verdict: Verdict::Unknown,
                    metrics: json!({}),
                },
                GitHubResult::Unchanged => Check::Unchanged,
                GitHubResult::RateLimited { retry_after } => {
                    return (
                        Check::RateLimited,
                        interval.max(retry_after.unwrap_or_default()),
                    );
                }
                GitHubResult::Unavailable { retry_after } => {
                    return (
                        Check::Unavailable,
                        interval.max(retry_after.unwrap_or_default()),
                    );
                }
            },
        };
        (next, interval)
    }
}

#[derive(Clone)]
struct Observation {
    wall_time: OffsetDateTime,
    validated_at: Instant,
    health: Health,
    metrics: Value,
}

#[derive(Clone)]
struct Incident {
    id: Uuid,
    opened_at: OffsetDateTime,
}

fn restore_incidents(journal: &rusqlite::Connection, targets: &mut [Target]) -> LiveResult<()> {
    for record in history::active(journal)? {
        if let Some(target) = targets
            .iter_mut()
            .find(|target| target.id == record.source_id)
        {
            target.incident = Some(Incident {
                id: Uuid::parse_str(&record.id)?,
                opened_at: OffsetDateTime::parse(&record.opened_at, &Rfc3339)?,
            });
        }
    }
    Ok(())
}

#[derive(Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
enum CollectionStatus {
    Pending,
    Current,
    Unavailable,
    RateLimited,
}

#[derive(Clone)]
struct HttpAttempts {
    outcomes: String,
    latest: Instant,
}

#[derive(Clone)]
struct Target {
    id: String,
    name: String,
    kind: &'static str,
    ttl_s: u64,
    worker_revision: u64,
    health: Health,
    streak: i8,
    collection: CollectionStatus,
    last: Option<Observation>,
    last_success_at: Option<OffsetDateTime>,
    incident: Option<Incident>,
    latency: VecDeque<u16>,
    attempts: Option<HttpAttempts>,
}

impl Target {
    fn pending(
        id: String,
        name: String,
        kind: &'static str,
        interval_s: u64,
        worker_revision: u64,
    ) -> Self {
        Self {
            id,
            name,
            kind,
            worker_revision,
            ttl_s: (interval_s * 3).max(30),
            health: Health::Unknown,
            streak: 0,
            collection: CollectionStatus::Pending,
            last: None,
            last_success_at: None,
            incident: None,
            latency: VecDeque::new(),
            attempts: None,
        }
    }

    fn accept(&mut self, result: Check, instant: Instant, wall_time: OffsetDateTime) {
        // A failed collection is an attempt even when it cannot refresh the observation.
        if self.kind == "http" && !matches!(result, Check::Unchanged) {
            let attempts = self.attempts.get_or_insert_with(|| HttpAttempts {
                outcomes: String::with_capacity(HISTORY_LIMIT),
                latest: instant,
            });
            if attempts.outcomes.len() == HISTORY_LIMIT {
                attempts.outcomes.remove(0);
            }
            attempts.outcomes.push(match &result {
                Check::Observed {
                    verdict: Verdict::Good,
                    ..
                } => 'S',
                Check::Observed {
                    verdict: Verdict::Bad,
                    ..
                } => 'F',
                _ => 'U',
            });
            attempts.latest = instant;
        }
        let (verdict, metrics) = match result {
            Check::Observed { verdict, metrics } => {
                self.collection = CollectionStatus::Current;
                (verdict, metrics)
            }
            Check::Unchanged => {
                if let Some(last) = &mut self.last {
                    last.validated_at = instant;
                    self.health = last.health;
                    self.collection = CollectionStatus::Current;
                }
                return;
            }
            Check::Unavailable | Check::RateLimited => {
                self.collection = if matches!(result, Check::RateLimited) {
                    CollectionStatus::RateLimited
                } else {
                    CollectionStatus::Unavailable
                };
                self.streak = 0;
                self.health = Health::Unknown;
                return;
            }
        };
        let verdict = if self.incident.is_some()
            && self.kind == "host"
            && metrics["disk_pct"]
                .as_f64()
                .is_some_and(|percent| percent >= 85.0)
        {
            Verdict::Bad
        } else {
            verdict
        };
        if self.kind == "http" && matches!(verdict, Verdict::Good) {
            self.last_success_at = Some(wall_time);
        }
        match verdict {
            Verdict::Good | Verdict::Warn => {
                self.streak = (self.streak.max(0) + 1).min(2);
                if self.streak == 2 {
                    self.incident = None;
                }
                self.health = if self.incident.is_some() {
                    Health::Critical
                } else if matches!(verdict, Verdict::Good) {
                    Health::Ok
                } else {
                    Health::Warning
                };
                if let Some(latency_ms) = metrics["latency_ms"]
                    .as_u64()
                    .and_then(|value| u16::try_from(value).ok())
                {
                    if self.latency.len() == HISTORY_LIMIT {
                        self.latency.pop_front();
                    }
                    self.latency.push_back(latency_ms);
                }
            }
            Verdict::Bad => {
                self.streak = (self.streak.min(0) - 1).max(-2);
                if self.streak == -2 && self.incident.is_none() {
                    self.incident = Some(Incident {
                        id: Uuid::new_v4(),
                        opened_at: wall_time,
                    });
                }
                self.health = if self.incident.is_some() {
                    Health::Critical
                } else {
                    Health::Warning
                };
            }
            Verdict::Unknown => {
                self.streak = 0;
                self.health = Health::Unknown;
            }
        }
        self.last = Some(Observation {
            wall_time,
            validated_at: instant,
            health: self.health,
            metrics,
        });
    }

    fn expires_at(&self) -> Option<Instant> {
        self.last
            .as_ref()
            .map(|last| last.validated_at + Duration::from_secs(self.ttl_s))
    }

    fn freshness(&self, now: Instant) -> &'static str {
        match self.expires_at() {
            None => "unavailable",
            Some(deadline) if now >= deadline => "stale",
            Some(_) => "fresh",
        }
    }

    fn valid_for(&self, reference: Instant) -> u64 {
        self.last.as_ref().map_or(0, |last| {
            Duration::from_secs(self.ttl_s)
                .saturating_sub(reference.saturating_duration_since(last.validated_at))
                .as_secs()
        })
    }

    fn as_json(&self, now: Instant) -> LiveResult<Value> {
        let observed_at = self
            .last
            .as_ref()
            .map(|last| last.wall_time.format(&Rfc3339))
            .transpose()?;
        let mut metrics = self
            .last
            .as_ref()
            .map(|last| last.metrics.clone())
            .unwrap_or_else(|| json!({}));
        if self.kind == "github" {
            metrics["collection_status"] = json!(self.collection);
        }
        if self.kind == "http" {
            if let Some(fields) = metrics.as_object_mut() {
                fields.remove("http_status");
                if self.collection != CollectionStatus::Current {
                    fields.remove("reason");
                }
            }
            let last_success_at = self
                .last_success_at
                .as_ref()
                .map(|timestamp| timestamp.format(&Rfc3339))
                .transpose()?;
            metrics["last_success_at"] = json!(last_success_at);
        }
        Ok(json!({
            "id": self.id, "name": self.name, "kind": self.kind, "health": self.health.label(),
            "freshness": self.freshness(now), "ttl_s": self.ttl_s, "observed_at": observed_at,
            "metrics": metrics,
            "sparkline": self.latency,
        }))
    }
}

fn project_details(
    targets: &[&Target],
    assigned: usize,
    reference: Instant,
    age_s: u64,
) -> LiveResult<Value> {
    let validity = |target: &Target| {
        let verified = if matches!(target.kind, "github" | "http") {
            target.collection == CollectionStatus::Current
        } else {
            target.health != Health::Unknown
        };
        if verified {
            target.valid_for(reference)
        } else {
            0
        }
    };
    let current = |target: &Target| validity(target) > age_s;
    let measurement = |target: &Target, field| {
        target
            .last
            .as_ref()
            .and_then(|last| last.metrics.get(field))
            .cloned()
            .unwrap_or(Value::Null)
    };
    let available = |kind| {
        targets
            .iter()
            .rev()
            .copied()
            .filter(|target| target.kind == kind)
            .max_by_key(|target| match (current(target), target.health) {
                (true, Health::Critical) => 3,
                (true, Health::Warning) => 2,
                (false, _) | (_, Health::Unknown) => 1,
                (true, Health::Ok) => 0,
            })
    };
    let http = if let Some(target) = available("http") {
        let last_success = target
            .last_success_at
            .map(|time| time.format(&Rfc3339))
            .transpose()?;
        let mut detail = json!({
            "id": target.id, "name": target.name, "health": target.health.label(),
            "valid_for_s": validity(target), "status": measurement(target, "http_status"),
            "latency_ms": measurement(target, "latency_ms"), "last_success_at": last_success,
        });
        if target.collection == CollectionStatus::Current
            && let Some(reason) = target
                .last
                .as_ref()
                .and_then(|last| last.metrics.get("reason"))
        {
            detail["reason"] = reason.clone();
        }
        if let Some(attempts) = &target.attempts {
            detail["attempts"] = json!({
                "outcomes": attempts.outcomes,
                "age_s": reference.saturating_duration_since(attempts.latest).as_secs().min(86_400),
            });
        }
        detail
    } else {
        Value::Null
    };
    let host = available("host").map(|target| {
        json!({
            "id": target.id, "name": target.name, "health": target.health.label(),
            "valid_for_s": validity(target), "cpu_pct": measurement(target, "cpu_pct"),
            "ram_pct": measurement(target, "ram_pct"), "disk_pct": measurement(target, "disk_pct"),
        })
    });
    let delivery_target = targets
        .iter()
        .rev()
        .copied()
        .filter(|target| target.kind == "github")
        .max_by_key(|target| {
            let run_time = target
                .last
                .as_ref()
                .and_then(|last| last.metrics["workflow"]["updated_at"].as_str());
            (current(target), run_time)
        });
    let delivery = delivery_target.map(|target| {
        let value = measurement(target, "workflow");
        let workflow = value.as_object().map(|_| {
            json!({
                "status": value["status"], "conclusion": value["conclusion"],
                "branch": value["branch"], "updated_at": value["updated_at"],
            })
        });
        json!({
            "id": target.id, "name": target.name, "valid_for_s": validity(target),
            "collection_status": target.collection, "workflow": workflow,
        })
    });
    let mut incidents = targets
        .iter()
        .copied()
        .filter_map(|target| target.incident.as_ref().map(|incident| (target, incident)));
    let open_incidents = incidents.clone().count();
    let primary = incidents.next().map(|first| {
        incidents.fold(first, |best, next| {
            let priority = |(target, incident): (&Target, &Incident)| {
                (
                    current(target) && target.health == Health::Critical,
                    incident.opened_at,
                )
            };
            if priority(next) > priority(best) {
                next
            } else {
                best
            }
        })
    });
    let incident = if let Some((target, incident)) = primary {
        let valid_for_s = if target.health == Health::Critical {
            validity(target)
        } else {
            0
        };
        json!({
            "name": target.name, "kind": target.kind, "valid_for_s": valid_for_s,
            "opened_at": incident.opened_at.format(&Rfc3339)?,
        })
    } else {
        Value::Null
    };
    let mut fresh = 0;
    let mut fresh_for_s = None;
    for remaining in targets
        .iter()
        .map(|target| validity(target))
        .filter(|&value| value > age_s)
    {
        fresh += 1;
        fresh_for_s = Some(fresh_for_s.map_or(remaining, |earliest: u64| earliest.min(remaining)));
    }
    Ok(json!({
        "fresh": fresh, "fresh_for_s": fresh_for_s.unwrap_or_default(),
        "missing": assigned - targets.len(), "open_incidents": open_incidents,
        "http": http, "host": host, "delivery": delivery, "incident": incident,
    }))
}

fn project_summary(
    project: &crate::projects::Project,
    targets: &[Target],
    reference: Instant,
    age_s: u64,
) -> LiveResult<Value> {
    let mut required = 0;
    let mut verified_required = 0;
    let mut coverage_for_s = None;
    let mut priority = 0;
    let mut signal_for_s = 0;
    let mut source = None;
    let mut observed_at = None;
    let mut assigned = Vec::with_capacity(project.sources.len());
    for assignment in &project.sources {
        let target = targets.iter().find(|target| target.id == assignment.id);
        assigned.extend(target);
        let verified = target.and_then(|target| {
            let remaining = target.valid_for(reference);
            (remaining > age_s && target.health != Health::Unknown)
                .then_some((target.health, remaining))
        });
        if assignment.required {
            required += 1;
            if let Some((_, remaining)) = verified {
                verified_required += 1;
                coverage_for_s =
                    Some(coverage_for_s.map_or(remaining, |earliest: u64| earliest.min(remaining)));
            }
        }
        // Optional delivery reports a build or deployment outcome, separate from service health.
        if !assignment.required && target.is_some_and(|target| target.kind == "github") {
            continue;
        }
        let rank = match verified.map(|(health, _)| health) {
            Some(Health::Critical) => 3,
            Some(Health::Warning) => 2,
            None if assignment.required => 1,
            _ => 0,
        };
        let duration = verified.map_or(0, |(_, remaining)| remaining);
        if rank > priority || (rank >= 2 && rank == priority && duration > signal_for_s) {
            priority = rank;
            signal_for_s = duration;
            source = Some(target.map_or(assignment.id.as_str(), |target| target.name.as_str()));
            observed_at = target
                .and_then(|target| target.last.as_ref())
                .map(|last| last.wall_time);
        }
    }
    let coverage_for_s = coverage_for_s.unwrap_or_default();
    let (health, valid_for_s) = match priority {
        3 => (Health::Critical, signal_for_s),
        2 => (Health::Warning, signal_for_s),
        _ if required > 0 && verified_required == required => (Health::Ok, coverage_for_s),
        _ => (Health::Unknown, 0),
    };
    Ok(json!({
        "id": project.id,
        "name": project.name,
        "glyph": project.glyph,
        "health": health.label(),
        "required": required,
        "verified_required": verified_required,
        "valid_for_s": valid_for_s,
        "coverage_for_s": coverage_for_s,
        "total": project.sources.len(),
        "source": source,
        "observed_at": observed_at.map(|timestamp| timestamp.format(&Rfc3339)).transpose()?,
        "details": project_details(&assigned, project.sources.len(), reference, age_s)?,
    }))
}

struct Published {
    snapshot: Arc<Snapshot>,
    generated_at: OffsetDateTime,
    checked_at: Instant,
    expires_at: Option<Instant>,
}

fn encode(targets: &[Target], generation: &str, sequence: u64) -> LiveResult<Published> {
    encode_at(targets, generation, sequence, OffsetDateTime::now_utc())
}

fn encode_at(
    targets: &[Target],
    generation: &str,
    sequence: u64,
    generated_at: OffsetDateTime,
) -> LiveResult<Published> {
    let instant = Instant::now();
    let mut health = Health::Ok;
    let mut fresh = 0;
    let mut expires_at = None;
    let mut incident_count = 0;
    for target in targets {
        let current = if let Some(deadline) = target.expires_at().filter(|&time| time > instant) {
            expires_at =
                Some(expires_at.map_or(deadline, |earliest: Instant| earliest.min(deadline)));
            fresh += 1;
            target.health
        } else {
            Health::Unknown
        };
        health = match (health, current) {
            (Health::Critical, _) | (_, Health::Critical) => Health::Critical,
            (Health::Warning, _) | (_, Health::Warning) => Health::Warning,
            (Health::Unknown, _) | (_, Health::Unknown) => Health::Unknown,
            _ => Health::Ok,
        };
        incident_count += usize::from(target.incident.is_some());
    }
    let incidents = targets
        .iter()
        .filter_map(|target| target.incident.as_ref().map(|incident| (target, incident)))
        .take(5)
        .map(|(target, incident)| {
            Ok(json!({
                "id": incident.id.simple().to_string(), "target_id": target.id,
            "severity": "critical", "title": if target.kind == "host" {
                format!("{} disk usage high", target.name)
            } else {
                format!("{} HTTP check failed", target.name)
            },
                "opened_at": incident.opened_at.format(&Rfc3339)?,
            }))
        })
        .collect::<LiveResult<Vec<_>>>()?;
    let visible_targets = targets
        .iter()
        .filter(|target| target.incident.is_some())
        .chain(targets.iter().filter(|target| target.incident.is_none()))
        .take(8)
        .map(|target| target.as_json(instant))
        .collect::<LiveResult<Vec<_>>>()?;
    let health = if targets.is_empty() {
        Health::Unknown
    } else {
        health
    };
    let document = json!({
        "schema_version": 1, "generation": generation, "sequence": sequence,
        "mode": "live", "generated_at": generated_at.format(&Rfc3339)?,
        "summary": {"health": health.label(), "fresh": fresh, "total": targets.len(), "open_incidents": incident_count},
        "targets": visible_targets, "incidents": incidents, "truncated": targets.len() > 8 || incident_count > 5,
    });
    // Between publications freshness can only decrease. Expiry changes the validator,
    // never the observation sequence or timestamp used for the terminal's age.
    let key = format!("{generation}-{sequence}-fresh-{fresh}");
    Ok(Published {
        snapshot: Arc::new(Snapshot::encode(&document, key)?),
        generated_at,
        checked_at: instant,
        expires_at,
    })
}

struct Current {
    targets: Vec<Target>,
    journal: Option<rusqlite::Connection>,
    sequence: u64,
    project_observation: u64,
    project_observed_at: Instant,
}

struct WorkerRuntime {
    snapshot: RwLock<Published>,
    current: Mutex<Current>,
    slots: Semaphore,
    generation: String,
}

impl WorkerRuntime {
    fn cached(&self) -> Option<Arc<Snapshot>> {
        let published = self
            .snapshot
            .read()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        published
            .expires_at
            .is_none_or(|deadline| Instant::now() < deadline)
            .then(|| published.snapshot.clone())
    }

    // Only the first reader after a TTL boundary re-encodes the bounded aggregate.
    // The caller holds the same state lock as publishers and checks again after waiting.
    fn current_snapshot(&self, current: &Current) -> LiveResult<Arc<Snapshot>> {
        if let Some(snapshot) = self.cached() {
            return Ok(snapshot);
        }
        let generated_at = self
            .snapshot
            .read()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .generated_at;
        let next = encode_at(
            &current.targets,
            &self.generation,
            current.sequence,
            generated_at,
        )?;
        let snapshot = next.snapshot.clone();
        *self
            .snapshot
            .write()
            .unwrap_or_else(std::sync::PoisonError::into_inner) = next;
        Ok(snapshot)
    }
}

pub(super) struct Live {
    runtime: Arc<WorkerRuntime>,
    workers: Mutex<Vec<Worker>>,
    approved: HashSet<SocketAddr>,
    non_http_ids: HashSet<String>,
}

struct Worker {
    http_id: Option<String>,
    task: JoinHandle<()>,
}

impl Live {
    pub(super) fn start(path: &Path, database: Option<&Path>) -> LiveResult<Self> {
        let mut bytes = Vec::new();
        File::open(path)?
            .take(MAX_CONFIG_BYTES + 1)
            .read_to_end(&mut bytes)?;
        if bytes.len() as u64 > MAX_CONFIG_BYTES {
            return Err("source configuration exceeds 32 KiB".into());
        }
        let mut config: Config = serde_json::from_slice(&bytes)?;
        let approved: HashSet<_> = config
            .approved_http_addresses
            .iter()
            .copied()
            .chain(config.http.iter().map(|source| source.approved_address))
            .collect();
        let mut pending_bootstrap = None;
        if let Some(path) = database {
            let connection = rusqlite::Connection::open(path)?;
            connection.busy_timeout(Duration::from_millis(100))?;
            crate::sources::initialize(&connection)?;
            let (sources, should_bootstrap) =
                crate::sources::load_effective(&connection, &config.http)?;
            config.http = sources;
            if should_bootstrap {
                pending_bootstrap = Some((connection, config.http.clone()));
            }
        }
        let count = config.http.len() + config.github.len() + usize::from(config.host.is_some());
        if count > 32 {
            return Err("configure at most 32 sources".into());
        }
        // Paused HTTP sources still own their project assignments and journal entries.
        let ids: HashSet<_> = config
            .http
            .iter()
            .map(|source| &source.id)
            .chain(config.host.iter().map(|source| &source.id))
            .chain(config.github.iter().map(|source| &source.id))
            .collect();
        if ids.len() != count {
            return Err(
                "configured source IDs must be unique, including paused HTTP sources".into(),
            );
        }
        let mut targets = Vec::with_capacity(count);
        let mut probes = Vec::with_capacity(count);
        let mut register =
            |id: String, name: String, probe: Probe, interval_s: u64| -> LiveResult<()> {
                if !valid_source_fields(&id, &name, interval_s) {
                    return Err("invalid source ID, name or interval".into());
                }
                targets.push(Target::pending(id, name, probe.kind(), interval_s, 0));
                probes.push((probe, Duration::from_secs(interval_s)));
                Ok(())
            };
        for source in config.http {
            if !approved.contains(&source.approved_address) {
                continue;
            }
            if !safe_admin_url(&source.url) {
                return Err("invalid approved HTTP destination".into());
            }
            let probe = source.probe().map_err(|_| "invalid HTTP source")?;
            register(
                source.id,
                source.name,
                Probe::Http {
                    probe,
                    fast_confirmation: source.fast_confirmation,
                },
                source.interval_s,
            )?;
        }
        if let Some(source) = config.host {
            let probe = HostProbe::new(source.mount)?;
            register(
                source.id,
                source.name,
                Probe::Host(Arc::new(Mutex::new(probe))),
                10,
            )?;
        }
        for source in config.github {
            let probe = GitHubProbe::for_workflow(
                &source.owner,
                &source.repository,
                source.workflow.as_deref(),
                &source.branch,
                &source.token_file,
            )?;
            register(source.id, source.name, Probe::GitHub(probe), 60)?;
        }
        if let Some((mut connection, sources)) = pending_bootstrap
            && !crate::sources::commit_bootstrap(&mut connection, &sources)?
        {
            return Err("HTTP sources changed during LIVE startup".into());
        }
        let non_http_ids = targets
            .iter()
            .filter(|target| target.kind != "http")
            .map(|target| target.id.clone())
            .collect();
        let journal = database.map(rusqlite::Connection::open).transpose()?;
        if let Some(journal) = &journal {
            journal.busy_timeout(Duration::from_millis(100))?;
            history::initialize(journal)?;
            restore_incidents(journal, &mut targets)?;
        }
        let generation = format!("live-{}", Uuid::new_v4().simple());
        let runtime = Arc::new(WorkerRuntime {
            snapshot: RwLock::new(encode(&targets, &generation, 0)?),
            current: Mutex::new(Current {
                targets,
                journal,
                sequence: 0,
                project_observation: 0,
                project_observed_at: Instant::now(),
            }),
            slots: Semaphore::new(4),
            generation,
        });
        let workers = probes
            .into_iter()
            .enumerate()
            .map(|(index, (probe, interval))| {
                let id = runtime
                    .current
                    .lock()
                    .unwrap_or_else(std::sync::PoisonError::into_inner)
                    .targets[index]
                    .id
                    .clone();
                spawn_worker(
                    id,
                    probe,
                    interval,
                    Duration::from_millis(index as u64 * 25),
                    0,
                    runtime.clone(),
                )
            })
            .collect();
        Ok(Self {
            runtime,
            workers: Mutex::new(workers),
            approved,
            non_http_ids,
        })
    }

    pub(super) async fn snapshot(&self) -> LiveResult<Arc<Snapshot>> {
        if let Some(snapshot) = self.runtime.cached() {
            return Ok(snapshot);
        }
        let runtime = self.runtime.clone();
        tokio::task::spawn_blocking(move || {
            let current = runtime
                .current
                .lock()
                .unwrap_or_else(std::sync::PoisonError::into_inner);
            runtime.current_snapshot(&current)
        })
        .await?
    }

    pub(super) fn with_projected_snapshot<T>(
        &self,
        document: &crate::projects::Document,
        read: impl FnOnce(&Snapshot, Vec<Value>, u64, u64) -> T,
    ) -> LiveResult<T> {
        let current = self
            .runtime
            .current
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let age = Instant::now().duration_since(current.project_observed_at);
        let age_s = age.as_secs() + u64::from(age.subsec_nanos() > 0);
        let projects = document
            .projects
            .iter()
            .map(|project| {
                project_summary(
                    project,
                    &current.targets,
                    current.project_observed_at,
                    age_s,
                )
            })
            .collect::<LiveResult<Vec<_>>>()?;
        let snapshot = self.runtime.current_snapshot(&current)?;
        let observation = current.project_observation;
        drop(current);
        Ok(read(&snapshot, projects, observation, age_s))
    }

    pub(super) fn approved_addresses(&self) -> Vec<SocketAddr> {
        let mut values: Vec<_> = self.approved.iter().copied().collect();
        values.sort_unstable();
        values
    }

    pub(super) fn project_sources(&self) -> Vec<crate::projects::Source> {
        let state = self
            .runtime
            .current
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        state
            .targets
            .iter()
            .map(|target| crate::projects::Source {
                id: target.id.clone(),
                name: target.name.clone(),
                kind: target.kind.to_owned(),
            })
            .collect()
    }

    pub(super) fn has_http_capacity(&self, stored_http: usize) -> bool {
        stored_http + self.non_http_ids.len() < 32
    }

    pub(super) fn prepare_http(&self, source: &HttpSource) -> LiveResult<HttpProbe> {
        if !self.approved.contains(&source.approved_address)
            || self.non_http_ids.contains(&source.id)
            || !valid_source_fields(&source.id, &source.name, source.interval_s)
            || !safe_admin_url(&source.url)
        {
            return Err("invalid or unapproved HTTP source".into());
        }
        source.probe()
    }

    pub(super) fn apply_http(
        &self,
        id: &str,
        creating: bool,
        replacement: Option<(&HttpSource, HttpProbe)>,
        save: impl FnOnce() -> LiveResult<bool>,
    ) -> LiveResult<bool> {
        let mut workers = self
            .workers
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let mut state = self
            .runtime
            .current
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let sequence = state
            .sequence
            .checked_add(1)
            .ok_or("snapshot sequence exhausted")?;
        let mut next = state.targets.clone();
        let previous = next
            .iter()
            .position(|target| target.kind == "http" && target.id == id)
            .map(|index| next.remove(index));
        if let Some((source, _)) = &replacement {
            let mut target = Target::pending(
                source.id.clone(),
                source.name.clone(),
                "http",
                source.interval_s,
                sequence,
            );
            if let Some(previous) = previous {
                target.incident = previous.incident;
            } else if !creating && let Some(journal) = &state.journal {
                // A paused source has a stored identity but no running target.
                restore_incidents(journal, std::slice::from_mut(&mut target))?;
            }
            let position = next
                .iter()
                .position(|target| target.kind != "http" || target.id.as_str() > id)
                .unwrap_or(next.len());
            next.insert(position, target);
        }
        let project_observation = state
            .project_observation
            .checked_add(1)
            .ok_or("project sequence exhausted")?;
        let encoded = encode(&next, &self.runtime.generation, sequence)?;
        // Keep old workers out of the journal between committing the edit and retiring their revision.
        if !save()? {
            return Ok(false);
        }
        workers.retain(|worker| {
            if worker.http_id.as_deref() == Some(id) {
                worker.task.abort();
                return false;
            }
            true
        });
        state.targets = next;
        state.sequence = sequence;
        state.project_observation = project_observation;
        state.project_observed_at = Instant::now();
        *self
            .runtime
            .snapshot
            .write()
            .unwrap_or_else(std::sync::PoisonError::into_inner) = encoded;
        drop(state);

        if let Some((source, probe)) = replacement {
            workers.push(spawn_worker(
                source.id.clone(),
                Probe::Http {
                    probe,
                    fast_confirmation: source.fast_confirmation,
                },
                Duration::from_secs(source.interval_s),
                Duration::ZERO,
                sequence,
                self.runtime.clone(),
            ));
        }
        Ok(true)
    }

    pub(super) async fn test_http(
        &self,
        source: HttpSource,
    ) -> LiveResult<(ProbeResult, Option<&'static str>)> {
        let (result, _, reason) = self.prepare_http(&source)?.collect_with_status().await;
        Ok((result, reason))
    }
}

#[derive(Debug, Eq, PartialEq)]
enum NextPoll {
    Scheduled,
    ConfirmFailure,
}

impl NextPoll {
    fn delay(self, scheduled: Duration, fast_confirmation: bool) -> Duration {
        if self == Self::ConfirmFailure && fast_confirmation {
            scheduled.min(Duration::from_secs(5))
        } else {
            scheduled
        }
    }
}

impl Current {
    fn apply(
        &mut self,
        source_id: &str,
        worker_revision: u64,
        result: Check,
        generation: &str,
        snapshot: &RwLock<Published>,
    ) -> LiveResult<NextPoll> {
        let now = Instant::now();
        let unchanged = matches!(result, Check::Unchanged);
        let wall_time = OffsetDateTime::now_utc();
        let Some(index) = self
            .targets
            .iter()
            .position(|target| target.id == source_id && target.worker_revision == worker_revision)
        else {
            return Ok(NextPoll::Scheduled);
        };
        let previous = &self.targets[index];
        let mut next = previous.clone();
        next.accept(result, now, wall_time);
        let confirm = next.kind == "http"
            && previous.streak >= 0
            && next.streak == -1
            && next.incident.is_none();
        let project_observation = if !unchanged || next.last.is_some() {
            Some(
                self.project_observation
                    .checked_add(1)
                    .ok_or("project sequence exhausted")?,
            )
        } else {
            None
        };
        let published_at = snapshot
            .read()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .checked_at;
        let publish = !unchanged
            || previous.health != next.health
            || previous.collection != next.collection
            || self.targets.iter().enumerate().any(|(position, target)| {
                let updated = if position == index { &next } else { target };
                target.freshness(published_at) != updated.freshness(now)
            });
        let transition = match (&previous.incident, &next.incident) {
            (None, Some(incident)) => {
                if let Some(journal) = &self.journal {
                    history::open(
                        journal,
                        &history::Record {
                            id: incident.id.simple().to_string(),
                            source_id: next.id.clone(),
                            opened_at: incident.opened_at.format(&Rfc3339)?,
                            resolved_at: None,
                            resolution_reason: None,
                        },
                    )?;
                }
                Some("opened")
            }
            (Some(incident), None) => {
                if let Some(journal) = &self.journal {
                    history::resolve(
                        journal,
                        &incident.id.simple().to_string(),
                        &wall_time.format(&Rfc3339)?,
                    )?;
                }
                Some("recovered")
            }
            _ => None,
        };
        if let Some(transition) = transition {
            eprintln!("OpsGlyph incident {transition} for {}", next.id);
        }
        self.targets[index] = next;
        if let Some(project_observation) = project_observation {
            self.project_observation = project_observation;
            self.project_observed_at = now;
        }
        if !publish {
            return Ok(NextPoll::Scheduled);
        }
        let sequence = self.sequence + 1;
        let encoded = encode(&self.targets, generation, sequence)?;
        *snapshot
            .write()
            .unwrap_or_else(std::sync::PoisonError::into_inner) = encoded;
        self.sequence = sequence;
        Ok(if confirm {
            NextPoll::ConfirmFailure
        } else {
            NextPoll::Scheduled
        })
    }
}

impl Drop for Live {
    fn drop(&mut self) {
        for worker in self
            .workers
            .get_mut()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
        {
            worker.task.abort();
        }
    }
}

fn valid_source_fields(id: &str, name: &str, interval_s: u64) -> bool {
    !id.is_empty()
        && id.len() <= 64
        && id
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'-' | b'_' | b'.'))
        && !name.trim().is_empty()
        && name.len() <= 48
        && !name.chars().any(char::is_control)
        && (1..=300).contains(&interval_s)
}

fn safe_admin_url(value: &str) -> bool {
    reqwest::Url::parse(value).is_ok_and(|url| {
        url.query().is_none()
            && url.fragment().is_none()
            && url.username().is_empty()
            && url.password().is_none()
    })
}

fn spawn_worker(
    source_id: String,
    mut probe: Probe,
    interval: Duration,
    initial_delay: Duration,
    revision: u64,
    runtime: Arc<WorkerRuntime>,
) -> Worker {
    let (http_id, fast_confirmation) = match &probe {
        Probe::Http {
            fast_confirmation, ..
        } => (Some(source_id.clone()), *fast_confirmation),
        _ => (None, false),
    };
    let task = tokio::spawn(async move {
        sleep(initial_delay).await;
        loop {
            let Ok(permit) = runtime.slots.acquire().await else {
                break;
            };
            let (result, delay) = probe.collect(interval).await;
            drop(permit);
            let publication = runtime.clone();
            let id = source_id.clone();
            let update = tokio::task::spawn_blocking(move || {
                let mut state = publication
                    .current
                    .lock()
                    .unwrap_or_else(std::sync::PoisonError::into_inner);
                // A blocking completion may outlive its cancelled HTTP worker.
                state.apply(
                    &id,
                    revision,
                    result,
                    &publication.generation,
                    &publication.snapshot,
                )
            })
            .await;
            let next = match update {
                Ok(Ok(next)) => next,
                _ => {
                    eprintln!("OpsGlyph could not publish an observation");
                    NextPoll::Scheduled
                }
            };
            sleep(next.delay(delay, fast_confirmation)).await;
        }
    });
    Worker { http_id, task }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn http_attempts_follow_checks_independently_of_incidents_and_latency() {
        let start = Instant::now();
        let mut target = Target::pending("web".into(), "DEMO web".into(), "http", 15, 0);
        let wall = OffsetDateTime::now_utc();
        let details = |target: &Target, at| project_details(&[target], 1, at, 0).unwrap();
        assert!(details(&target, start)["http"].get("attempts").is_none());
        let expected = "SSFUFFSSU";
        for (index, status) in [200, 200, 503, 429, 503, 503, 200, 200, 401]
            .into_iter()
            .enumerate()
        {
            let result = match status {
                200 => Check::Observed {
                    verdict: Verdict::Good,
                    metrics: json!({"http_status": status, "latency_ms": index}),
                },
                503 => Check::Observed {
                    verdict: Verdict::Bad,
                    metrics: json!({"http_status": status}),
                },
                _ => Check::Unavailable,
            };
            let at = start + Duration::from_secs(index as u64 * 15);
            target.accept(result, at, wall);
            let detail = details(&target, at + Duration::from_secs(3));
            assert_eq!(
                detail["http"]["attempts"],
                json!({"outcomes": &expected[..=index], "age_s": 3})
            );
            if index == 6 {
                assert_eq!(detail["http"]["health"], "critical");
                assert_eq!(detail["open_incidents"], 1);
            }
        }
        assert_eq!(target.latency, [0, 1, 6, 7]);
        let later = start + Duration::from_secs(132);
        assert_eq!(details(&target, later)["http"]["attempts"]["age_s"], 12);
        assert_eq!(details(&target, later)["http"]["valid_for_s"], 0);
        assert!(target.as_json(later).unwrap().get("attempts").is_none());
        for _ in 0..16 {
            target.accept(Check::RateLimited, later, wall);
        }
        assert_eq!(
            details(&target, later)["http"]["attempts"]["outcomes"],
            format!("{}{}", &expected[1..], "U".repeat(16))
        );
        let expired = later + Duration::from_secs(90_000);
        assert_eq!(
            details(&target, expired)["http"]["attempts"]["age_s"],
            86_400
        );
    }

    #[test]
    fn http_attempts_belong_to_the_selected_source() {
        let now = Instant::now();
        let wall = OffsetDateTime::now_utc();
        let mut a = Target::pending("a".into(), "DEMO A".into(), "http", 15, 0);
        let mut b = Target::pending("b".into(), "DEMO B".into(), "http", 15, 0);
        let check = |verdict| Check::Observed {
            verdict,
            metrics: json!({}),
        };
        a.accept(check(Verdict::Good), now, wall);
        b.accept(check(Verdict::Bad), now, wall);
        let details = project_details(&[&a, &b], 2, now, 0).unwrap();
        assert_eq!(details["http"]["id"], "b");
        assert_eq!(details["http"]["attempts"]["outcomes"], "F");
        a.accept(check(Verdict::Unknown), now, wall);
        b.accept(check(Verdict::Good), now, wall);
        let details = project_details(&[&a, &b], 2, now, 0).unwrap();
        assert_eq!(details["http"]["id"], "a");
        assert_eq!(details["http"]["attempts"]["outcomes"], "SU");
    }

    #[test]
    fn fast_confirmation_only_follows_a_new_definitive_failure_outside_an_incident() {
        use NextPoll::{ConfirmFailure, Scheduled};
        let target = Target::pending("web".into(), "DEMO web".into(), "http", 60, 2);
        let snapshot = RwLock::new(encode(std::slice::from_ref(&target), "generation", 0).unwrap());
        let mut current = Current {
            targets: vec![target],
            journal: None,
            sequence: 0,
            project_observation: 0,
            project_observed_at: Instant::now(),
        };
        let observed = |verdict| Check::Observed {
            verdict,
            metrics: json!({}),
        };
        let bad = || observed(Verdict::Bad);
        let good = || observed(Verdict::Good);
        assert_eq!(
            current
                .apply("web", 1, bad(), "generation", &snapshot)
                .unwrap(),
            Scheduled
        );
        for (result, expected, incident) in [
            (bad(), ConfirmFailure, false),
            (good(), Scheduled, false),
            (bad(), ConfirmFailure, false),
            (Check::Unavailable, Scheduled, false),
            (bad(), ConfirmFailure, false),
            (observed(Verdict::Unknown), Scheduled, false),
            (bad(), ConfirmFailure, false),
            (bad(), Scheduled, true),
            (bad(), Scheduled, true),
            (Check::Unavailable, Scheduled, true),
            (bad(), Scheduled, true),
            (good(), Scheduled, true),
            (bad(), Scheduled, true),
            (good(), Scheduled, true),
            (good(), Scheduled, false),
            (bad(), ConfirmFailure, false),
        ] {
            let next = current
                .apply("web", 2, result, "generation", &snapshot)
                .unwrap();
            assert_eq!(next, expected);
            assert_eq!(current.targets[0].incident.is_some(), incident);
            assert_eq!(current.targets[0].ttl_s, 180);
        }
        for seconds in [1, 5, 6, 15, 60, 300] {
            let interval = Duration::from_secs(seconds);
            assert_eq!(Scheduled.delay(interval, true), interval);
            assert_eq!(ConfirmFailure.delay(interval, false), interval);
            assert_eq!(
                ConfirmFailure.delay(interval, true),
                Duration::from_secs(seconds.min(5))
            );
        }
    }

    #[tokio::test(start_paused = true)]
    async fn a_retired_worker_cannot_publish_into_a_reused_source_id() {
        let now = Instant::now();
        let target = Target::pending("web".into(), "Replacement".into(), "http", 30, 2);
        let snapshot = RwLock::new(encode(std::slice::from_ref(&target), "generation", 2).unwrap());
        let mut current = Current {
            targets: vec![target],
            journal: None,
            sequence: 2,
            project_observation: 2,
            project_observed_at: now,
        };
        let good = || Check::Observed {
            verdict: Verdict::Good,
            metrics: json!({"latency_ms": 15}),
        };
        current
            .apply("web", 1, good(), "generation", &snapshot)
            .unwrap();
        assert_eq!(current.sequence, 2);
        assert!(current.targets[0].last_success_at.is_none());
        current
            .apply("web", 2, good(), "generation", &snapshot)
            .unwrap();
        assert_eq!(current.sequence, 3);
        assert!(current.targets[0].last_success_at.is_some());
    }

    #[tokio::test(start_paused = true)]
    async fn project_details_keep_availability_delivery_and_incidents_with_their_owners() {
        let now = Instant::now();
        let wall_time = OffsetDateTime::now_utc();
        let target = |id: &str, name: &str, kind, ttl_s, verdict, metrics: Value| {
            let mut target = Target {
                id: id.into(),
                name: name.into(),
                kind,
                ttl_s,
                worker_revision: 0,
                health: Health::Unknown,
                streak: 0,
                collection: CollectionStatus::Pending,
                last: None,
                last_success_at: None,
                incident: None,
                latency: VecDeque::new(),
                attempts: None,
            };
            for _ in 0..2 {
                target.accept(
                    Check::Observed {
                        verdict,
                        metrics: metrics.clone(),
                    },
                    now,
                    wall_time,
                );
            }
            target
        };
        let targets = [
            target(
                "sky-http",
                "Sky API check",
                "http",
                30,
                Verdict::Good,
                json!({
                    "latency_ms":73, "http_status":200,
                }),
            ),
            target(
                "deploy",
                "release-demo.yml",
                "github",
                90,
                Verdict::Warn,
                json!({
                    "workflow": {
                        "status":"completed","conclusion":"failure","branch":"main",
                        "updated_at":"2026-12-11T09:00:00Z",
                        "url":"https://example.com/actions/runs/12"
                    }
                }),
            ),
            target(
                "harbor-http",
                "Harbor Web check",
                "http",
                60,
                Verdict::Bad,
                json!({
                    "http_status":503,
                }),
            ),
        ];
        let sky = serde_json::from_value(json!({
            "id":"sky","name":"Sky API","glyph":"pulse",
            "sources":[{"id":"sky-http","required":true},{"id":"deploy","required":false}],
        }))
        .unwrap();
        let harbor = serde_json::from_value(json!({
            "id":"harbor","name":"Harbor Web","glyph":"grid",
            "sources":[{"id":"harbor-http","required":true}],
        }))
        .unwrap();

        let first = project_summary(&sky, &targets, now, 0).unwrap();
        let second = project_summary(&harbor, &targets, now, 0).unwrap();
        assert_eq!(first["details"]["http"]["id"], "sky-http");
        assert_eq!(first["details"]["http"]["status"], 200);
        assert_eq!(first["health"], "ok");
        assert_eq!(first["details"]["fresh"], 2);
        assert_eq!(first["details"]["fresh_for_s"], 30);
        assert_eq!(
            first["details"]["delivery"]["workflow"]["conclusion"],
            "failure"
        );
        assert!(
            first["details"]["delivery"]["workflow"]
                .get("url")
                .is_none()
        );
        assert_eq!(first["details"]["open_incidents"], 0);
        assert_eq!(second["details"]["http"]["status"], 503);
        assert!(second["details"]["delivery"].is_null());
        assert_eq!(second["details"]["open_incidents"], 1);
        assert_eq!(second["details"]["incident"]["name"], "Harbor Web check");
        assert_eq!(second["details"]["incident"]["valid_for_s"], 60);
        assert_eq!(
            project_summary(&sky, &targets, now, 31).unwrap()["details"]["fresh"],
            1
        );
        assert_eq!(
            project_summary(&harbor, &targets, now, 61).unwrap()["details"]["open_incidents"],
            1
        );
        assert!(
            targets[0].as_json(now).unwrap()["metrics"]
                .get("http_status")
                .is_none()
        );
    }

    #[tokio::test(start_paused = true)]
    async fn projects_distinguish_optional_coverage_and_current_incidents() {
        let start = Instant::now();
        let observed_at = OffsetDateTime::now_utc();
        let mut good = Target {
            id: "required".into(),
            name: "Required API".into(),
            kind: "http",
            ttl_s: 30,
            worker_revision: 0,
            health: Health::Unknown,
            streak: 0,
            collection: CollectionStatus::Pending,
            last: None,
            last_success_at: None,
            incident: None,
            latency: VecDeque::new(),
            attempts: None,
        };
        good.accept(
            Check::Observed {
                verdict: Verdict::Good,
                metrics: json!({}),
            },
            start,
            observed_at,
        );
        let mut project: crate::projects::Project = serde_json::from_value(json!({
            "id": "test", "name": "Test", "glyph": "pulse",
            "sources": [{"id":"required","required":true},{"id":"optional","required":false}],
        }))
        .unwrap();
        let healthy = project_summary(&project, std::slice::from_ref(&good), start, 0).unwrap();
        assert_eq!(healthy["health"], "ok");
        assert_eq!(healthy["verified_required"], 1);
        assert_eq!(healthy["valid_for_s"], 30);
        let aged = project_summary(&project, std::slice::from_ref(&good), start, 31).unwrap();
        assert_eq!(aged["health"], "unknown");
        assert_eq!(aged["valid_for_s"], 0);
        project.sources[1].required = true;
        let incomplete = project_summary(&project, std::slice::from_ref(&good), start, 0).unwrap();
        assert_eq!(incomplete["health"], "unknown");
        assert_eq!(incomplete["source"], "optional");
        let mut broken = good.clone();
        broken.id = "optional".into();
        broken.name = "Broken endpoint".into();
        for _ in 0..2 {
            broken.accept(
                Check::Observed {
                    verdict: Verdict::Bad,
                    metrics: json!({}),
                },
                start,
                observed_at,
            );
        }
        broken.ttl_s = 90;
        let incident =
            project_summary(&project, &[good.clone(), broken.clone()], start, 0).unwrap();
        assert_eq!(incident["health"], "critical");
        assert_eq!(incident["valid_for_s"], 90);
        assert_eq!(incident["coverage_for_s"], 30);
        assert_eq!(incident["source"], "Broken endpoint");
        assert_eq!(incident["verified_required"], 2);

        let after_coverage_expiry =
            project_summary(&project, &[good.clone(), broken.clone()], start, 31).unwrap();
        assert_eq!(after_coverage_expiry["health"], "critical");
        assert_eq!(after_coverage_expiry["verified_required"], 1);

        good.health = Health::Critical;
        broken.health = Health::Warning;
        let targets = vec![good, broken];
        let legacy = encode(&targets, "late-test", 1).unwrap();
        let feed = Arc::new(Live {
            runtime: Arc::new(WorkerRuntime {
                snapshot: RwLock::new(legacy),
                current: Mutex::new(Current {
                    targets,
                    journal: None,
                    sequence: 1,
                    project_observation: 1,
                    project_observed_at: start,
                }),
                slots: Semaphore::new(4),
                generation: "late-test".into(),
            }),
            workers: Mutex::new(Vec::new()),
            approved: HashSet::new(),
            non_http_ids: HashSet::new(),
        });
        let document = crate::projects::Document {
            projects: vec![project],
        };
        let app = crate::device_router(crate::Feed::Live(feed.clone()), None);
        use axum::body::{Body, to_bytes};
        use axum::http::{Request, StatusCode, header};
        use tower::ServiceExt;
        let get = |etag: &str| {
            app.clone().oneshot(
                Request::get("/api/v1/device/snapshot")
                    .header(header::IF_NONE_MATCH, etag)
                    .body(Body::empty())
                    .unwrap(),
            )
        };
        let initial = get("\"none\"").await.unwrap();
        let tag = initial.headers()[header::ETAG].clone();
        let initial: Value = serde_json::from_slice(
            &to_bytes(initial.into_body(), crate::SNAPSHOT_LIMIT)
                .await
                .unwrap(),
        )
        .unwrap();
        assert_eq!(initial["summary"]["health"], "critical");
        tokio::time::advance(Duration::from_secs(31)).await;
        let expired = get(tag.to_str().unwrap()).await.unwrap();
        assert_eq!(expired.status(), StatusCode::OK);
        let changed = expired.headers()[header::ETAG].clone();
        assert_ne!(tag, changed);
        let body: Value = serde_json::from_slice(
            &to_bytes(expired.into_body(), crate::SNAPSHOT_LIMIT)
                .await
                .unwrap(),
        )
        .unwrap();
        assert_eq!(body["summary"]["health"], "warning");
        assert_eq!(body["summary"]["fresh"], 1);
        assert_eq!(body["sequence"], initial["sequence"]);
        assert_eq!(body["generated_at"], initial["generated_at"]);
        assert_eq!(
            get(changed.to_str().unwrap()).await.unwrap().status(),
            StatusCode::NOT_MODIFIED
        );
        feed.with_projected_snapshot(&document, |snapshot, items, _, age_s| {
            let aggregate: Value = serde_json::from_slice(&snapshot.body).unwrap();
            assert_eq!(aggregate["summary"]["health"], "warning");
            assert_eq!(age_s, 31);
            assert_eq!(items[0]["health"], "warning");
            assert_eq!(items[0]["source"], "Broken endpoint");
            assert_eq!(items[0]["valid_for_s"], 90);
            assert_eq!(items[0]["verified_required"], 1);
        })
        .unwrap();
        tokio::time::advance(Duration::from_secs(59)).await;
        feed.with_projected_snapshot(&document, |snapshot, items, _, age_s| {
            let aggregate: Value = serde_json::from_slice(&snapshot.body).unwrap();
            assert_eq!(aggregate["summary"]["health"], "unknown");
            assert_eq!(aggregate["summary"]["fresh"], 0);
            assert_eq!(aggregate["targets"][0]["freshness"], "stale");
            assert_eq!(age_s, 90);
            assert_eq!(items[0]["health"], "unknown");
            assert_eq!(items[0]["verified_required"], 0);
        })
        .unwrap();
    }

    #[tokio::test(start_paused = true)]
    async fn github_revalidation_keeps_cached_measurements_fresh() {
        let started_at = Instant::now();
        let observed_at = OffsetDateTime::now_utc();
        let mut target = Target {
            id: "github".into(),
            name: "Delivery".into(),
            kind: "github",
            ttl_s: 180,
            worker_revision: 0,
            health: Health::Unknown,
            streak: 0,
            collection: CollectionStatus::Pending,
            last: None,
            last_success_at: None,
            incident: None,
            latency: VecDeque::new(),
            attempts: None,
        };
        target.accept(
            Check::Observed {
                verdict: Verdict::Good,
                metrics: json!({"workflow": "cached"}),
            },
            started_at,
            observed_at,
        );
        let snapshot = RwLock::new(encode(std::slice::from_ref(&target), "generation", 1).unwrap());
        let mut state = Current {
            targets: vec![target],
            journal: None,
            sequence: 1,
            project_observation: 1,
            project_observed_at: started_at,
        };
        for _ in 0..4 {
            tokio::time::advance(Duration::from_secs(60)).await;
            state
                .apply("github", 0, Check::Unchanged, "generation", &snapshot)
                .unwrap();
        }
        assert_eq!(state.targets[0].freshness(Instant::now()), "fresh");
        assert_eq!(
            state.targets[0].last.as_ref().unwrap().wall_time,
            observed_at
        );
        assert_eq!(
            state.sequence, 1,
            "an unchanged fresh snapshot keeps its ETag"
        );
        assert_eq!(state.project_observation, 5);
        assert_eq!(state.project_observed_at, Instant::now());

        for (check, expected) in [
            (Check::Unavailable, "unavailable"),
            (Check::RateLimited, "rate_limited"),
        ] {
            state
                .apply("github", 0, check, "generation", &snapshot)
                .unwrap();
            assert!(matches!(state.targets[0].health, Health::Unknown));
            let target = state.targets[0].as_json(Instant::now()).unwrap();
            assert_eq!(target["metrics"]["collection_status"], expected);
            assert_eq!(target["metrics"]["workflow"], "cached");
        }
        state
            .apply("github", 0, Check::Unchanged, "generation", &snapshot)
            .unwrap();
        assert!(matches!(state.targets[0].health, Health::Ok));
        let target = state.targets[0].as_json(Instant::now()).unwrap();
        assert_eq!(target["metrics"]["collection_status"], "current");
        assert_eq!(
            state.targets[0].last.as_ref().unwrap().wall_time,
            observed_at
        );
    }
}
