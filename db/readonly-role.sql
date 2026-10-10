-- The read-only role: layer 3 of the three that keep this tool from modifying the
-- database it analyses.
--
-- ### Why this file exists
--
-- SECURITY.md has always said layer 3 is "the only one PostgreSQL itself enforces, so
-- it is the one to rely on" — and for two milestones the project recommended it without
-- creating it. A security layer that nobody has ever run is not a layer; it is a plan.
-- This file creates it, `scripts/local-postgres.sh load` runs it, and a live test
-- connects as this role and proves a write is refused by the server rather than by us.
--
-- ### What it does and does not grant
--
-- CONNECT and USAGE, plus SELECT on every table that exists now and on every table
-- created later in this schema. No INSERT, UPDATE, DELETE, TRUNCATE, REFERENCES or
-- TRIGGER. No CREATE on the schema, so it cannot make itself a table to write to.
--
-- It is deliberately NOT a superuser, NOT the owner of anything, and has no password
-- here: this is for a local development cluster using trust authentication over a Unix
-- socket. A deployment supplies a password through the environment like every other
-- credential in this project — never in a file like this one.

-- Idempotent: `load` and `reset` both run this, and a role that already exists is not
-- an error worth stopping for.
DO $$
BEGIN
    IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'qpe_ro') THEN
        CREATE ROLE qpe_ro LOGIN NOINHERIT;
    END IF;
END
$$;

-- Nothing by default, then exactly what is needed. Starting from a revoke means a
-- privilege granted by an earlier version of this file does not silently survive.
REVOKE ALL ON SCHEMA public FROM qpe_ro;
REVOKE ALL ON ALL TABLES IN SCHEMA public FROM qpe_ro;
REVOKE ALL ON ALL SEQUENCES IN SCHEMA public FROM qpe_ro;

GRANT CONNECT ON DATABASE qpe TO qpe_ro;
GRANT USAGE ON SCHEMA public TO qpe_ro;
GRANT SELECT ON ALL TABLES IN SCHEMA public TO qpe_ro;

-- Tables created after this runs are covered too, so reloading the schema does not
-- quietly leave the role without access — or, worse, leave a new table writable.
ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT SELECT ON TABLES TO qpe_ro;

-- The role must not be able to create a table of its own and write to that.
REVOKE CREATE ON SCHEMA public FROM qpe_ro;
REVOKE CREATE ON SCHEMA public FROM PUBLIC;

-- pg_stats and information_schema are readable by any role for the objects it can see,
-- so the statistics import and the catalog read work as this role with no extra grant.
-- That is worth stating because it is the reason the whole application can run
-- read-only: nothing it does needs a write privilege.
