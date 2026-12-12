import { loadConfig } from '../src/config.js';
import { openDatabase } from '../src/db.js';
import { DEMO_PASSWORD, DEMO_USERS, seed } from '../src/seed.js';

const config = loadConfig();
const db = openDatabase(config.dbPath);
seed(db, { bcryptRounds: config.bcryptRounds });
db.close();

console.log(`Seeded ${config.dbPath} with demo data:`);
for (const user of DEMO_USERS) {
  console.log(`  ${user.email} / ${DEMO_PASSWORD}  (${user.tasks.length} tasks)`);
}
