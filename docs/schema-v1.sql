-- Tagger local catalog schema v1.
-- CMake embeds this exact file and its SHA-256 as migration version 1.

PRAGMA foreign_keys = ON;

CREATE TABLE schema_migrations (
  version INTEGER PRIMARY KEY,
  name TEXT NOT NULL,
  checksum TEXT NOT NULL,
  applied_at INTEGER NOT NULL
) STRICT;

CREATE TABLE collections (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  name TEXT NOT NULL,
  cover_image_id INTEGER REFERENCES images(id) ON DELETE SET NULL DEFERRABLE INITIALLY DEFERRED,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
) STRICT;

CREATE TABLE images (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  content_hash BLOB,
  mime_type TEXT,
  file_size INTEGER CHECK (file_size IS NULL OR file_size >= 0),
  width INTEGER CHECK (width IS NULL OR width > 0),
  height INTEGER CHECK (height IS NULL OR height > 0),
  pixel_count INTEGER GENERATED ALWAYS AS (
    CASE WHEN width IS NOT NULL AND height IS NOT NULL THEN width * height END
  ) STORED,
  aspect_ratio REAL GENERATED ALWAYS AS (
    CASE WHEN height > 0 THEN width * 1.0 / height END
  ) STORED,
  orientation INTEGER,
  has_alpha INTEGER NOT NULL DEFAULT 0 CHECK (has_alpha IN (0, 1)),
  frame_count INTEGER NOT NULL DEFAULT 1 CHECK (frame_count >= 1),
  created_at INTEGER,
  modified_at INTEGER,
  captured_at INTEGER,
  imported_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  active_inference_run_id INTEGER REFERENCES inference_runs(id) ON DELETE SET NULL
    DEFERRABLE INITIALLY DEFERRED,
  availability TEXT NOT NULL DEFAULT 'available'
    CHECK (availability IN ('available', 'missing', 'permission_denied', 'corrupt')),
  exact_hash_algorithm TEXT,
  phash BLOB,
  dhash BLOB,
  center_phash BLOB,
  analysis_version INTEGER,
  average_oklab_l REAL,
  average_oklab_a REAL,
  average_oklab_b REAL,
  hue REAL,
  saturation REAL,
  lightness REAL,
  color_bucket INTEGER,
  transparent_ratio REAL CHECK (
    transparent_ratio IS NULL OR (transparent_ratio >= 0.0 AND transparent_ratio <= 1.0)
  )
) STRICT;

CREATE TABLE image_assets (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  provider TEXT NOT NULL
    CHECK (provider IN ('desktop_path', 'android_media_store', 'ios_photo_kit', 'app_private')),
  provider_asset_id TEXT NOT NULL,
  normalized_path TEXT,
  display_name TEXT NOT NULL,
  normalized_name TEXT NOT NULL,
  extension TEXT,
  file_identity TEXT,
  availability TEXT NOT NULL DEFAULT 'available'
    CHECK (availability IN ('available', 'missing', 'permission_denied')),
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  UNIQUE (provider, provider_asset_id)
) STRICT;

CREATE TABLE collection_images (
  collection_id INTEGER NOT NULL REFERENCES collections(id) ON DELETE CASCADE,
  image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  added_at INTEGER NOT NULL,
  position INTEGER,
  PRIMARY KEY (collection_id, image_id)
) WITHOUT ROWID, STRICT;

CREATE TABLE tag_vocabularies (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  name TEXT NOT NULL,
  revision TEXT NOT NULL,
  tag_count INTEGER NOT NULL CHECK (tag_count >= 0),
  created_at INTEGER NOT NULL,
  UNIQUE (name, revision)
) STRICT;

CREATE TABLE tags (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  vocabulary_id INTEGER NOT NULL REFERENCES tag_vocabularies(id) ON DELETE RESTRICT,
  tag_index INTEGER NOT NULL CHECK (tag_index >= 0),
  external_tag_id INTEGER NOT NULL CHECK (external_tag_id >= 0),
  name TEXT NOT NULL,
  normalized_name TEXT NOT NULL,
  category INTEGER NOT NULL,
  source_count INTEGER NOT NULL CHECK (source_count >= 0),
  UNIQUE (vocabulary_id, tag_index),
  UNIQUE (vocabulary_id, external_tag_id),
  UNIQUE (vocabulary_id, category, normalized_name)
) STRICT;

