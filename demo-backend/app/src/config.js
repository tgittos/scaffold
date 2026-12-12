// Central place for runtime configuration, read from environment variables.

const isProduction = process.env.NODE_ENV === 'production';

const DEV_JWT_SECRET = 'taskflow-dev-secret-change-me';

export function loadConfig(env = process.env) {
  const jwtSecret = env.JWT_SECRET || (isProduction ? undefined : DEV_JWT_SECRET);
  if (!jwtSecret) {
    throw new Error('JWT_SECRET must be set when NODE_ENV=production');
  }
  if (!env.JWT_SECRET && !isProduction) {
    console.warn('[taskflow] JWT_SECRET not set; using an insecure development secret.');
  }

  return {
    port: Number(env.PORT) || 3000,
    dbPath: env.DATABASE_PATH || 'data/taskflow.db',
    jwtSecret,
    jwtExpiresIn: env.JWT_EXPIRES_IN || '1h',
    bcryptRounds: Number(env.BCRYPT_ROUNDS) || 10,
  };
}
