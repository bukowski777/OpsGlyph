use std::error::Error;
use std::path::{Path, PathBuf};
use std::thread;

use sysinfo::{
    CpuRefreshKind, DiskRefreshKind, Disks, MINIMUM_CPU_UPDATE_INTERVAL, MemoryRefreshKind,
    RefreshKind, System,
};

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct HostReading {
    pub cpu_pct: Option<f32>,
    pub ram_pct: Option<f32>,
    pub disk_pct: Option<f32>,
    pub uptime_s: u64,
}

pub struct HostProbe {
    mount: PathBuf,
    system: System,
    disks: Disks,
}

impl HostProbe {
    pub fn new(mount: PathBuf) -> Result<Self, Box<dyn Error + Send + Sync>> {
        let mount = mount.canonicalize()?;
        let refreshes = RefreshKind::nothing()
            .with_cpu(CpuRefreshKind::nothing().with_usage())
            .with_memory(MemoryRefreshKind::nothing().with_ram());
        let mut system = System::new_with_specifics(refreshes)?;
        let disks =
            Disks::new_with_refreshed_list_specifics(DiskRefreshKind::nothing().with_storage())?;
        if relevant_disk(&disks, &mount).is_none() {
            return Err(format!("no mounted filesystem contains {}", mount.display()).into());
        }

        thread::sleep(MINIMUM_CPU_UPDATE_INTERVAL);
        system.refresh_cpu_usage();

        Ok(Self {
            mount,
            system,
            disks,
        })
    }

    pub fn sample(&mut self) -> Option<HostReading> {
        self.system.refresh_cpu_usage();
        self.system
            .refresh_memory_specifics(MemoryRefreshKind::nothing().with_ram());
        self.disks
            .refresh_specifics(true, DiskRefreshKind::nothing().with_storage());

        let uptime_s = System::uptime().ok()?;
        let cpu_pct = (!self.system.cpus().is_empty())
            .then(|| finite_percent(self.system.global_cpu_usage()))
            .flatten();
        let ram_pct = ratio_percent(self.system.used_memory(), self.system.total_memory());
        let disk_pct = relevant_disk(&self.disks, &self.mount).and_then(|disk| {
            ratio_percent(
                disk.total_space().saturating_sub(disk.available_space()),
                disk.total_space(),
            )
        });

        Some(HostReading {
            cpu_pct,
            ram_pct,
            disk_pct,
            uptime_s,
        })
    }
}

fn relevant_disk<'a>(disks: &'a Disks, mount: &Path) -> Option<&'a sysinfo::Disk> {
    disks
        .iter()
        .filter(|disk| mount.starts_with(disk.mount_point()))
        .max_by_key(|disk| disk.mount_point().components().count())
}

fn ratio_percent(used: u64, total: u64) -> Option<f32> {
    (total > 0).then(|| (used.min(total) as f64 * 100.0 / total as f64) as f32)
}

fn finite_percent(value: f32) -> Option<f32> {
    value.is_finite().then(|| value.clamp(0.0, 100.0))
}

#[cfg(test)]
mod tests {
    use std::path::PathBuf;

    use super::{HostProbe, finite_percent, ratio_percent};

    #[test]
    fn missing_denominator_is_not_reported_as_zero() {
        assert_eq!(ratio_percent(0, 0), None);
        assert_eq!(ratio_percent(25, 100), Some(25.0));
    }

    #[test]
    fn invalid_cpu_values_are_absent_and_valid_values_are_bounded() {
        assert_eq!(finite_percent(f32::NAN), None);
        assert_eq!(finite_percent(101.0), Some(100.0));
    }

    #[cfg(any(target_os = "linux", target_os = "macos"))]
    #[test]
    fn initializes_the_current_host_mount() {
        let mut probe = HostProbe::new(PathBuf::from("/")).unwrap();
        if let Some(reading) = probe.sample() {
            assert!(reading.uptime_s > 0);
            for percentage in [reading.cpu_pct, reading.ram_pct, reading.disk_pct]
                .into_iter()
                .flatten()
            {
                assert!((0.0..=100.0).contains(&percentage));
            }
            assert!(reading.ram_pct.is_some());
            assert!(reading.disk_pct.is_some());
        }
    }
}
