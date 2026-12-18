-- ALICE catalog migration v9.
-- Full-text trigram index over image filenames and user notes for fast substring search.

CREATE VIRTUAL TABLE image_search_fts USING fts5(
  display_name,
  note,
  tokenize='trigram'
);

INSERT INTO image_search_fts(rowid, display_name, note)
SELECT i.id,
       COALESCE((SELECT group_concat(a.normalized_name, ' ')
                 FROM image_assets a
                 WHERE a.image_id = i.id), ''),
       COALESCE((SELECT ua.note
                 FROM image_user_attributes ua
                 WHERE ua.image_id = i.id), '')
FROM images i;

CREATE TRIGGER trg_image_assets_fts_insert
AFTER INSERT ON image_assets
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         COALESCE((SELECT ua.note
                   FROM image_user_attributes ua
                   WHERE ua.image_id = NEW.image_id), '');
END;

CREATE TRIGGER trg_image_assets_fts_update
AFTER UPDATE OF display_name, normalized_name ON image_assets
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         COALESCE((SELECT ua.note
                   FROM image_user_attributes ua
                   WHERE ua.image_id = NEW.image_id), '');
END;

CREATE TRIGGER trg_image_assets_fts_delete
AFTER DELETE ON image_assets
BEGIN
  DELETE FROM image_search_fts WHERE rowid = OLD.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note)
  SELECT OLD.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = OLD.image_id), ''),
         COALESCE((SELECT ua.note
                   FROM image_user_attributes ua
                   WHERE ua.image_id = OLD.image_id), '')
  WHERE EXISTS (SELECT 1 FROM images WHERE id = OLD.image_id);
END;

CREATE TRIGGER trg_image_user_attributes_fts_insert
AFTER INSERT ON image_user_attributes
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         NEW.note;
END;

CREATE TRIGGER trg_image_user_attributes_fts_update
AFTER UPDATE OF note ON image_user_attributes
BEGIN
  DELETE FROM image_search_fts WHERE rowid = NEW.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note)
  SELECT NEW.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = NEW.image_id), ''),
         NEW.note;
END;

CREATE TRIGGER trg_image_user_attributes_fts_delete
AFTER DELETE ON image_user_attributes
BEGIN
  DELETE FROM image_search_fts WHERE rowid = OLD.image_id;
  INSERT INTO image_search_fts(rowid, display_name, note)
  SELECT OLD.image_id,
         COALESCE((SELECT group_concat(a.normalized_name, ' ')
                   FROM image_assets a
                   WHERE a.image_id = OLD.image_id), ''),
         ''
  WHERE EXISTS (SELECT 1 FROM images WHERE id = OLD.image_id);
END;

CREATE TRIGGER trg_images_fts_delete
AFTER DELETE ON images
BEGIN
  DELETE FROM image_search_fts WHERE rowid = OLD.id;
END;
