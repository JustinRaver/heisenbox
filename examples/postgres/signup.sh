#!/bin/sh
# Two people sign up with the same name at the same moment. A single statement looks whether the
# name is free and takes it.
#
#   heisenbox test --image postgres:18-alpine --setup "$(cat examples/postgres/setup.sh)" \
#     --add examples/postgres/signup.sh /box/signup.sh
signup() {
  psql -U postgres -qc "insert into users (name)
    select 'ada' where not exists (select 1 from users where name = 'ada')"
}
signup & signup &
wait
count=$(psql -U postgres -Atc "select count(*) from users where name = 'ada'")
echo "$count users with the name ada"
test "$count" = 1
