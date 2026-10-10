#!/usr/bin/env bash
#
# Start PostgreSQL WITHOUT Docker, using a local cluster in a temporary directory.
#
# ### Why this exists alongside docker-compose.yml
#
# Docker is the documented path and the one most developers will use. But a Docker
# daemon is not always available — a restricted CI runner, a locked-down corporate
# machine, or a container that cannot nest containers — and "you need Docker" is a
# poor answer when `initdb` is right there. This script needs nothing but the
# PostgreSQL server binaries.
#
# It is also what the project's own verification runs against, so the integration is
# exercised on every developer machine rather than only where Docker happens to work.
#
#   ./scripts/local-postgres.sh start     # initdb if needed, then start
#   ./scripts/local-postgres.sh load      # create database, schema, seed
#   ./scripts/local-postgres.sh env       # print the variables to export
#   ./scripts/local-postgres.sh psql      # open a shell
#   ./scripts/local-postgres.sh reset     # drop and reload the data
#   ./scripts/local-postgres.sh stop
#   ./scripts/local-postgres.sh destroy   # stop and delete the cluster
#
# Trust authentication over a Unix socket only, on a non-default port, with no TCP
# listener at all. That is safe for a local development cluster and is why no password
# appears anywhere in this script.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

: "${QPE_PGPORT:=5433}"
: "${QPE_PGDATA:=${TMPDIR:-/tmp}/qpe-pgdata}"
: "${QPE_PGSOCKET:=${TMPDIR:-/tmp}}"
: "${QPE_PGDATABASE:=qpe}"
: "${QPE_PGUSER:=qpe}"

# Find the server binaries: they are not on PATH on Debian/Ubuntu.
find_bindir() {
    if command -v pg_ctl > /dev/null 2>&1; then
        dirname "$(command -v pg_ctl)"
        return 0
    fi
    for candidate in /usr/lib/postgresql/*/bin /usr/local/pgsql/bin /opt/homebrew/opt/postgresql*/bin; do
        if [ -x "$candidate/pg_ctl" ]; then
            echo "$candidate"
            return 0
        fi
    done
    echo "error: could not find pg_ctl. Install the PostgreSQL server package," >&2
    echo "       or use Docker instead: docker compose up -d" >&2
    return 1
}

BINDIR="$(find_bindir)"

# initdb and postgres refuse to run as root, for good reason. When this script IS run
# as root (a container, typically), drop to the postgres system user.
AS_USER=""
if [ "$(id -u)" = "0" ]; then
    if id postgres > /dev/null 2>&1; then
        AS_USER="postgres"
    else
        echo "error: running as root and there is no 'postgres' user to drop to." >&2
        echo "       PostgreSQL will not run as root. Create the user or run as yourself." >&2
        exit 1
    fi
fi

run_pg() {
    if [ -n "$AS_USER" ]; then
        su "$AS_USER" -c "$*"
    else
        bash -c "$*"
    fi
}

export PGHOST="$QPE_PGSOCKET"
export PGPORT="$QPE_PGPORT"
export PGUSER="$QPE_PGUSER"
export PGDATABASE="$QPE_PGDATABASE"

is_running() {
    run_pg "'$BINDIR/pg_ctl' -D '$QPE_PGDATA' status" > /dev/null 2>&1
}

cmd_start() {
    if is_running; then
        echo "PostgreSQL is already running on port $QPE_PGPORT."
        return 0
    fi
    if [ ! -f "$QPE_PGDATA/PG_VERSION" ]; then
        echo "Initializing a new cluster in $QPE_PGDATA ..."
        mkdir -p "$QPE_PGDATA"
        if [ -n "$AS_USER" ]; then chown -R "$AS_USER" "$QPE_PGDATA"; fi
        # Trust auth, socket only. No password exists to leak.
        run_pg "'$BINDIR/initdb' -D '$QPE_PGDATA' -U '$QPE_PGUSER' --auth=trust --encoding=UTF8 --locale=C" \
            > /dev/null
    fi
    echo "Starting PostgreSQL on port $QPE_PGPORT (socket $QPE_PGSOCKET) ..."
    # -h '' disables the TCP listener entirely: nothing outside this machine can reach
    # it, which is the right posture for a development cluster with trust auth.
    # Parallelism off, to match docker-compose.yml — see the comment there.
    run_pg "'$BINDIR/pg_ctl' -D '$QPE_PGDATA' -l '$QPE_PGDATA/server.log' \
        -o \"-p $QPE_PGPORT -k '$QPE_PGSOCKET' -h '' -c max_parallel_workers_per_gather=0 -c track_io_timing=on\" \
        -w start"
    echo "Ready. Export the connection variables with:  eval \"\$($0 env)\""
}

