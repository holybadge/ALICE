use serde::{Deserialize, Serialize};
use std::{
    collections::HashMap,
    path::{Path, PathBuf},
    sync::{Arc, OnceLock, RwLock},
    time::{SystemTime, UNIX_EPOCH},
};
use tauri::State;

const BUILTIN_ZH_JSON: &str = include_str!("../../public/tag-translations-zh.json");
const CUSTOM_FILE_NAME: &str = "tag-translations-custom.json";
const MAX_DICTIONARY_FILE_BYTES: u64 = 16 * 1024 * 1024;
const MAX_DICTIONARY_ENTRIES: usize = 100_000;

#[derive(Clone, Copy, Debug, Default, Deserialize, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub(crate) enum TagDisplayLanguage {
    #[default]
    Zh,
    Bilingual,
    En,
}

impl TagDisplayLanguage {
    pub(crate) fn parse(value: &str) -> Result<Self, String> {
        match value {
            "zh" => Ok(Self::Zh),
            "bilingual" => Ok(Self::Bilingual),
            "en" => Ok(Self::En),
            _ => Err(format!("unsupported tag display language: {value}")),
        }
    }
}

#[derive(Clone, Debug, Default, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct CustomTagDictionaryPayload {
    pub entries: HashMap<String, Vec<String>>,
    pub count: usize,
    pub source_name: Option<String>,
    pub updated_at: Option<i64>,
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
struct PersistedCustomDictionary {
    version: u32,
    source_name: Option<String>,
    updated_at: Option<i64>,
    entries: HashMap<String, Vec<String>>,
}

#[derive(Debug, Deserialize)]
struct BuiltinDictionaryFile {
    entries: HashMap<String, Vec<String>>,
}

static BUILTIN_ENTRIES: OnceLock<HashMap<String, Vec<String>>> = OnceLock::new();

fn builtin_entries() -> &'static HashMap<String, Vec<String>> {
    BUILTIN_ENTRIES.get_or_init(|| {
        serde_json::from_str::<BuiltinDictionaryFile>(BUILTIN_ZH_JSON)
            .map(|file| {
                file.entries
                    .into_iter()
                    .filter_map(|(key, values)| {
                        let normalized = normalize_tag_key(&key)?;
                        let cleaned = clean_terms(&normalized, values);
                        (!cleaned.is_empty()).then_some((normalized, cleaned))
                    })
                    .collect()
            })
            .unwrap_or_default()
    })
}

pub(crate) struct TagTranslationState {
    custom_path: PathBuf,
    custom: RwLock<CustomTagDictionaryPayload>,
    language: RwLock<TagDisplayLanguage>,
}

impl TagTranslationState {
    pub(crate) fn new(data_dir: PathBuf) -> Self {
        let custom_path = data_dir.join(CUSTOM_FILE_NAME);
        let loaded = load_persisted_custom(&custom_path).unwrap_or_default();
        Self {
            custom_path,
            custom: RwLock::new(loaded),
            language: RwLock::new(TagDisplayLanguage::Zh),
        }
    }

    pub(crate) fn custom_payload(&self) -> CustomTagDictionaryPayload {
        self.custom
            .read()
            .map(|guard| guard.clone())
            .unwrap_or_default()
    }

    pub(crate) fn set_language(&self, language: TagDisplayLanguage) {
        if let Ok(mut guard) = self.language.write() {
            *guard = language;
        }
    }

    pub(crate) fn language(&self) -> TagDisplayLanguage {
        self.language.read().map(|guard| *guard).unwrap_or_default()
    }

    pub(crate) fn format_display_name(&self, raw_name: &str) -> Option<String> {
        let language = self.language();
        if language == TagDisplayLanguage::En {
            return None;
        }
        let key = normalize_tag_key(raw_name)?;
        let primary = self
            .custom
            .read()
            .ok()
            .and_then(|guard| guard.entries.get(&key).and_then(|v| v.first()).cloned())
            .or_else(|| builtin_entries().get(&key).and_then(|v| v.first()).cloned())?;
        if primary.eq_ignore_ascii_case(raw_name) {
            return None;
        }
        Some(match language {
            TagDisplayLanguage::Zh => primary,
            TagDisplayLanguage::Bilingual => format!("{primary} ({raw_name})"),
            TagDisplayLanguage::En => return None,
        })
    }

