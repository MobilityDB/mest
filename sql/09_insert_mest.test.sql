-------------------------------------------------------------------------------
-- Tests of the multi-entry indexes filled by inserting into their table: each
-- index is created on an empty table, so that every key goes through the
-- insertion of the access method rather than through the build, and answers
-- as the sequential scan after the inserts, after updates, and after deletes
-- and a vacuum
-------------------------------------------------------------------------------

DROP TABLE IF EXISTS tbl_multirange_insert;
CREATE TABLE tbl_multirange_insert(k int, i int4multirange);
DROP TABLE IF EXISTS tbl_path_insert;
CREATE TABLE tbl_path_insert(k int, p path);

-- The answers of a few queries on both tables, by whatever plan is allowed
CREATE FUNCTION pg_temp.answers() RETURNS text LANGUAGE plpgsql AS $$
DECLARE
  result text;
BEGIN
  SELECT string_agg(n::text, ',') INTO result FROM (
    SELECT COUNT(*) AS n FROM tbl_multirange_insert
      WHERE i && int4range(100, 110)
    UNION ALL
    SELECT COUNT(*) FROM tbl_multirange_insert
      WHERE i @> 1000
    UNION ALL
    SELECT COUNT(*) FROM tbl_multirange_insert
      WHERE i << int4range(50, 60)
    UNION ALL
    SELECT COUNT(*) FROM tbl_path_insert
      WHERE p && path '[(10,-1),(10,100)]'
    UNION ALL
    SELECT COUNT(*) FROM tbl_path_insert
      WHERE p |&> path '[(0,10),(100,10)]' ) s;
  RETURN result;
END;
$$;

-- Several thousand rows of several keys each, enough to split pages
CREATE FUNCTION pg_temp.fill() RETURNS void LANGUAGE sql AS $$
  INSERT INTO tbl_multirange_insert
  SELECT k, int4multirange(int4range(k % 1000, k % 1000 + 5),
    int4range(k % 1000 + 20, k % 1000 + 30), int4range(k, k + 2))
  FROM generate_series(1, 5000) AS k;
  INSERT INTO tbl_path_insert
  SELECT k, path(('[(' || k % 50 || ',' || k % 40 || '),(' || k % 50 + 50 ||
    ',50),(' || k % 50 + 100 || ',' || k % 30 || ')]')::path)
  FROM generate_series(1, 5000) AS k;
$$;

DROP TABLE IF EXISTS test_mest_insert;
CREATE TABLE test_mest_insert(step text, am text, answers text);

-- The answers of the sequential scan
SELECT pg_temp.fill();
INSERT INTO test_mest_insert SELECT 'inserted', 'seq', pg_temp.answers();
UPDATE tbl_multirange_insert SET k = k WHERE k % 7 = 0;
UPDATE tbl_path_insert SET k = k WHERE k % 7 = 0;
INSERT INTO test_mest_insert SELECT 'updated', 'seq', pg_temp.answers();
DELETE FROM tbl_multirange_insert WHERE k % 3 = 0;
DELETE FROM tbl_path_insert WHERE k % 3 = 0;
VACUUM tbl_multirange_insert, tbl_path_insert;
INSERT INTO test_mest_insert SELECT 'deleted', 'seq', pg_temp.answers();

-- The same steps with the indexes of each access method in place
CREATE FUNCTION pg_temp.steps(am text) RETURNS void LANGUAGE plpgsql AS $$
BEGIN
  TRUNCATE tbl_multirange_insert, tbl_path_insert;
  EXECUTE format('CREATE INDEX tbl_multirange_insert_idx ON '
    'tbl_multirange_insert USING %s(i)', am);
  EXECUTE format('CREATE INDEX tbl_path_insert_idx ON '
    'tbl_path_insert USING %s(p)', am);
  PERFORM pg_temp.fill();
  SET LOCAL enable_seqscan = off;
  INSERT INTO test_mest_insert SELECT 'inserted', am, pg_temp.answers();
  RESET enable_seqscan;
  UPDATE tbl_multirange_insert SET k = k WHERE k % 7 = 0;
  UPDATE tbl_path_insert SET k = k WHERE k % 7 = 0;
  SET LOCAL enable_seqscan = off;
  INSERT INTO test_mest_insert SELECT 'updated', am, pg_temp.answers();
  RESET enable_seqscan;
  DELETE FROM tbl_multirange_insert WHERE k % 3 = 0;
  DELETE FROM tbl_path_insert WHERE k % 3 = 0;
END;
$$;

SELECT pg_temp.steps('mgist');
VACUUM tbl_multirange_insert, tbl_path_insert;
SET enable_seqscan = off;
INSERT INTO test_mest_insert SELECT 'deleted', 'mgist', pg_temp.answers();
RESET enable_seqscan;
DROP INDEX tbl_multirange_insert_idx, tbl_path_insert_idx;

SELECT pg_temp.steps('mspgist');
VACUUM tbl_multirange_insert, tbl_path_insert;
SET enable_seqscan = off;
INSERT INTO test_mest_insert SELECT 'deleted', 'mspgist', pg_temp.answers();
RESET enable_seqscan;
DROP INDEX tbl_multirange_insert_idx, tbl_path_insert_idx;

-- Each index answers as the sequential scan at each step
SELECT t.step, t.am, t.answers = s.answers AS same
FROM test_mest_insert t JOIN test_mest_insert s
  ON s.step = t.step AND s.am = 'seq'
WHERE t.am <> 'seq'
ORDER BY t.step, t.am;

-- The answers themselves, so that a change of all of them shows
SELECT step, answers FROM test_mest_insert WHERE am = 'seq' ORDER BY step;

DROP TABLE test_mest_insert;
DROP TABLE tbl_multirange_insert;
DROP TABLE tbl_path_insert;
