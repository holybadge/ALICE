-- ALICE catalog migration v7.
-- Extends inference_runs.backend to support Windows ML and DirectML execution providers.

CREATE TABLE inference_runs_v7 (
  id INTEGER PRIMARY KEY,
  uuid TEXT NOT NULL UNIQUE,
  model_id INTEGER NOT NULL REFERENCES models(id) ON DELETE RESTRICT,
  backend TEXT NOT NULL
    CHECK (backend IN ('onnx_cpu', 'onnx_cuda', 'onnx_winml', 'onnx_directml', 'tensorrt', 'remote')),
  status TEXT NOT NULL
    CHECK (status IN ('queued', 'running', 'succeeded', 'failed', 'cancelled')),
  remote_request_id TEXT,
  started_at INTEGER,
  completed_at INTEGER,
  error_code TEXT,
  error_message TEXT,
  created_at INTEGER NOT NULL
) STRICT;

INSERT INTO inference_runs_v7(
  id, uuid, model_id, backend, status, remote_request_id,
  started_at, completed_at, error_code, error_message, created_at
)
SELECT
  id, uuid, model_id, backend, status, remote_request_id,
  started_at, completed_at, error_code, error_message, created_at
FROM inference_runs;

DROP TABLE inference_runs;
ALTER TABLE inference_runs_v7 RENAME TO inference_runs;

CREATE INDEX idx_inference_runs_model_status
  ON inference_runs(model_id, status, created_at DESC);
