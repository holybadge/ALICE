use std::process::Command;

use serde::{Deserialize, Serialize};

pub(crate) const REPOSITORY_URL: &str = "https://github.com/holybadge/ALICE";
pub(crate) const RELEASES_URL: &str = "https://github.com/holybadge/ALICE/releases";
const LATEST_RELEASE_API_URL: &str = "https://api.github.com/repos/holybadge/ALICE/releases/latest";

#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub(crate) struct UpdateCheckResult {
    pub(crate) current_version: String,
    pub(crate) latest_version: Option<String>,
    pub(crate) update_available: bool,
    pub(crate) release_url: String,
    pub(crate) release_name: Option<String>,
    pub(crate) published_at: Option<String>,
    pub(crate) status: String,
}

#[derive(Debug, Deserialize)]
struct GitHubLatestRelease {
    tag_name: String,
    html_url: Option<String>,
    name: Option<String>,
    published_at: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct ParsedVersion {
    major: u64,
    minor: u64,
    patch: u64,
    prerelease: Option<String>,
}

fn parse_semver(raw: &str) -> Option<ParsedVersion> {
    let trimmed = raw
        .trim()
        .strip_prefix('v')
        .or_else(|| raw.trim().strip_prefix('V'))
        .unwrap_or(raw.trim());
    let without_build = trimmed.split('+').next().unwrap_or(trimmed);
    let (core, prerelease) = match without_build.split_once('-') {
        Some((core, pre)) if !pre.is_empty() => (core, Some(pre.to_string())),
        _ => (without_build, None),
    };
    let mut parts = core.split('.');
    let major = parts.next()?.parse::<u64>().ok()?;
    let minor = parts.next().unwrap_or("0").parse::<u64>().ok()?;
    let patch = parts.next().unwrap_or("0").parse::<u64>().ok()?;
    if parts.next().is_some() {
        return None;
    }
    Some(ParsedVersion {
        major,
        minor,
        patch,
        prerelease,
    })
}

pub(crate) fn is_newer_version(current: &str, latest: &str) -> bool {
    let (Some(cur), Some(lat)) = (parse_semver(current), parse_semver(latest)) else {
        return false;
    };
    match (lat.major, lat.minor, lat.patch).cmp(&(cur.major, cur.minor, cur.patch)) {
        std::cmp::Ordering::Greater => true,
        std::cmp::Ordering::Less => false,
        std::cmp::Ordering::Equal => match (&cur.prerelease, &lat.prerelease) {
            (Some(_), None) => true,
            (None, Some(_)) => false,
            (Some(c), Some(l)) => l > c,
            (None, None) => false,
        },
    }
}

fn build_curl_command(current_version: &str) -> Command {
    #[cfg(target_os = "windows")]
    let mut command = {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        let mut cmd = Command::new("curl.exe");
        cmd.creation_flags(CREATE_NO_WINDOW);
        cmd
    };
    #[cfg(not(target_os = "windows"))]
    let mut command = Command::new("curl");

    command
        .arg("--silent")
        .arg("--show-error")
        .arg("--location")
        .arg("--max-time")
        .arg("10")
        .arg("--proto")
        .arg("=https")
        .arg("--header")
        .arg("Accept: application/vnd.github+json")
        .arg("--header")
        .arg(format!("User-Agent: ALICE/{current_version}"))
        .arg("--write-out")
        .arg("\n%{http_code}")
        .arg(LATEST_RELEASE_API_URL);
    command
}

fn parse_curl_response(current_version: &str, stdout: &str) -> Result<UpdateCheckResult, String> {
    let trimmed = stdout.trim_end_matches(['\r', '\n']);
    let (body, status_str) = trimmed
        .rsplit_once('\n')
        .ok_or_else(|| "unexpected empty response while checking for updates".to_string())?;
    let status_code = status_str.trim().parse::<u16>().map_err(|_| {
        format!(
            "invalid HTTP status from update check: {}",
            status_str.trim()
        )
    })?;

    if status_code == 404 {
        return Ok(UpdateCheckResult {
            current_version: current_version.to_string(),
            latest_version: None,
            update_available: false,
            release_url: RELEASES_URL.to_string(),
            release_name: None,
            published_at: None,
            status: "no_releases".into(),
        });
    }
    if !(200..300).contains(&status_code) {
        return Err(format!(
            "GitHub Releases returned HTTP {status_code}; please try again later"
        ));
    }

    let release: GitHubLatestRelease = serde_json::from_str(body)
        .map_err(|error| format!("failed to parse GitHub release metadata: {error}"))?;
    let normalized_latest = release
        .tag_name
        .trim()
        .strip_prefix('v')
        .or_else(|| release.tag_name.trim().strip_prefix('V'))
        .unwrap_or(release.tag_name.trim())
        .to_string();
    let update_available = is_newer_version(current_version, &normalized_latest);
    Ok(UpdateCheckResult {
        current_version: current_version.to_string(),
        latest_version: Some(normalized_latest),
        update_available,
        release_url: release
            .html_url
            .filter(|url| url.starts_with(REPOSITORY_URL))
            .unwrap_or_else(|| RELEASES_URL.to_string()),
        release_name: release.name.filter(|name| !name.trim().is_empty()),
        published_at: release.published_at,
        status: if update_available {
            "update_available".into()
        } else {
            "up_to_date".into()
        },
    })
}

pub(crate) fn check_latest_release(current_version: &str) -> Result<UpdateCheckResult, String> {
    let output = build_curl_command(current_version)
        .output()
        .map_err(|error| format!("failed to launch curl for update check: {error}"))?;
    if !output.status.success() {
        let stderr = String::from_utf8_lossy(&output.stderr).trim().to_string();
        return Err(if stderr.is_empty() {
            "network request failed while checking for updates".into()
        } else {
            format!("network request failed: {stderr}")
        });
    }
    let stdout = String::from_utf8_lossy(&output.stdout);
    parse_curl_response(current_version, &stdout)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn semver_comparison_handles_stable_and_prerelease() {
        assert!(is_newer_version("0.2.1", "0.2.2"));
        assert!(is_newer_version("0.2.1", "v0.3.0"));
        assert!(is_newer_version("0.3.0-rc.1", "0.3.0"));
        assert!(!is_newer_version("0.3.0", "0.3.0-rc.1"));
        assert!(!is_newer_version("0.2.1", "0.2.1"));
        assert!(!is_newer_version("0.3.0", "0.2.9"));
    }

    #[test]
    fn parse_curl_response_handles_update_available() {
        let raw = r#"{"tag_name":"v0.3.0","html_url":"https://github.com/holybadge/ALICE/releases/tag/v0.3.0","name":"ALICE 0.3.0","published_at":"2026-12-20T00:00:00Z"}
200"#;
        let result = parse_curl_response("0.2.1", raw).expect("parse 200");
        assert!(result.update_available);
        assert_eq!(result.status, "update_available");
        assert_eq!(result.latest_version.as_deref(), Some("0.3.0"));
        assert_eq!(
            result.release_url,
            "https://github.com/holybadge/ALICE/releases/tag/v0.3.0"
        );
    }

    #[test]
    fn parse_curl_response_handles_404_no_releases() {
        let raw = "{\"message\":\"Not Found\"}\n404";
        let result = parse_curl_response("0.2.1", raw).expect("parse 404");
        assert!(!result.update_available);
        assert_eq!(result.status, "no_releases");
        assert_eq!(result.latest_version, None);
    }

    #[test]
    fn parse_curl_response_rejects_untrusted_release_url() {
        let raw = r#"{"tag_name":"v0.3.0","html_url":"https://evil.example/download"}
200"#;
        let result = parse_curl_response("0.2.1", raw).expect("parse 200");
        assert_eq!(result.release_url, RELEASES_URL);
    }
}
