use super::{FailureStage, ItemError, TagExchangeDetail};
use serde_json::{json, Value};
use std::collections::{HashMap, HashSet};

/// Fetch tag state in bounded batches. The old per-image RPC loop made a
/// 3,500-image package perform thousands of synchronous round trips.
pub(super) fn load_tag_details(
    request: &mut impl FnMut(&str, Value) -> Result<Value, String>,
    image_ids: &[String],
) -> Result<HashMap<String, Value>, String> {
    let mut details = HashMap::new();
    for chunk in image_ids.chunks(100) {
        let expected = chunk.iter().map(String::as_str).collect::<HashSet<_>>();
        let response = request(
            "images.tags.batchGet",
            json!({"schemaVersion": 1, "imageIds": chunk}),
        )?;
        let items = response["items"]
            .as_array()
            .ok_or("image exchange tag response is invalid")?;
        if items.len() != expected.len() {
            return Err("image exchange tag response has an unexpected item count".into());
        }
        let mut returned = HashSet::new();
        for item in items {
            let id = item["imageId"]
                .as_str()
                .ok_or("image exchange tag response is missing image ID")?;
            if !expected.contains(&id) || !returned.insert(id) {
                return Err("image exchange tag response contains an unexpected image ID".into());
            }
            details.insert(id.to_owned(), item.clone());
        }
        if returned.len() != expected.len() {
            return Err("image exchange tag response is missing an image ID".into());
        }
    }
    Ok(details)
}

pub(super) fn tag_details(value: &Value) -> Vec<TagExchangeDetail> {
    value
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|tag| {
            Some(TagExchangeDetail {
                name: tag["name"].as_str()?.to_owned(),
                category: tag["category"].as_i64().unwrap_or(0) as i32,
                confidence: tag["confidence"].as_f64(),
                source: tag["source"].as_str().unwrap_or("model").to_owned(),
                state: tag["state"].as_str().map(str::to_owned),
            })
        })
        .collect()
}

pub(super) fn tag_details_from_response(value: &Value) -> Vec<Value> {
    let mut details = value["effectiveTags"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|tag| {
            Some(json!({
                "name": tag["name"].as_str()?,
                "category": tag["category"].as_i64().unwrap_or(0),
                "confidence": tag["confidence"].clone(),
                "source": tag["source"].as_str().unwrap_or("model"),
                "state": Value::Null,
            }))
        })
        .collect::<Vec<_>>();
    for decision in value["manualDecisions"].as_array().into_iter().flatten() {
        let Some(name) = decision["name"].as_str() else {
            continue;
        };
        if let Some(existing) = details.iter_mut().find(|item| item["name"] == name) {
            existing["state"] = decision["state"].clone();
        } else {
            details.push(json!({
                "name": name,
                "category": decision["category"].as_i64().unwrap_or(0),
                "confidence": Value::Null,
                "source": "manual",
                "state": decision["state"].clone(),
            }));
        }
    }
    details
}

pub(super) fn imported_tag_details(item: &Value) -> Result<Vec<TagExchangeDetail>, ItemError> {
    if let Some(value) = item.get("tagDetails") {
        let tags = value.as_array().ok_or_else(|| {
            ItemError::new(
                "invalid_tags",
                FailureStage::Tags,
                "tagDetails must be an array of tag details",
            )
        })?;
        let mut result = Vec::with_capacity(tags.len());
        let mut names = HashSet::new();
        for tag in tags {
            let name = tag["name"]
                .as_str()
                .filter(|name| !name.trim().is_empty())
                .ok_or_else(|| {
                    ItemError::new(
                        "invalid_tags",
                        FailureStage::Tags,
                        "tag names must be non-empty strings",
                    )
                })?;
            if !names.insert(name.to_owned()) {
                continue;
            }
            let category = tag["category"].as_i64().unwrap_or(0);
            let confidence = tag["confidence"].as_f64();
            if confidence.is_some_and(|value| !value.is_finite()) {
                return Err(ItemError::new(
                    "invalid_tags",
                    FailureStage::Tags,
                    "tag confidence must be finite",
                ));
            }
            let state = match tag["state"].as_str() {
                None => None,
                Some("accepted") => Some("accepted".to_owned()),
                Some("rejected") => Some("rejected".to_owned()),
                Some(_) => {
                    return Err(ItemError::new(
                        "invalid_tags",
                        FailureStage::Tags,
                        "tag state must be accepted or rejected",
                    ))
                }
            };
            result.push(TagExchangeDetail {
                name: name.to_owned(),
                category: category as i32,
                confidence,
                source: tag["source"].as_str().unwrap_or("imported").to_owned(),
                state,
            });
        }
        return Ok(result);
    }
    let Some(tags) = item.get("tags") else {
        return Ok(Vec::new());
    };
    let tags = tags.as_array().ok_or_else(|| {
        ItemError::new(
            "invalid_tags",
            FailureStage::Tags,
            "tags must be an array of tag names",
        )
    })?;
    let mut result = Vec::with_capacity(tags.len());
    let mut names = HashSet::new();
    for tag in tags {
        let name = tag
            .as_str()
            .filter(|name| !name.trim().is_empty())
            .ok_or_else(|| {
                ItemError::new(
                    "invalid_tags",
                    FailureStage::Tags,
                    "tag names must be non-empty strings",
                )
            })?;
        if names.insert(name.to_owned()) {
            result.push(TagExchangeDetail {
                name: name.to_owned(),
                category: 0,
                confidence: None,
                source: "imported".into(),
                state: None,
            });
        }
    }
    Ok(result)
}

