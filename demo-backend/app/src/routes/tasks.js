import { Router } from 'express';
import { TASK_STATUSES } from '../db.js';
import { badRequest, notFound } from '../errors.js';

const MAX_TITLE = 200;
const MAX_DESCRIPTION = 5000;
const DATE_RE = /^\d{4}-\d{2}-\d{2}$/;
const FIELDS = ['title', 'description', 'status', 'due_date'];

function isValidDate(value) {
  if (!DATE_RE.test(value)) return false;
  const d = new Date(`${value}T00:00:00Z`);
  return !Number.isNaN(d.getTime()) && d.toISOString().startsWith(value);
}

/**
 * Validate a task payload. With `partial` (PUT), only supplied fields are
 * checked but at least one must be present; otherwise `title` is required.
 * Returns an object containing only the recognised, validated fields.
 */
function validateTask(body, { partial }) {
  if (body === null || typeof body !== 'object' || Array.isArray(body)) {
    throw badRequest('Request body must be a JSON object');
  }
  const errors = {};
  const out = {};

  if (body.title !== undefined || !partial) {
    if (typeof body.title !== 'string' || !body.title.trim()) {
      errors.title = 'Title is required';
    } else if (body.title.trim().length > MAX_TITLE) {
      errors.title = `Title must be at most ${MAX_TITLE} characters`;
    } else {
      out.title = body.title.trim();
    }
  }

  if (body.description !== undefined) {
    if (typeof body.description !== 'string') {
      errors.description = 'Description must be a string';
    } else if (body.description.length > MAX_DESCRIPTION) {
      errors.description = `Description must be at most ${MAX_DESCRIPTION} characters`;
    } else {
      out.description = body.description;
    }
  }

  if (body.status !== undefined) {
    if (!TASK_STATUSES.includes(body.status)) {
      errors.status = `Status must be one of: ${TASK_STATUSES.join(', ')}`;
    } else {
      out.status = body.status;
    }
  }

  if (body.due_date !== undefined) {
    if (body.due_date === null) {
      out.due_date = null;
    } else if (typeof body.due_date !== 'string' || !isValidDate(body.due_date)) {
      errors.due_date = 'due_date must be a YYYY-MM-DD date or null';
    } else {
      out.due_date = body.due_date;
    }
  }

  if (Object.keys(errors).length) throw badRequest('Validation failed', errors);
  if (partial && Object.keys(out).length === 0) {
    throw badRequest(`Provide at least one of: ${FIELDS.join(', ')}`);
  }
  return out;
}

/** Parse a positive integer route id; anything else is treated as not found. */
function parseId(raw) {
  return /^[1-9]\d*$/.test(raw) ? Number(raw) : null;
}

export function tasksRouter({ db }) {
  const router = Router();

  // Every statement is scoped by user_id so a user can never read or modify
  // another user's task. Tasks owned by someone else look exactly like
  // tasks that don't exist (404), so ids aren't leaked.
  const listMine = db.prepare('SELECT * FROM tasks WHERE user_id = ? ORDER BY id');
  const listMineByStatus = db.prepare(
    'SELECT * FROM tasks WHERE user_id = ? AND status = ? ORDER BY id',
  );
  const getMine = db.prepare('SELECT * FROM tasks WHERE id = ? AND user_id = ?');
  const insert = db.prepare(`
    INSERT INTO tasks (user_id, title, description, status, due_date)
    VALUES (@user_id, @title, @description, @status, @due_date)
  `);
  const update = db.prepare(`
    UPDATE tasks
       SET title = @title, description = @description, status = @status, due_date = @due_date,
           updated_at = strftime('%Y-%m-%dT%H:%M:%fZ', 'now')
     WHERE id = @id AND user_id = @user_id
  `);
  const remove = db.prepare('DELETE FROM tasks WHERE id = ? AND user_id = ?');

  router.get('/', (req, res) => {
    // Listing is always restricted to the caller's own tasks. `mine=true` is
    // accepted (and is the only supported mode); other values are rejected
    // rather than silently ignored so clients aren't misled.
    const { mine, status } = req.query;
    if (mine !== undefined && mine !== 'true') {
      throw badRequest('Only mine=true is supported; tasks are always scoped to the current user');
    }
    if (status !== undefined && !TASK_STATUSES.includes(status)) {
      throw badRequest(`status must be one of: ${TASK_STATUSES.join(', ')}`);
    }
    const tasks = status ? listMineByStatus.all(req.user.id, status) : listMine.all(req.user.id);
    res.json({ tasks });
  });

  router.post('/', (req, res) => {
    const data = validateTask(req.body, { partial: false });
    const info = insert.run({
      user_id: req.user.id,
      title: data.title,
      description: data.description ?? '',
      status: data.status ?? 'todo',
      due_date: data.due_date ?? null,
    });
    const task = getMine.get(info.lastInsertRowid, req.user.id);
    res.status(201).location(`/tasks/${task.id}`).json({ task });
  });

  router.get('/:id', (req, res) => {
    const id = parseId(req.params.id);
    const task = id && getMine.get(id, req.user.id);
    if (!task) throw notFound('Task not found');
    res.json({ task });
  });

  router.put('/:id', (req, res) => {
    const id = parseId(req.params.id);
    const existing = id && getMine.get(id, req.user.id);
    if (!existing) throw notFound('Task not found');

    const changes = validateTask(req.body, { partial: true });
    update.run({ ...existing, ...changes, id, user_id: req.user.id });
    res.json({ task: getMine.get(id, req.user.id) });
  });

  router.delete('/:id', (req, res) => {
    const id = parseId(req.params.id);
    const info = id ? remove.run(id, req.user.id) : { changes: 0 };
    if (info.changes === 0) throw notFound('Task not found');
    res.status(204).end();
  });

  return router;
}
