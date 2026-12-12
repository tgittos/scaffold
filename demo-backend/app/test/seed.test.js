import assert from 'node:assert/strict';
import { after, before, test } from 'node:test';
import { DEMO_PASSWORD, DEMO_USERS, seed } from '../src/seed.js';
import { startTestServer } from './helpers.js';

let t;
before(async () => { t = await startTestServer(); });
after(async () => { await t.close(); });

test('seed creates demo users who can log in and see only their own tasks', async () => {
  seed(t.db, { bcryptRounds: 4 });
  seed(t.db, { bcryptRounds: 4 }); // idempotent

  assert.equal(t.db.prepare('SELECT COUNT(*) AS n FROM users').get().n, DEMO_USERS.length);

  for (const demo of DEMO_USERS) {
    const login = await t.request('POST', '/login', { body: { email: demo.email, password: DEMO_PASSWORD } });
    assert.equal(login.status, 200);

    const res = await t.request('GET', '/tasks?mine=true', { token: login.body.token });
    assert.deepEqual(res.body.tasks.map((x) => x.title), demo.tasks.map((x) => x.title));
  }
});

test('seed leaves non-demo users alone', async () => {
  const other = await t.signup('carol@example.com');
  seed(t.db, { bcryptRounds: 4 });
  const res = await t.request('GET', '/tasks', { token: other.token });
  assert.equal(res.status, 200);
});
