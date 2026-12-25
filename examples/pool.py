"""A pool that hands out at most one connection, or so it says.

    heisenbox test --image python:3.14-alpine --setup 'python3 -c "import traceback"' \\
      --add examples/pool.py python3 /box/pool.py
"""
import sys
import threading

# Python threads keep the global lock for 5 ms at a time. The tests of CPython use this line as
# well, so that threads can take turns more often.
sys.setswitchinterval(1e-6)


class Pool:
    def __init__(self, size):
        self.free = size
        self.used = []

    def connect(self):
        return object()

    def take(self):
        if self.free == 0:
            return None
        connection = self.connect()
        self.free -= 1
        self.used.append(connection)
        return connection


pool = Pool(1)
threads = [threading.Thread(target=pool.take) for _ in range(2)]
for t in threads:
    t.start()
for t in threads:
    t.join()
print(len(pool.used), 'connections of 1 are in use')
assert len(pool.used) <= 1
