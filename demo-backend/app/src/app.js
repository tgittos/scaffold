import express from 'express';
import { HttpError } from './errors.js';
import { requireAuth } from './middleware/auth.js';
import { authRouter } from './routes/auth.js';
import { tasksRouter } from './routes/tasks.js';

/**
 * Build the Express app. Dependencies are injected so tests can supply their
 * own database and secrets.
 */
export function createApp({ db, jwtSecret, jwtExpiresIn = '1h', bcryptRounds = 10 }) {
  if (!db) throw new Error('createApp: db is required');
  if (!jwtSecret) throw new Error('createApp: jwtSecret is required');

  const app = express();
  app.disable('x-powered-by');
  app.use(express.json({ limit: '100kb' }));

  app.get('/health', (_req, res) => res.json({ status: 'ok' }));
  app.use(authRouter({ db, jwtSecret, jwtExpiresIn, bcryptRounds }));
  app.use('/tasks', requireAuth({ db, jwtSecret }), tasksRouter({ db }));

  app.use((_req, _res, next) => next(new HttpError(404, 'Not found')));

  // eslint-disable-next-line no-unused-vars
  app.use((err, _req, res, _next) => {
    // Malformed JSON / oversized bodies from express.json()
    if (err.type === 'entity.parse.failed') {
      return res.status(400).json({ error: 'Malformed JSON body' });
    }
    if (err.type === 'entity.too.large') {
      return res.status(413).json({ error: 'Request body too large' });
    }
    if (err instanceof HttpError) {
      const body = { error: err.message };
      if (err.details) body.details = err.details;
      return res.status(err.status).json(body);
    }
    console.error(err);
    res.status(500).json({ error: 'Internal server error' });
  });

  return app;
}
