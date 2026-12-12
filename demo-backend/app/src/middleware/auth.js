import jwt from 'jsonwebtoken';
import { unauthorized } from '../errors.js';

/**
 * Require a valid `Authorization: Bearer <jwt>` header. On success sets
 * `req.user = { id, email }`. The user must still exist in the database, so
 * tokens for deleted accounts stop working immediately.
 */
export function requireAuth({ db, jwtSecret }) {
  const findUser = db.prepare('SELECT id, email FROM users WHERE id = ?');

  return (req, _res, next) => {
    const header = req.get('authorization') || '';
    const [scheme, token] = header.split(' ');
    if (scheme !== 'Bearer' || !token) {
      return next(unauthorized('Missing or malformed Authorization header'));
    }

    let payload;
    try {
      payload = jwt.verify(token, jwtSecret, { algorithms: ['HS256'] });
    } catch {
      return next(unauthorized('Invalid or expired token'));
    }

    const user = Number.isInteger(Number(payload.sub)) ? findUser.get(Number(payload.sub)) : undefined;
    if (!user) {
      return next(unauthorized('Invalid or expired token'));
    }

    req.user = user;
    next();
  };
}
