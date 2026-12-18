use super::*;
#[test]
fn configuration_cannot_escape_runtime_root() {
    let root = tempfile::tempdir().unwrap();
    let state = RuntimeState::new(root.path().into(), "unused.exe".into(), None);
    for name in [
        "../outside",
        "cuda-../../outside",
        "cuda-not-a-uuid",
        "C:\\outside",
    ] {
        fs::write(
            state.config_path(),
            serde_json::to_vec(&Configuration {
                directory_name: name.into(),
            })
            .unwrap(),
        )
        .unwrap();
        assert!(state.configured_directory().is_err());
    }
    let id = uuid::Uuid::now_v7();
    state
        .save_configuration(&Configuration {
            directory_name: format!("cuda-{id}"),
        })
        .unwrap();
    assert_eq!(
        state.configured_directory().unwrap(),
        Some(state.root().join(format!("cuda-{id}")))
    );
    state.use_bundled().unwrap();
    assert!(state.configured_directory().unwrap().is_none());
}

#[test]
#[cfg(not(target_os = "linux"))]
fn runtime_rejects_missing_and_wrong_architecture_libraries() {
    let root = tempfile::tempdir().unwrap();
    assert!(validate_directory(root.path()).is_err());
    let mut pe = vec![0; 70];
    pe[..2].copy_from_slice(b"MZ");
    pe[60..64].copy_from_slice(&64u32.to_le_bytes());
    pe[64..68].copy_from_slice(b"PE\0\0");
    pe[68..70].copy_from_slice(&[0x64, 0x86]);
    for name in REQUIRED {
        fs::write(root.path().join(name), &pe).unwrap();
    }
    validate_directory(root.path()).unwrap();
    pe[68..70].copy_from_slice(&[0x4c, 0x01]);
    fs::write(root.path().join("cudnn64_9.dll"), &pe).unwrap();
    assert!(validate_directory(root.path()).unwrap_err().contains("x64"));
}

#[test]
#[cfg(target_os = "linux")]
fn linux_runtime_validates_architecture_and_materializes_internal_links() {
    use std::os::unix::fs::symlink;
    let root = tempfile::tempdir().unwrap();
    assert!(validate_directory(root.path()).is_err());
    let mut elf = [0u8; 20];
    elf[..7].copy_from_slice(b"\x7fELF\x02\x01\x01");
    elf[16..20].copy_from_slice(&[3, 0, 62, 0]);
    let target = root.path().join("libonnxruntime.so.1.27.1");
    fs::write(&target, elf).unwrap();
    symlink(target.file_name().unwrap(), root.path().join(REQUIRED[0])).unwrap();
    for name in &REQUIRED[1..] {
        fs::write(root.path().join(name), elf).unwrap();
    }
    validate_directory(root.path()).unwrap();
    assert_eq!(
        library_source(root.path(), &root.path().join(REQUIRED[0])).unwrap(),
        target
    );
    elf[18] = 183; // AArch64 is not compatible with the x86_64 sidecar.
    fs::write(&target, elf).unwrap();
    assert!(validate_directory(root.path()).unwrap_err().contains("x64"));
    let outside = tempfile::NamedTempFile::new().unwrap();
    fs::remove_file(root.path().join(REQUIRED[0])).unwrap();
    symlink(outside.path(), root.path().join(REQUIRED[0])).unwrap();
    assert!(library_source(root.path(), &root.path().join(REQUIRED[0])).is_err());
}

#[test]
#[cfg(target_os = "linux")]
fn rejected_import_preserves_previous_configuration() {
    let data = tempfile::tempdir().unwrap();
    let source = tempfile::tempdir().unwrap();
    let state = RuntimeState::new(data.path().into(), "unused".into(), None);
    state
        .save_configuration(&Configuration {
            directory_name: format!("cuda-{}", uuid::Uuid::now_v7()),
        })
        .unwrap();
    let before = fs::read(state.config_path()).unwrap();
    assert!(state.install(source.path()).is_err());
    assert_eq!(fs::read(state.config_path()).unwrap(), before);
}

