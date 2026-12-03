-- Online Retail Store Management System: MySQL schema
-- Money is stored as integer paise/cents (price_cents) to avoid floating point errors.

CREATE DATABASE IF NOT EXISTS retailstore
  CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;
USE retailstore;

-- Admins and customers share one table; role decides what they can do.
CREATE TABLE IF NOT EXISTS users (
  id              INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
  role            ENUM('admin','customer') NOT NULL DEFAULT 'customer',
  name            VARCHAR(100) NOT NULL,
  email           VARCHAR(190) NOT NULL UNIQUE,
  password_hash   VARCHAR(255) NOT NULL,           -- pbkdf2_sha256$iter$salt$hash
  phone           VARCHAR(30)  NULL,
  address         VARCHAR(500) NULL,
  active          TINYINT(1)   NOT NULL DEFAULT 1,
  failed_logins   INT UNSIGNED NOT NULL DEFAULT 0,
  locked_until    DATETIME     NULL,               -- brute-force lockout
  created_at      DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  last_login_at   DATETIME     NULL
) ENGINE=InnoDB;

-- Only a SHA-256 of the session token is stored; the raw token lives in the cookie.
CREATE TABLE IF NOT EXISTS sessions (
  token_hash  CHAR(64)     NOT NULL PRIMARY KEY,
  user_id     INT UNSIGNED NOT NULL,
  created_at  DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  expires_at  DATETIME     NOT NULL,
  ip          VARCHAR(45)  NULL,
  INDEX idx_sessions_user (user_id),
  INDEX idx_sessions_exp (expires_at),
  FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS products (
  id             INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
  sku            VARCHAR(40)  NOT NULL UNIQUE,
  name           VARCHAR(150) NOT NULL,
  description    TEXT         NULL,
  category       VARCHAR(60)  NOT NULL DEFAULT 'General',
  price_cents    INT UNSIGNED NOT NULL,
  stock          INT          NOT NULL DEFAULT 0,
  reorder_level  INT          NOT NULL DEFAULT 5,   -- low-stock threshold
  active         TINYINT(1)   NOT NULL DEFAULT 1,   -- 0 = removed from catalogue (soft delete)
  created_at     DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  updated_at     DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  CHECK (stock >= 0),
  INDEX idx_products_category (category)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS orders (
  id                INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
  user_id           INT UNSIGNED NOT NULL,
  status            ENUM('PENDING_PAYMENT','PAID','PROCESSING','SHIPPED','DELIVERED','CANCELLED')
                    NOT NULL DEFAULT 'PENDING_PAYMENT',
  total_cents       INT UNSIGNED NOT NULL,
  shipping_address  VARCHAR(500) NOT NULL,
  tracking_number   VARCHAR(60)  NULL,
  created_at        DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  paid_at           DATETIME     NULL,
  updated_at        DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  INDEX idx_orders_user (user_id),
  INDEX idx_orders_status (status),
  INDEX idx_orders_paid (paid_at),
  FOREIGN KEY (user_id) REFERENCES users(id)
) ENGINE=InnoDB;

-- unit_price_cents is copied at order time so later price edits don't rewrite history.
CREATE TABLE IF NOT EXISTS order_items (
  order_id          INT UNSIGNED NOT NULL,
  product_id        INT UNSIGNED NOT NULL,
  product_name      VARCHAR(150) NOT NULL,
  qty               INT UNSIGNED NOT NULL,
  unit_price_cents  INT UNSIGNED NOT NULL,
  PRIMARY KEY (order_id, product_id),
  FOREIGN KEY (order_id) REFERENCES orders(id) ON DELETE CASCADE,
  FOREIGN KEY (product_id) REFERENCES products(id)
) ENGINE=InnoDB;

-- Tracking timeline: one row per status change.
CREATE TABLE IF NOT EXISTS order_events (
  id          INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
  order_id    INT UNSIGNED NOT NULL,
  status      VARCHAR(30)  NOT NULL,
  note        VARCHAR(255) NULL,
  actor       VARCHAR(30)  NOT NULL DEFAULT 'system',   -- customer / admin / daemon
  created_at  DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  INDEX idx_events_order (order_id),
  FOREIGN KEY (order_id) REFERENCES orders(id) ON DELETE CASCADE
) ENGINE=InnoDB;

-- Full card numbers and CVVs are never stored: only brand + last 4 digits.
CREATE TABLE IF NOT EXISTS payments (
  id            INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
  order_id      INT UNSIGNED NOT NULL,
  method        ENUM('CARD','UPI') NOT NULL,
  amount_cents  INT UNSIGNED NOT NULL,
  status        ENUM('SUCCESS','FAILED','REFUNDED') NOT NULL,
  txn_ref       CHAR(20)     NOT NULL UNIQUE,
  card_brand    VARCHAR(20)  NULL,
  card_last4    CHAR(4)      NULL,
  upi_id        VARCHAR(100) NULL,
  message       VARCHAR(255) NULL,
  created_at    DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  INDEX idx_payments_order (order_id),
  FOREIGN KEY (order_id) REFERENCES orders(id) ON DELETE CASCADE
) ENGINE=InnoDB;

-- Every stock movement (sale, cancellation, restock, manual correction).
CREATE TABLE IF NOT EXISTS inventory_log (
  id          INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
  product_id  INT UNSIGNED NOT NULL,
  delta       INT          NOT NULL,
  stock_after INT          NOT NULL,
  reason      ENUM('INITIAL','SALE','CANCEL','RESTOCK','ADJUST') NOT NULL,
  order_id    INT UNSIGNED NULL,
  user_id     INT UNSIGNED NULL,
  note        VARCHAR(255) NULL,
  created_at  DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  INDEX idx_invlog_product (product_id),
  FOREIGN KEY (product_id) REFERENCES products(id) ON DELETE CASCADE
) ENGINE=InnoDB;

-- Raised and resolved by the background daemon (retailstored).
CREATE TABLE IF NOT EXISTS stock_alerts (
  id           INT UNSIGNED AUTO_INCREMENT PRIMARY KEY,
  product_id   INT UNSIGNED NOT NULL,
  stock        INT          NOT NULL,
  created_at   DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,
  resolved_at  DATETIME     NULL,
  INDEX idx_alerts_open (resolved_at),
  FOREIGN KEY (product_id) REFERENCES products(id) ON DELETE CASCADE
) ENGINE=InnoDB;