    pub(crate) fn import_custom_file(
        &self,
        path: &Path,
    ) -> Result<CustomTagDictionaryPayload, String> {
        let metadata =
            std::fs::metadata(path).map_err(|error| format!("无法读取词典文件：{}", error))?;
        if !metadata.is_file() {
            return Err("请选择有效的词典文件（CSV / TSV / JSON）".into());
        }
        if metadata.len() > MAX_DICTIONARY_FILE_BYTES {
            return Err("词典文件过大（上限 16 MiB）".into());
        }
        let raw = std::fs::read_to_string(path)
            .map_err(|error| format!("词典文件必须是 UTF-8 编码文本：{}", error))?;
        let extension = path
            .extension()
            .and_then(|ext| ext.to_str())
            .map(|ext| ext.to_ascii_lowercase())
            .unwrap_or_default();
        let entries = parse_custom_dictionary(&raw, &extension)?;
        if entries.is_empty() {
            return Err("未在文件中解析到任何有效标签翻译条目".into());
        }
        let source_name = path
            .file_name()
            .and_then(|name| name.to_str())
            .map(str::to_string);
        let updated_at = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .ok()
            .and_then(|duration| i64::try_from(duration.as_millis()).ok());
        let persisted = PersistedCustomDictionary {
            version: 1,
            source_name: source_name.clone(),
            updated_at,
            entries: entries.clone(),
        };
        if let Some(parent) = self.custom_path.parent() {
            std::fs::create_dir_all(parent)
                .map_err(|error| format!("无法创建词典目录：{}", error))?;
        }
        let encoded = serde_json::to_vec(&persisted)
            .map_err(|error| format!("序列化自定义词典失败：{}", error))?;
        std::fs::write(&self.custom_path, encoded)
            .map_err(|error| format!("保存自定义词典失败：{}", error))?;
        let payload = CustomTagDictionaryPayload {
            count: entries.len(),
            entries,
            source_name,
            updated_at,
        };
        if let Ok(mut guard) = self.custom.write() {
            *guard = payload.clone();
        }
        Ok(payload)
    }

    pub(crate) fn reset_custom(&self) -> Result<CustomTagDictionaryPayload, String> {
        if self.custom_path.exists() {
            std::fs::remove_file(&self.custom_path)
                .map_err(|error| format!("删除自定义词典失败：{}", error))?;
        }
        let empty = CustomTagDictionaryPayload::default();
        if let Ok(mut guard) = self.custom.write() {
            *guard = empty.clone();
        }
        Ok(empty)
    }
}

fn load_persisted_custom(path: &Path) -> Option<CustomTagDictionaryPayload> {
    let raw = std::fs::read_to_string(path).ok()?;
    let persisted = serde_json::from_str::<PersistedCustomDictionary>(&raw).ok()?;
    let mut entries = HashMap::with_capacity(persisted.entries.len());
    for (key, values) in persisted.entries {
        let Some(normalized) = normalize_tag_key(&key) else {
            continue;
        };
        let cleaned = clean_terms(&normalized, values);
        if !cleaned.is_empty() {
            entries.insert(normalized, cleaned);
        }
    }
    Some(CustomTagDictionaryPayload {
        count: entries.len(),
        entries,
        source_name: persisted.source_name,
        updated_at: persisted.updated_at,
    })
}

fn normalize_tag_key(raw: &str) -> Option<String> {
    let trimmed = raw.trim().trim_start_matches('\u{feff}');
    if trimmed.is_empty() || trimmed.len() > 256 {
        return None;
    }
    Some(trimmed.to_ascii_lowercase())
}

fn clean_terms(normalized_key: &str, raw_terms: Vec<String>) -> Vec<String> {
    let mut cleaned = Vec::new();
    for term in raw_terms {
        let compact = term.split_whitespace().collect::<Vec<_>>().join(" ");
        if compact.is_empty() || compact.len() > 128 {
            continue;
        }
        if compact.to_ascii_lowercase() == normalized_key {
            continue;
        }
        if cleaned
            .iter()
            .any(|existing: &String| existing.eq_ignore_ascii_case(&compact))
        {
            continue;
        }
        cleaned.push(compact);
        if cleaned.len() >= 8 {
            break;
        }
    }
    cleaned
}

fn split_aliases(raw: &str) -> Vec<String> {
    raw.split(['|', ';', '；', '、', '，'])
        .map(str::trim)
        .filter(|part| !part.is_empty())
        .map(str::to_string)
        .collect()
}

