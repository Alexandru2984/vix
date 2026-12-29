ALTER TABLE vix_matches
  ADD COLUMN IF NOT EXISTS mode TEXT NOT NULL DEFAULT 'rush';

ALTER TABLE vix_matches
  ADD COLUMN IF NOT EXISTS map TEXT NOT NULL DEFAULT 'center';

CREATE INDEX IF NOT EXISTS idx_vix_match_players_human_ended_at
  ON vix_match_players (ended_at DESC)
  WHERE NOT is_bot;
