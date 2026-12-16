-- ALICE catalog migration v4.
-- Makes inference execution input descriptors explicitly disjoint.

ALTER TABLE inference_execution_items RENAME TO inference_execution_items_v3;

CREATE TABLE inference_execution_items (
  job_id INTEGER NOT NULL REFERENCES inference_execution_jobs(id) ON DELETE CASCADE,
  ordinal INTEGER NOT NULL CHECK (ordinal >= 0),
  client_image_id TEXT NOT NULL,
  input_kind TEXT NOT NULL CHECK (input_kind IN ('upload', 'catalog')),
  encoding TEXT,
  byte_length INTEGER,
  sha256 TEXT,
  source_key TEXT,
  source_identity TEXT,
  status TEXT NOT NULL CHECK (
    status IN ('pending', 'ready', 'running', 'succeeded', 'failed', 'cancelled')
  ),
  backend TEXT,
  completed_at INTEGER,
  result_json TEXT CHECK (result_json IS NULL OR json_valid(result_json)),
  error_code TEXT,
  retryable INTEGER CHECK (retryable IS NULL OR retryable IN (0, 1)),
  CHECK (
    (input_kind = 'upload' AND
      encoding IS NOT NULL AND encoding <> '' AND
      byte_length IS NOT NULL AND byte_length > 0 AND
      sha256 IS NOT NULL AND sha256 <> '' AND
      source_key IS NULL AND source_identity IS NULL)
    OR
    (input_kind = 'catalog' AND
      encoding IS NULL AND byte_length IS NULL AND sha256 IS NULL AND
      source_key IS NOT NULL AND source_key <> '' AND
      source_identity IS NOT NULL AND source_identity <> '')
  ),
  PRIMARY KEY(job_id, ordinal),
  UNIQUE(job_id, client_image_id)
) WITHOUT ROWID, STRICT;

-- v3 had no discriminator and required both descriptor groups. Its only producer
-- was the catalog execution prototype, so preserve the source descriptor and
-- remove the placeholder upload fields while upgrading.
INSERT INTO inference_execution_items(
  job_id,ordinal,client_image_id,input_kind,source_key,source_identity,status,
  backend,completed_at,result_json,error_code,retryable
)
SELECT
  job_id,ordinal,client_image_id,'catalog',source_key,source_identity,status,
  backend,completed_at,result_json,error_code,retryable
FROM inference_execution_items_v3;

DROP TABLE inference_execution_items_v3;
