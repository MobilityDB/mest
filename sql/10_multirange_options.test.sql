-------------------------------------------------------------------------------
-- Tests of the number of keys that a multirange is given: one per range, or at
-- most max_ranges, each then covering several consecutive ranges
-------------------------------------------------------------------------------

SELECT ranges('{[1,3), [5,7), [9,11)}'::int4multirange);
SELECT ranges('{[1,3), [5,7), [9,11)}'::int4multirange, 2);
SELECT ranges('{[1,3), [5,7), [9,11)}'::int4multirange, 1);
SELECT ranges('{}'::int4multirange);

DROP TABLE IF EXISTS tbl_mr_options;
CREATE TABLE tbl_mr_options(k int, mr int4multirange);
-- The ranges of a value lie far apart, and every tenth value has five of them
INSERT INTO tbl_mr_options
SELECT k, (SELECT range_agg(int4range(k + i * 1000, k + i * 1000 + 5))
  FROM generate_series(0, CASE WHEN k % 10 = 0 THEN 4 ELSE 1 END) AS i)
FROM generate_series(1, 1000) AS k;

CREATE INDEX tbl_mr_options_mgist_idx ON tbl_mr_options USING MGIST(mr);
CREATE INDEX tbl_mr_options_mgist_2_idx ON tbl_mr_options
  USING MGIST(mr multirange_mrtree_ops (max_ranges = 2));
CREATE INDEX tbl_mr_options_mspgist_idx ON tbl_mr_options USING MSPGIST(mr);
CREATE INDEX tbl_mr_options_mspgist_2_idx ON tbl_mr_options
  USING MSPGIST(mr multirange_mquadtree_ops (max_ranges = 2));
SELECT relname, reltuples FROM pg_class
WHERE relname LIKE 'tbl_mr_options_%' ORDER BY relname;
DROP INDEX tbl_mr_options_mgist_idx, tbl_mr_options_mgist_2_idx,
  tbl_mr_options_mspgist_idx, tbl_mr_options_mspgist_2_idx;

-- Queries that merged ranges could answer wrongly: a key may be larger than
-- any range of its value, and cover gaps that the query does not cover
CREATE TABLE tbl_mr_queries(q text, no_idx bigint);
INSERT INTO tbl_mr_queries(q) VALUES
  ('mr = (SELECT mr FROM tbl_mr_options WHERE k = 10)'),
  ('mr = (SELECT mr FROM tbl_mr_options WHERE k = 11)'),
  ('mr <@ int4multirange ''{[0,60), [1000,1060), [2000,2060), [3000,3060), [4000,4060)}'''),
  ('mr <@ int4multirange ''{[0,60), [1000,1060)}'''),
  ('mr @> int4multirange ''{[21,23), [2021,2023)}'''),
  ('mr @> int4multirange ''{[21,23), [1021,1023)}'''),
  ('mr && int4multirange ''{[500,510), [3500,3510)}'''),
  ('mr && int4range ''[2500,2510)'''),
  ('mr @> 1500'),
  ('mr -|- int4multirange ''{[4015,4100)}'''),
  ('mr << int4range ''[1100,1200)''');

CREATE FUNCTION pg_temp.answer(q text) RETURNS bigint LANGUAGE plpgsql AS $$
DECLARE
  result bigint;
BEGIN
  EXECUTE 'SELECT COUNT(*) FROM tbl_mr_options WHERE ' || q INTO result;
  RETURN result;
END;
$$;

UPDATE tbl_mr_queries SET no_idx = pg_temp.answer(q);
SELECT * FROM tbl_mr_queries ORDER BY q;

-- The queries that an index answers otherwise than the sequential scan
SET enable_seqscan = off;
CREATE INDEX tbl_mr_options_idx ON tbl_mr_options USING MGIST(mr);
SELECT * FROM tbl_mr_queries WHERE no_idx <> pg_temp.answer(q);
DROP INDEX tbl_mr_options_idx;
CREATE INDEX tbl_mr_options_idx ON tbl_mr_options
  USING MGIST(mr multirange_mrtree_ops (max_ranges = 2));
SELECT * FROM tbl_mr_queries WHERE no_idx <> pg_temp.answer(q);
DROP INDEX tbl_mr_options_idx;
CREATE INDEX tbl_mr_options_idx ON tbl_mr_options USING MSPGIST(mr);
SELECT * FROM tbl_mr_queries WHERE no_idx <> pg_temp.answer(q);
DROP INDEX tbl_mr_options_idx;
CREATE INDEX tbl_mr_options_idx ON tbl_mr_options
  USING MSPGIST(mr multirange_mquadtree_ops (max_ranges = 2));
SELECT * FROM tbl_mr_queries WHERE no_idx <> pg_temp.answer(q);
RESET enable_seqscan;

DROP TABLE tbl_mr_queries;
DROP TABLE tbl_mr_options;
