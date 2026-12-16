use std::{env, ffi::c_void, fs, path::PathBuf};
use tauri::utils::config::WebviewInstallMode;

const BROWSER_FOLDER_VARIABLE: &str = "WEBVIEW2_BROWSER_EXECUTABLE_FOLDER";

/// Run before constructing Tauri's runtime or starting application worker threads.
/// The override is process-local and retained only after the loader accepts it.
pub fn configure_webview2_runtime(config: &mut tauri::Config) -> Result<(), String> {
    if let WebviewInstallMode::FixedRuntime { .. } = &config.bundle.windows.webview_install_mode {
        return Err("Bundled Fixed WebView2 runtimes are unsupported. Use Evergreen.".into());
    }

    let initial_error = match tauri::webview_version() {
        Ok(_) => return Ok(()),
        Err(error) => error.to_string(),
    };

    if let Some(folder) = env::var_os(BROWSER_FOLDER_VARIABLE) {
        return Err(format!(
            "WebView2 Runtime is unavailable at the explicitly configured \
             {BROWSER_FOLDER_VARIABLE}={}: {initial_error}. \
             Verify that this folder contains a WebView2 Runtime matching the \
             application architecture, or remove the override to use the installed runtime.",
            PathBuf::from(folder).display(),
        ));
    }
    for variable in ["WEBVIEW2_RELEASE_CHANNELS", "WEBVIEW2_CHANNEL_SEARCH_KIND"] {
        if env::var_os(variable).is_some() {
            return Err(format!(
                "WebView2 default discovery failed ({initial_error}) while {variable} is explicitly configured; \
                 the application will not override that administrator or process selection."
            ));
        }
    }
    if let Some(policy) = webview_policy_present()? {
        return Err(format!(
            "WebView2 default discovery failed ({initial_error}); the managed policy key \
             {policy} is present, so the application will not override administrator runtime selection."
        ));
    }

    let mut candidates = installed_runtime_candidates();
    candidates.sort_by(|left, right| right.0.cmp(&left.0).then_with(|| left.1.cmp(&right.1)));
    candidates.dedup();

    let mut last_failure = None;
    for (_, folder) in candidates {
        env::set_var(BROWSER_FOLDER_VARIABLE, &folder);
        match tauri::webview_version() {
            Ok(version) => {
                eprintln!(
                    "WebView2 default discovery failed ({initial_error}); \
                     using installed runtime {version} from {} for this process.",
                    folder.display(),
                );
                return Ok(());
            }
            Err(error) => last_failure = Some(format!("{}: {error}", folder.display())),
        }
    }
    env::remove_var(BROWSER_FOLDER_VARIABLE);

    let details = last_failure
        .map(|failure| format!(" The last installed-runtime probe also failed: {failure}."))
        .unwrap_or_default();
    Err(format!(
        "WebView2 Runtime could not be loaded: {initial_error}.{details} \
         Repair or install Microsoft Edge WebView2 Runtime for this application architecture, \
         or set {BROWSER_FOLDER_VARIABLE} to a complete compatible runtime folder."
    ))
}

/// Return the first managed WebView2 policy key found. A missing key is `None`;
/// an access failure is reported so fallback cannot silently bypass policy.
fn webview_policy_present() -> Result<Option<String>, String> {
    const KEY_QUERY_VALUE: u32 = 0x0001;
    const KEY_WOW64_64KEY: u32 = 0x0100;
    const KEY_WOW64_32KEY: u32 = 0x0200;
    const ERROR_FILE_NOT_FOUND: i32 = 2;
    const ERROR_PATH_NOT_FOUND: i32 = 3;
    let registry_path = r"Software\Policies\Microsoft\Edge\WebView2";
    let subkey = registry_path
        .encode_utf16()
        .chain(Some(0))
        .collect::<Vec<_>>();

    for (hive, predefined) in [("HKLM", 0x80000002u32), ("HKCU", 0x80000001u32)] {
        // Win32 predefined HKEY values are sign-extended pointer constants.
        let root = predefined as i32 as isize as *mut c_void;
        for (view, flag) in [("64", KEY_WOW64_64KEY), ("32", KEY_WOW64_32KEY)] {
            let mut key = std::ptr::null_mut();
            // SAFETY: subkey is NUL-terminated and output points to writable HKEY storage.
            let status = unsafe {
                RegOpenKeyExW(root, subkey.as_ptr(), 0, KEY_QUERY_VALUE | flag, &mut key)
            };
            match status {
                0 => {
                    // SAFETY: a successful open returned an owned registry handle.
                    unsafe { RegCloseKey(key) };
                    return Ok(Some(format!(r"{hive}\{registry_path} ({view}-bit view)")));
                }
                ERROR_FILE_NOT_FOUND | ERROR_PATH_NOT_FOUND => {}
                _ => {
                    return Err(format!(
                        "Cannot inspect managed WebView2 policy in {hive}\\{registry_path} ({view}-bit view): {}. \
                         Automatic runtime fallback is disabled until the policy can be checked.",
                        std::io::Error::from_raw_os_error(status),
                    ));
                }
            }
        }
    }
    Ok(None)
}

