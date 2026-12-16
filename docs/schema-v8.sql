-- ALICE catalog migration v8.
-- Adds per-model semantic embedding vectors for CLIP / SigLIP multimodal search
-- and L3 semantic near-duplicate variant grouping.

CREATE TABLE image_embeddings (
  image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
  model_id TEXT NOT NULL CHECK (length(model_id) > 0),
  model_revision TEXT NOT NULL CHECK (length(model_revision) > 0),
  dimension INTEGER NOT NULL CHECK (dimension > 0),
  quantization TEXT NOT NULL CHECK (quantization IN ('fp16', 'int8', 'fp32')),
  vector_blob BLOB NOT NULL CHECK (length(vector_blob) > 0),
  scale REAL NOT NULL DEFAULT 1.0 CHECK (scale > 0.0),
  l2_norm REAL NOT NULL DEFAULT 1.0 CHECK (l2_norm > 0.0),
  created_at INTEGER NOT NULL,
  updated_at INTEGER NOT NULL,
  PRIMARY KEY (model_id, model_revision, image_id)
) WITHOUT ROWID, STRICT;

CREATE INDEX idx_image_embeddings_image
  ON image_embeddings(image_id);
