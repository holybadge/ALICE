use super::*;
use std::io::Cursor;

const FIRST_ID: &str = "019b33f9-9b7d-7000-8000-000000000001";
const SECOND_ID: &str = "019b33f9-9b7d-7000-8000-000000000002";

fn png_bytes() -> Vec<u8> {
    let pixels = image::RgbaImage::from_pixel(2, 2, image::Rgba([30, 80, 150, 255]));
    let mut output = Cursor::new(Vec::new());
    image::DynamicImage::ImageRgba8(pixels)
        .write_to(&mut output, image::ImageFormat::Png)
        .expect("test PNG should encode");
    output.into_inner()
}

fn original_item(id: &str, bytes: &[u8]) -> Value {
    json!({
        "imageId": id,
        "archivePath": format!("originals/{id}.png"),
        "archiveSize": bytes.len(),
        "archiveSha256": format!("{:x}", Sha256::digest(bytes))
    })
}

fn manifest(images: Vec<Value>) -> Value {
    json!({"format": FORMAT, "version": PACK_VERSION_V2, "exportedAt": 1, "images": images})
}

fn write_pack(path: &Path, manifest: Value, entries: &[(&str, &[u8])]) {
    let file = File::create(path).expect("test pack should be created");
    let mut archive = ZipWriter::new(file);
    let options = SimpleFileOptions::default().compression_method(CompressionMethod::Deflated);
    for (name, bytes) in entries {
        archive
            .start_file(*name, options)
            .expect("test entry should start");
        archive.write_all(bytes).expect("test entry should write");
    }
    archive
        .start_file("manifest.json", options)
        .expect("manifest should start");
    archive
        .write_all(&serde_json::to_vec(&manifest).expect("manifest should encode"))
        .expect("manifest should write");
    archive.finish().expect("test pack should finish");
}

fn assert_rejected(manifest: Value, entries: &[(&str, &[u8])], error_fragment: &str) {
    let root = tempfile::tempdir().expect("test root should exist");
    let pack = root.path().join("invalid.taggerpack");
    let imports = root.path().join("imports");
    std::fs::create_dir(&imports).expect("import parent should exist");
    let extracted = imports.join("catalog");
    write_pack(&pack, manifest, entries);
    let error = read_manifest(&pack, &extracted).expect_err("invalid pack should be rejected");
    assert!(error.contains(error_fragment), "unexpected error: {error}");
    assert!(!extracted.exists(), "failed import published originals");
    assert_eq!(
        std::fs::read_dir(&imports)
            .expect("import parent should exist")
            .count(),
        0,
        "failed import left staged originals"
    );
    assert_eq!(
        std::fs::read_dir(root.path())
            .expect("test root should exist")
            .count(),
        2,
        "failed import wrote outside its extraction destination"
    );
}

#[test]
fn archive_paths_are_platform_independently_safe() {
    assert_eq!(
        safe_archive_path("originals/image.png"),
        Some(PathBuf::from("originals/image.png"))
    );
    for unsafe_path in [
        "../image.png",
        "originals/../image.png",
        "originals\\..\\image.png",
        "/originals/image.png",
        "\\originals\\image.png",
        "C:/originals/image.png",
        "originals//image.png",
        "originals/./image.png",
        "originals/image.png:stream",
    ] {
        assert!(
            safe_archive_path(unsafe_path).is_none(),
            "accepted unsafe path {unsafe_path}"
        );
    }
}

#[test]
fn duplicate_content_hash_mapping_keeps_catalog_order() {
    let root = tempfile::tempdir().expect("test root should exist");
    let bytes = png_bytes();
    let first = root.path().join("first.png");
    let second = root.path().join("second.png");
    std::fs::write(&first, &bytes).expect("first image should exist");
    std::fs::write(&second, &bytes).expect("second image should exist");
    let images = vec![
        json!({"imageId": FIRST_ID, "path": first}),
        json!({"imageId": SECOND_ID, "path": second}),
    ];
    let hash = format!("{:x}", Sha256::digest(&bytes));
    assert_eq!(
        hash_existing_images(&images).get(&hash),
        Some(&FIRST_ID.to_owned())
    );
}

#[test]
fn taggerpack_manifest_and_original_round_trip() {
    let root = tempfile::tempdir().expect("test root should exist");
    let original = root.path().join("private-source.PNG");
    let bytes = png_bytes();
    std::fs::write(&original, &bytes).expect("original should exist");
    let pack = root.path().join("valid.taggerpack");
    std::fs::write(&pack, b"previous export").expect("previous export should exist");
    write_taggerpack(
        &pack,
        vec![json!({
            "imageId": FIRST_ID,
            "path": original,
            "displayName": "My image",
            "favorite": true,
            "rating": 4,
            "note": "portable metadata",
            "tags": ["landscape"]
        })],
        42,
        true,
        |id| {
            assert_eq!(id, FIRST_ID);
            Ok(original.clone())
        },
    )
    .expect("production writer should export PNG");
    let extracted = root.path().join("extracted");
    let (manifest, sources) = read_manifest(&pack, &extracted).expect("export should import");
    let digest = format!("{:x}", Sha256::digest(&bytes));
    assert_eq!(manifest.version, 3);
    assert_eq!(manifest.exported_at, 42);
    assert_eq!(manifest.images.len(), 1);
    let item = &manifest.images[0];
    assert!(
        item.get("path").is_none(),
        "private source path leaked into manifest"
    );
    assert!(
        item.get("imageId").is_none(),
        "source library UUID leaked into v3 manifest"
    );
    assert_eq!(item["archivePath"], format!("originals/{digest}.png"));
    assert_eq!(item["archiveSize"], bytes.len() as u64);
    assert_eq!(item["archiveSha256"], digest);
    assert_eq!(item["contentSha256"], digest);
    assert_eq!(item["note"], "portable metadata");
    assert_eq!(item["tags"], json!(["landscape"]));
    assert_eq!(sources, vec![extracted.join(format!("{digest}.png"))]);
    assert_eq!(
        std::fs::read(&sources[0]).expect("original should exist"),
        bytes
    );
}

