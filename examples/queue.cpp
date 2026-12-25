// The consumer looks for work, and waits if there is none. If the producer comes in between, its
// signal is lost, and the consumer waits forever.
//
//   zig c++ -target riscv64-linux-musl -static -g -O1 -std=c++20 -UNDEBUG -o queue examples/queue.cpp
//   heisenbox test ./queue
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <queue>
#include <thread>

class Queue {
  std::mutex lock;
  std::condition_variable filled;
  std::queue<int> items;

  bool empty() {
    std::lock_guard guard(lock);
    return items.empty();
  }

 public:
  void push(int item) {
    {
      std::lock_guard guard(lock);
      items.push(item);
    }
    filled.notify_one();
  }

  int pop() {
    if (empty()) {
      std::unique_lock guard(lock);
      filled.wait(guard);
    }
    std::lock_guard guard(lock);
    int item = items.front();
    items.pop();
    return item;
  }
};

int main() {
  Queue queue;
  std::thread consumer([&] { printf("got %d\n", queue.pop()); });
  std::thread producer([&] { queue.push(42); });
  consumer.join();
  producer.join();
}
