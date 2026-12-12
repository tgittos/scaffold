import bcrypt from 'bcryptjs';

export const DEMO_PASSWORD = 'password123';

export const DEMO_USERS = [
  {
    email: 'alice@example.com',
    tasks: [
      { title: 'Write project proposal', description: 'Draft the Q3 proposal for review', status: 'in_progress', due_date: '2030-01-15' },
      { title: 'Book dentist appointment', description: '', status: 'todo', due_date: null },
      { title: 'Renew passport', description: 'Photos are in the desk drawer', status: 'done', due_date: null },
    ],
  },
  {
    email: 'bob@example.com',
    tasks: [
      { title: 'Fix login bug', description: 'Users report intermittent 500s on /login', status: 'todo', due_date: '2030-02-01' },
      { title: 'Plan team offsite', description: '', status: 'in_progress', due_date: null },
    ],
  },
];

/**
 * Insert demo users and tasks. Idempotent: existing demo users (and, via
 * ON DELETE CASCADE, their tasks) are removed and recreated. Non-demo data is
 * left untouched.
 */
export function seed(db, { bcryptRounds = 10 } = {}) {
  const hash = bcrypt.hashSync(DEMO_PASSWORD, bcryptRounds);
  const deleteUser = db.prepare('DELETE FROM users WHERE email = ?');
  const insertUser = db.prepare('INSERT INTO users (email, password_hash) VALUES (?, ?)');
  const insertTask = db.prepare(`
    INSERT INTO tasks (user_id, title, description, status, due_date)
    VALUES (@user_id, @title, @description, @status, @due_date)
  `);

  const run = db.transaction(() => {
    for (const user of DEMO_USERS) {
      deleteUser.run(user.email);
      const userId = insertUser.run(user.email, hash).lastInsertRowid;
      for (const task of user.tasks) insertTask.run({ ...task, user_id: userId });
    }
  });
  run();
}