#[test]
fn metadata_only_pack_skips_missing_source_and_exports_remaining_records() {
    let root = tempfile::tempdir().expect("test root should exist");
    let original = root.path().join("private-photo.png");
    let bytes = png_bytes();
    std::fs::write(&original, &bytes).expect("source should exist");
    let pack = root.path().join("metadata.taggerpack");
    let result = write_taggerpack(
        &pack,
        vec![
            json!({
                "imageId": FIRST_ID, "path": root.path().join("missing.png"),
                "displayName": "缺失原图.png", "tags": ["skip"]
            }),
            json!({"imageId": SECOND_ID, "path": original, "tags": ["sky"]}),
        ],
        1,
        false,
        |_| panic!("metadata export must not resolve originals"),
    )
    .expect("metadata export should continue after a missing original");
    assert_eq!(result.image_count, 1);
    assert_eq!(result.failed_count, 1);
    assert_eq!(result.failures.len(), 1);
    assert_eq!(result.failures[0].record_number, 1);
    assert_eq!(result.failures[0].display_name, "缺失原图.png");
    assert_eq!(result.failures[0].code, "original_unreadable");
    let extracted = root.path().join("not-created/catalog");
    let (manifest, sources) = read_manifest(&pack, &extracted).expect("metadata should import");
    assert_eq!(sources, vec![PathBuf::new()]);
    assert_eq!(manifest.images.len(), 1);
    assert_eq!(manifest.images[0]["tags"], json!(["sky"]));
    assert!(manifest.images[0].get("path").is_none());
    assert!(manifest.images[0].get("archivePath").is_none());
    assert_eq!(
        manifest.images[0]["contentSha256"],
        format!("{:x}", Sha256::digest(&bytes))
    );
    assert!(!extracted.parent().expect("extraction parent").exists());
}

#[test]
fn metadata_only_export_preserves_destination_when_all_sources_are_unreadable() {
    let root = tempfile::tempdir().expect("test root should exist");
    let pack = root.path().join("metadata.taggerpack");
    let previous = b"previous export";
    std::fs::write(&pack, previous).expect("previous export should exist");
    let missing = root.path().join("missing-photo.png");
    let error = write_taggerpack(
        &pack,
        vec![
            json!({"imageId": FIRST_ID, "path": missing, "displayName": "missing-photo.png"}),
            json!({"imageId": SECOND_ID, "displayName": "no-path.png"}),
        ],
        1,
        false,
        |_| panic!("metadata export must not resolve originals"),
    )
    .expect_err("an entirely unreadable export must not publish an empty pack");
    assert!(error.contains("2 skipped"), "{error}");
    assert!(error.contains("missing-photo.png"), "{error}");
    assert_eq!(
        std::fs::read(&pack).expect("destination should survive"),
        previous
    );
}

#[test]
fn checksum_failure_after_first_original_discards_all_staging() {
    let bytes = png_bytes();
    let first = original_item(FIRST_ID, &bytes);
    let second = original_item(SECOND_ID, &bytes);
    let mut changed = bytes.clone();
    let last = changed.last_mut().expect("PNG contains bytes");
    *last ^= 1;
    assert_rejected(
        manifest(vec![first.clone(), second.clone()]),
        &[
            (first["archivePath"].as_str().expect("first path"), &bytes),
            (
                second["archivePath"].as_str().expect("second path"),
                &changed,
            ),
        ],
        "checksum or size mismatch",
    );
}

#[test]
fn taggerpack_rejects_invalid_integrity_declarations_and_versions() {
    let bytes = png_bytes();
    let item = original_item(FIRST_ID, &bytes);
    let entry_name = item["archivePath"].as_str().expect("original path");
    for (field, value, error_fragment) in [
        ("archiveSha256", None, "checksum is missing"),
        ("archiveSha256", Some(json!("abc")), "checksum is invalid"),
        (
            "archiveSha256",
            Some(json!("A".repeat(64))),
            "checksum is invalid",
        ),
        (
            "archiveSha256",
            Some(json!("g".repeat(64))),
            "checksum is invalid",
        ),
        ("archiveSize", None, "size is missing or invalid"),
        ("archiveSize", Some(json!(-1)), "size is missing or invalid"),
        ("archiveSize", Some(json!(bytes.len() + 1)), "invalid size"),
    ] {
        let mut invalid = item.clone();
        if let Some(value) = value {
            invalid[field] = value;
        } else {
            invalid.as_object_mut().expect("image object").remove(field);
        }
        assert_rejected(
            manifest(vec![invalid]),
            &[(entry_name, &bytes)],
            error_fragment,
        );
    }
    for version in [1, 4] {
        let mut invalid = manifest(vec![item.clone()]);
        invalid["version"] = json!(version);
        assert_rejected(invalid, &[(entry_name, &bytes)], "version is unsupported");
    }
}

#[test]
fn taggerpack_v3_privacy_strips_private_metadata_and_filters_ratings() {
    let root = tempfile::tempdir().expect("test root should exist");
    let safe_path = root.path().join("safe.png");
    let explicit_path = root.path().join("explicit.png");
    let safe_bytes = png_bytes();
    let explicit_pixels = image::RgbaImage::from_pixel(2, 2, image::Rgba([200, 30, 50, 255]));
    let mut explicit_buf = Cursor::new(Vec::new());
    image::DynamicImage::ImageRgba8(explicit_pixels)
        .write_to(&mut explicit_buf, image::ImageFormat::Png)
        .expect("png");
    let explicit_bytes = explicit_buf.into_inner();
    std::fs::write(&safe_path, &safe_bytes).expect("write safe");
    std::fs::write(&explicit_path, &explicit_bytes).expect("write explicit");

    let images = vec![
        json!({
            "imageId": FIRST_ID,
            "path": safe_path,
            "displayName": "safe.png",
            "favorite": true,
            "rating": 5,
            "note": "private note",
            "tags": ["general", "smile"],
            "tagDetails": [
                {"name": "general", "category": 9, "confidence": 0.99, "source": "model", "state": null},
                {"name": "smile", "category": 0, "confidence": 0.95, "source": "model", "state": null}
            ]
        }),
        json!({
            "imageId": SECOND_ID,
            "path": explicit_path,
            "displayName": "explicit.png",
            "favorite": false,
            "rating": 1,
            "note": "secret",
            "tags": ["explicit"],
            "tagDetails": [
                {"name": "explicit", "category": 9, "confidence": 0.99, "source": "model", "state": null}
            ]
        }),
    ];
    let privacy = ExportPrivacyOptions {
        strip_private_metadata: true,
        allowed_ratings: Some(vec!["general".into(), "sensitive".into()]),
    };
    let (filtered, filtered_count) =
        filter_images_by_ratings(images, privacy.allowed_ratings.as_deref());
    assert_eq!(filtered.len(), 1);
    assert_eq!(filtered_count, 1);

    let pack = root.path().join("share-v3.taggerpack");
    archive::write_taggerpack_with_privacy(
        &pack,
        filtered,
        99,
        true,
        &privacy,
        filtered_count,
        |_| Ok(safe_path.clone()),
    )
    .expect("v3 privacy pack should export");

    let extracted = root.path().join("extracted");
    let (manifest, sources) = read_manifest(&pack, &extracted).expect("v3 pack should read");
    assert_eq!(manifest.version, 3);
    assert_eq!(manifest.images.len(), 1);
    let item = &manifest.images[0];
    assert!(item.get("imageId").is_none());
    assert!(item.get("path").is_none());
    assert!(item.get("favorite").is_none());
    assert!(item.get("rating").is_none());
    assert!(item.get("note").is_none());
    assert_eq!(sources.len(), 1);

    // Importing a stripped pack into a library must not clobber existing favorite/rating/note.
    let mut attribute_calls = 0usize;
    let mut accepted_tags = Vec::new();
    let import_result = import::import_data_with_policy_mode(
        root.path(),
        &pack,
        None,
        &HashSet::new(),
        TagConflictPolicy::Merge,
        |method, params| match method {
            "images.query" => Ok(json!({"items": [{
                "imageId": FIRST_ID,
                "path": safe_path
            }], "nextCursor": null})),
            "images.tags.batchGet" => Ok(json!({"items": [{
                "imageId": FIRST_ID,
                "effectiveTags": [{"tagId": "t-old", "name": "blue_eyes", "category": 0, "confidence": 0.9, "source": "model"}],
                "manualDecisions": []
            }]})),
            "images.attributes.update" => {
                attribute_calls += 1;
                Ok(json!({"ok": true}))
            }
            "tags.search" => {
                let query = params["query"].as_str().unwrap_or_default();
                Ok(json!({"tags": [{"tagId": format!("tag-{query}"), "name": query, "category": 0, "sourceCount": 1}]}))
            }
            "images.tags.manual" => {
                if params["operation"] == "accept" {
                    for id in params["tagIds"].as_array().into_iter().flatten() {
                        accepted_tags.push(id.as_str().unwrap_or_default().to_string());
                    }
                }
                Ok(json!({"imageCount": 1, "tagCount": 1, "pairCount": 1}))
            }
            other => Err(format!("unexpected RPC {other}")),
        },
    )
    .expect("v3 merge import should succeed");
    assert_eq!(import_result.imported_count, 1);
    assert_eq!(import_result.failed_count, 0);
    assert_eq!(
        attribute_calls, 0,
        "stripped pack must not overwrite receiver attributes"
    );
    assert!(accepted_tags.contains(&"tag-smile".to_string()));
}

