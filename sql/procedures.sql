-- 거래소 저장 프로시저 (MySQL 8.0)
--
-- 서버는 CALL 만 한다. 쓰기 프로시저(등록/구매/취소)는 안에서 트랜잭션을 열고 닫음.
-- 데드락(1213)/락 대기 초과(1205)는 롤백 후 에러를 그대로 던지고, 재시도는 서버(MarketDao.cpp)가 CALL 을 다시 함.
-- 트랜잭션 안에서 START TRANSACTION 을 또 만나면 앞의 게 자동 커밋되니까 이 프로시저들끼리는 묶어서 부르면 안 됨
-- 첫 결과 셋 첫 컬럼이 결과 코드. 값은 Common/Protocol.h 의 Result 랑 같음
--   0 OK, 4 ACCOUNT_NOT_FOUND, 5 ITEM_NOT_FOUND, 6 LISTING_NOT_FOUND,
--   7 NOT_OWNER, 8 CANNOT_BUY_OWN, 9 NOT_ENOUGH_GOLD, 10 GOLD_OVERFLOW
-- 인자는 p_, 변수는 v_ 붙임. 컬럼 이름이랑 같으면 컬럼 대신 변수로 읽혀서 조건이 엉뚱하게 됨
--
-- 관리자 계정으로 실행 (DEFINER 권한으로 돌아서 앱 계정은 EXECUTE 만 있으면 됨)

USE portfolio_market;

DROP PROCEDURE IF EXISTS sp_login;
DROP PROCEDURE IF EXISTS sp_get_inventory;
DROP PROCEDURE IF EXISTS sp_market_register;
DROP PROCEDURE IF EXISTS sp_market_list;
DROP PROCEDURE IF EXISTS sp_market_buy;
DROP PROCEDURE IF EXISTS sp_market_cancel;

DELIMITER $$

-- 결과: (result)
CREATE PROCEDURE sp_login(IN p_account_id BIGINT)
BEGIN
    IF EXISTS (SELECT 1 FROM account WHERE account_id = p_account_id) THEN
        SELECT 0 AS result;
    ELSE
        SELECT 4 AS result;
    END IF;
END$$

-- 결과 셋 2개: (result, gold) / (item_uid, item_id, count) 목록
-- 계정 없으면 첫 번째만
CREATE PROCEDURE sp_get_inventory(IN p_account_id BIGINT)
body: BEGIN
    DECLARE v_gold BIGINT DEFAULT NULL;
    DECLARE CONTINUE HANDLER FOR NOT FOUND BEGIN END;   -- 행 없으면 변수 NULL 그대로

    SELECT gold INTO v_gold FROM account WHERE account_id = p_account_id;
    IF v_gold IS NULL THEN
        SELECT 4 AS result, 0 AS gold;
        LEAVE body;
    END IF;

    SELECT 0 AS result, v_gold AS gold;

    SELECT item_uid, item_id, count
      FROM inventory
     WHERE account_id = p_account_id
     ORDER BY item_uid
     LIMIT 200;
END$$

-- 등록: 인벤에서 빼고 거래소에 넣음. 아이템은 항상 둘 중 한 곳에만
-- 결과: (result, market_id)
CREATE PROCEDURE sp_market_register(IN p_seller_id BIGINT, IN p_item_uid BIGINT, IN p_price BIGINT)
body: BEGIN
    DECLARE v_item_id   INT    DEFAULT NULL;
    DECLARE v_count     INT    DEFAULT NULL;
    DECLARE v_market_id BIGINT DEFAULT NULL;
    DECLARE CONTINUE HANDLER FOR NOT FOUND BEGIN END;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION
    BEGIN
        ROLLBACK;
        RESIGNAL;   -- 원래 에러 번호 그대로 서버로 (1213 이면 서버가 재시도)
    END;

    START TRANSACTION;

    -- 내 거 맞는지 보면서 잠금
    SELECT item_id, count INTO v_item_id, v_count
      FROM inventory
     WHERE item_uid = p_item_uid AND account_id = p_seller_id
       FOR UPDATE;

    IF v_item_id IS NULL THEN
        ROLLBACK;
        SELECT 5 AS result, 0 AS market_id;
        LEAVE body;
    END IF;

    DELETE FROM inventory WHERE item_uid = p_item_uid;
    IF ROW_COUNT() <> 1 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'sp_market_register: inventory delete';
    END IF;

    -- item_uid UNIQUE 라서 꼬여도 같은 아이템 두 번은 못 올라감
    INSERT INTO market (seller_id, item_uid, item_id, count, price, reg_time)
    VALUES (p_seller_id, p_item_uid, v_item_id, v_count, p_price, NOW());
    SET v_market_id = LAST_INSERT_ID();

    COMMIT;
    SELECT 0 AS result, v_market_id AS market_id;