CREATE TABLE models (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  model_id TEXT NOT NULL,
  revision TEXT NOT NULL,
  artifact_revision TEXT NOT NULL,
  vocabulary_id INTEGER NOT NULL REFERENCES tag_vocabularies(id) ON DELETE RESTRICT,
  preprocess_version INTEGER NOT NULL CHECK (preprocess_version >= 1),
  input_width INTEGER NOT NULL CHECK (input_width > 0),
  input_height INTEGER NOT NULL CHECK (input_height > 0),
  input_layout TEXT NOT NULL CHECK (input_layout IN ('nhwc', 'nchw')),
  precision TEXT NOT NULL,
  manifest_json TEXT NOT NULL CHECK (json_valid(manifest_json)),
  created_at INTEGER NOT NULL,
  UNIQUE (model_id, revision, artifact_revision)
) STRICT;

CREATE TABLE inference_runs (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  model_id INTEGER NOT NULL REFERENCES models(id) ON DELETE RESTRICT,
  backend TEXT NOT NULL
    CHECK (backend IN ('onnx_cpu', 'onnx_cuda', 'tensorrt', 'remote')),
  status TEXT NOT NULL
    CHECK (status IN ('queued', 'running', 'succeeded', 'failed', 'cancelled')),
  remote_request_id TEXT,
  started_at INTEGER,
  completed_at INTEGER,
  error_code TEXT,
  error_message TEXT,
  created_at INTEGER NOT NULL
) STRICT;

CREATE TABLE tag_observations (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE RESTRICT,
  source TEXT NOT NULL CHECK (source IN ('model', 'imported')),
  inference_run_id INTEGER REFERENCES inference_runs(id) ON DELETE CASCADE,
  confidence REAL CHECK (confidence IS NULL OR (confidence >= 0.0 AND confidence <= 1.0)),
  created_at INTEGER NOT NULL,
  CHECK (
    (source = 'model' AND inference_run_id IS NOT NULL AND confidence IS NOT NULL)
    OR source = 'imported'
  )
) STRICT;

CREATE UNIQUE INDEX uq_model_observation
  ON tag_observations(image_id, tag_id, inference_run_id)
  WHERE source = 'model';

CREATE TABLE manual_tag_decisions (
  image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE RESTRICT,
  state TEXT NOT NULL CHECK (state IN ('accepted', 'rejected')),
  updated_at INTEGER NOT NULL,
  PRIMARY KEY (image_id, tag_id)
) WITHOUT ROWID, STRICT;

CREATE TABLE effective_image_tags (
  image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE RESTRICT,
  confidence REAL CHECK (confidence IS NULL OR (confidence >= 0.0 AND confidence <= 1.0)),
  source TEXT NOT NULL CHECK (source IN ('model', 'manual', 'imported')),
  inference_run_id INTEGER REFERENCES inference_runs(id) ON DELETE SET NULL,
  updated_at INTEGER NOT NULL,
  PRIMARY KEY (image_id, tag_id)
) WITHOUT ROWID, STRICT;

CREATE TABLE image_color_swatches (
  image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  rank INTEGER NOT NULL CHECK (rank >= 0),
  weight REAL NOT NULL CHECK (weight >= 0.0 AND weight <= 1.0),
  oklab_l REAL NOT NULL,
  oklab_a REAL NOT NULL,
  oklab_b REAL NOT NULL,
  color_bucket INTEGER,
  rgb INTEGER NOT NULL,
  PRIMARY KEY (image_id, rank)
) WITHOUT ROWID, STRICT;

CREATE TABLE duplicate_groups (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  algorithm TEXT NOT NULL CHECK (length(algorithm) > 0),
  algorithm_version INTEGER NOT NULL CHECK (algorithm_version > 0),
  status TEXT NOT NULL DEFAULT 'candidate'
    CHECK (status IN ('candidate', 'confirmed', 'ignored')),
  canonical_image_id INTEGER REFERENCES images(id) ON DELETE SET NULL,
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
) STRICT;