#[test]
fn taggerpack_rejects_traversal_entries() {
    for path in [
        "../outside.png",
        "originals/../../outside.png",
        "originals\\..\\outside.png",
        "/outside.png",
        "C:/outside.png",
    ] {
        assert_rejected(manifest(vec![]), &[(path, b"unsafe")], "unsafe entry");
    }
}

#[test]
fn taggerpack_rejects_aliases_undeclared_files_and_flattening_collisions() {
    let bytes = png_bytes();
    let item = original_item(FIRST_ID, &bytes);
    let path = item["archivePath"].as_str().expect("original path");
    assert_rejected(
        manifest(vec![item.clone()]),
        &[(path, &bytes), (&path.to_ascii_uppercase(), &bytes)],
        "unsafe entry",
    );
    assert_rejected(
        manifest(vec![item.clone()]),
        &[(path, &bytes), ("extra.png", &bytes)],
        "undeclared originals",
    );
    // Both paths would flatten to the same basename. v2 requires the UUID
    // filename directly beneath originals, so nested paths fail before writes.
    let nested_path = format!("originals/nested/{FIRST_ID}.png");
    let mut nested = original_item(SECOND_ID, &bytes);
    nested["archivePath"] = json!(nested_path);
    assert_rejected(
        manifest(vec![item.clone(), nested]),
        &[(path, &bytes), (&nested_path, &bytes)],
        "path is not canonical",
    );
}

#[test]
fn taggerpack_rejects_exact_duplicate_zip_entries() {
    let root = tempfile::tempdir().expect("test root should exist");
    let pack = root.path().join("duplicate.taggerpack");
    let bytes = png_bytes();
    let first_path = format!("originals/{FIRST_ID}.png");
    let second_path = format!("originals/{SECOND_ID}.png");
    assert_eq!(first_path.len(), second_path.len());
    write_pack(
        &pack,
        manifest(vec![original_item(FIRST_ID, &bytes)]),
        &[(&first_path, &bytes), (&second_path, &bytes)],
    );

    // ZipWriter rejects duplicate names, while ZipArchive can hide duplicates
    // behind its name index. Rename the second entry in both ZIP headers to
    // reproduce an archive containing two physical entries with the same name.
    let mut encoded = std::fs::read(&pack).expect("test pack should exist");
    let positions = encoded
        .windows(second_path.len())
        .enumerate()
        .filter_map(|(offset, value)| (value == second_path.as_bytes()).then_some(offset))
        .collect::<Vec<_>>();
    assert_eq!(
        positions.len(),
        2,
        "filename must occur only in ZIP headers"
    );
    assert_eq!(
        &encoded[positions[0] - 30..positions[0] - 26],
        b"PK\x03\x04"
    );
    assert_eq!(
        &encoded[positions[1] - 46..positions[1] - 42],
        b"PK\x01\x02"
    );
    for offset in positions {
        encoded[offset..offset + second_path.len()].copy_from_slice(first_path.as_bytes());
    }
    std::fs::write(&pack, encoded).expect("duplicate ZIP should be written");

    let extracted = root.path().join("extracted");
    let error = read_manifest(&pack, &extracted).expect_err("duplicate ZIP entries must fail");
    assert!(
        error.contains("duplicate or inconsistent ZIP directory"),
        "unexpected error: {error}"
    );
    assert!(!extracted.exists(), "duplicate ZIP published originals");
    assert_eq!(
        std::fs::read_dir(root.path())
            .expect("test root exists")
            .count(),
        1,
        "duplicate ZIP left staged originals"
    );
}

#[test]
fn taggerpack_rejects_symlink_entries_before_extracting() {
    let root = tempfile::tempdir().expect("test root should exist");
    let pack = root.path().join("symlink.taggerpack");
    let mut archive = ZipWriter::new(File::create(&pack).expect("pack should exist"));
    let options = SimpleFileOptions::default();
    archive
        .add_symlink("originals/link.png", "../../outside.png", options)
        .expect("symlink entry should write");
    archive
        .start_file("manifest.json", options)
        .expect("manifest entry should start");
    archive
        .write_all(&serde_json::to_vec(&manifest(vec![])).expect("manifest should encode"))
        .expect("manifest should write");
    archive.finish().expect("pack should finish");
    let extracted = root.path().join("extracted");
    let error = read_manifest(&pack, &extracted).expect_err("symlink must be rejected");
    assert!(error.contains("unsafe entry"), "unexpected error: {error}");
    assert!(!extracted.exists());
    assert_eq!(
        std::fs::read_dir(root.path())
            .expect("test root exists")
            .count(),
        1
    );
}

