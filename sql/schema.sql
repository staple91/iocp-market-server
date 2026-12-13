-- 거래소 포트폴리오 서버 스키마 (MySQL 8.0, InnoDB)

CREATE DATABASE IF NOT EXISTS portfolio_market DEFAULT CHARACTER SET utf8mb4;
USE portfolio_market;

DROP TABLE IF EXISTS market_log;
DROP TABLE IF EXISTS market;
DROP TABLE IF EXISTS inventory;
DROP TABLE IF EXISTS account;

CREATE TABLE account (
    account_id  BIGINT      NOT NULL,
    gold        BIGINT      NOT NULL DEFAULT 0,
    PRIMARY KEY (account_id),
    CONSTRAINT ck_account_gold CHECK (gold >= 0)
) ENGINE = InnoDB;

-- 보유 중인 아이템. 거래소에 올린 아이템은 여기서 빠진다.
CREATE TABLE inventory (
    item_uid    BIGINT      NOT NULL,
    account_id  BIGINT      NOT NULL,
    item_id     INT         NOT NULL,
    count       INT         NOT NULL,
    PRIMARY KEY (item_uid),
    KEY ix_account (account_id)
) ENGINE = InnoDB;

-- 판매 중인 등록 건만 둔다. 팔리거나 취소되면 market_log 로 옮기고 삭제한다.
CREATE TABLE market (
    market_id   BIGINT      NOT NULL AUTO_INCREMENT,
    seller_id   BIGINT      NOT NULL,
    item_uid    BIGINT      NOT NULL,
    item_id     INT         NOT NULL,
    count       INT         NOT NULL,
    price       BIGINT      NOT NULL,
    reg_time    DATETIME    NOT NULL,
    PRIMARY KEY (market_id),
    UNIQUE KEY ux_item_uid (item_uid),                 -- 같은 아이템 중복 등록 방지
    KEY ix_item_price (item_id, price, market_id),     -- 아이템별 가격순 목록
    KEY ix_price (price, market_id),                   -- 전체 가격순 목록
    KEY ix_seller (seller_id)
) ENGINE = InnoDB;

-- 거래 완료/취소 기록
CREATE TABLE market_log (
    log_id      BIGINT      NOT NULL AUTO_INCREMENT,
    market_id   BIGINT      NOT NULL,
    seller_id   BIGINT      NOT NULL,
    buyer_id    BIGINT      NULL,
    item_uid    BIGINT      NOT NULL,
    item_id     INT         NOT NULL,
    count       INT         NOT NULL,
    price       BIGINT      NOT NULL,
    result      TINYINT     NOT NULL,                  -- 1 판매, 2 취소
    reg_time    DATETIME    NOT NULL,
    done_time   DATETIME    NOT NULL,
    PRIMARY KEY (log_id),
    UNIQUE KEY ux_market (market_id),                  -- 한 등록 건은 한 번만 끝난다
    KEY ix_seller (seller_id),
    KEY ix_buyer (buyer_id)
) ENGINE = InnoDB;
