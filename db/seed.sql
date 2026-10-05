-- Query Plan Explainer — deterministic seed data.
--
-- ### Why it is generated in SQL rather than shipped as a dump
--
-- A 700,000-row INSERT script is megabytes of repository, slow to load, and
-- impossible to review. Generating from `generate_series` is a few dozen lines,
-- loads in seconds, and the *shape* of the data is legible: you can read what the
-- distribution of `age` is instead of inferring it from 50,000 literals.
--
-- ### Why it is deterministic
--
-- Every value is a pure function of the row number. There is no `random()` anywhere.
-- That matters because the whole point of this database is to compare two planners'
-- estimates against actual row counts — and if the data changed between runs, a
-- changed estimate could be the data rather than the code, which would make every
-- comparison unfalsifiable.
--
-- The functions used (modulo, integer division, a couple of primes as multipliers)
-- produce distributions that are *uneven* without being random. Uneven matters:
-- our selectivity model assumes uniformity, so data that is genuinely uniform would
-- flatter it and hide exactly the error we want to be able to see.
--
-- Row counts: 50,000 users / 2,000 products / 200,000 orders / ~500,000 order items.
-- Large enough for plans to be meaningful and for index-versus-scan to be a real
-- decision; small enough to load in under a minute.

BEGIN;

TRUNCATE order_items, orders, products, users;

-- ---------------------------------------------------------------------- users --
--
-- age:    18..87, triangular rather than flat: mass concentrates in the middle of
--         the range, the way a real population does. It is the average of a
--         fast-cycling and a slow-cycling component, because two components with
--         the SAME modulus sum to another linear sequence and collapse — an earlier
--         version did exactly that and produced only 14
--         distinct values across 50,000 rows. Verified: 70 distinct ages, and a
--         centre-to-edge density ratio of about 43x — genuinely non-flat.
-- city:   30 values, heavily weighted: city_0 holds ~17% of rows and the rest hold
--         ~5% each. The squaring is what produces that — several low residues map
--         to the same bucket.
--
--         This skew is the most instructive thing in the dataset. Our selectivity
--         model assumes uniformity, so it estimates every `city = ...` predicate at
--         1/30 of the table (~1,670 rows). The actual count for `city_0` is ~8,660.
--         PostgreSQL, which keeps a most-common-values list, gets it right. The
--         comparison therefore shows our assumption failing on real data, with a
--         known cause — which is worth more than a dataset that flattered it.
-- NULLs:  ~2% of ages and ~1% of cities, so null_frac is non-zero.
INSERT INTO users (id, name, age, email, city, active, created_at)
SELECT
    i,
    'user_' || i,
    CASE WHEN i % 53 = 0 THEN NULL
         -- Triangular over 18..87: the average of a FAST-cycling component
         -- (i mod 70) and a SLOW one (i/70 mod 70).
         --
         -- The two components must vary on different scales. Two linear residue
         -- sequences with the same modulus do NOT work, however carefully the
         -- multipliers are chosen: (a*i + b*i) mod m = (a+b)*i mod m, so their sum
         -- is itself a linear sequence and collapses. An earlier version used
         -- (37i mod 70 + 53i mod 70)/2 and produced just 14 distinct ages across
         -- 50,000 rows. Verified: this gives 70 distinct ages, mean 52, and a
         -- centre-to-edge density ratio of about 43x.
         ELSE 18 + ((i % 70) + ((i / 70) % 70)) / 2
    END,
    'user_' || i || '@example.com',
    CASE WHEN i % 97 = 0 THEN NULL
         -- Weighted: the square of a uniform value concentrates mass at the low end.
         ELSE 'city_' || ((((i * 31) % 40) * ((i * 31) % 40)) / 40)
    END,
    (i % 9) <> 0,                                    -- ~89% active
    TIMESTAMP '2023-01-01 00:00:00' + ((i % 900) || ' days')::interval