#[test]
fn failed_export_preserves_destination_and_removes_temporary_files() {
    for failure in ["resolve", "unsupported_image", "duplicate_id"] {
        let root = tempfile::tempdir().expect("test root should exist");
        let original = root.path().join("source.png");
        let bytes = if failure == "unsupported_image" {
            b"not an image".to_vec()
        } else {
            png_bytes()
        };
        std::fs::write(&original, bytes).expect("source should exist");
        let destination = root.path().join("existing.taggerpack");
        let previous = b"previous export must survive";
        std::fs::write(&destination, previous).expect("previous export should exist");
        let mut images = vec![json!({"imageId": FIRST_ID})];
        if failure == "duplicate_id" {
            images.push(images[0].clone());
        }
        write_taggerpack(&destination, images, 1, true, |_| {
            if failure == "resolve" {
                Err("original is unavailable".into())
            } else {
                Ok(original.clone())
            }
        })
        .expect_err("failed original should fail export");
        assert_eq!(
            std::fs::read(&destination).expect("destination should survive"),
            previous
        );
        assert_eq!(
            std::fs::read_dir(root.path())
                .expect("test root exists")
                .count(),
            2,
            "{failure} left a temporary export"
        );
    }
}

#[test]
fn original_copy_enforces_actual_size_limit_and_image_type() {
    let bytes = png_bytes();
    let mut source = Cursor::new(&bytes);
    let mut output = Vec::new();
    let limit = bytes.len() as u64 - 1;
    let error =
        copy_original(&mut source, &mut output, limit).expect_err("oversized input must fail");
    assert!(error.contains("size limit"), "unexpected error: {error}");
    assert!(
        source.position() <= limit + 1,
        "copy read beyond its bounded probe"
    );
    assert!(output.len() as u64 <= limit, "copy wrote beyond its limit");
    for unsupported in [b"".as_slice(), b"this is not an image".as_slice()] {
        let error = copy_original(&mut Cursor::new(unsupported), &mut Vec::new(), 1024)
            .expect_err("non-image must fail");
        assert!(
            error.contains("unsupported image type"),
            "unexpected error: {error}"
        );
    }
}

fn write_json_import(root: &Path, images: Vec<Value>) -> PathBuf {
    let source = root.join("import.json");
    std::fs::write(
        &source,
        serde_json::to_vec(&json!({
            "format": FORMAT, "version": VERSION, "exportedAt": 1, "images": images
        }))
        .expect("JSON should encode"),
    )
    .expect("JSON should write");
    source
}

#[test]
fn exchange_import_continues_after_rpc_and_item_failures() {
    let root = tempfile::tempdir().expect("test directory");
    let original = root.path().join("source.png");
    std::fs::write(&original, png_bytes()).expect("original should write");
    let source = write_json_import(
        root.path(),
        vec![
            json!({"imageId": FIRST_ID, "displayName": "RPC failure", "path": original}),
            json!({"imageId": FIRST_ID, "displayName": "Item failure", "path": original}),
            json!({"imageId": FIRST_ID, "path": original, "note": "after failure"}),
            json!({"imageId": FIRST_ID, "note": "metadata only"}),
        ],
    );
    let mut imports = 0;
    let mut updated_ids = Vec::new();
    let result = import_data_with_request(root.path(), &source, Some(SECOND_ID), |method, params| {
        match method {
            "images.importFiles" => {
                imports += 1;
                assert_eq!(params["collectionId"], SECOND_ID);
                assert_eq!(params["paths"], json!([original]));
                match imports {
                    1 => Err("catalog unavailable (retryable=true)".into()),
                    2 => Ok(json!({"items": [{"status": "failed", "imageId": FIRST_ID, "code": "unsupported_format", "message": "unsupported source image"}]})),
                    _ => Ok(json!({"items": [{"status": "reused", "imageId": SECOND_ID}]})),
                }
            }
            "images.attributes.update" => {
                updated_ids.push(params["imageId"].as_str().expect("image ID").to_owned());
                Ok(json!({}))
            }
            "collections.images.add" => {
                assert_eq!(params["collectionId"], SECOND_ID);
                assert_eq!(params["imageIds"], json!([FIRST_ID]));
                Ok(json!({"collectionId": SECOND_ID, "requestedImageCount": 1, "addedImageCount": 1}))
            }
            _ => panic!("unexpected request: {method}"),
        }
    }).expect("item failures must not reject the exchange");
    assert_eq!(imports, 3);
    assert_eq!(updated_ids, [SECOND_ID, FIRST_ID]);
    assert_eq!(
        (
            result.image_count,
            result.imported_count,
            result.failed_count
        ),
        (4, 2, 2)
    );
    assert_eq!(result.failures[0].record_number, 1);
    assert_eq!(result.failures[0].display_name, "RPC failure");
    assert_eq!(result.failures[0].code, "import_request_failed");
    assert_eq!(result.failures[0].stage, FailureStage::Source);
    assert_eq!(
        result.failures[0].message,
        "catalog unavailable (retryable=true)"
    );
    assert_eq!(result.failures[1].record_number, 2);
    assert_eq!(result.failures[1].code, "unsupported_format");
    assert_eq!(result.failures[1].message, "unsupported source image");
    let encoded = serde_json::to_value(result).expect("result should encode");
    assert_eq!(encoded["failedCount"], 2);
    assert_eq!(encoded["failures"][0]["recordNumber"], 1);
    assert_eq!(encoded["failures"][0]["stage"], "source");
}

#[test]
fn declared_json_paths_never_fall_back_to_existing_image_ids() {
    let root = tempfile::tempdir().expect("test directory");
    let source = write_json_import(
        root.path(),
        vec![
            json!({"imageId": FIRST_ID, "path": root.path().join("missing.png")}),
            json!({"imageId": FIRST_ID, "path": "relative.png"}),
            json!({"imageId": FIRST_ID, "path": root.path()}),
            json!({"imageId": FIRST_ID, "path": null}),
            json!({"imageId": FIRST_ID, "path": 42}),
            json!({"imageId": FIRST_ID, "path": "/invalid\u{0}.png"}),
            json!({"imageId": SECOND_ID, "path": "", "note": "intentional metadata-only"}),
        ],
    );
    let mut updates = 0;
    let result = import_data_with_request(root.path(), &source, None, |method, params| {
        assert_eq!(
            method, "images.attributes.update",
            "invalid paths must fail before backend writes"
        );
        assert_eq!(
            params["imageId"], SECOND_ID,
            "a declared path fell back to the existing ID"
        );
        updates += 1;
        Ok(json!({}))
    })
    .expect("bad source paths are item failures");
    assert_eq!(updates, 1);
    assert_eq!((result.imported_count, result.failed_count), (1, 6));
    assert_eq!(result.failures[0].code, "file_not_found");
    assert!(result.failures[1..]
        .iter()
        .all(|failure| failure.code == "invalid_source_path"));
}

