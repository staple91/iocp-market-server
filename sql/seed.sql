-- 테스트 데이터: 계정 2,000개, 계정당 골드 1,000,000, 아이템 10개 (총 20,000개)
-- item_uid = 100000 + n, 계정 = n / 10 + 1

USE portfolio_market;
SET SESSION cte_max_recursion_depth = 100000;

TRUNCATE TABLE market_log;
TRUNCATE TABLE market;
TRUNCATE TABLE inventory;
TRUNCATE TABLE account;

INSERT INTO account (account_id, gold)
WITH RECURSIVE seq (n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM seq WHERE n < 2000)
SELECT n, 1000000 FROM seq;

INSERT INTO inventory (item_uid, account_id, item_id, count)
WITH RECURSIVE seq (n) AS (SELECT 0 UNION ALL SELECT n + 1 FROM seq WHERE n < 19999)
SELECT 100000 + n, n DIV 10 + 1, (n * 7) % 50 + 1, 1 FROM seq;