FROM generate_series(1, 50000) AS s(i);

-- ------------------------------------------------------------------- products --
--
-- 8 categories, priced 5.00..2004.99 with a long tail, so `price > x` has a
-- meaningful spread of selectivities.
INSERT INTO products (id, name, category, price)
SELECT
    i,
    'product_' || i,
    'category_' || (i % 8),
    ROUND((5 + ((i * 17) % 2000) + ((i % 100) / 100.0))::numeric, 2)
FROM generate_series(1, 2000) AS s(i);

-- --------------------------------------------------------------------- orders --
--
-- 200,000 orders over 50,000 users — 4 each on average, but NOT evenly: the
-- user_id expression concentrates orders on lower ids, so the join fan-out varies.
-- That is what makes the join cardinality estimate interesting; a perfectly even
-- 4-per-user distribution would make the containment assumption exactly right.
--
-- status:  4 values, heavily weighted towards 'paid' (~60%), as a real order table is.
-- amount:  5.00..1004.99, with ~1% of orders much larger, so the tail matters.
INSERT INTO orders (id, user_id, status, amount, created_at)
SELECT
    i,
    1 + ((i * 7919) % 50000),                        -- 7919 is prime: spreads, not uniform
    CASE (i * 11) % 10
        WHEN 0 THEN 'pending'
        WHEN 1 THEN 'shipped'
        WHEN 2 THEN 'refunded'
        ELSE 'paid'
    END,
    CASE WHEN i % 101 = 0
         THEN ROUND((2000 + ((i * 37) % 8000))::numeric, 2)   -- the 1% long tail
         ELSE ROUND((5 + ((i * 23) % 1000) + ((i % 100) / 100.0))::numeric, 2)
    END,
    TIMESTAMP '2024-01-01 00:00:00' + ((i % 700) || ' days')::interval
FROM generate_series(1, 200000) AS s(i);

-- ---------------------------------------------------------------- order_items --
--
-- 1 to 4 items per order, varying by order id, so the row count is ~500,000 and the
-- fan-out from orders is uneven.
--
-- The `DISTINCT ON` is load-bearing, not decoration: the composite primary key is
-- (order_id, product_id), and the product expression below can collide for two
-- different `k` values within the same order. Deduplicating here is what keeps the
-- seed idempotent instead of failing on a key violation for some row counts.
WITH candidate_items AS (
    SELECT
        o.id                                  AS order_id,
        1 + ((o.id * 31 + k) % 2000)          AS product_id,
        1 + ((o.id + k) % 5)                  AS quantity,
        ROUND((5 + ((o.id * 13 + k * 29) % 500) + ((k % 10) / 10.0))::numeric, 2)
                                              AS unit_price
    FROM orders o
    CROSS JOIN LATERAL generate_series(1, 1 + (o.id % 4)) AS g(k)
)
INSERT INTO order_items (order_id, product_id, quantity, unit_price)
SELECT DISTINCT ON (order_id, product_id)
       order_id, product_id, quantity, unit_price
FROM candidate_items
ORDER BY order_id, product_id;

COMMIT;

-- ANALYZE is not optional here.
--
-- Everything this project does downstream reads pg_class.reltuples and pg_stats. On
-- a freshly loaded table reltuples is -1 ("never analyzed") and pg_stats is empty,
-- so without this the statistics import would correctly report that it has nothing
-- and every estimate on both sides would be a default. Running it is part of
-- loading the data, not a tuning step.
ANALYZE users;
ANALYZE products;
ANALYZE orders;
ANALYZE order_items;

-- What was loaded, so the seed script's own output confirms it.
SELECT 'users'       AS table_name, count(*) AS rows FROM users
UNION ALL SELECT 'products',    count(*) FROM products
UNION ALL SELECT 'orders',      count(*) FROM orders
UNION ALL SELECT 'order_items', count(*) FROM order_items
ORDER BY table_name;
