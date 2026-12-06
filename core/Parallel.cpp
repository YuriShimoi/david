#include "core/Parallel.h"
#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace david {

void parallelFor(int count, const std::function<void(int index)>& fn) {
  if(count <= 0) return;
  const int MAX_THREADS = 16;
  int cores = std::clamp(int(std::thread::hardware_concurrency()), 1, MAX_THREADS);
  int threads = std::min(cores, count);
  std::atomic<int> next = 0;
  std::exception_ptr failure;
  std::mutex failureLock;
  auto work = [&] {
    while(true) {
      int index = next++;
      if(index >= count) return;
      try {
        fn(index);
      } catch(...) {
        std::lock_guard<std::mutex> guard(failureLock);
        if(!failure) failure = std::current_exception();
        // No point in starting more jobs
        next = count;
      }
    }
  };
  std::vector<std::thread> pool;
  for(int i = 1; i < threads; i++) pool.emplace_back(work);
  work();
  for(auto& t : pool) t.join();
  if(failure) std::rethrow_exception(failure);
}

}
