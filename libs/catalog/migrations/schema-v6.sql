-- ALICE catalog migration v6.
-- Image color attributes become ranked visual dominant colors.
-- The scalar columns hue/saturation/lightness/color_bucket now describe the
-- primary dominant color (image_color_swatches rank 0) instead of a pixel
-- average; the historical average Oklab columns are renamed to make that
-- explicit. Legacy databases already store their single average color as the
-- rank-0 swatch, so no swatch backfill is required.

ALTER TABLE images RENAME COLUMN average_oklab_l TO primary_oklab_l;
ALTER TABLE images RENAME COLUMN average_oklab_a TO primary_oklab_a;
ALTER TABLE images RENAME COLUMN average_oklab_b TO primary_oklab_b;