CREATE TABLE duplicate_group_members (
  group_id INTEGER NOT NULL REFERENCES duplicate_groups(id) ON DELETE CASCADE,
  image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  distance REAL CHECK (distance IS NULL OR distance >= 0.0),
  PRIMARY KEY (group_id, image_id)
) WITHOUT ROWID, STRICT;

CREATE TABLE duplicate_exclusions (
  image_id_a INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  image_id_b INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  created_at INTEGER NOT NULL,
  CHECK (image_id_a < image_id_b),
  PRIMARY KEY (image_id_a, image_id_b)
) WITHOUT ROWID, STRICT;

CREATE TABLE jobs (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  type TEXT NOT NULL,
  status TEXT NOT NULL
    CHECK (status IN ('queued', 'running', 'paused', 'succeeded', 'failed', 'cancelled')),
  priority INTEGER NOT NULL DEFAULT 0,
  completed INTEGER NOT NULL DEFAULT 0 CHECK (completed >= 0),
  total INTEGER NOT NULL DEFAULT 0 CHECK (total >= 0),
  payload_version INTEGER NOT NULL DEFAULT 1,
  payload_json TEXT NOT NULL CHECK (json_valid(payload_json)),
  error_code TEXT,
  error_message TEXT,
  created_at INTEGER NOT NULL,
  started_at INTEGER,
  updated_at INTEGER NOT NULL,
  completed_at INTEGER
) STRICT;

CREATE TABLE saved_queries (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  name TEXT NOT NULL,
  query_version INTEGER NOT NULL DEFAULT 1,
  query_json TEXT NOT NULL CHECK (json_valid(query_json)),
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL
) STRICT;

CREATE INDEX idx_images_imported_id
  ON images(imported_at DESC, id DESC);
CREATE INDEX idx_images_modified_id
  ON images(modified_at DESC, id DESC);
CREATE INDEX idx_images_dimensions
  ON images(width, height, id);
CREATE INDEX idx_images_aspect_id
  ON images(aspect_ratio, id);
CREATE INDEX idx_images_color_bucket
  ON images(color_bucket, id);
CREATE INDEX idx_images_content_hash
  ON images(content_hash) WHERE content_hash IS NOT NULL;

CREATE INDEX idx_image_assets_image
  ON image_assets(image_id);
CREATE INDEX idx_image_assets_name
  ON image_assets(normalized_name, image_id);
CREATE INDEX idx_image_assets_extension
  ON image_assets(extension, image_id);
CREATE INDEX idx_image_assets_path
  ON image_assets(normalized_path, image_id) WHERE normalized_path IS NOT NULL;

CREATE INDEX idx_collection_images_added
  ON collection_images(collection_id, added_at DESC, image_id DESC);

CREATE INDEX idx_tags_lookup
  ON tags(vocabulary_id, category, normalized_name);

CREATE INDEX idx_inference_runs_model_status
  ON inference_runs(model_id, status, created_at DESC);

CREATE INDEX idx_tag_observations_image
  ON tag_observations(image_id, tag_id);
CREATE INDEX idx_tag_observations_run
  ON tag_observations(inference_run_id, image_id);

CREATE INDEX idx_manual_tag_state
  ON manual_tag_decisions(tag_id, state, image_id);

CREATE INDEX idx_effective_tag_image
  ON effective_image_tags(tag_id, image_id);
CREATE INDEX idx_effective_tag_confidence
  ON effective_image_tags(tag_id, confidence DESC, image_id DESC);
CREATE INDEX idx_effective_image_source
  ON effective_image_tags(image_id, source, tag_id);

CREATE INDEX idx_color_swatches_bucket
  ON image_color_swatches(color_bucket, image_id);
CREATE INDEX idx_duplicate_members_image
  ON duplicate_group_members(image_id, group_id);
CREATE INDEX idx_jobs_status_priority
  ON jobs(status, priority DESC, created_at, id);