#[test]
fn declared_csv_paths_never_fall_back_and_metadata_rows_continue() {
    let root = tempfile::tempdir().expect("test directory");
    let source = root.path().join("import.csv");
    {
        let mut writer = csv::Writer::from_path(&source).expect("CSV should open");
        writer
            .write_record(["imageId", "sourcePath", "displayName", "note", "tags"])
            .expect("CSV header");
        writer
            .write_record([
                FIRST_ID,
                root.path()
                    .join("missing.png")
                    .to_str()
                    .expect("UTF-8 path"),
                "缺失文件",
                "must not change",
                "[]",
            ])
            .expect("CSV missing row");
        writer
            .write_record([
                FIRST_ID,
                "relative.png",
                "相对路径",
                "must not change",
                "[]",
            ])
            .expect("CSV relative row");
        writer
            .write_record([SECOND_ID, "", "已有图片", "restored", "[]"])
            .expect("CSV metadata row");
        writer.flush().expect("CSV flush");
    }
    let mut updates = 0;
    let result = import_data_with_request(root.path(), &source, None, |method, params| {
        assert_eq!(method, "images.attributes.update");
        assert_eq!(params["imageId"], SECOND_ID);
        assert_eq!(params["note"], "restored");
        updates += 1;
        Ok(json!({}))
    })
    .expect("CSV should finish");
    assert_eq!(updates, 1);
    assert_eq!(
        (
            result.image_count,
            result.imported_count,
            result.failed_count
        ),
        (3, 1, 2)
    );
    assert_eq!(result.failures[0].display_name, "缺失文件");
    assert_eq!(result.failures[0].code, "file_not_found");
    assert_eq!(result.failures[1].code, "invalid_source_path");
}

#[test]
fn metadata_only_import_requires_the_backend_uuid_contract() {
    let root = tempfile::tempdir().expect("test directory");
    let source = write_json_import(
        root.path(),
        vec![
            json!({}),
            json!({"imageId": "not-an-id"}),
            json!({"imageId": FIRST_ID.to_uppercase()}),
            json!({"imageId": FIRST_ID.replace("7000", "4000")}),
            json!({"imageId": FIRST_ID.replace("8000", "c000")}),
            json!({"imageId": SECOND_ID}),
        ],
    );
    let mut updates = 0;
    let result = import_data_with_request(root.path(), &source, None, |method, params| {
        assert_eq!(method, "images.attributes.update");
        assert_eq!(params["imageId"], SECOND_ID);
        updates += 1;
        Ok(json!({}))
    })
    .expect("UUID errors are item failures");
    assert_eq!(updates, 1);
    assert_eq!((result.imported_count, result.failed_count), (1, 5));
    assert!(
        result
            .failures
            .iter()
            .all(|failure| failure.code == "invalid_image_id"
                && failure.stage == FailureStage::Source)
    );
}

#[test]
fn metadata_only_import_adds_target_membership_idempotently_for_all_formats() {
    for format in ["json", "csv", "taggerpack"] {
        let root = tempfile::tempdir().expect("test directory");
        let image = json!({"imageId": FIRST_ID, "note": "restored"});
        let source = match format {
            "json" => write_json_import(root.path(), vec![image]),
            "taggerpack" => {
                let source = root.path().join("metadata.taggerpack");
                write_pack(&source, manifest(vec![image]), &[]);
                source
            }
            "csv" => {
                let source = root.path().join("metadata.csv");
                let mut writer = csv::Writer::from_path(&source).expect("CSV should open");
                writer
                    .write_record(["imageId", "sourcePath", "note"])
                    .expect("CSV header");
                writer
                    .write_record([FIRST_ID, "", "restored"])
                    .expect("CSV record");
                writer.flush().expect("CSV flush");
                source
            }
            _ => unreachable!(),
        };
        let mut calls = Vec::new();
        let mut membership_exists = false;
        // Re-import the same file: an existing membership must remain a success.
        for _ in 0..2 {
            let result = import_data_with_request(root.path(), &source, Some(SECOND_ID), |method, params| {
                calls.push(method.to_owned());
                match method {
                    "collections.images.add" => {
                        assert_eq!(params["schemaVersion"], 1);
                        assert_eq!(params["collectionId"], SECOND_ID);
                        assert_eq!(params["imageIds"], json!([FIRST_ID]));
                        assert!(params["addedAt"].as_i64().is_some_and(|value| value > 0));
                        let added = if membership_exists { 0 } else { 1 };
                        membership_exists = true;
                        Ok(json!({"collectionId": SECOND_ID, "requestedImageCount": 1, "addedImageCount": added}))
                    }
                    "images.attributes.update" => {
                        assert!(membership_exists, "metadata was applied before membership");
                        assert_eq!(params["imageId"], FIRST_ID);
                        assert_eq!(params["note"], "restored");
                        Ok(json!({}))
                    }
                    _ => panic!("unexpected request {method}"),
                }
            }).expect("metadata import should finish");
            assert_eq!(result.failed_count, 0, "{format}");
            assert_eq!(result.imported_count, 1, "{format}");
        }
        assert_eq!(
            calls,
            [
                "collections.images.add",
                "images.attributes.update",
                "collections.images.add",
                "images.attributes.update"
            ],
            "{format}"
        );
    }
}

#[test]
fn metadata_only_membership_errors_skip_attributes_and_continue() {
    let root = tempfile::tempdir().expect("test directory");
    let source = write_json_import(
        root.path(),
        vec![json!({"imageId": FIRST_ID}), json!({"imageId": SECOND_ID})],
    );
    for message in [
        "image was not found",
        "collection was not found",
        "collection ID must be a UUIDv7",
    ] {
        let mut additions = 0;
        let mut updates = 0;
        let result = import_data_with_request(root.path(), &source, Some(SECOND_ID), |method, params| {
            match method {
                "collections.images.add" => {
                    additions += 1;
                    if additions == 1 { Err(message.into()) }
                    else { Ok(json!({"collectionId": SECOND_ID, "requestedImageCount": 1, "addedImageCount": 1})) }
                }
                "images.attributes.update" => {
                    assert_eq!(params["imageId"], SECOND_ID);
                    updates += 1;
                    Ok(json!({}))
                }
                _ => panic!("unexpected request {method}"),
            }
        }).expect("membership failures must not reject the exchange");
        assert_eq!((additions, updates), (2, 1));
        assert_eq!((result.imported_count, result.failed_count), (1, 1));
        assert_eq!(result.failures[0].record_number, 1);
        assert_eq!(result.failures[0].code, "collection_add_failed");
        assert_eq!(result.failures[0].stage, FailureStage::Source);
        assert_eq!(result.failures[0].message, message);
    }
}

