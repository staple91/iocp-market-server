-- 정합성 검사: 테스트 후 실행. value 와 expected 가 모두 같아야 한다.
-- 수수료가 없으므로 골드 총량과 아이템 총개수는 거래를 아무리 해도 변하지 않아야 한다.

USE portfolio_market;

SELECT 'total_gold' AS check_name,
       (SELECT SUM(gold) FROM account) AS value,
       2000 * 1000000 AS expected
UNION ALL
SELECT 'total_items',
       (SELECT COUNT(*) FROM inventory) + (SELECT COUNT(*) FROM market),
       20000
UNION ALL
SELECT 'item_in_both_inventory_and_market',
       (SELECT COUNT(*) FROM inventory i JOIN market m ON m.item_uid = i.item_uid),
       0
UNION ALL
SELECT 'negative_gold',
       (SELECT COUNT(*) FROM account WHERE gold < 0),
       0
UNION ALL
SELECT 'sold_count_in_log',
       (SELECT COUNT(*) FROM market_log WHERE result = 1),
       NULL;
