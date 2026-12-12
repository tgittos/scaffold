# Taskflow

A small task manager REST API built with **Express 5** and **SQLite** (via `better-sqlite3`).
Users sign up and log in to get a JWT. Passwords are hashed with bcrypt. Each user can only see and change their own tasks.

## Requirements

- Node.js 20 or newer (tested on 22)
- No database server needed. SQLite is embedded, and the database file is created on first run.

## Setup

```bash
npm install
npm run seed      # optional: create demo users and tasks
npm start         # http://localhost:3000
```

Demo accounts created by `npm run seed` (it's safe to run more than once. It only resets the demo users):

| Email               | Password      | Tasks |
|---------------------|---------------|-------|
| alice@example.com   | password123   | 3     |
| bob@example.com     | password123   | 2     |

### Configuration

All settings are environment variables:

| Variable         | Default              | Notes |
|------------------|----------------------|-------|
| `PORT`           | `3000`               | |
| `DATABASE_PATH`  | `data/taskflow.db`   | The directory is created if it doesn't exist. |
| `JWT_SECRET`     | dev-only fallback    | **Required** when `NODE_ENV=production`. Without it, the server uses an insecure dev secret and logs a warning. |
| `JWT_EXPIRES_IN` | `1h`                 | Any [`jsonwebtoken`](https://github.com/auth0/node-jsonwebtoken#usage) duration, e.g. `15m`, `7d`. |
| `BCRYPT_ROUNDS`  | `10`                 | bcrypt cost factor. |

## Tests

```bash
npm test
```

The tests use Node's built-in test runner. Each test file starts the real app on a random port with its own SQLite database file in a temp directory, makes real HTTP requests, and deletes the database afterwards. Nothing is mocked. The tests cover:

- signup/login, validation, duplicate emails, and bcrypt hashes stored instead of plaintext
- rejected tokens: missing, malformed, wrong secret, expired, `alg=none`, and tokens for deleted users
- full task CRUD, input validation, and status filtering
- ownership: another user's task returns 404 for GET, PUT and DELETE and the task is left unchanged. A client-supplied `user_id` is ignored, and every task endpoint returns 401 without a token.
- the seed script

## API

All request and response bodies are JSON. Errors look like `{ "error": "message", "details"?: { field: "message" } }`.

### Auth

| Method | Path      | Body                    | Success |
|--------|-----------|-------------------------|---------|
| POST   | `/signup` | `{ email, password }`   | `201 { user: { id, email }, token }` |
| POST   | `/login`  | `{ email, password }`   | `200 { user: { id, email }, token }` |

- Emails are case-insensitive. Passwords must be 8–72 bytes (bcrypt ignores anything past 72 bytes).
- Signup returns `409` if the email is already registered and `400` on validation errors.
- Login returns `401` with the same message whether the email is unknown or the password is wrong.

Send the token on every `/tasks` request:

```
Authorization: Bearer <token>
```

### Tasks

A task looks like this:

```json
{
  "id": 1,
  "user_id": 1,
  "title": "Write project proposal",
  "description": "Draft the Q3 proposal for review",
  "status": "todo",
  "due_date": "2030-01-15",
  "created_at": "2025-01-01T12:00:00.000Z",
  "updated_at": "2025-01-01T12:00:00.000Z"
}
```

`status` is one of `todo`, `in_progress` or `done`. `due_date` is `YYYY-MM-DD` or `null`.

| Method | Path                 | Body | Success |
|--------|----------------------|------|---------|
| GET    | `/tasks?mine=true`   | –    | `200 { tasks: [...] }`. Add `&status=done` to filter. |
| POST   | `/tasks`             | `{ title, description?, status?, due_date? }` | `201 { task }` with a `Location` header |
| GET    | `/tasks/:id`         | –    | `200 { task }` |
| PUT    | `/tasks/:id`         | any subset of `{ title, description, status, due_date }` (at least one) | `200 { task }` |
| DELETE | `/tasks/:id`         | –    | `204` |

How ownership works:

- Every SQL statement on tasks includes `user_id = <caller>`, so a request can only ever touch the caller's own rows.
- Another user's task returns **404**, the same as a task that doesn't exist, so task ids aren't revealed.
- A `user_id` field in the request body is ignored. You can't create a task for someone else or hand one over.
- `GET /tasks` always returns only the caller's tasks. `mine=true` is accepted, and leaving it out gives the same result. Any other value of `mine` (for example `mine=false`) returns `400` instead of being silently ignored.
- `PUT` changes only the fields you send (a partial update). Send `"due_date": null` to clear the due date.

### Example

```bash
TOKEN=$(curl -s -X POST localhost:3000/login \
  -H 'content-type: application/json' \
  -d '{"email":"alice@example.com","password":"password123"}' | node -pe 'JSON.parse(require("fs").readFileSync(0)).token')

curl -s localhost:3000/tasks?mine=true -H "authorization: Bearer $TOKEN"

curl -s -X POST localhost:3000/tasks -H "authorization: Bearer $TOKEN" \
  -H 'content-type: application/json' -d '{"title":"Try Taskflow","status":"in_progress"}'
```

## Project layout

```
src/
  app.js              Express app factory (dependencies injected, used by tests)
  server.js           Entry point: loads config, opens the DB, starts listening
  config.js           Environment configuration
  db.js               SQLite connection and schema
  errors.js           HttpError helpers
  middleware/auth.js  Bearer JWT verification
  routes/auth.js      POST /signup, POST /login
  routes/tasks.js     /tasks CRUD, always scoped to the current user
  seed.js             Demo data (used by scripts/seed.js and the tests)
scripts/seed.js       `npm run seed`
test/                 Integration tests (node:test + a real SQLite file)
```

## Notes

- Password hashing uses [`bcryptjs`](https://github.com/dcodeIO/bcrypt.js), a pure-JS bcrypt implementation. Its hashes are standard `$2b$` bcrypt hashes, and it avoids a second native build step on top of `better-sqlite3`.
- The schema is created with `CREATE TABLE IF NOT EXISTS` on startup. There's no migration tool, so a future schema change would need one.
- There's no rate limiting on `/login` or `/signup`. Put the API behind a rate limiter or reverse proxy before exposing it publicly.