#[test]
fn metadata_only_rejects_invalid_target_collection_before_backend_request() {
    let root = tempfile::tempdir().expect("test directory");
    let source = write_json_import(root.path(), vec![json!({"imageId": FIRST_ID})]);
    let mut requests = 0;
    let result = import_data_with_request(
        root.path(),
        &source,
        Some("not-a-collection"),
        |method, _| {
            requests += 1;
            panic!("invalid target reached backend method {method}");
        },
    )
    .expect("invalid target is an item failure");
    assert_eq!(requests, 0);
    assert_eq!((result.imported_count, result.failed_count), (0, 1));
    assert_eq!(result.failures[0].code, "invalid_collection_id");
    assert_eq!(result.failures[0].stage, FailureStage::Source);
}

#[test]
fn invalid_membership_responses_do_not_apply_metadata() {
    let root = tempfile::tempdir().expect("test directory");
    let responses = [
        json!({}),
        json!({"error": {"message": "collection was not found"}}),
        json!({"collectionId": FIRST_ID, "requestedImageCount": 1, "addedImageCount": 1}),
        json!({"collectionId": SECOND_ID, "requestedImageCount": 0, "addedImageCount": 0}),
        json!({"collectionId": SECOND_ID, "requestedImageCount": 1}),
        json!({"collectionId": SECOND_ID, "requestedImageCount": 1, "addedImageCount": 2}),
        json!({"collectionId": SECOND_ID, "requestedImageCount": 1, "addedImageCount": -1}),
        json!({"collectionId": SECOND_ID, "requestedImageCount": 1, "addedImageCount": "1"}),
    ];
    let mut images = vec![json!({"imageId": FIRST_ID}); responses.len()];
    images.push(json!({"imageId": SECOND_ID}));
    let source = write_json_import(root.path(), images);
    let mut additions = 0;
    let mut updates = 0;
    let result = import_data_with_request(root.path(), &source, Some(SECOND_ID), |method, params| {
        match method {
            "collections.images.add" => {
                let response = responses.get(additions).cloned().unwrap_or_else(|| {
                    json!({"collectionId": SECOND_ID, "requestedImageCount": 1, "addedImageCount": 0})
                });
                additions += 1;
                Ok(response)
            }
            "images.attributes.update" => {
                assert_eq!(params["imageId"], SECOND_ID);
                updates += 1;
                Ok(json!({}))
            }
            _ => panic!("unexpected request {method}"),
        }
    }).expect("invalid responses must not stop later records");
    assert_eq!((additions, updates), (responses.len() + 1, 1));
    assert_eq!(
        (result.imported_count, result.failed_count),
        (1, responses.len())
    );
    assert!(result
        .failures
        .iter()
        .all(|failure| failure.code == "collection_add_response_invalid"
            && failure.stage == FailureStage::Source));
}

#[test]
fn metadata_only_missing_images_without_target_are_item_failures() {
    let root = tempfile::tempdir().expect("test directory");
    let source = write_json_import(
        root.path(),
        vec![json!({"imageId": FIRST_ID}), json!({"imageId": SECOND_ID})],
    );
    let mut updates = 0;
    let result = import_data_with_request(root.path(), &source, None, |method, params| {
        assert_eq!(method, "images.attributes.update");
        updates += 1;
        if params["imageId"] == FIRST_ID {
            Err("image was not found".into())
        } else {
            Ok(json!({}))
        }
    })
    .expect("missing images must not stop later records");
    assert_eq!(updates, 2);
    assert_eq!((result.imported_count, result.failed_count), (1, 1));
    assert_eq!(result.failures[0].code, "attributes_update_failed");
    assert_eq!(result.failures[0].stage, FailureStage::Attributes);
}

#[test]
fn attribute_and_tag_errors_preserve_stage_and_allow_later_records() {
    let root = tempfile::tempdir().expect("test directory");
    let source = write_json_import(
        root.path(),
        vec![
            json!({"imageId": FIRST_ID, "note": "attributes fail"}),
            json!({"imageId": FIRST_ID, "tags": ["search_fails"]}),
            json!({"imageId": FIRST_ID, "tags": ["write_fails"]}),
            json!({"imageId": FIRST_ID, "tags": ["unknown_tag"]}),
            json!({"imageId": FIRST_ID, "tags": [42]}),
            json!({"imageId": SECOND_ID, "tags": ["known_tag"]}),
        ],
    );
    let mut attributes = 0;
    let mut tag_writes = Vec::new();
    let result = import_data_with_request(root.path(), &source, None, |method, params| {
        match method {
            "images.attributes.update" => {
                attributes += 1;
                if params["note"] == "attributes fail" { Err("read-only catalog".into()) }
                else { Ok(json!({})) }
            }
            "tags.search" => match params["query"].as_str().expect("tag name") {
                "search_fails" => Err("tag search unavailable".into()),
                "unknown_tag" => Ok(json!({"tags": [{"name": "unknown_tag_other", "tagId": FIRST_ID}]})),
                name => Ok(json!({"tags": [{"name": name, "tagId": if name == "write_fails" { FIRST_ID } else { SECOND_ID }}]})),
            },
            "images.tags.manual" => {
                tag_writes.push(params["imageIds"][0].as_str().expect("image ID").to_owned());
                if params["tagIds"][0] == FIRST_ID { Err("tag write unavailable".into()) }
                else { Ok(json!({})) }
            }
            _ => panic!("unexpected request {method}"),
        }
    }).expect("metadata errors should be reported per record");
    assert_eq!(attributes, 6);
    assert_eq!(tag_writes, [FIRST_ID, SECOND_ID]);
    assert_eq!((result.imported_count, result.failed_count), (1, 5));
    assert_eq!(result.failures[0].stage, FailureStage::Attributes);
    assert_eq!(result.failures[0].code, "attributes_update_failed");
    assert_eq!(result.failures[0].message, "read-only catalog");
    assert!(result.failures[1..]
        .iter()
        .all(|failure| failure.stage == FailureStage::Tags));
    assert_eq!(result.failures[1].code, "tag_update_failed");
    assert_eq!(result.failures[1].message, "tag search unavailable");
    assert_eq!(result.failures[2].message, "tag write unavailable");
    assert_eq!(result.failures[3].code, "tag_not_found");
    assert!(result.failures[3].message.contains("unknown_tag"));
    assert_eq!(result.failures[4].code, "invalid_tags");
}

