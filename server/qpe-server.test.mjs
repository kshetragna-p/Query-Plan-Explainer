/**
 * Tests for the HTTP boundary.
 *
 * `node --test server/` runs them. No test framework: `node:test` is built in, and a
 * dependency inside the trust boundary is a dependency that has to be audited.
 *
 * The properties worth testing here are not "does it return JSON". They are:
 *
 *   - SQL reaches the binary as a single argv entry, so there is no shell to exploit.
 *   - PostgreSQL's own error text does not reach a browser.
 *   - EXPLAIN ANALYZE cannot be triggered without an explicit acknowledgement.
 *   - A refused statement is a 200 with `ok: false`, not a 500 — the gate refusing
 *     your SQL is an answer, not a server fault.
 */

import assert from 'node:assert/strict';
import { chmodSync, mkdtempSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import test, { after, before, describe } from 'node:test';

import {
  config,
  createApiServer,
  databaseConfigured,
  routes,
  runPgTool,
  sanitize,
} from './qpe-server.mjs';

// ------------------------------------------------------------------- fake binaries --

const scratch = mkdtempSync(path.join(tmpdir(), 'qpe-server-test-'));

/** Write an executable shell script and return its path. */
function fakeBinary(name, body) {
  const file = path.join(scratch, name);
  writeFileSync(file, `#!/bin/sh\n${body}\n`);
  chmodSync(file, 0o755);
  return file;
}

/** Echoes its own arguments back as JSON, so a test can see exactly what it received. */
const argvEcho = fakeBinary(
  'argv-echo',
  `printf '{"ok":true,"receivedArgv":['
   first=1
   for a in "$@"; do
     if [ $first -eq 1 ]; then first=0; else printf ','; fi
     printf '%s' "$a" | sed 's/\\\\/\\\\\\\\/g; s/"/\\\\"/g' | tr -d '\\n' | sed 's/^/"/; s/$/"/'
   done
   printf ']}'`,
);

const notJson = fakeBinary('not-json', 'echo "Connecting to the database ..."');
const slow = fakeBinary('slow', 'sleep 5; echo "{}"');
const refuses = fakeBinary(
  'refuses',
  `printf '{"ok":false,"stage":"policy","message":"Only read-only SELECT queries are currently supported.","policy":{"allowed":false,"rule":"statement-kind"},"error":null}'
   exit 5`,
);
const leaks = fakeBinary(
  'leaks',
  `printf '{"ok":false,"stage":"query","message":"The database rejected the query.","error":{"status":"query failed","message":"The database rejected the query.","databaseMessage":"ERROR: relation \\"internal_secrets\\" does not exist","sqlState":"42P01"},"postgresPlanError":{"databaseMessage":"nested leak"}}'
   exit 4`,
);

// ------------------------------------------------------------- configuration checks --

describe('database configuration', () => {
  test('needs a database name and a way to reach the server', () => {
    assert.equal(databaseConfigured({ PGDATABASE: 'qpe', PGHOST: 'localhost' }), true);
    assert.equal(databaseConfigured({ PGDATABASE: 'qpe', PGSOCKETDIR: '/tmp' }), true);
    // A database name alone is not a connection.
    assert.equal(databaseConfigured({ PGDATABASE: 'qpe' }), false);
    // A host alone says nothing about which database.
    assert.equal(databaseConfigured({ PGHOST: 'localhost' }), false);
    assert.equal(databaseConfigured({}), false);
  });
});

// --------------------------------------------------------------------- sanitisation --

describe('sanitize', () => {
  test("removes PostgreSQL's own error text wherever it appears", () => {
    const cleaned = sanitize({
      ok: false,
      error: { message: 'ours', databaseMessage: 'theirs, with a schema name in it' },
      nested: { deeper: [{ databaseMessage: 'also theirs' }] },
    });
    assert.equal(cleaned.error.databaseMessage, null);
    assert.equal(cleaned.nested.deeper[0].databaseMessage, null);
    // Our own message survives: it is what the user is shown.
    assert.equal(cleaned.error.message, 'ours');
  });

  test('leaves every other field untouched, including nulls and numbers', () => {
    const input = {
      ok: true,
      plan: { nodeType: 'Seq Scan', actualRowsTotal: null, planRows: 0, children: [] },
    };
    assert.deepEqual(sanitize(input), input);
  });

  test('keeps the database text when a developer opts in', () => {
    const previous = config.devErrors;
    config.devErrors = true;
    try {
      const kept = sanitize({ error: { databaseMessage: 'theirs' } });
      assert.equal(kept.error.databaseMessage, 'theirs');
    } finally {
      config.devErrors = previous;
    }
  });
});

// -------------------------------------------------------------------- the subprocess --

describe('runPgTool', () => {
  test('passes SQL as a single argv entry, so there is no shell to exploit', async () => {
    // Every one of these is harmless as an argv entry and dangerous as a shell string.
    for (const sql of [
      "SELECT 'a; rm -rf /' FROM users",
      'SELECT $$x$$ FROM users -- "quoted"',
      "SELECT * FROM users WHERE name = '\"); DROP TABLE users; --'",
      'SELECT `backticks` FROM users',
    ]) {
      const result = await runPgTool('run', ['--sql', sql], { binary: argvEcho });
      assert.equal(result.ok, true, `argv-echo should succeed for: ${sql}`);
      // The binary saw: run, --json, --sql, <the SQL verbatim>. Four arguments, and the
      // fourth is byte-for-byte what was asked for.
      assert.deepEqual(result.receivedArgv.slice(0, 3), ['run', '--json', '--sql']);
      assert.equal(result.receivedArgv[3], sql);
      assert.equal(result.receivedArgv.length, 4);
    }
  });

  test('always adds --json, so stdout is one document', async () => {
    const result = await runPgTool('ping', [], { binary: argvEcho });
    assert.deepEqual(result.receivedArgv, ['ping', '--json']);
  });

  test('reports a missing binary with the command that builds it', async () => {
    const result = await runPgTool('ping', [], {
      binary: path.join(scratch, 'does-not-exist'),
    });
    assert.equal(result.ok, false);
    assert.equal(result.stage, 'server');
    assert.match(result.message, /not built/);
    assert.match(result.message, /cmake --build/);
  });

  test('treats a non-zero exit with a valid document as the answer, not a failure', async () => {
    // qpe-pg exits 5 for a refused statement. The document IS the answer.
    const result = await runPgTool('run', ['--sql', 'DROP TABLE users'], {
      binary: refuses,
    });
    assert.equal(result.ok, false);
    assert.equal(result.stage, 'policy');
    assert.equal(result.policy.rule, 'statement-kind');
    assert.equal(
      result.message,
      'Only read-only SELECT queries are currently supported.',
      'the required message must survive the hop unchanged',
    );
  });

  test('strips the database text from a subprocess response', async () => {
    const result = await runPgTool('run', ['--sql', 'SELECT 1'], { binary: leaks });
    assert.equal(result.ok, false);
    assert.equal(result.error.databaseMessage, null);
    assert.equal(result.postgresPlanError.databaseMessage, null);
    // The SQLSTATE is not sensitive and is useful, so it stays.
    assert.equal(result.error.sqlState, '42P01');
  });

  test('reports unparseable output as a server fault, not a database error', async () => {
    const result = await runPgTool('ping', [], { binary: notJson });
    assert.equal(result.ok, false);
    assert.equal(result.stage, 'server');
    assert.match(result.message, /no JSON output/);
  });

  test('kills a subprocess that outlasts its timeout', async () => {
    const started = Date.now();
    const result = await runPgTool('ping', [], { binary: slow, timeoutMs: 300 });
    assert.equal(result.ok, false);
    assert.equal(result.stage, 'timeout');
    assert.ok(
      Date.now() - started < 4000,
      'it must not have waited for the 5-second sleep to finish',
    );
  });
});

// -------------------------------------------------------------------------- routes --

describe('request validation', () => {
  test('every SQL endpoint refuses an empty or missing query', async () => {
    for (const route of [
      'POST /api/database/run',
      'POST /api/database/explain',
      'POST /api/database/explain-analyze',
      'POST /api/database/compare',
    ]) {
      for (const body of [{}, { sql: '' }, { sql: '   ' }, { sql: 42 }, null]) {
        const result = await routes[route](body);
        assert.equal(result.ok, false, `${route} with ${JSON.stringify(body)}`);
        assert.equal(result.httpStatus, 400);
        assert.match(result.message, /non-empty "sql" string/);
      }
    }
  });

  test('explain-analyze requires an explicit acknowledgement', async () => {
    const withoutAck = await routes['POST /api/database/explain-analyze']({
      sql: 'SELECT 1 FROM users',
    });
    assert.equal(withoutAck.ok, false);
    assert.equal(withoutAck.stage, 'acknowledgement');
    assert.match(withoutAck.message, /executes the query/);

    // A truthy-but-not-true value is not an acknowledgement. `true` only, so a
    // stray string cannot wander in from a query parameter.
    for (const value of ['true', 1, {}, [], 'yes']) {
      const result = await routes['POST /api/database/explain-analyze']({
        sql: 'SELECT 1 FROM users',
        acknowledgeExecution: value,
      });
      assert.equal(result.ok, false, `acknowledgeExecution: ${JSON.stringify(value)}`);
      assert.equal(result.stage, 'acknowledgement');
    }
  });

  test('compare needs an acknowledgement only when it would execute', async () => {
    const previous = config.binary;
    config.binary = argvEcho;
    try {
      // analyze: false — no execution, so no acknowledgement needed.
      const plain = await routes['POST /api/database/compare']({ sql: 'SELECT 1 FROM users' });
      assert.equal(plain.ok, true);
      assert.equal(plain.receivedArgv[0], 'compare');

      // analyze: true without the flag is refused...
      const refused = await routes['POST /api/database/compare']({
        sql: 'SELECT 1 FROM users',
        analyze: true,
      });
      assert.equal(refused.stage, 'acknowledgement');

      // ...and with it, runs the analyzing command.
      const allowed = await routes['POST /api/database/compare']({
        sql: 'SELECT 1 FROM users',
        analyze: true,
        acknowledgeExecution: true,
      });
      assert.equal(allowed.receivedArgv[0], 'compare-analyze');
    } finally {
      config.binary = previous;
    }
  });

  test('useSampleStatistics adds --no-pg-stats and nothing else', async () => {
    const previous = config.binary;
    config.binary = argvEcho;
    try {
      const result = await routes['POST /api/database/compare']({
        sql: 'SELECT 1 FROM users',
        useSampleStatistics: true,
      });
      assert.deepEqual(result.receivedArgv, [
        'compare',
        '--json',
        '--sql',
        'SELECT 1 FROM users',
        '--no-pg-stats',
      ]);
    } finally {
      config.binary = previous;
    }
  });

  test('health answers without touching the database', async () => {
    const result = await routes['GET /api/health']();
    assert.equal(result.ok, true);
    assert.equal(typeof result.binaryPresent, 'boolean');
    assert.equal(typeof result.databaseConfigured, 'boolean');
    // The UI reads this to decide whether to warn before EXPLAIN ANALYZE.
    assert.equal(result.executionRequiresAcknowledgement, true);
  });
});

// ------------------------------------------------------------------ the HTTP surface --

describe('the HTTP surface', () => {
  let server;
  let origin;
  let previousBinary;

  before(async () => {
    previousBinary = config.binary;
    config.binary = argvEcho;
    server = createApiServer();
    await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
    origin = `http://127.0.0.1:${server.address().port}`;
  });

  after(async () => {
    config.binary = previousBinary;
    await new Promise((resolve) => server.close(resolve));
  });

  test('an unknown endpoint is a JSON 404, not an HTML error page', async () => {
    const response = await fetch(`${origin}/api/nothing-here`);
    assert.equal(response.status, 404);
    assert.match(response.headers.get('content-type') ?? '', /application\/json/);
    const body = await response.json();
    assert.equal(body.ok, false);
    assert.match(body.message, /No such endpoint/);
  });

  test('a refused statement is 200 with ok:false, not a 5xx', async () => {
    const previous = config.binary;
    config.binary = refuses;
    try {
      const response = await fetch(`${origin}/api/database/run`, {
        method: 'POST',
        headers: { 'content-type': 'application/json' },
        body: JSON.stringify({ sql: 'DROP TABLE users' }),
      });
      // The gate refusing SQL is a correct answer to a reasonable question. A 500
      // would tell the user the server is broken, which it is not.
      assert.equal(response.status, 200);
      const body = await response.json();
      assert.equal(body.ok, false);
      assert.equal(body.stage, 'policy');
    } finally {
      config.binary = previous;
    }
  });

  test('a validation failure is a 400', async () => {
    const response = await fetch(`${origin}/api/database/run`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({}),
    });
    assert.equal(response.status, 400);
  });

  test('a body over the size cap is refused rather than buffered', async () => {
    const response = await fetch(`${origin}/api/database/run`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ sql: `SELECT '${'x'.repeat(config.maxBodyBytes + 1024)}'` }),
    }).catch((error) => error);

    // Node may surface the server's reset as a fetch failure rather than a response;
    // either outcome is the request being refused, which is what matters.
    if (response instanceof Error) {
      assert.ok(response, 'the connection was closed, which is a refusal');
    } else {
      assert.equal(response.status, 400);
      const body = await response.json();
      assert.match(body.message, /exceeds/);
    }
  });

  test('malformed JSON is reported as such', async () => {
    const response = await fetch(`${origin}/api/database/run`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: '{not json',
    });
    assert.equal(response.status, 400);
    const body = await response.json();
    assert.match(body.message, /not valid JSON/);
  });

  test('responses are not cached', async () => {
    const response = await fetch(`${origin}/api/health`);
    assert.equal(response.headers.get('cache-control'), 'no-store');
  });
});