END$$

-- 목록: OFFSET 안 쓰고 마지막으로 본 (price, market_id) 다음부터.
-- 뒤 페이지도 인덱스에서 바로 찾아서 속도 일정. p_item_id 0 이면 전체
-- 결과: (market_id, seller_id, item_id, count, price) 목록. 결과 코드 없음
CREATE PROCEDURE sp_market_list(IN p_item_id INT, IN p_last_price BIGINT, IN p_last_market_id BIGINT)
BEGIN
    IF p_item_id > 0 THEN
        SELECT market_id, seller_id, item_id, count, price
          FROM market
         WHERE item_id = p_item_id
           AND (price > p_last_price OR (price = p_last_price AND market_id > p_last_market_id))
         ORDER BY price, market_id
         LIMIT 20;
    ELSE
        SELECT market_id, seller_id, item_id, count, price
          FROM market
         WHERE price > p_last_price OR (price = p_last_price AND market_id > p_last_market_id)
         ORDER BY price, market_id
         LIMIT 20;
    END IF;
END$$

-- 구매: 등록 건 잠금 → 골드 잠금(계정 번호순) → 골드 이동 → 로그 → 삭제 → 지급
-- 결과: (result, item_uid, remain_gold)
CREATE PROCEDURE sp_market_buy(IN p_buyer_id BIGINT, IN p_market_id BIGINT)
body: BEGIN
    DECLARE v_seller_id   BIGINT DEFAULT NULL;
    DECLARE v_item_uid    BIGINT DEFAULT NULL;
    DECLARE v_item_id     INT    DEFAULT NULL;
    DECLARE v_count       INT    DEFAULT NULL;
    DECLARE v_price       BIGINT DEFAULT NULL;
    DECLARE v_first_gold  BIGINT DEFAULT NULL;
    DECLARE v_second_gold BIGINT DEFAULT NULL;
    DECLARE v_buyer_gold  BIGINT DEFAULT NULL;
    DECLARE v_seller_gold BIGINT DEFAULT NULL;
    DECLARE CONTINUE HANDLER FOR NOT FOUND BEGIN END;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION
    BEGIN
        ROLLBACK;
        RESIGNAL;
    END;

    START TRANSACTION;

    -- 1) 등록 건 잠금. 여러 명이 동시에 오면 먼저 잡은 한 명만 진행,
    --    나머지는 기다렸다가 행이 없어진 걸 보고 6(LISTING_NOT_FOUND)
    SELECT seller_id, item_uid, item_id, count, price
      INTO v_seller_id, v_item_uid, v_item_id, v_count, v_price
      FROM market
     WHERE market_id = p_market_id
       FOR UPDATE;

    IF v_seller_id IS NULL THEN
        ROLLBACK;
        SELECT 6 AS result, 0 AS item_uid, 0 AS remain_gold;
        LEAVE body;
    END IF;

    IF v_seller_id = p_buyer_id THEN
        ROLLBACK;
        SELECT 8 AS result, 0 AS item_uid, 0 AS remain_gold;
        LEAVE body;
    END IF;

    -- 2) 계정은 항상 번호 작은 쪽부터 잠금.
    --    A→B, B→A 구매가 동시에 와도 순서가 같으니 데드락 안 남
    SELECT gold INTO v_first_gold  FROM account WHERE account_id = LEAST(p_buyer_id, v_seller_id)    FOR UPDATE;
    SELECT gold INTO v_second_gold FROM account WHERE account_id = GREATEST(p_buyer_id, v_seller_id) FOR UPDATE;

    IF v_first_gold IS NULL OR v_second_gold IS NULL THEN
        ROLLBACK;
        SELECT 4 AS result, 0 AS item_uid, 0 AS remain_gold;
        LEAVE body;
    END IF;

    IF p_buyer_id < v_seller_id THEN
        SET v_buyer_gold = v_first_gold, v_seller_gold = v_second_gold;
    ELSE
        SET v_buyer_gold = v_second_gold, v_seller_gold = v_first_gold;
    END IF;

    IF v_buyer_gold < v_price THEN
        ROLLBACK;
        SELECT 9 AS result, 0 AS item_uid, 0 AS remain_gold;
        LEAVE body;
    END IF;

    IF v_seller_gold > 9223372036854775807 - v_price THEN
        ROLLBACK;
        SELECT 10 AS result, 0 AS item_uid, 0 AS remain_gold;
        LEAVE body;
    END IF;

    -- 3) 골드 이동
    UPDATE account SET gold = gold - v_price WHERE account_id = p_buyer_id;
    IF ROW_COUNT() <> 1 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'sp_market_buy: buyer gold';
    END IF;

    UPDATE account SET gold = gold + v_price WHERE account_id = v_seller_id;
    IF ROW_COUNT() <> 1 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'sp_market_buy: seller gold';
    END IF;

    -- 4) 기록 남기고 등록 건 삭제
    INSERT INTO market_log (market_id, seller_id, buyer_id, item_uid, item_id, count, price, result, reg_time, done_time)
    SELECT market_id, seller_id, p_buyer_id, item_uid, item_id, count, price, 1, reg_time, NOW()
      FROM market
     WHERE market_id = p_market_id;
    IF ROW_COUNT() <> 1 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'sp_market_buy: log';
    END IF;

    DELETE FROM market WHERE market_id = p_market_id;
    IF ROW_COUNT() <> 1 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'sp_market_buy: market delete';
    END IF;

    -- 5) 구매자 인벤으로 (item_uid 유지)
    INSERT INTO inventory (item_uid, account_id, item_id, count)
    VALUES (v_item_uid, p_buyer_id, v_item_id, v_count);

    COMMIT;
    SELECT 0 AS result, v_item_uid AS item_uid, v_buyer_gold - v_price AS remain_gold;
