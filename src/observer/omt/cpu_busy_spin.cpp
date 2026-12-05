/*
 * Copyright (c) 2025 OceanBase.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "observer/omt/cpu_busy_spin.h"
#if defined(__linux__) && !defined(__ANDROID__)
#include <algorithm>
#include <cerrno>
#include <sched.h>
#include <time.h>
#endif

namespace oceanbase {
namespace omt {

#if defined(__linux__) && !defined(__ANDROID__)
int64_t CpuBusySpin::now_us()
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000L + ts.tv_nsec / 1000;
}

int CpuBusySpin::automatic_thread_count()
{
  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  // Respect the runtime timer's inherited cpuset/affinity. Fail closed when it
  // cannot be inspected; do not assume all host CPUs are available.
  return sched_getaffinity(0, sizeof(cpus), &cpus) == 0
      ? std::min(MAX_THREADS, 2 * CPU_COUNT(&cpus)) : 0;
}

void *CpuBusySpin::run(void *arg)
{
  auto &self = *static_cast<CpuBusySpin *>(arg);
  pthread_setname_np(pthread_self(), "CpuBusySpin");
  while (!self.workers_exit_.load(std::memory_order_relaxed)
         && !self.stopped_.load(std::memory_order_relaxed)) {
    if (now_us() < self.busy_until_us_.load(std::memory_order_relaxed)) {
      // Stay runnable without locks, allocator traffic, I/O or sched_yield.
      // A processor spin hint keeps this thread runnable while reducing
      // competition for execution resources with useful SMT siblings. It is
      // not a scheduler yield. Keep batches short because hint latency varies
      // across processors; deadline and shutdown checks must stay responsive.
      for (int i = 0; i < 4096; ++i) {
#if defined(__x86_64__) || defined(__i386__)
        __asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__)
        __asm__ __volatile__("yield" ::: "memory");
#else
        __asm__ __volatile__("" ::: "memory");
#endif
      }
    } else {
      const struct timespec delay = {0, 10 * 1000 * 1000};
      nanosleep(&delay, nullptr);
    }
  }
  return nullptr;
}

void CpuBusySpin::join_workers()
{
  busy_until_us_.store(0, std::memory_order_relaxed);
  workers_exit_.store(true, std::memory_order_relaxed);
  for (int i = 0; i < worker_count_; ++i) {
    pthread_join(workers_[i], nullptr);
  }
  worker_count_ = 0;
}

int CpuBusySpin::create_workers(int count)
{
  pthread_attr_t attr;
  int error = pthread_attr_init(&attr);
  if (error == 0) {
    // These workers call no database code and need no database TLS/context.
    // Leave room for the executable's static TLS as well as the worker stack.
    error = pthread_attr_setstacksize(&attr, 256 * 1024);
    workers_exit_.store(false, std::memory_order_relaxed);
    while (error == 0 && worker_count_ < count
           && !stopped_.load(std::memory_order_relaxed)) {
      error = pthread_create(&workers_[worker_count_], &attr, run, this);
      if (error == 0) {
        ++worker_count_;
      }
    }
    pthread_attr_destroy(&attr);
  }
  if (error != 0 || stopped_.load(std::memory_order_relaxed)) {
    join_workers();
  }
  return error;
}
#endif

int CpuBusySpin::update(uint64_t requests, uint64_t user_sessions, int threads,
                        int64_t min_requests, int64_t min_sessions, int64_t idle_us)
{
  int error = 0;
#if defined(__linux__) && !defined(__ANDROID__)
  std::lock_guard<std::mutex> guard(mutex_);
  if (stopped_.load(std::memory_order_relaxed)) {
    return 0;
  }
  const int64_t now = now_us();
  const int64_t elapsed = now - last_sample_us_;
  const uint64_t received = requests >= last_requests_ ? requests - last_requests_ : 0;
  const bool high = last_sample_us_ != 0 && elapsed > 0
      && (min_sessions == 0 || user_sessions >= static_cast<uint64_t>(min_sessions))
      && static_cast<double>(received) * 1000000.0 >= static_cast<double>(min_requests) * elapsed;
  last_sample_us_ = now;
  last_requests_ = requests;
  high_samples_ = high ? std::min(2, high_samples_ + 1) : 0;

  if (threads == 0) {
    join_workers();
    high_samples_ = 0;
    retry_after_us_ = 0;
  } else if (high_samples_ >= 2 && now >= retry_after_us_) {
    const int count = threads == -1 ? automatic_thread_count() : threads;
    if (count <= 0 || count > MAX_THREADS) {
      join_workers();
      error = EINVAL;
    } else {
      if (worker_count_ != count) {
        join_workers();
        error = create_workers(count);
      }
      if (error == 0 && !stopped_.load(std::memory_order_relaxed)) {
        busy_until_us_.store(now_us() + idle_us, std::memory_order_relaxed);
      }
    }
    if (error != 0) {
      retry_after_us_ = now + 5 * 1000000L;
    }
  }
#else
  (void)requests;
  (void)user_sessions;
  (void)threads;
  (void)min_requests;
  (void)min_sessions;
  (void)idle_us;
#endif
  return error;
}

void CpuBusySpin::stop()
{
#if defined(__linux__) && !defined(__ANDROID__)
  stopped_.store(true, std::memory_order_relaxed);
  std::lock_guard<std::mutex> guard(mutex_);
  join_workers();
#endif
}

} // namespace omt
} // namespace oceanbase
