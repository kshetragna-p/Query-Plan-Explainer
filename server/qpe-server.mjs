#!/usr/bin/env node
/**
 * The server-side PostgreSQL boundary.
 *
 * See server/README.md for why this exists and why it shells out to `qpe-pg` rather
 * than reimplementing any part of the engine. The short version: there must be exactly
 * one read-only gate, and it is the tested one in C++.
 *
 * No dependencies. `node:http` is enough for a boundary this thin, and a dependency
 * here would be a dependency inside the trust boundary.
 */

import { createServer } from 'node:http';
import { execFile } from 'node:child_process';
import { existsSync } from 'node:fs';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');

export const config = {
  port: Number(process.env.QPE_SERVER_PORT ?? 5174),
  host: process.env.QPE_SERVER_HOST ?? '127.0.0.1',
  binary: process.env.QPE_PG_BINARY ?? path.join(repoRoot, 'build', 'cli', 'qpe-pg'),
  timeoutMs: Number(process.env.QPE_SERVER_TIMEOUT_MS ?? 20000),
  /** PostgreSQL's own error text is withheld unless a developer asks for it. */
  devErrors: process.env.QPE_DEV_ERRORS === '1',
  /** A query is a query, not an upload. */
  maxBodyBytes: 64 * 1024,
};

/** Variables `qpe-pg` reads. Listed explicitly so nothing else leaks into the child. */
const PG_ENVIRONMENT = [
  'PGHOST',
  'PGPORT',
  'PGDATABASE',
  'PGUSER',
  'PGPASSWORD',
  'PGSOCKETDIR',
  'PGSSLMODE',
];

export function databaseConfigured(env = process.env) {
  // Mirrors ConnectionConfig::configuredInEnvironment(): a database name plus some way
  // to reach the server.
  return Boolean(env.PGDATABASE && (env.PGHOST || env.PGSOCKETDIR));
}

/** The child's environment: PATH and the PG* variables, and nothing else. */
function childEnvironment(env = process.env) {
  const out = { PATH: env.PATH ?? '/usr/bin:/bin' };
  for (const key of PG_ENVIRONMENT) {
    if (env[key] !== undefined) out[key] = env[key];
  }
  return out;
}

// ------------------------------------------------------------------ the subprocess --

/**
 * Run `qpe-pg <command> --json [...]` and return the parsed document.
 *
 * `args` is an array and goes straight to execFile, so the SQL is `argv[n]` and there
 * is no shell to re-parse it. This is the single most important line in the file.
 *
 * A non-zero exit is NOT treated as a failure by itself: `qpe-pg` exits 5 for a
 * refused statement and 6 when our engine cannot plan a query, and both come with a
 * well-formed JSON document that is the real answer. Only an unparseable stdout is a
 * server-side failure.
 */
export function runPgTool(command, args = [], options = {}) {
  const binary = options.binary ?? config.binary;
  const argv = [command, '--json', ...args];

  return new Promise((resolve) => {
    if (!existsSync(binary)) {
      resolve({
        ok: false,
        stage: 'server',
        message:
          `The qpe-pg binary is not built (looked in ${path.relative(repoRoot, binary)}). ` +
          'Run: cmake --build build',
        error: null,
      });
      return;
    }

    execFile(
      binary,
      argv,
      {
        env: childEnvironment(options.env ?? process.env),
        timeout: options.timeoutMs ?? config.timeoutMs,
        killSignal: 'SIGKILL',
        maxBuffer: 32 * 1024 * 1024, // a large EXPLAIN plus both plan trees
        cwd: repoRoot,
      },
      (error, stdout, stderr) => {
        const trimmed = (stdout ?? '').trim();

        if (trimmed) {
          try {
            resolve(sanitize(JSON.parse(trimmed)));
            return;
          } catch {
            // Fall through: stdout was not JSON, which is a bug in the CLI's --json
            // mode rather than a database problem, and is reported as such.
          }
        }

        if (error && error.killed) {
          resolve({
            ok: false,
            stage: 'timeout',
            message:
              `The database command took longer than ${
                options.timeoutMs ?? config.timeoutMs
              } ms and was stopped.`,
            error: null,
          });
          return;
        }

        resolve({
          ok: false,
          stage: 'server',
          message: 'The database command produced no JSON output.',
          // stderr is the CLI's own narration, which is ours, not PostgreSQL's — but
          // it is still developer-facing detail, so it follows the same rule.
          error: config.devErrors ? { detail: (stderr ?? '').trim().slice(0, 2000) } : null,
        });
      },
    );
  });
}

