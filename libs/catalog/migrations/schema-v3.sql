-- Tagger catalog migration v3.
-- Persistent transport-neutral inference execution identities and item order.

CREATE TABLE inference_execution_jobs (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  owner_id TEXT NOT NULL,
  request_id TEXT NOT NULL,
  request_hash TEXT NOT NULL,
  model_id TEXT NOT NULL,
  semantic_revision TEXT NOT NULL,
  artifact_revision TEXT NOT NULL,
  vocabulary_revision TEXT NOT NULL,
  preprocess_version INTEGER NOT NULL CHECK (preprocess_version > 0),
  status TEXT NOT NULL CHECK (
    status IN (
      'awaitingUpload', 'queued', 'running',
      'succeeded', 'failed', 'cancelled'
    )
  ),
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  completed_at INTEGER,
  expires_at INTEGER NOT NULL,
  error_code TEXT,
  retryable INTEGER CHECK (retryable IS NULL OR retryable IN (0, 1)),
  UNIQUE(owner_id, request_id)
) STRICT;

CREATE INDEX inference_execution_jobs_status_idx
  ON inference_execution_jobs(status, created_at, id);
CREATE INDEX inference_execution_jobs_expiry_idx
  ON inference_execution_jobs(expires_at, id);

CREATE TABLE inference_execution_items (
  job_id INTEGER NOT NULL REFERENCES inference_execution_jobs(id) ON DELETE CASCADE,
  ordinal INTEGER NOT NULL CHECK (ordinal >= 0),
  client_image_id TEXT NOT NULL,
  encoding TEXT NOT NULL,
  byte_length INTEGER NOT NULL CHECK (byte_length > 0),
  sha256 TEXT NOT NULL,
  source_key TEXT NOT NULL,
  source_identity TEXT NOT NULL,
  status TEXT NOT NULL CHECK (
    status IN ('pending', 'ready', 'running', 'succeeded', 'failed', 'cancelled')
  ),
  backend TEXT,
  completed_at INTEGER,
  result_json TEXT CHECK (result_json IS NULL OR json_valid(result_json)),
  error_code TEXT,
  retryable INTEGER CHECK (retryable IS NULL OR retryable IN (0, 1)),
  PRIMARY KEY(job_id, ordinal),
  UNIQUE(job_id, client_image_id)
) WITHOUT ROWID, STRICT;