#[link(name = "advapi32")]
unsafe extern "system" {
    fn RegOpenKeyExW(
        key: *mut c_void,
        subkey: *const u16,
        options: u32,
        access: u32,
        result: *mut *mut c_void,
    ) -> i32;
    fn RegCloseKey(key: *mut c_void) -> i32;
}

fn installed_runtime_candidates() -> Vec<([u32; 4], PathBuf)> {
    let mut candidates = Vec::new();
    for variable in ["ProgramFiles(x86)", "ProgramFiles", "LOCALAPPDATA"] {
        let Some(root) = env::var_os(variable).map(PathBuf::from) else {
            continue;
        };
        if !root.is_absolute() {
            continue;
        }
        let root = root.join("Microsoft/EdgeWebView/Application");
        let Ok(entries) = fs::read_dir(root) else {
            continue;
        };
        for entry in entries.flatten() {
            let Some(version) = entry.file_name().to_str().and_then(parse_runtime_version) else {
                continue;
            };
            let folder = entry.path();
            if folder.is_dir()
                && folder.join("msedgewebview2.exe").is_file()
                && folder.join(browser_client_library()).is_file()
            {
                candidates.push((version, folder));
            }
        }
    }
    candidates
}

fn browser_client_library() -> &'static str {
    #[cfg(target_arch = "x86_64")]
    return "EBWebView/x64/EmbeddedBrowserWebView.dll";
    #[cfg(target_arch = "x86")]
    return "EBWebView/x86/EmbeddedBrowserWebView.dll";
    #[cfg(target_arch = "aarch64")]
    return "EBWebView/arm64/EmbeddedBrowserWebView.dll";
    #[cfg(not(any(target_arch = "x86_64", target_arch = "x86", target_arch = "aarch64")))]
    return "EBWebView/unsupported-architecture/EmbeddedBrowserWebView.dll";
}

fn parse_runtime_version(name: &str) -> Option<[u32; 4]> {
    let mut parts = name.split('.');
    let mut version = [0; 4];
    for value in &mut version {
        let part = parts.next()?;
        if part.is_empty() || !part.bytes().all(|byte| byte.is_ascii_digit()) {
            return None;
        }
        *value = part.parse().ok()?;
    }
    parts.next().is_none().then_some(version)
}

#[cfg(test)]
mod tests {
    use super::parse_runtime_version;

    #[test]
    fn installed_versions_sort_numerically_with_newest_first() {
        let mut versions = ["99.0.9999.99", "152.0.9.0", "152.0.10.0", "100.0.1.0"]
            .map(|name| (parse_runtime_version(name).unwrap(), name));
        versions.sort_by(|left, right| right.0.cmp(&left.0));
        assert_eq!(
            versions.map(|(_, name)| name),
            ["152.0.10.0", "152.0.9.0", "100.0.1.0", "99.0.9999.99"],
        );
    }

    #[test]
    fn only_four_numeric_version_components_are_accepted() {
        for name in [
            "SetupMetrics",
            "",
            "152.0.1",
            "152.0.1.2.3",
            "152..1.2",
            "152.0.1.",
            "152.0.1.2-beta",
            "+152.0.1.2",
            " 152.0.1.2",
            "152.0.1.2 ",
            "152.0.1/2",
            "4294967296.0.1.2",
            "１５２.0.1.2",
        ] {
            assert!(parse_runtime_version(name).is_none(), "accepted {name:?}");
        }
    }
}
