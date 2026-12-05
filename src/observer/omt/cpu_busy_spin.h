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

#pragma once

#include <cstdint>
#if defined(__linux__) && !defined(__ANDROID__)
#include <atomic>
#include <mutex>
#include <pthread.h>
#endif

namespace oceanbase {
namespace omt {

// Competition scheduling experiment: keep runnable threads on busy workloads
// to reduce wakeup/GIL handoffs in a colocated client. This does not reduce the
// database's own lock operations. No request-specific state or SQL is inspected.
class CpuBusySpin
{
public:
  CpuBusySpin() = default;
  ~CpuBusySpin() { stop(); }
  CpuBusySpin(const CpuBusySpin &) = delete;
  CpuBusySpin &operator=(const CpuBusySpin &) = delete;

  // Called by the runtime timer, never by request workers. Returns POSIX errno.
  int update(uint64_t requests, uint64_t user_sessions, int threads,
             int64_t min_requests, int64_t min_sessions, int64_t idle_us);
  // Idempotent and permanent. May race with update(); joins before returning.
  void stop();

private:
#if defined(__linux__) && !defined(__ANDROID__)
  static constexpr int MAX_THREADS = 256;
  static int64_t now_us();
  static int automatic_thread_count();
  static void *run(void *self);
  int create_workers(int count);
  void join_workers(); // mutex_ held, no worker takes mutex_

  std::mutex mutex_;
  std::atomic<bool> stopped_{false};
  std::atomic<bool> workers_exit_{false};
  std::atomic<int64_t> busy_until_us_{0};
  pthread_t workers_[MAX_THREADS]{};
  int worker_count_ = 0;
  int high_samples_ = 0;
  int64_t last_sample_us_ = 0;
  uint64_t last_requests_ = 0;
  int64_t retry_after_us_ = 0;
#endif
};

} // namespace omt
} // namespace oceanbase