pub(crate) fn parse_custom_dictionary(
    raw: &str,
    extension: &str,
) -> Result<HashMap<String, Vec<String>>, String> {
    let content = raw.trim_start_matches('\u{feff}').trim();
    if content.is_empty() {
        return Ok(HashMap::new());
    }
    if extension == "json" || content.starts_with('{') {
        return parse_json_dictionary(content);
    }
    parse_delimited_dictionary(content, extension == "tsv")
}

fn parse_json_dictionary(content: &str) -> Result<HashMap<String, Vec<String>>, String> {
    let value: serde_json::Value =
        serde_json::from_str(content).map_err(|error| format!("JSON 词典格式无效：{}", error))?;
    let object = value
        .get("entries")
        .and_then(serde_json::Value::as_object)
        .or_else(|| value.as_object())
        .ok_or_else(|| "JSON 词典必须是对象或包含 entries 对象".to_string())?;
    if object.len() > MAX_DICTIONARY_ENTRIES {
        return Err(format!("词典条目数超过上限（{MAX_DICTIONARY_ENTRIES}）"));
    }
    let mut entries = HashMap::with_capacity(object.len());
    for (key, val) in object {
        let Some(normalized) = normalize_tag_key(key) else {
            continue;
        };
        let terms = match val {
            serde_json::Value::String(text) => split_aliases(text),
            serde_json::Value::Array(items) => items
                .iter()
                .filter_map(serde_json::Value::as_str)
                .map(str::to_string)
                .collect(),
            _ => continue,
        };
        let cleaned = clean_terms(&normalized, terms);
        if !cleaned.is_empty() {
            entries.insert(normalized, cleaned);
        }
    }
    Ok(entries)
}

fn parse_delimited_dictionary(
    content: &str,
    force_tab: bool,
) -> Result<HashMap<String, Vec<String>>, String> {
    let mut entries = HashMap::new();
    for (line_index, line) in content.lines().enumerate() {
        let trimmed = line.trim();
        if trimmed.is_empty() || trimmed.starts_with('#') {
            continue;
        }
        let delimiter = if force_tab || (trimmed.contains('\t') && !trimmed.contains(',')) {
            '\t'
        } else {
            ','
        };
        let cols = parse_csv_line(trimmed, delimiter);
        if cols.len() < 2 {
            continue;
        }
        let first_lower = cols[0].trim().to_ascii_lowercase();
        if line_index == 0
            && matches!(
                first_lower.as_str(),
                "name" | "tag" | "tag_name" | "english" | "en" | "key"
            )
        {
            continue;
        }
        let Some(normalized) = normalize_tag_key(&cols[0]) else {
            continue;
        };
        let mut terms = Vec::new();
        // Support both standard `tag,translation[,alias1|alias2]` and Danbooru 4-col `tag,category,count,translation`.
        if cols.len() >= 4
            && cols[1].trim().chars().all(|ch| ch.is_ascii_digit())
            && cols[2].trim().chars().all(|ch| ch.is_ascii_digit())
        {
            terms.extend(split_aliases(&cols[3]));
            for extra in cols.iter().skip(4) {
                terms.extend(split_aliases(extra));
            }
        } else {
            let primary = cols[1].trim();
            if !primary.is_empty() {
                terms.push(primary.to_string());
            }
            for extra in cols.iter().skip(2) {
                terms.extend(split_aliases(extra));
            }
        }
        let cleaned = clean_terms(&normalized, terms);
        if !cleaned.is_empty() {
            entries.insert(normalized, cleaned);
            if entries.len() > MAX_DICTIONARY_ENTRIES {
                return Err(format!("词典条目数超过上限（{MAX_DICTIONARY_ENTRIES}）"));
            }
        }
    }
    Ok(entries)
}

fn parse_csv_line(line: &str, delimiter: char) -> Vec<String> {
    let mut fields = Vec::new();
    let mut current = String::new();
    let mut chars = line.chars().peekable();
    let mut in_quotes = false;
    while let Some(ch) = chars.next() {
        if in_quotes {
            if ch == '"' {
                if chars.peek() == Some(&'"') {
                    chars.next();
                    current.push('"');
                } else {
                    in_quotes = false;
                }
            } else {
                current.push(ch);
            }
        } else if ch == '"' && current.is_empty() {
            in_quotes = true;
        } else if ch == delimiter {
            fields.push(std::mem::take(&mut current));
        } else {
            current.push(ch);
        }
    }
    fields.push(current);
    fields
}