#[test]
#[ignore = "requires ALICE_TEST_CUDA_SOURCE and ALICE_TEST_SIDECAR on a Linux NVIDIA host"]
#[cfg(target_os = "linux")]
fn real_linux_cuda_import_restart_and_restore() {
    let source = PathBuf::from(std::env::var_os("ALICE_TEST_CUDA_SOURCE").expect("CUDA source"));
    let sidecar = PathBuf::from(std::env::var_os("ALICE_TEST_SIDECAR").expect("built sidecar"));
    let data = tempfile::tempdir().unwrap();
    let state = RuntimeState::new(data.path().into(), sidecar.clone(), None);
    let installed = state.install(&source).unwrap();
    assert!(installed.configured && installed.restart_required && !installed.active);
    let directory = installed.directory.unwrap();
    for name in REQUIRED {
        assert!(fs::symlink_metadata(directory.join(name))
            .unwrap()
            .is_file());
    }
    let restarted = RuntimeState::new(data.path().into(), sidecar, None);
    restarted.prepare_startup();
    assert!(restarted.status().active, "{:?}", restarted.status().error);
    assert!(!restarted.status().restart_required);
    if let (Some(repository), Some(image)) = (
        std::env::var_os("ALICE_TEST_MODEL_REPOSITORY"),
        std::env::var_os("ALICE_TEST_IMAGE"),
    ) {
        let (send, receive) = std::sync::mpsc::channel();
        let mut command = std::process::Command::new(restarted.sidecar());
        command
            .arg("--stdio")
            .arg("--database")
            .arg(data.path().join("inference.sqlite3"))
            .arg("--model-repository")
            .arg(repository)
            .env("TAGGER_MODEL_ROOT", data.path().join("models"))
            .env("XDG_CACHE_HOME", data.path().join("cache"))
            .env("LD_LIBRARY_PATH", &directory);
        let backend = super::super::BackendProcess::spawn(command, move |event| {
            let _ = send.send(event);
        })
        .unwrap();
        let request = |method, params: serde_json::Value| {
            backend
                .request_with_timeout(
                    method,
                    params.as_object().unwrap().clone(),
                    Some(std::time::Duration::from_secs(60)),
                )
                .unwrap()
        };
        let models = request("models.list", serde_json::json!({}));
        let imported = request(
            "images.importFiles",
            serde_json::json!({
                "schemaVersion": 1, "importedAt": 1000, "paths": [PathBuf::from(image)]
            }),
        );
        let job = request(
            "inference.create",
            serde_json::json!({
                "schemaVersion": 1, "id": uuid::Uuid::now_v7().to_string(),
                "imageIds": [imported["items"][0]["imageId"]],
                "modelId": models["models"][0]["modelId"],
                "revision": models["models"][0]["revision"],
                "backend": "onnxCuda", "createdAt": 1001
            }),
        );
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(120);
        loop {
            let event = receive
                .recv_timeout(deadline.saturating_duration_since(std::time::Instant::now()))
                .unwrap();
            if event.event == "job.updated" && event.data.get("id") == Some(&job["job"]["id"]) {
                let status = event.data["status"].as_str().unwrap();
                assert!(
                    !matches!(status, "failed" | "cancelled"),
                    "{:?}",
                    event.data
                );
                if status == "succeeded" {
                    assert_eq!(event.data["payload"]["selectedBackend"], "onnxCuda");
                    println!("Imported runtime GPU inference: {}", event.data["payload"]);
                    break;
                }
            }
        }
    }
    let invalid = tempfile::tempdir().unwrap();
    let previous = fs::read(restarted.config_path()).unwrap();
    assert!(restarted.install(invalid.path()).is_err());
    assert_eq!(fs::read(restarted.config_path()).unwrap(), previous);
    fs::remove_file(directory.join(REQUIRED[2])).unwrap();
    restarted.prepare_startup();
    assert!(!restarted.status().active);
    assert!(restarted.status().error.is_some());
    restarted.use_bundled().unwrap();
    restarted.prepare_startup();
    assert!(!restarted.status().configured && !restarted.status().active);
    assert!(restarted.status().error.is_none());
}

#[test]
fn cleanup_unused_runtimes_reclaims_only_stale_cuda_directories() {
    let data = tempfile::tempdir().unwrap();
    let state = RuntimeState::new(data.path().into(), "unused".into(), None);
    let root = state.root();
    let stale = root.join(format!("cuda-{}", uuid::Uuid::now_v7()));
    let active = root.join(format!("cuda-{}", uuid::Uuid::now_v7()));
    let configured = root.join(format!("cuda-{}", uuid::Uuid::now_v7()));
    let unrelated = root.join("keep-other");
    for dir in [&stale, &active, &configured, &unrelated] {
        fs::create_dir_all(dir).unwrap();
    }
    *state.active_directory.write().unwrap() = Some(active.clone());
    state
        .save_configuration(&Configuration {
            directory_name: configured.file_name().unwrap().to_string_lossy().into(),
        })
        .unwrap();
    let removed = state.cleanup_unused_runtimes();
    assert_eq!(removed, 1);
    assert!(!stale.exists());
    assert!(active.exists());
    assert!(configured.exists());
    assert!(unrelated.exists());
}

#[test]
fn find_runtime_directory_discovers_nested_zip_archive() {
    use std::io::Write;
    let root = tempfile::tempdir().unwrap();
    let zip_path = root.path().join("ort-gpu.zip");
    {
        let file = fs::File::create(&zip_path).unwrap();
        let mut writer = zip::ZipWriter::new(file);
        let options = zip::write::SimpleFileOptions::default();
        for name in REQUIRED {
            writer
                .start_file(format!("onnxruntime-gpu/lib/{name}"), options)
                .unwrap();
            writer.write_all(b"placeholder").unwrap();
        }
        writer.finish().unwrap();
    }
    let extracted = extract_runtime_archive(root.path(), &zip_path).unwrap();
    let found = find_runtime_directory(extracted.path(), 3).unwrap();
    assert!(found.ends_with("onnxruntime-gpu/lib") || found.ends_with("onnxruntime-gpu\\lib"));
}

#[test]
#[cfg(target_os = "windows")]
fn windows_disables_manual_cuda_import() {
    let data = tempfile::tempdir().unwrap();
    let source = tempfile::tempdir().unwrap();
    let state = RuntimeState::new(data.path().into(), "unused.exe".into(), None);
    let status = state.status();
    assert_eq!(status.platform, "windows");
    assert!(!status.supported);
    assert!(state
        .install(source.path())
        .unwrap_err()
        .contains("Windows ML"));
}
