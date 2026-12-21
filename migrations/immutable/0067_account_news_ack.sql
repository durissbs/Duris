-- Account-level news acknowledgement, with the same binary digest representation
-- as player_data.last_read_news_hash. Existing characters retain their own hash.
SET @account_news_sql = IF(EXISTS(
    SELECT 1 FROM information_schema.columns
    WHERE table_schema=DATABASE() AND table_name='accounts'
      AND column_name='last_read_news_hash'),
    'SELECT 1',
    'ALTER TABLE accounts ADD COLUMN last_read_news_hash VARBINARY(64) NOT NULL DEFAULT ''''');
PREPARE account_news_stmt FROM @account_news_sql;
EXECUTE account_news_stmt;
DEALLOCATE PREPARE account_news_stmt;
