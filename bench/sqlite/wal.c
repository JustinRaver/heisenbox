// One thread writes to a database, another one checkpoints it in the background.
// Afterwards every row that was committed has to be there.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sqlite3.h"

static int committed;

static void check(sqlite3 *db, int rc, const char *what) {
  if (rc == SQLITE_OK || rc == SQLITE_ROW || rc == SQLITE_DONE) return;
  printf("%s: %s\n", what, sqlite3_errmsg(db));
  exit(2);
}

static int number(sqlite3 *db, const char *sql) {
  sqlite3_stmt *s;
  check(db, sqlite3_prepare_v2(db, sql, -1, &s, 0), sql);
  check(db, sqlite3_step(s), sql);
  int n = sqlite3_column_int(s, 0);
  sqlite3_finalize(s);
  return n;
}

static sqlite3 *connect(void) {
  sqlite3 *db;
  check(db, sqlite3_open("/tmp/test.db", &db), "open");
  sqlite3_busy_timeout(db, 10000);
  check(db, sqlite3_exec(db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA wal_autocheckpoint=0", 0, 0, 0), "configure");
  return db;
}

static void *work(void *arg) {
  sqlite3 *db = arg;
  static const int rows[] = {30, 1, 30, 1};
  for (int i = 0; i < 4; i++) {
    char sql[200];
    snprintf(sql, sizeof sql, "WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<%d) INSERT INTO t SELECT NULL, randomblob(500) FROM n", rows[i]);
    check(db, sqlite3_exec(db, sql, 0, 0, 0), "insert");
    __atomic_fetch_add(&committed, rows[i], __ATOMIC_SEQ_CST);
  }
  return 0;
}

static void *checkpoint(void *arg) {
  sqlite3 *db = arg;
  for (int i = 0; i < 4; i++) {
    int rc = sqlite3_wal_checkpoint_v2(db, 0, SQLITE_CHECKPOINT_PASSIVE, 0, 0);
    if (rc != SQLITE_BUSY) check(db, rc, "checkpoint");
  }
  return 0;
}

int main(void) {
  sqlite3 *a = connect();
  check(a, sqlite3_exec(a, "CREATE TABLE t(id INTEGER PRIMARY KEY, data BLOB)", 0, 0, 0), "create");
  sqlite3 *b = connect();
  pthread_t t[2];
  pthread_create(&t[0], 0, work, a);
  pthread_create(&t[1], 0, checkpoint, b);
  pthread_join(t[0], 0);
  pthread_join(t[1], 0);
  sqlite3_close(a);
  sqlite3_close(b);
  sqlite3 *c = connect();
  sqlite3_stmt *s;
  check(c, sqlite3_prepare_v2(c, "PRAGMA integrity_check", -1, &s, 0), "check");
  check(c, sqlite3_step(s), "check");
  const char *verdict = (const char *)sqlite3_column_text(s, 0);
  int found = number(c, "SELECT count(*) FROM t");
  if (strcmp(verdict, "ok") || found != committed) {
    printf("integrity: %s\nrows committed: %d, rows found: %d\n", verdict, committed, found);
    return 1;
  }
}