END$$

-- 취소: 잠금 → 주인 확인 → 로그 → 삭제 → 인벤으로
-- 결과: (result, item_uid)
CREATE PROCEDURE sp_market_cancel(IN p_seller_id BIGINT, IN p_market_id BIGINT)
body: BEGIN
    DECLARE v_seller_id BIGINT DEFAULT NULL;
    DECLARE v_item_uid  BIGINT DEFAULT NULL;
    DECLARE v_item_id   INT    DEFAULT NULL;
    DECLARE v_count     INT    DEFAULT NULL;
    DECLARE CONTINUE HANDLER FOR NOT FOUND BEGIN END;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION
    BEGIN
        ROLLBACK;
        RESIGNAL;
    END;

    START TRANSACTION;

    SELECT seller_id, item_uid, item_id, count
      INTO v_seller_id, v_item_uid, v_item_id, v_count
      FROM market
     WHERE market_id = p_market_id
       FOR UPDATE;

    IF v_seller_id IS NULL THEN
        ROLLBACK;
        SELECT 6 AS result, 0 AS item_uid;
        LEAVE body;
    END IF;

    IF v_seller_id <> p_seller_id THEN
        ROLLBACK;
        SELECT 7 AS result, 0 AS item_uid;
        LEAVE body;
    END IF;

    INSERT INTO market_log (market_id, seller_id, buyer_id, item_uid, item_id, count, price, result, reg_time, done_time)
    SELECT market_id, seller_id, NULL, item_uid, item_id, count, price, 2, reg_time, NOW()
      FROM market
     WHERE market_id = p_market_id;
    IF ROW_COUNT() <> 1 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'sp_market_cancel: log';
    END IF;

    DELETE FROM market WHERE market_id = p_market_id;
    IF ROW_COUNT() <> 1 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'sp_market_cancel: market delete';
    END IF;

    INSERT INTO inventory (item_uid, account_id, item_id, count)
    VALUES (v_item_uid, p_seller_id, v_item_id, v_count);

    COMMIT;
    SELECT 0 AS result, v_item_uid AS item_uid;
END$$

DELIMITER ;
