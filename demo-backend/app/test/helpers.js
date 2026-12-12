import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { createApp } from '../src/app.js';
import { openDatabase } from '../src/db.js';

export const JWT_SECRET = 'test-secret';

/**
 * Start the app on a random port backed by a fresh SQLite database file in a
 * temp directory. Returns helpers for making requests and a `close()` that
 * stops the server and removes the database.
 */
export async function startTestServer() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'taskflow-test-'));
  const dbPath = path.join(dir, 'test.db');
  const db = openDatabase(dbPath);
  const app = createApp({ db, jwtSecret: JWT_SECRET, bcryptRounds: 4 });

  const server = await new Promise((resolve) => {
    const s = app.listen(0, '127.0.0.1', () => resolve(s));
  });
  const baseUrl = `http://127.0.0.1:${server.address().port}`;

  async function request(method, url, { body, token, rawBody, headers = {} } = {}) {
    const init = { method, headers: { ...headers } };
    if (token) init.headers.authorization = `Bearer ${token}`;
    if (body !== undefined || rawBody !== undefined) {
      init.headers['content-type'] = 'application/json';
      init.body = rawBody ?? JSON.stringify(body);
    }
    const res = await fetch(baseUrl + url, init);
    const text = await res.text();
    return { status: res.status, headers: res.headers, body: text ? JSON.parse(text) : null };
  }

  async function signup(email, password = 'correct-horse-battery') {
    const res = await request('POST', '/signup', { body: { email, password } });
    if (res.status !== 201) throw new Error(`signup failed: ${res.status} ${JSON.stringify(res.body)}`);
    return res.body;
  }

  async function close() {
    await new Promise((resolve) => server.close(resolve));
    db.close();
    fs.rmSync(dir, { recursive: true, force: true });
  }

  return { db, dbPath, baseUrl, request, signup, close };
}
