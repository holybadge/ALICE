-- ALICE catalog migration v5.
-- User-owned image attributes are independent from model rating tags.

CREATE TABLE image_user_attributes (
  image_id INTEGER PRIMARY KEY REFERENCES images(id) ON DELETE CASCADE,
  favorite INTEGER NOT NULL DEFAULT 0 CHECK (favorite IN (0, 1)),
  rating INTEGER CHECK (rating IS NULL OR (rating >= 0 AND rating <= 5)),
  note TEXT NOT NULL DEFAULT '' CHECK (length(note) <= 4000),
  updated_at INTEGER NOT NULL
) WITHOUT ROWID, STRICT;