#[test]
fn invalid_import_responses_do_not_apply_metadata() {
    let root = tempfile::tempdir().expect("test directory");
    let original = root.path().join("source.png");
    std::fs::write(&original, png_bytes()).expect("original should write");
    let responses = [
        json!({"items": []}),
        json!({"items": [{"imageId": FIRST_ID}]}),
        json!({"items": [{"status": "failed", "imageId": FIRST_ID, "code": "catalog_write_failed"}]}),
        json!({"items": [{"status": "imported", "imageId": "invalid"}]}),
        json!({"items": [{"status": "imported", "imageId": FIRST_ID}, {"status": "imported", "imageId": SECOND_ID}]}),
    ];
    let mut images = vec![json!({"path": original, "imageId": FIRST_ID}); responses.len()];
    images.push(json!({"imageId": SECOND_ID}));
    let source = write_json_import(root.path(), images);
    let mut imports = 0;
    let mut updates = 0;
    let result = import_data_with_request(root.path(), &source, None, |method, params| {
        if method == "images.importFiles" {
            let response = responses[imports].clone();
            imports += 1;
            Ok(response)
        } else {
            assert_eq!(method, "images.attributes.update");
            assert_eq!(params["imageId"], SECOND_ID);
            updates += 1;
            Ok(json!({}))
        }
    })
    .expect("invalid responses should not terminate import");
    assert_eq!(imports, 5);
    assert_eq!(updates, 1);
    assert_eq!((result.imported_count, result.failed_count), (1, 5));
    assert_eq!(result.failures[2].code, "catalog_write_failed");
    assert_eq!(result.failures[3].code, "invalid_image_id");
}

#[test]
fn exchange_failure_details_are_bounded_without_truncating_processing() {
    let root = tempfile::tempdir().expect("test directory");
    let mut images = vec![json!({"imageId": "invalid"}); MAX_FAILURE_DETAILS + 7];
    images.push(json!({"imageId": FIRST_ID}));
    let source = write_json_import(root.path(), images);
    let mut updates = 0;
    let result = import_data_with_request(root.path(), &source, None, |method, _| {
        assert_eq!(method, "images.attributes.update");
        updates += 1;
        Ok(json!({}))
    })
    .expect("bounded details should not stop processing");
    assert_eq!(updates, 1);
    assert_eq!(result.image_count, MAX_FAILURE_DETAILS + 8);
    assert_eq!(result.failed_count, MAX_FAILURE_DETAILS + 7);
    assert_eq!(result.imported_count, 1);
    assert_eq!(result.failures.len(), MAX_FAILURE_DETAILS);
    assert_eq!(
        result.failures.last().expect("last failure").record_number,
        MAX_FAILURE_DETAILS
    );
}

#[test]
fn validated_pack_import_continues_after_backend_failure() {
    let root = tempfile::tempdir().expect("test directory");
    let pack = root.path().join("import.taggerpack");
    let bytes = png_bytes();
    let first = original_item(FIRST_ID, &bytes);
    let second = original_item(SECOND_ID, &bytes);
    write_pack(
        &pack,
        manifest(vec![first.clone(), second.clone()]),
        &[
            (
                first["archivePath"].as_str().expect("first original"),
                &bytes,
            ),
            (
                second["archivePath"].as_str().expect("second original"),
                &bytes,
            ),
        ],
    );
    let mut imports = 0;
    let mut updates = 0;
    let result = import_data_with_request(root.path(), &pack, None, |method, params| {
        if method == "images.query" {
            Ok(json!({"items": [], "nextCursor": null}))
        } else if method == "images.importFiles" {
            imports += 1;
            let original = Path::new(params["paths"][0].as_str().expect("extracted source"));
            assert!(original.starts_with(root.path().join("imported-assets")));
            assert_eq!(std::fs::read(original).expect("verified original"), bytes);
            if imports == 1 {
                Err("temporary backend error".into())
            } else {
                Ok(json!({"items": [{"status": "imported", "imageId": SECOND_ID}]}))
            }
        } else {
            assert_eq!(method, "images.attributes.update");
            assert_eq!(params["imageId"], SECOND_ID);
            updates += 1;
            Ok(json!({}))
        }
    })
    .expect("valid pack should report per-image results");
    assert_eq!((imports, updates), (2, 1));
    assert_eq!((result.imported_count, result.failed_count), (1, 1));
    assert_eq!(result.failures[0].code, "import_request_failed");
}

#[test]
fn metadata_only_taggerpack_reports_unmatched_original_and_imports_later_match() {
    let root = tempfile::tempdir().expect("test directory");
    let original = root.path().join("existing.png");
    let bytes = png_bytes();
    std::fs::write(&original, &bytes).expect("existing image should write");
    let pack = root.path().join("data-only.taggerpack");
    let mut pack_manifest = manifest(vec![
        json!({"imageId": FIRST_ID, "contentSha256": "1".repeat(64), "displayName": "missing.png"}),
        json!({"contentSha256": format!("{:x}", Sha256::digest(&bytes)), "displayName": "matched.png"}),
    ]);
    pack_manifest["version"] = json!(PACK_VERSION);
    write_pack(&pack, pack_manifest, &[]);

    let mut updated = Vec::new();
    let result =
        import_data_with_request(root.path(), &pack, None, |method, params| match method {
            "images.query" => {
                Ok(json!({"items":[{"imageId":FIRST_ID,"path":original}],"nextCursor":null}))
            }
            "images.tags.batchGet" => {
                Ok(json!({"items":[{"imageId":FIRST_ID,"effectiveTags":[],"manualDecisions":[]}]}))
            }
            "images.attributes.update" => {
                updated.push(params["imageId"].clone());
                Ok(json!({}))
            }
            _ => panic!("unexpected request {method}"),
        })
        .expect("a missing local original must not stop later records");
    assert_eq!(updated, vec![json!(FIRST_ID)]);
    assert_eq!((result.imported_count, result.failed_count), (1, 1));
    assert_eq!(result.failures[0].record_number, 1);
    assert_eq!(result.failures[0].display_name, "missing.png");
    assert_eq!(result.failures[0].code, "missing_local_original");
    assert_eq!(result.failures[0].stage, FailureStage::Source);
}

