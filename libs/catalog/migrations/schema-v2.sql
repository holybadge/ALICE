-- Tagger local catalog migration v2.
-- Fingerprint analysis metadata makes unchanged duplicate scans reusable.

ALTER TABLE images ADD COLUMN fingerprint_file_size INTEGER
  CHECK (fingerprint_file_size IS NULL OR fingerprint_file_size >= 0);
ALTER TABLE images ADD COLUMN fingerprint_modified_at INTEGER;
ALTER TABLE images ADD COLUMN fingerprint_mean REAL;
ALTER TABLE images ADD COLUMN fingerprint_deviation REAL
  CHECK (fingerprint_deviation IS NULL OR fingerprint_deviation >= 0.0);
ALTER TABLE images ADD COLUMN fingerprint_updated_at INTEGER;
