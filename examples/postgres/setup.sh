# Runs once in the box: starts a PostgreSQL server with an empty table.
set -e
mkdir -p /data /run/postgresql && chown postgres /data /run/postgresql
su postgres -c "initdb -D /data --no-sync --auth=trust --locale=C --encoding=UTF8 >/dev/null 2>&1"
su postgres -c "pg_ctl -D /data -w -l /tmp/log start >/dev/null \
  -o '-c fsync=off -c autovacuum=off -c shared_buffers=16MB -c max_connections=10'"
psql -U postgres -qc "create table users (id serial, name text)"
