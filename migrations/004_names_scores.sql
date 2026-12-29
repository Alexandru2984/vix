-- Names that only the holder of a player code may use. The code itself is
-- never stored; `owner` is its SHA-256 digest.
CREATE TABLE IF NOT EXISTS vix_names (
  name_key TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  owner TEXT NOT NULL,
  claimed_at TIMESTAMPTZ NOT NULL DEFAULT now()
);

-- Scores that others can try to beat: the official results of a daily
-- challenge (`daily_day` and `owner` set) and results shared as a link.
CREATE TABLE IF NOT EXISTS vix_scores (
  id TEXT PRIMARY KEY,
  seed TEXT NOT NULL,
  mode TEXT NOT NULL,
  map TEXT NOT NULL,
  name TEXT NOT NULL,
  score INTEGER NOT NULL CHECK (score >= 0),
  daily_day DATE,
  owner TEXT,
  created_at TIMESTAMPTZ NOT NULL DEFAULT now(),
  CHECK (daily_day IS NULL OR owner IS NOT NULL)
);

CREATE UNIQUE INDEX IF NOT EXISTS idx_vix_scores_one_attempt
  ON vix_scores (daily_day, owner)
  WHERE daily_day IS NOT NULL;

CREATE INDEX IF NOT EXISTS idx_vix_scores_created_at
  ON vix_scores (created_at DESC);
