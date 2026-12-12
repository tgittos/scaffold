import { Router } from 'express';
import bcrypt from 'bcryptjs';
import jwt from 'jsonwebtoken';
import { badRequest, conflict, unauthorized } from '../errors.js';

const EMAIL_RE = /^[^\s@]+@[^\s@]+\.[^\s@]+$/;
const MIN_PASSWORD_LENGTH = 8;
const MAX_PASSWORD_LENGTH = 72; // bcrypt ignores bytes beyond 72

// Hash used to keep login timing similar whether or not the email exists.
const DUMMY_HASH = bcrypt.hashSync('taskflow-dummy-password', 10);

function parseCredentials(body) {
  const email = typeof body?.email === 'string' ? body.email.trim().toLowerCase() : '';
  const password = typeof body?.password === 'string' ? body.password : '';
  return { email, password };
}

export function authRouter({ db, jwtSecret, jwtExpiresIn, bcryptRounds }) {
  const router = Router();
  const insertUser = db.prepare('INSERT INTO users (email, password_hash) VALUES (?, ?)');
  const findByEmail = db.prepare('SELECT id, email, password_hash FROM users WHERE email = ?');

  const issueToken = (user) =>
    jwt.sign({ sub: String(user.id), email: user.email }, jwtSecret, {
      algorithm: 'HS256',
      expiresIn: jwtExpiresIn,
    });

  router.post('/signup', async (req, res) => {
    const { email, password } = parseCredentials(req.body);
    const errors = {};
    if (!EMAIL_RE.test(email)) errors.email = 'A valid email is required';
    if (password.length < MIN_PASSWORD_LENGTH) {
      errors.password = `Password must be at least ${MIN_PASSWORD_LENGTH} characters`;
    } else if (Buffer.byteLength(password) > MAX_PASSWORD_LENGTH) {
      errors.password = `Password must be at most ${MAX_PASSWORD_LENGTH} bytes`;
    }
    if (Object.keys(errors).length) throw badRequest('Validation failed', errors);

    if (findByEmail.get(email)) throw conflict('Email is already registered');

    const hash = await bcrypt.hash(password, bcryptRounds);
    let id;
    try {
      id = Number(insertUser.run(email, hash).lastInsertRowid);
    } catch (err) {
      // Lost a race with a concurrent signup for the same email.
      if (err.code === 'SQLITE_CONSTRAINT_UNIQUE') throw conflict('Email is already registered');
      throw err;
    }

    const user = { id, email };
    res.status(201).json({ user, token: issueToken(user) });
  });

  router.post('/login', async (req, res) => {
    const { email, password } = parseCredentials(req.body);
    if (!email || !password) throw badRequest('Email and password are required');

    const row = findByEmail.get(email);
    const ok = await bcrypt.compare(password, row ? row.password_hash : DUMMY_HASH);
    if (!row || !ok) throw unauthorized('Invalid email or password');

    const user = { id: row.id, email: row.email };
    res.json({ user, token: issueToken(user) });
  });

  return router;
}
