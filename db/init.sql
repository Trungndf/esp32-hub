CREATE TABLE IF NOT EXISTS devices (
  id        TEXT PRIMARY KEY,
  name      TEXT,
  info      JSONB DEFAULT '{}'::jsonb,
  last_seen TIMESTAMPTZ
);

CREATE TABLE IF NOT EXISTS telemetry (
  id        BIGSERIAL PRIMARY KEY,
  device_id TEXT NOT NULL REFERENCES devices(id) ON DELETE CASCADE,
  data      JSONB NOT NULL,
  ts        TIMESTAMPTZ NOT NULL DEFAULT now()
);
CREATE INDEX IF NOT EXISTS idx_telemetry_dev_ts ON telemetry(device_id, ts DESC);

CREATE TABLE IF NOT EXISTS commands (
  id         BIGSERIAL PRIMARY KEY,
  device_id  TEXT NOT NULL,
  command    TEXT NOT NULL,
  payload    JSONB NOT NULL DEFAULT '{}'::jsonb,
  status     TEXT NOT NULL DEFAULT 'pending',  -- pending | sent | ok | error
  result     JSONB,
  created_at TIMESTAMPTZ NOT NULL DEFAULT now(),
  sent_at    TIMESTAMPTZ,
  acked_at   TIMESTAMPTZ
);
CREATE INDEX IF NOT EXISTS idx_commands_dev ON commands(device_id, status);