cmd_stop() {
    if ! is_running; then
        echo "Not running."
        return 0
    fi
    run_pg "'$BINDIR/pg_ctl' -D '$QPE_PGDATA' -m fast -w stop"
}

cmd_load() {
    is_running || cmd_start
    echo "Creating database '$QPE_PGDATABASE' ..."
    psql -q -d postgres -c "DROP DATABASE IF EXISTS $QPE_PGDATABASE;" > /dev/null
    psql -q -d postgres -c "CREATE DATABASE $QPE_PGDATABASE;" > /dev/null
    echo "Loading schema ..."
    psql -q -v ON_ERROR_STOP=1 -d "$QPE_PGDATABASE" -f "$REPO_ROOT/db/schema.sql" > /dev/null
    echo "Seeding data (this takes about 20 seconds) ..."
    psql -q -v ON_ERROR_STOP=1 -d "$QPE_PGDATABASE" -f "$REPO_ROOT/db/seed.sql"
    # Layer 3 of the read-only defence. Created by default rather than recommended:
    # a security layer nobody has run is a plan, not a layer.
    echo "Creating the read-only role ..."
    psql -q -v ON_ERROR_STOP=1 -d "$QPE_PGDATABASE" -f "$REPO_ROOT/db/readonly-role.sql" > /dev/null
    echo "Done."
    echo
    echo "Two sets of connection settings are available:"
    echo "  eval \"\$($0 env)\"            # as the owner — can write; what the seeder uses"
    echo "  eval \"\$($0 env-readonly)\"   # as qpe_ro — PostgreSQL refuses writes outright"
}

cmd_reset() { cmd_load; }

cmd_env() {
    # Printed rather than exported, because a script cannot change its parent's
    # environment. `eval "$(... env)"` is the documented idiom.
    echo "export PGHOST='$QPE_PGSOCKET'"
    echo "export PGPORT='$QPE_PGPORT'"
    echo "export PGDATABASE='$QPE_PGDATABASE'"
    echo "export PGUSER='$QPE_PGUSER'"
    echo "export PGSOCKETDIR='$QPE_PGSOCKET'"
    echo "# no PGPASSWORD: this cluster uses trust authentication over a local socket"
}

cmd_env_readonly() {
    # The same cluster, as the role that cannot write. This is what a deployment of
    # the HTTP boundary should use: with it, a bug in our own gate costs nothing,
    # because the server refuses the statement regardless.
    echo "export PGHOST='$QPE_PGSOCKET'"
    echo "export PGPORT='$QPE_PGPORT'"
    echo "export PGDATABASE='$QPE_PGDATABASE'"
    echo "export PGUSER='qpe_ro'"
    echo "export PGSOCKETDIR='$QPE_PGSOCKET'"
    echo "# no PGPASSWORD: this cluster uses trust authentication over a local socket"
}

cmd_psql() {
    is_running || cmd_start
    exec psql -d "$QPE_PGDATABASE"
}

cmd_destroy() {
    cmd_stop || true
    echo "Deleting $QPE_PGDATA ..."
    rm -rf "$QPE_PGDATA"
}

cmd_status() {
    if is_running; then
        echo "running on port $QPE_PGPORT (data $QPE_PGDATA)"
        psql -q -d "$QPE_PGDATABASE" -c "SELECT current_database(), version();" 2>/dev/null || true
    else
        echo "not running"
    fi
}

case "${1:-}" in
    start)   cmd_start ;;
    stop)    cmd_stop ;;
    load)    cmd_load ;;
    reset)   cmd_reset ;;
    env)     cmd_env ;;
    env-readonly) cmd_env_readonly ;;
    psql)    cmd_psql ;;
    status)  cmd_status ;;
    destroy) cmd_destroy ;;
    *)
        echo "usage: $0 {start|stop|load|reset|env|env-readonly|psql|status|destroy}" >&2
        exit 2
        ;;
esac