pub(super) fn apply_attributes(
    request: &mut impl FnMut(&str, Value) -> Result<Value, String>,
    image_id: &str,
    item: &Value,
    skip_when_stripped: bool,
) -> Result<(), ItemError> {
    if skip_when_stripped
        && item.get("favorite").is_none()
        && item.get("rating").is_none()
        && item.get("note").is_none()
    {
        return Ok(());
    }
    request(
        "images.attributes.update",
        json!({
            "schemaVersion": 1,
            "imageId": image_id,
            "favorite": item["favorite"].as_bool().unwrap_or(false),
            "rating": item["rating"].clone(),
            "note": item["note"].as_str().unwrap_or_default(),
            "updatedAt": chrono::Utc::now().timestamp_millis()
        }),
    )
    .map_err(|message| {
        ItemError::new(
            "attributes_update_failed",
            FailureStage::Attributes,
            message,
        )
    })?;
    Ok(())
}

pub(super) fn resolve_import_tags(
    request: &mut impl FnMut(&str, Value) -> Result<Value, String>,
    details: &[TagExchangeDetail],
) -> Result<Vec<(TagExchangeDetail, String)>, ItemError> {
    let mut resolved = Vec::with_capacity(details.len());
    for detail in details {
        let found = request(
            "tags.search",
            json!({"schemaVersion": 1, "query": detail.name, "limit": 10}),
        )
        .map_err(|message| ItemError::new("tag_update_failed", FailureStage::Tags, message))?;
        let candidates = found["tags"].as_array().ok_or_else(|| {
            ItemError::new(
                "tag_update_failed",
                FailureStage::Tags,
                "tag search returned invalid results",
            )
        })?;
        let tag_id = candidates
            .iter()
            .find(|candidate| candidate["name"].as_str() == Some(detail.name.as_str()))
            .and_then(|candidate| candidate["tagId"].as_str())
            .ok_or_else(|| {
                ItemError::new(
                    "tag_not_found",
                    FailureStage::Tags,
                    format!(
                        "tag is not installed in the local vocabulary: {}",
                        detail.name
                    ),
                )
            })?;
        resolved.push((detail.clone(), tag_id.to_owned()));
    }
    Ok(resolved)
}

pub(super) fn apply_tag_operation(
    request: &mut impl FnMut(&str, Value) -> Result<Value, String>,
    image_id: &str,
    tag_ids: &[String],
    operation: &str,
) -> Result<(), ItemError> {
    for chunk in tag_ids.chunks(100) {
        if chunk.is_empty() {
            continue;
        }
        request(
            "images.tags.manual",
            json!({
                "schemaVersion": 1,
                "imageIds": [image_id],
                "tagIds": chunk,
                "operation": operation,
                "updatedAt": chrono::Utc::now().timestamp_millis()
            }),
        )
        .map_err(|message| ItemError::new("tag_update_failed", FailureStage::Tags, message))?;
    }
    Ok(())
}

pub(super) fn apply_import_tags(
    request: &mut impl FnMut(&str, Value) -> Result<Value, String>,
    image_id: &str,
    details: &[TagExchangeDetail],
) -> Result<(), ItemError> {
    let resolved = resolve_import_tags(request, details)?;
    let mut accepted = Vec::new();
    let mut rejected = Vec::new();
    for (detail, tag_id) in resolved {
        if detail.state.as_deref() == Some("rejected") {
            rejected.push(tag_id);
        } else {
            accepted.push(tag_id);
        }
    }
    apply_tag_operation(request, image_id, &accepted, "accept")?;
    apply_tag_operation(request, image_id, &rejected, "reject")
}

pub(super) fn apply_overwrite_tags(
    request: &mut impl FnMut(&str, Value) -> Result<Value, String>,
    image_id: &str,
    current: &Value,
    details: &[TagExchangeDetail],
) -> Result<(), ItemError> {
    let resolved = resolve_import_tags(request, details)?;
    let incoming_names = details
        .iter()
        .map(|detail| detail.name.as_str())
        .collect::<HashSet<_>>();
    // An accepted manual tag appears in both lists. The manual-tag API
    // rejects repeated IDs, so merge them before making bounded requests.
    let mut seen_stale_ids = HashSet::new();
    let stale = current["effectiveTags"]
        .as_array()
        .into_iter()
        .flatten()
        .chain(current["manualDecisions"].as_array().into_iter().flatten())
        .filter(|tag| {
            tag["name"]
                .as_str()
                .is_some_and(|name| !incoming_names.contains(name))
        })
        .filter_map(|tag| tag["tagId"].as_str().map(str::to_owned))
        .filter(|tag_id| seen_stale_ids.insert(tag_id.clone()))
        .collect::<Vec<_>>();
    apply_tag_operation(request, image_id, &stale, "reject")?;

    let mut accepted = Vec::new();
    let mut rejected = Vec::new();
    for (detail, tag_id) in resolved {
        if detail.state.as_deref() == Some("rejected") {
            rejected.push(tag_id);
        } else {
            accepted.push(tag_id);
        }
    }
    apply_tag_operation(request, image_id, &accepted, "accept")?;
    apply_tag_operation(request, image_id, &rejected, "reject")
}

pub(super) enum TagApplyMode {
    Import,
    Keep,
    Overwrite(Value),
}

pub(super) fn apply_metadata(
    request: &mut impl FnMut(&str, Value) -> Result<Value, String>,
    image_id: &str,
    item: &Value,
    mode: TagApplyMode,
    skip_stripped_attributes: bool,
) -> Result<(), ItemError> {
    apply_attributes(request, image_id, item, skip_stripped_attributes)?;
    let details = imported_tag_details(item)?;
    match mode {
        TagApplyMode::Import => apply_import_tags(request, image_id, &details),
        TagApplyMode::Keep => Ok(()),
        TagApplyMode::Overwrite(current) => {
            apply_overwrite_tags(request, image_id, &current, &details)
        }
    }
}
