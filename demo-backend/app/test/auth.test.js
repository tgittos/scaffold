import assert from 'node:assert/strict';
import { after, before, describe, test } from 'node:test';
import jwt from 'jsonwebtoken';
import { JWT_SECRET, startTestServer } from './helpers.js';

describe('auth', () => {
  let t;
  before(async () => { t = await startTestServer(); });
  after(async () => { await t.close(); });

  describe('POST /signup', () => {
    test('creates a user, returns a JWT, and stores a bcrypt hash (not the password)', async () => {
      const res = await t.request('POST', '/signup', {
        body: { email: 'New.User@Example.com', password: 'supersecret1' },
      });
      assert.equal(res.status, 201);
      assert.equal(res.body.user.email, 'new.user@example.com');
      assert.equal(typeof res.body.user.id, 'number');
      assert.equal(res.body.user.password_hash, undefined);

      const payload = jwt.verify(res.body.token, JWT_SECRET);
      assert.equal(payload.sub, String(res.body.user.id));

      const row = t.db.prepare('SELECT password_hash FROM users WHERE id = ?').get(res.body.user.id);
      assert.match(row.password_hash, /^\$2[aby]\$\d{2}\$/);
      assert.ok(!row.password_hash.includes('supersecret1'));
    });

    test('rejects a duplicate email (case-insensitive) with 409', async () => {
      await t.signup('dupe@example.com');
      const res = await t.request('POST', '/signup', {
        body: { email: 'DUPE@example.com', password: 'anotherpass' },
      });
      assert.equal(res.status, 409);
    });

    test('validates email and password', async () => {
      const res = await t.request('POST', '/signup', { body: { email: 'not-an-email', password: 'short' } });
      assert.equal(res.status, 400);
      assert.ok(res.body.details.email);
      assert.ok(res.body.details.password);

      const missing = await t.request('POST', '/signup', { body: {} });
      assert.equal(missing.status, 400);
    });

    test('rejects malformed JSON with 400', async () => {
      const res = await t.request('POST', '/signup', { rawBody: '{"email":' });
      assert.equal(res.status, 400);
      assert.equal(res.body.error, 'Malformed JSON body');
    });
  });

  describe('POST /login', () => {
    before(async () => { await t.signup('login@example.com', 'my-password-1'); });

    test('returns a token for valid credentials', async () => {
      const res = await t.request('POST', '/login', {
        body: { email: 'LOGIN@example.com', password: 'my-password-1' },
      });
      assert.equal(res.status, 200);
      assert.equal(res.body.user.email, 'login@example.com');
      assert.ok(jwt.verify(res.body.token, JWT_SECRET));
    });

    test('rejects a wrong password with 401', async () => {
      const res = await t.request('POST', '/login', {
        body: { email: 'login@example.com', password: 'wrong-password' },
      });
      assert.equal(res.status, 401);
      assert.equal(res.body.token, undefined);
    });

    test('rejects an unknown email with the same 401 message', async () => {
      const unknown = await t.request('POST', '/login', {
        body: { email: 'nobody@example.com', password: 'whatever123' },
      });
      const wrong = await t.request('POST', '/login', {
        body: { email: 'login@example.com', password: 'wrong-password' },
      });
      assert.equal(unknown.status, 401);
      assert.equal(unknown.body.error, wrong.body.error);
    });

    test('requires email and password', async () => {
      const res = await t.request('POST', '/login', { body: { email: 'login@example.com' } });
      assert.equal(res.status, 400);
    });
  });

  describe('token handling on protected routes', () => {
    test('rejects requests without a token', async () => {
      const res = await t.request('GET', '/tasks?mine=true');
      assert.equal(res.status, 401);
    });

    test('rejects a malformed Authorization header', async () => {
      const res = await t.request('GET', '/tasks', { headers: { authorization: 'Token abc' } });
      assert.equal(res.status, 401);
    });

    test('rejects a token signed with a different secret', async () => {
      const { user } = await t.signup('forged@example.com');
      const forged = jwt.sign({ sub: String(user.id) }, 'not-the-secret');
      const res = await t.request('GET', '/tasks', { token: forged });
      assert.equal(res.status, 401);
    });

    test('rejects an expired token', async () => {
      const { user } = await t.signup('expired@example.com');
      const expired = jwt.sign({ sub: String(user.id) }, JWT_SECRET, { expiresIn: -10 });
      const res = await t.request('GET', '/tasks', { token: expired });
      assert.equal(res.status, 401);
    });

    test('rejects an unsigned (alg=none) token', async () => {
      const { user } = await t.signup('none@example.com');
      const unsigned = jwt.sign({ sub: String(user.id) }, null, { algorithm: 'none' });
      const res = await t.request('GET', '/tasks', { token: unsigned });
      assert.equal(res.status, 401);
    });

    test('rejects a valid token for a user that no longer exists', async () => {
      const { user, token } = await t.signup('deleted@example.com');
      t.db.prepare('DELETE FROM users WHERE id = ?').run(user.id);
      const res = await t.request('GET', '/tasks', { token });
      assert.equal(res.status, 401);
    });
  });
});