#[test]
fn taggerpack_content_hash_mapping_imports_tags_without_reimporting_original() {
    let root = tempfile::tempdir().expect("test directory");
    let original = root.path().join("existing.png");
    let bytes = png_bytes();
    std::fs::write(&original, &bytes).expect("existing image should write");
    let pack = root.path().join("mapping.taggerpack");
    let mut item = original_item(SECOND_ID, &bytes);
    item["contentSha256"] = json!(format!("{:x}", Sha256::digest(&bytes)));
    item["displayName"] = json!("portable-name.png");
    item["tagDetails"] = json!([{"name":"sky","category":0,"confidence":0.82,"source":"model-v2","state":"accepted"}]);
    write_pack(
        &pack,
        manifest(vec![item]),
        &[("originals/019b33f9-9b7d-7000-8000-000000000002.png", &bytes)],
    );

    let mut methods = Vec::new();
    let result = import_data_with_request(root.path(), &pack, None, |method, params| {
        methods.push(method.to_owned());
        match method {
            "images.query" => Ok(json!({"items":[{"imageId":FIRST_ID,"path":original,"displayName":"existing.png"}],"nextCursor":null})),
            "images.tags.batchGet" => Ok(json!({"items":[{"imageId":FIRST_ID,"effectiveTags":[],"manualDecisions":[]}]})),
            "images.attributes.update" => {
                assert_eq!(params["imageId"], FIRST_ID);
                Ok(json!({}))
            }
            "tags.search" => Ok(json!({"tags":[{"name":"sky","tagId":"tag-sky"}]})),
            "images.tags.manual" => {
                assert_eq!(params["imageIds"], json!([FIRST_ID]));
                assert_eq!(params["tagIds"], json!(["tag-sky"]));
                assert_eq!(params["operation"], "accept");
                Ok(json!({}))
            }
            _ => panic!("unexpected request {method}"),
        }
    }).expect("content hash mapping should succeed");
    assert_eq!((result.imported_count, result.failed_count), (1, 0));
    assert!(!methods.contains(&"images.importFiles".to_owned()));
    assert_eq!(
        methods
            .iter()
            .filter(|method| method.as_str() == "images.query")
            .count(),
        1
    );
}

#[test]
fn taggerpack_content_hash_mapping_overwrite_rejects_stale_tags() {
    let root = tempfile::tempdir().expect("test directory");
    let original = root.path().join("existing.png");
    let bytes = png_bytes();
    std::fs::write(&original, &bytes).expect("existing image should write");
    let hash = format!("{:x}", Sha256::digest(&bytes));
    let pack = root.path().join("overwrite.taggerpack");
    let mut item = original_item(SECOND_ID, &bytes);
    item["contentSha256"] = json!(hash.clone());
    item["tagDetails"] =
        json!([{"name":"new_tag","category":0,"confidence":0.7,"source":"model-v2","state":null}]);
    write_pack(
        &pack,
        manifest(vec![item]),
        &[("originals/019b33f9-9b7d-7000-8000-000000000002.png", &bytes)],
    );

    let mut operations = Vec::new();
    let result = import_data_with_policy(root.path(), &pack, None, &HashSet::from([hash]), |method, params| {
        match method {
            "images.query" => Ok(json!({"items":[{"imageId":FIRST_ID,"path":original}],"nextCursor":null})),
            "images.tags.batchGet" => Ok(json!({"items":[{"imageId":FIRST_ID,
                "effectiveTags":[{"tagId":"tag-old","name":"old_tag","category":0,"source":"manual"}],
                "manualDecisions":[
                    {"tagId":"tag-old","name":"old_tag","category":0,"state":"accepted"},
                    {"tagId":"tag-rejected","name":"rejected_tag","category":0,"state":"rejected"}
                ]}]})),
            "images.attributes.update" => Ok(json!({})),
            "tags.search" => Ok(json!({"tags":[{"name":"new_tag","tagId":"tag-new"}]})),
            "images.tags.manual" => {
                let ids = params["tagIds"].as_array().expect("tag IDs");
                assert_eq!(ids.len(), ids.iter().collect::<HashSet<_>>().len(),
                    "manual tag API rejects repeated IDs, including accepted tags in both response lists");
                operations.push((params["operation"].as_str().unwrap_or_default().to_owned(), params["tagIds"].clone()));
                Ok(json!({}))
            }
            _ => panic!("unexpected request {method}"),
        }
    }).expect("overwrite mapping should succeed");
    assert_eq!((result.imported_count, result.failed_count), (1, 0));
    assert_eq!(
        operations,
        vec![
            ("reject".into(), json!(["tag-old", "tag-rejected"])),
            ("accept".into(), json!(["tag-new"]))
        ]
    );
}

#[test]
fn invalid_pack_is_rejected_before_any_backend_request() {
    let root = tempfile::tempdir().expect("test directory");
    let pack = root.path().join("invalid.taggerpack");
    let bytes = png_bytes();
    let mut item = original_item(FIRST_ID, &bytes);
    item["archiveSha256"] = json!("0".repeat(64));
    write_pack(
        &pack,
        manifest(vec![item.clone()]),
        &[(item["archivePath"].as_str().expect("original path"), &bytes)],
    );
    let error = import_data_with_request(root.path(), &pack, None, |method, _| {
        panic!("unvalidated archive reached backend method {method}")
    })
    .expect_err("corrupt pack should fail before import");
    assert!(error.contains("checksum or size mismatch"));
}

#[test]
fn persistent_hash_cache_reuses_unchanged_files_and_rehashes_modified_files() {
    let root = tempfile::tempdir().expect("test directory");
    let img = root.path().join("photo.png");
    let cache_path = root.path().join("taggerpack-hash-cache.json");
    let v1 = png_bytes();
    std::fs::write(&img, &v1).expect("write v1");
    let images = vec![json!({"imageId": FIRST_ID, "path": img})];

    let first = import::hash_existing_images_cached(&images, Some(&cache_path));
    assert_eq!(first.len(), 1);
    let expected_v1 = format!("{:x}", Sha256::digest(&v1));
    assert_eq!(first.get(&expected_v1).map(String::as_str), Some(FIRST_ID));
    assert!(cache_path.is_file(), "hash cache file should be persisted");

    // Second call with unchanged stat hits cache.
    let second = import::hash_existing_images_cached(&images, Some(&cache_path));
    assert_eq!(second.get(&expected_v1).map(String::as_str), Some(FIRST_ID));

    // Modify file size so stat fingerprint changes; cache must rehash.
    let mut v2 = v1.clone();
    v2.extend_from_slice(b"extra-bytes");
    std::fs::write(&img, &v2).expect("write v2");
    let expected_v2 = format!("{:x}", Sha256::digest(&v2));
    let third = import::hash_existing_images_cached(&images, Some(&cache_path));
    assert_eq!(third.get(&expected_v2).map(String::as_str), Some(FIRST_ID));
    assert!(!third.contains_key(&expected_v1));
}
