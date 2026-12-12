import assert from 'node:assert/strict';
import { after, before, beforeEach, describe, test } from 'node:test';
import { startTestServer } from './helpers.js';

describe('tasks', () => {
  let t;
  let alice;
  let bob;

  before(async () => {
    t = await startTestServer();
    alice = await t.signup('alice@example.com');
    bob = await t.signup('bob@example.com');
  });
  after(async () => { await t.close(); });
  beforeEach(() => { t.db.prepare('DELETE FROM tasks').run(); });

  const create = async (user, body) => {
    const res = await t.request('POST', '/tasks', { token: user.token, body });
    assert.equal(res.status, 201, JSON.stringify(res.body));
    return res.body.task;
  };

  describe('POST /tasks', () => {
    test('creates a task owned by the caller with defaults', async () => {
      const res = await t.request('POST', '/tasks', { token: alice.token, body: { title: '  Buy milk  ' } });
      assert.equal(res.status, 201);
      assert.equal(res.headers.get('location'), `/tasks/${res.body.task.id}`);
      assert.deepEqual(
        { ...res.body.task, id: undefined, created_at: undefined, updated_at: undefined },
        { id: undefined, user_id: alice.user.id, title: 'Buy milk', description: '', status: 'todo', due_date: null, created_at: undefined, updated_at: undefined },
      );

      const row = t.db.prepare('SELECT * FROM tasks WHERE id = ?').get(res.body.task.id);
      assert.equal(row.user_id, alice.user.id);
    });

    test('accepts all fields', async () => {
      const task = await create(alice, {
        title: 'Ship it', description: 'v1 release', status: 'in_progress', due_date: '2030-05-01',
      });
      assert.equal(task.description, 'v1 release');
      assert.equal(task.status, 'in_progress');
      assert.equal(task.due_date, '2030-05-01');
    });

    test('ignores a client-supplied user_id (cannot create tasks for someone else)', async () => {
      const task = await create(alice, { title: 'Sneaky', user_id: bob.user.id });
      assert.equal(task.user_id, alice.user.id);
      const bobs = await t.request('GET', '/tasks?mine=true', { token: bob.token });
      assert.equal(bobs.body.tasks.length, 0);
    });

    test('validates input', async () => {
      const cases = [
        {},
        { title: '' },
        { title: '   ' },
        { title: 42 },
        { title: 'x'.repeat(201) },
        { title: 'ok', status: 'archived' },
        { title: 'ok', due_date: '2030-13-01' },
        { title: 'ok', due_date: 'tomorrow' },
        { title: 'ok', description: 7 },
      ];
      for (const body of cases) {
        const res = await t.request('POST', '/tasks', { token: alice.token, body });
        assert.equal(res.status, 400, `expected 400 for ${JSON.stringify(body)}`);
      }
      const arr = await t.request('POST', '/tasks', { token: alice.token, body: [] });
      assert.equal(arr.status, 400);
    });
  });

  describe('GET /tasks', () => {
    test('?mine=true returns only the caller\'s tasks', async () => {
      await create(alice, { title: 'A1' });
      await create(alice, { title: 'A2' });
      await create(bob, { title: 'B1' });

      const a = await t.request('GET', '/tasks?mine=true', { token: alice.token });
      assert.equal(a.status, 200);
      assert.deepEqual(a.body.tasks.map((x) => x.title), ['A1', 'A2']);
      assert.ok(a.body.tasks.every((x) => x.user_id === alice.user.id));

      const b = await t.request('GET', '/tasks?mine=true', { token: bob.token });
      assert.deepEqual(b.body.tasks.map((x) => x.title), ['B1']);
    });

    test('without ?mine is still scoped to the caller', async () => {
      await create(alice, { title: 'A1' });
      await create(bob, { title: 'B1' });
      const res = await t.request('GET', '/tasks', { token: alice.token });
      assert.equal(res.status, 200);
      assert.deepEqual(res.body.tasks.map((x) => x.title), ['A1']);
    });

    test('rejects mine=false rather than exposing other users\' tasks', async () => {
      await create(bob, { title: 'B1' });
      const res = await t.request('GET', '/tasks?mine=false', { token: alice.token });
      assert.equal(res.status, 400);
    });

    test('filters by status', async () => {
      await create(alice, { title: 'todo one' });
      await create(alice, { title: 'done one', status: 'done' });
      await create(bob, { title: 'bob done', status: 'done' });

      const res = await t.request('GET', '/tasks?mine=true&status=done', { token: alice.token });
      assert.deepEqual(res.body.tasks.map((x) => x.title), ['done one']);

      const bad = await t.request('GET', '/tasks?mine=true&status=nope', { token: alice.token });
      assert.equal(bad.status, 400);
    });

    test('returns an empty list for a user with no tasks', async () => {
      const res = await t.request('GET', '/tasks?mine=true', { token: alice.token });
      assert.deepEqual(res.body, { tasks: [] });
    });
  });

  describe('GET /tasks/:id', () => {
    test('returns the caller\'s task', async () => {
      const task = await create(alice, { title: 'Mine' });
      const res = await t.request('GET', `/tasks/${task.id}`, { token: alice.token });
      assert.equal(res.status, 200);
      assert.deepEqual(res.body.task, task);
    });

    test('returns 404 for another user\'s task (no existence leak)', async () => {
      const task = await create(alice, { title: 'Private' });
      const other = await t.request('GET', `/tasks/${task.id}`, { token: bob.token });
      const missing = await t.request('GET', '/tasks/999999', { token: bob.token });
      assert.equal(other.status, 404);
      assert.deepEqual(other.body, missing.body);
    });

    test('returns 404 for non-numeric ids', async () => {
      for (const id of ['abc', '0', '-1', '1.5', '1e3']) {
        const res = await t.request('GET', `/tasks/${id}`, { token: alice.token });
        assert.equal(res.status, 404, `id=${id}`);
      }
    });
  });

  describe('PUT /tasks/:id', () => {
    test('updates supplied fields and leaves others unchanged', async () => {
      const task = await create(alice, { title: 'Draft', description: 'keep me', due_date: '2030-01-01' });
      const res = await t.request('PUT', `/tasks/${task.id}`, {
        token: alice.token, body: { status: 'done', title: 'Final' },
      });
      assert.equal(res.status, 200);
      assert.equal(res.body.task.title, 'Final');
      assert.equal(res.body.task.status, 'done');
      assert.equal(res.body.task.description, 'keep me');
      assert.equal(res.body.task.due_date, '2030-01-01');
      assert.ok(res.body.task.updated_at >= task.updated_at);

      const cleared = await t.request('PUT', `/tasks/${task.id}`, { token: alice.token, body: { due_date: null } });
      assert.equal(cleared.body.task.due_date, null);
    });

    test('cannot update another user\'s task, and the task is untouched', async () => {
      const task = await create(alice, { title: 'Alice only' });
      const res = await t.request('PUT', `/tasks/${task.id}`, { token: bob.token, body: { title: 'pwned' } });
      assert.equal(res.status, 404);
      const row = t.db.prepare('SELECT title FROM tasks WHERE id = ?').get(task.id);
      assert.equal(row.title, 'Alice only');
    });

    test('cannot transfer ownership via user_id', async () => {
      const task = await create(alice, { title: 'Mine' });
      const res = await t.request('PUT', `/tasks/${task.id}`, {
        token: alice.token, body: { title: 'Still mine', user_id: bob.user.id },
      });
      assert.equal(res.status, 200);
      assert.equal(res.body.task.user_id, alice.user.id);
    });

    test('validates input', async () => {
      const task = await create(alice, { title: 'Valid' });
      for (const body of [{}, { title: '' }, { status: 'bogus' }, { unknown: 1 }]) {
        const res = await t.request('PUT', `/tasks/${task.id}`, { token: alice.token, body });
        assert.equal(res.status, 400, `expected 400 for ${JSON.stringify(body)}`);
      }
    });

    test('returns 404 for a missing task', async () => {
      const res = await t.request('PUT', '/tasks/999999', { token: alice.token, body: { title: 'x' } });
      assert.equal(res.status, 404);
    });
  });

  describe('DELETE /tasks/:id', () => {
    test('deletes the caller\'s task', async () => {
      const task = await create(alice, { title: 'Delete me' });
      const res = await t.request('DELETE', `/tasks/${task.id}`, { token: alice.token });
      assert.equal(res.status, 204);
      const again = await t.request('GET', `/tasks/${task.id}`, { token: alice.token });
      assert.equal(again.status, 404);
    });

    test('cannot delete another user\'s task', async () => {
      const task = await create(alice, { title: 'Keep me' });
      const res = await t.request('DELETE', `/tasks/${task.id}`, { token: bob.token });
      assert.equal(res.status, 404);
      const row = t.db.prepare('SELECT id FROM tasks WHERE id = ?').get(task.id);
      assert.ok(row, 'task should still exist');
    });

    test('returns 404 for a missing task', async () => {
      const res = await t.request('DELETE', '/tasks/999999', { token: alice.token });
      assert.equal(res.status, 404);
    });
  });

  test('every task endpoint requires authentication', async () => {
    const task = await create(alice, { title: 'Auth check' });
    const calls = [
      ['GET', '/tasks?mine=true'],
      ['POST', '/tasks', { title: 'x' }],
      ['GET', `/tasks/${task.id}`],
      ['PUT', `/tasks/${task.id}`, { title: 'x' }],
      ['DELETE', `/tasks/${task.id}`],
    ];
    for (const [method, url, body] of calls) {
      const res = await t.request(method, url, { body });
      assert.equal(res.status, 401, `${method} ${url}`);
    }
  });
});
