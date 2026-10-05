-- Query Plan Explainer — sample schema.
--
-- Shaped to make query optimization *visible*, which means a few specific things:
--
--   * A star-ish shape: two dimension tables (users, products) and two fact tables
--     (orders, order_items). That gives join graphs with more than one sensible
--     order, which is what the Milestone 5 enumerator is for.
--   * Very different table sizes. A join between a 2,000-row table and a
--     200,000-row one is where hash-join-versus-nested-loop actually turns over.
--   * Columns with very different selectivities: `users.id` is unique,
--     `users.city` has ~40 values, `orders.status` has 4. Equality on each produces
--     a wildly different estimate, which is what makes the cost model's output
--     interesting rather than uniform.
--   * Real NULLs in a couple of places, so `null_frac` is not always 0 and the
--     (1 - nullFraction) factor in our selectivity model has something to do.
--
-- Deliberately NOT included: partitions, inheritance, views, materialized views,
-- triggers, or generated columns. Our engine does not model any of them, and a
-- schema exercising features the optimizer cannot see would make the comparison
-- against PostgreSQL misleading rather than instructive.

BEGIN;

DROP TABLE IF EXISTS order_items CASCADE;
DROP TABLE IF EXISTS orders CASCADE;
DROP TABLE IF EXISTS products CASCADE;
DROP TABLE IF EXISTS users CASCADE;

-- ---------------------------------------------------------------------- users --
CREATE TABLE users (
    id          integer     PRIMARY KEY,
    name        text        NOT NULL,
    age         integer,                      -- nullable on purpose: gives null_frac > 0
    email       text        NOT NULL,
    city        text,                         -- nullable on purpose
    active      boolean     NOT NULL DEFAULT true,
    created_at  timestamp   NOT NULL,

    CONSTRAINT users_age_sane CHECK (age IS NULL OR (age >= 0 AND age <= 130))
);

COMMENT ON TABLE users IS
    'Dimension table. ~50,000 rows. id is unique; city has ~40 distinct values.';

-- --------------------------------------------------------------------- orders --
CREATE TABLE orders (
    id          integer     PRIMARY KEY,
    user_id     integer     NOT NULL,
    status      text        NOT NULL,
    amount      numeric(10,2) NOT NULL,
    created_at  timestamp   NOT NULL,

    CONSTRAINT orders_user_fk FOREIGN KEY (user_id) REFERENCES users(id),
    CONSTRAINT orders_status_known CHECK (status IN ('pending','paid','shipped','refunded')),
    CONSTRAINT orders_amount_positive CHECK (amount > 0)
);

COMMENT ON TABLE orders IS
    'Fact table. ~200,000 rows, about 4 per user. status has exactly 4 values.';

-- ------------------------------------------------------------------- products --
CREATE TABLE products (
    id        integer       PRIMARY KEY,
    name      text          NOT NULL,
    category  text          NOT NULL,
    price     numeric(10,2) NOT NULL,

    CONSTRAINT products_price_positive CHECK (price > 0)
);

COMMENT ON TABLE products IS
    'Small dimension table. 2,000 rows — small enough that a nested loop join '
    'against it can genuinely win on cost.';

-- ---------------------------------------------------------------- order_items --
CREATE TABLE order_items (
    order_id    integer       NOT NULL,
    product_id  integer       NOT NULL,
    quantity    integer       NOT NULL,
    unit_price  numeric(10,2) NOT NULL,

    -- A composite primary key: one row per (order, product). It also gives the
    -- planner a useful index for the order_id join without a separate index.
    CONSTRAINT order_items_pk PRIMARY KEY (order_id, product_id),
    CONSTRAINT order_items_order_fk   FOREIGN KEY (order_id)   REFERENCES orders(id),
    CONSTRAINT order_items_product_fk FOREIGN KEY (product_id) REFERENCES products(id),
    CONSTRAINT order_items_quantity_positive CHECK (quantity > 0)
);

COMMENT ON TABLE order_items IS
    'Largest table, ~500,000 rows. The four-way join through this table is the '
    'query where join ordering matters most.';

-- ----------------------------------------------------------------- indexes ----
--
-- Chosen so that PostgreSQL has real alternatives to a sequential scan, because a
-- comparison in which PostgreSQL only ever picks Seq Scan teaches nothing. Our own
-- engine has no index operators at all (Milestone 6's deferred list), so these are
-- exactly where the two planners are *expected* to diverge — and seeing that
-- divergence explained is the point of the comparison.

CREATE INDEX users_city_idx        ON users (city);
CREATE INDEX users_age_idx         ON users (age);
CREATE INDEX orders_user_id_idx    ON orders (user_id);
CREATE INDEX orders_status_idx     ON orders (status);
CREATE INDEX orders_amount_idx     ON orders (amount);
CREATE INDEX products_category_idx ON products (category);
CREATE INDEX products_price_idx    ON products (price);
CREATE INDEX order_items_product_idx ON order_items (product_id);

COMMIT;
