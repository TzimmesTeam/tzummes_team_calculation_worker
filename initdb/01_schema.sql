CREATE TABLE IF NOT EXISTS flow (
    id            BIGSERIAL          PRIMARY KEY,
    date          TEXT               NOT NULL,
    type          TEXT               NOT NULL,
    amount        DOUBLE PRECISION   NOT NULL,
    balance_after DOUBLE PRECISION   NOT NULL,
    days          INTEGER            NOT NULL
);

CREATE TABLE IF NOT EXISTS deal (
    id       BIGINT   PRIMARY KEY,
    run_id   BIGINT   NOT NULL,
    batch_id BIGINT   NOT NULL,
    flow_ids BIGINT[] NOT NULL DEFAULT '{}',
    status   TEXT     NOT NULL
                     CHECK (status IN ('ok','error'))
);

CREATE INDEX IF NOT EXISTS idx_deal_run    ON deal (run_id);
CREATE INDEX IF NOT EXISTS idx_deal_batch  ON deal (batch_id);
CREATE INDEX IF NOT EXISTS idx_deal_status ON deal (status);