/**
 * Strip anything a browser should not see.
 *
 * Only one field qualifies: PostgreSQL's own error text, which can carry a schema
 * name, a function body or the text of an internal query. `qpe-pg` emits it because it
 * runs on the trusted side for a developer; this is the point at which it stops.
 *
 * Recursive, because the field appears in several places (`error`, `postgresPlanError`)
 * and a new one should not need remembering here.
 */
export function sanitize(value) {
  if (Array.isArray(value)) return value.map(sanitize);
  if (value === null || typeof value !== 'object') return value;

  const out = {};
  for (const [key, child] of Object.entries(value)) {
    if (key === 'databaseMessage' && !config.devErrors) {
      out[key] = null;
      continue;
    }
    out[key] = sanitize(child);
  }
  return out;
}

// --------------------------------------------------------------------- the routes --

/** `{sql}` with a non-empty string, within the size cap. */
function readSql(body) {
  if (typeof body?.sql !== 'string' || body.sql.trim() === '') {
    return { error: 'This endpoint needs a non-empty "sql" string.' };
  }
  return { sql: body.sql };
}

/**
 * The execution acknowledgement.
 *
 * Note what this is and is not. It is NOT what makes `EXPLAIN ANALYZE` safe — the
 * read-only gate is, and it runs in C++ before a byte is sent. It is a record that the
 * caller knew the query would run, which keeps "we warned the user" from being a
 * property of whichever UI happened to send the request.
 */
function requireAcknowledgement(body) {
  if (body?.acknowledgeExecution !== true) {
    return {
      error:
        'EXPLAIN ANALYZE executes the query. Send "acknowledgeExecution": true to ' +
        'confirm the user was told.',
    };
  }
  return {};
}

export const routes = {
  'GET /api/health': async () => ({
    ok: true,
    stage: 'health',
    // Deliberately answered without touching the database: a UI needs to know whether
    // to offer the database features at all, and that question must be answerable when
    // the database is down.
    engine: 'query-plan-explainer',
    binaryPresent: existsSync(config.binary),
    databaseConfigured: databaseConfigured(),
    executionRequiresAcknowledgement: true,
  }),

  'GET /api/database/status': () => runPgTool('ping'),

  'GET /api/database/statistics': () => runPgTool('stats'),

  'POST /api/database/run': (body) => {
    const { sql, error } = readSql(body);
    if (error) return badRequest(error);
    return runPgTool('run', ['--sql', sql]);
  },

  'POST /api/database/explain': (body) => {
    const { sql, error } = readSql(body);
    if (error) return badRequest(error);
    return runPgTool('explain', ['--sql', sql]);
  },

  'POST /api/database/explain-analyze': (body) => {
    const { sql, error } = readSql(body);
    if (error) return badRequest(error);
    const ack = requireAcknowledgement(body);
    if (ack.error) return badRequest(ack.error, 'acknowledgement');
    return runPgTool('explain-analyze', ['--sql', sql]);
  },

  'POST /api/database/compare': (body) => {
    const { sql, error } = readSql(body);
    if (error) return badRequest(error);
    const analyze = body?.analyze === true;
    if (analyze) {
      const ack = requireAcknowledgement(body);
      if (ack.error) return badRequest(ack.error, 'acknowledgement');
    }
    const args = ['--sql', sql];
    if (body?.useSampleStatistics === true) args.push('--no-pg-stats');
    return runPgTool(analyze ? 'compare-analyze' : 'compare', args);
  },
};

