-- ALICE catalog migration v10.
-- Embedded AIGC generation metadata (ComfyUI / A1111 / Forge / NovelAI)
-- and FTS5 trigram index expansion to include generation prompts and model names.

CREATE TABLE image_generation_metadata (
  image_id INTEGER PRIMARY KEY REFERENCES images(id) ON DELETE CASCADE,
  generator TEXT NOT NULL CHECK (generator IN ('a1111', 'comfyui', 'novelai', 'other')),
  positive_prompt TEXT NOT NULL DEFAULT '',
  negative_prompt TEXT NOT NULL DEFAULT '',
  model_name TEXT NOT NULL DEFAULT '',
  sampler TEXT NOT NULL DEFAULT '',
  seed TEXT NOT NULL DEFAULT '',
  steps INTEGER CHECK (steps IS NULL OR steps >= 0),
  cfg_scale REAL CHECK (cfg_scale IS NULL OR cfg_scale >= 0),
  raw_json TEXT NOT NULL DEFAULT '',
  updated_at INTEGER NOT NULL
);

CREATE INDEX idx_image_generation_metadata_generator
  ON image_generation_metadata(generator);

DROP TRIGGER IF EXISTS trg_image_assets_fts_insert;
DROP TRIGGER IF EXISTS trg_image_assets_fts_update;
DROP TRIGGER IF EXISTS trg_image_assets_fts_delete;
DROP TRIGGER IF EXISTS trg_image_user_attributes_fts_insert;
DROP TRIGGER IF EXISTS trg_image_user_attributes_fts_update;
DROP TRIGGER IF EXISTS trg_image_user_attributes_fts_delete;
DROP TRIGGER IF EXISTS trg_images_fts_delete;
DROP TABLE IF EXISTS image_search_fts;

CREATE VIRTUAL TABLE image_search_fts USING fts5(
  display_name,
  note,
  generation_text,
  tokenize='trigram'
);

INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
SELECT i.id,
       COALESCE((SELECT group_concat(a.normalized_name, ' ')
                 FROM image_assets a
                 WHERE a.image_id = i.id), ''),
       COALESCE((SELECT ua.note
                 FROM image_user_attributes ua
                 WHERE ua.image_id = i.id), ''),
       COALESCE((SELECT gm.positive_prompt || ' ' || gm.negative_prompt || ' ' || gm.model_name || ' ' || gm.sampler || ' ' || gm.seed
                 FROM image_generation_metadata gm
                 WHERE gm.image_id = i.id), '')
FROM images i;

CREATE TRIGGER trg_image_assets_fts_insert
AFTER INSERT ON image_assets
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         COALESCE((SELECT ua.note
                   FROM image_user_attributes ua
                   WHERE ua.image_id = NEW.image_id), ''),
         COALESCE((SELECT gm.positive_prompt || ' ' || gm.negative_prompt || ' ' || gm.model_name || ' ' || gm.sampler || ' ' || gm.seed
                   FROM image_generation_metadata gm
                   WHERE gm.image_id = NEW.image_id), '');
END;

CREATE TRIGGER trg_image_assets_fts_update
AFTER UPDATE OF display_name, normalized_name ON image_assets
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         COALESCE((SELECT ua.note
                   FROM image_user_attributes ua
                   WHERE ua.image_id = NEW.image_id), ''),
         COALESCE((SELECT gm.positive_prompt || ' ' || gm.negative_prompt || ' ' || gm.model_name || ' ' || gm.sampler || ' ' || gm.seed
                   FROM image_generation_metadata gm
                   WHERE gm.image_id = NEW.image_id), '');
END;

CREATE TRIGGER trg_image_assets_fts_delete
AFTER DELETE ON image_assets
BEGIN
  DELETE FROM image_search_fts WHERE rowid = OLD.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
  SELECT OLD.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = OLD.image_id), ''),
         COALESCE((SELECT ua.note
                   FROM image_user_attributes ua
                   WHERE ua.image_id = OLD.image_id), ''),
         COALESCE((SELECT gm.positive_prompt || ' ' || gm.negative_prompt || ' ' || gm.model_name || ' ' || gm.sampler || ' ' || gm.seed
                   FROM image_generation_metadata gm
                   WHERE gm.image_id = OLD.image_id), '')
  WHERE EXISTS (SELECT 1 FROM images WHERE id = OLD.image_id);
END;

CREATE TRIGGER trg_image_user_attributes_fts_insert
AFTER INSERT ON image_user_attributes
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         NEW.note,
         COALESCE((SELECT gm.positive_prompt || ' ' || gm.negative_prompt || ' ' || gm.model_name || ' ' || gm.sampler || ' ' || gm.seed
                   FROM image_generation_metadata gm
                   WHERE gm.image_id = NEW.image_id), '');
END;

CREATE TRIGGER trg_image_user_attributes_fts_update
AFTER UPDATE OF note ON image_user_attributes
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         NEW.note,
         COALESCE((SELECT gm.positive_prompt || ' ' || gm.negative_prompt || ' ' || gm.model_name || ' ' || gm.sampler || ' ' || gm.seed
                   FROM image_generation_metadata gm
                   WHERE gm.image_id = NEW.image_id), '');
END;

CREATE TRIGGER trg_image_user_attributes_fts_delete
AFTER DELETE ON image_user_attributes
BEGIN
  DELETE FROM image_search_fts WHERE rowid = OLD.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
  SELECT OLD.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = OLD.image_id), ''),
         '',
         COALESCE((SELECT gm.positive_prompt || ' ' || gm.negative_prompt || ' ' || gm.model_name || ' ' || gm.sampler || ' ' || gm.seed
                   FROM image_generation_metadata gm
                   WHERE gm.image_id = OLD.image_id), '')
  WHERE EXISTS (SELECT 1 FROM images WHERE id = OLD.image_id);
END;

CREATE TRIGGER trg_image_generation_metadata_fts_insert
AFTER INSERT ON image_generation_metadata
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         COALESCE((SELECT ua.note
                   FROM image_user_attributes ua
                   WHERE ua.image_id = NEW.image_id), ''),
         NEW.positive_prompt || ' ' || NEW.negative_prompt || ' ' || NEW.model_name || ' ' || NEW.sampler || ' ' || NEW.seed;
END;

CREATE TRIGGER trg_image_generation_metadata_fts_update
AFTER UPDATE OF positive_prompt, negative_prompt, model_name, sampler, seed ON image_generation_metadata
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         COALESCE((SELECT ua.note
                   FROM image_user_attributes ua
                   WHERE ua.image_id = NEW.image_id), ''),
         NEW.positive_prompt || ' ' || NEW.negative_prompt || ' ' || NEW.model_name || ' ' || NEW.sampler || ' ' || NEW.seed;
END;

CREATE TRIGGER trg_image_generation_metadata_fts_delete
AFTER DELETE ON image_generation_metadata
BEGIN
  DELETE FROM image_search_fts WHERE rowid = OLD.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note, generation_text)
  SELECT OLD.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = OLD.image_id), ''),
         COALESCE((SELECT ua.note
                   FROM image_user_attributes ua
                   WHERE ua.image_id = OLD.image_id), ''),
         ''
  WHERE EXISTS (SELECT 1 FROM images WHERE id = OLD.image_id);
END;

CREATE TRIGGER trg_images_fts_delete
AFTER DELETE ON images
BEGIN
  DELETE FROM image_search_fts WHERE rowid = OLD.id;
END;