#[tauri::command]
pub(crate) fn tag_translations_get_custom(
    state: State<'_, Arc<TagTranslationState>>,
) -> CustomTagDictionaryPayload {
    state.custom_payload()
}

#[tauri::command]
pub(crate) fn tag_translations_import_custom(
    state: State<'_, Arc<TagTranslationState>>,
    path: PathBuf,
) -> Result<CustomTagDictionaryPayload, String> {
    state.import_custom_file(&path)
}

#[tauri::command]
pub(crate) fn tag_translations_reset_custom(
    state: State<'_, Arc<TagTranslationState>>,
) -> Result<CustomTagDictionaryPayload, String> {
    state.reset_custom()
}

#[tauri::command]
pub(crate) fn tag_translations_set_language(
    state: State<'_, Arc<TagTranslationState>>,
    language: String,
) -> Result<(), String> {
    let parsed = TagDisplayLanguage::parse(&language)?;
    state.set_language(parsed);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn builtin_dictionary_loads_full_wd_vocabulary() {
        let builtin = builtin_entries();
        assert!(
            builtin.len() >= 10_000,
            "unexpected builtin size: {}",
            builtin.len()
        );
        assert_eq!(
            builtin
                .get("hatsune_miku")
                .and_then(|v| v.first())
                .map(String::as_str),
            Some("初音未来")
        );
        assert_eq!(
            builtin
                .get("general")
                .and_then(|v| v.first())
                .map(String::as_str),
            Some("全年龄")
        );
        assert!(
            !builtin.contains_key("cosplay"),
            "cosplay must remain untranslated"
        );
        assert_eq!(
            builtin
                .get("nakiri_ayame")
                .and_then(|v| v.first())
                .map(String::as_str),
            Some("百鬼绫目")
        );
    }

    #[test]
    fn custom_csv_and_json_dictionaries_parse_all_supported_layouts() {
        let csv = "\u{feff}name,zh,aliases\n# comment\n1girl,单人少女,女孩|一少女\nblue_eyes,蓝瞳\nhatsune_miku,4,100000,\"初音未来|葱娘\"\n";
        let parsed = parse_custom_dictionary(csv, "csv").expect("csv should parse");
        assert_eq!(parsed["1girl"], vec!["单人少女", "女孩", "一少女"]);
        assert_eq!(parsed["blue_eyes"], vec!["蓝瞳"]);
        assert_eq!(parsed["hatsune_miku"], vec!["初音未来", "葱娘"]);

        let json = r#"{"entries":{"smile":["微笑","笑容"],"blush":"脸红|害羞"}}"#;
        let parsed_json = parse_custom_dictionary(json, "json").expect("json should parse");
        assert_eq!(parsed_json["smile"], vec!["微笑", "笑容"]);
        assert_eq!(parsed_json["blush"], vec!["脸红", "害羞"]);
    }

    #[test]
    fn custom_dictionary_overrides_builtin_and_respects_language_mode() {
        let dir = tempfile::tempdir().expect("temp dir should exist");
        let state = TagTranslationState::new(dir.path().to_path_buf());
        assert_eq!(
            state.format_display_name("hatsune_miku").as_deref(),
            Some("初音未来")
        );
        state.set_language(TagDisplayLanguage::Bilingual);
        assert_eq!(
            state.format_display_name("hatsune_miku").as_deref(),
            Some("初音未来 (hatsune_miku)")
        );
        state.set_language(TagDisplayLanguage::En);
        assert_eq!(state.format_display_name("hatsune_miku"), None);

        let csv_path = dir.path().join("custom.csv");
        std::fs::write(&csv_path, "hatsune_miku,初音殿下,MIKU\n").expect("csv written");
        let payload = state
            .import_custom_file(&csv_path)
            .expect("custom import should succeed");
        assert_eq!(payload.count, 1);
        state.set_language(TagDisplayLanguage::Zh);
        assert_eq!(
            state.format_display_name("hatsune_miku").as_deref(),
            Some("初音殿下")
        );

        let reloaded = TagTranslationState::new(dir.path().to_path_buf());
        assert_eq!(reloaded.custom_payload().count, 1);
        assert_eq!(
            reloaded.format_display_name("hatsune_miku").as_deref(),
            Some("初音殿下")
        );

        let cleared = state.reset_custom().expect("reset should succeed");
        assert_eq!(cleared.count, 0);
        assert_eq!(
            state.format_display_name("hatsune_miku").as_deref(),
            Some("初音未来")
        );
    }
}