function badRequest(message, stage = 'request') {
  return { ok: false, stage, message, error: null, httpStatus: 400 };
}

// ---------------------------------------------------------------------- the server --

function readBody(request) {
  return new Promise((resolve, reject) => {
    let size = 0;
    const chunks = [];
    request.on('data', (chunk) => {
      size += chunk.length;
      if (size > config.maxBodyBytes) {
        reject(new Error(`The request body exceeds ${config.maxBodyBytes} bytes.`));
        request.destroy();
        return;
      }
      chunks.push(chunk);
    });
    request.on('end', () => {
      const text = Buffer.concat(chunks).toString('utf8');
      if (!text.trim()) {
        resolve({});
        return;
      }
      try {
        resolve(JSON.parse(text));
      } catch {
        reject(new Error('The request body is not valid JSON.'));
      }
    });
    request.on('error', reject);
  });
}

function send(response, status, payload) {
  const { httpStatus, ...rest } = payload ?? {};
  const body = JSON.stringify(rest, null, 2);
  response.writeHead(httpStatus ?? status, {
    'content-type': 'application/json; charset=utf-8',
    'content-length': Buffer.byteLength(body),
    // Belt and braces: nothing here is meant to be cached, and a stale plan is worse
    // than no plan.
    'cache-control': 'no-store',
  });
  response.end(body);
}

export function createApiServer() {
  return createServer(async (request, response) => {
    const url = new URL(request.url ?? '/', `http://${request.headers.host ?? 'localhost'}`);
    const key = `${request.method} ${url.pathname}`;

    // The frontend is served by Vite in development and from a static directory in
    // production; in both cases it is same-origin with this server through a proxy, so
    // no CORS headers are needed. A preflight is answered rather than hanging.
    if (request.method === 'OPTIONS') {
      response.writeHead(204, { allow: 'GET, POST, OPTIONS' });
      response.end();
      return;
    }

    const handler = routes[key];
    if (!handler) {
      send(response, 404, {
        ok: false,
        stage: 'request',
        message: `No such endpoint: ${key}`,
        error: null,
      });
      return;
    }

    let body = {};
    if (request.method === 'POST') {
      try {
        body = await readBody(request);
      } catch (error) {
        send(response, 400, {
          ok: false,
          stage: 'request',
          message: error instanceof Error ? error.message : 'Unreadable request body.',
          error: null,
        });
        return;
      }
    }

    try {
      const payload = await handler(body);
      // A refused statement or a database error is a well-formed answer, so it is 200
      // with `ok: false`. Only a server fault is a 5xx — which keeps "the gate refused
      // your SQL" from showing up in a UI as "the server is broken".
      send(response, 200, payload);
    } catch (error) {
      send(response, 500, {
        ok: false,
        stage: 'server',
        message: 'The server failed to handle the request.',
        error: config.devErrors
          ? { detail: error instanceof Error ? error.message : String(error) }
          : null,
      });
    }
  });
}

// Started directly rather than imported by a test.
if (process.argv[1] && import.meta.url === `file://${path.resolve(process.argv[1])}`) {
  const server = createApiServer();
  server.listen(config.port, config.host, () => {
    const where = `http://${config.host}:${config.port}`;
    process.stdout.write(`Query Plan Explainer database API on ${where}\n`);
    process.stdout.write(
      `  qpe-pg:    ${existsSync(config.binary) ? config.binary : `${config.binary}  (NOT BUILT)`}\n`,
    );
    process.stdout.write(
      `  database:  ${
        databaseConfigured()
          ? `${process.env.PGDATABASE} as ${process.env.PGUSER ?? '(default user)'}`
          : 'not configured — the UI will offer analysis only'
      }\n`,
    );
    if (config.devErrors) {
      process.stdout.write("  QPE_DEV_ERRORS=1: PostgreSQL's own error text is included\n");
    }
  });
}
