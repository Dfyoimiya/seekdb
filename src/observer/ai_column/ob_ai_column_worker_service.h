/**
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

#include "lib/atomic/ob_atomic.h"
#include "lib/thread/ob_simple_thread_pool.h"
#include "lib/utility/ob_macro_utils.h"
#include "observer/ai_column/ob_ai_column_task_group.h"
#include "observer/ai_column/ob_ai_column_task_operator.h"
#include "observer/ai_column/ob_ai_column_worker_processor.h"
#include "rootserver/ob_server_thread_helper.h"

namespace oceanbase
{
namespace observer
{

class ObAiColumnWorkerService;

// Executor pool for blocking model calls / the publish transaction.
class ObAiColumnWorkerPool final : public common::ObSimpleThreadPool
{
public:
  static const int64_t MAX_QUEUE_SIZE = 128;
  static const char *const POOL_THREAD_NAME;  // "AiColWkrPool"
  ObAiColumnWorkerPool() : owner_(nullptr), thread_cnt_(0), is_inited_(false), stopped_(false) {}
  virtual ~ObAiColumnWorkerPool() {}

  int init(ObAiColumnWorkerService *owner, const int64_t thread_cnt);
  int start();
  void stop();
  void wait();
  void destroy();
  int push_group(ObAiColumnTaskGroup *group);
  bool is_inited() const { return is_inited_; }

protected:
  virtual void handle(void *task) override;
  virtual void handle_drop(void *task) override;

private:
  ObAiColumnWorkerService *owner_;
  int64_t thread_cnt_;
  bool is_inited_;
  volatile bool stopped_;
  DISALLOW_COPY_AND_ASSIGN(ObAiColumnWorkerPool);
};

// Background AI-column worker server module (lifecycle + poller + pool).
class ObAiColumnWorkerService : public rootserver::ObServerThreadHelper
{
public:
  static const int64_t MIN_POLL_INTERVAL_US = 1 * 1000L;
  static const int64_t MAX_POLL_INTERVAL_US = 10 * 1000L * 1000L;
  static const int64_t DEFAULT_POLL_INTERVAL_US = 100 * 1000L;
  static const int64_t MIN_WORKER_THREADS = 1;
  static const int64_t MAX_WORKER_THREADS = 16;
  static const int64_t DEFAULT_WORKER_THREADS = 2;
  static const int64_t HEARTBEAT_LOG_INTERVAL_US = 5 * 1000L * 1000L;
  static const char *const WORKER_THREAD_NAME;  // "AIColWorker"

  ObAiColumnWorkerService();
  virtual ~ObAiColumnWorkerService();

  static int server_module_init(ObAiColumnWorkerService *&service);
  static void wakeup_worker();

  int init();
  int start();
  virtual void do_work() override;
  void stop();
  void wait();
  void destroy();

  int activate();
  void deactivate();
  void notify();

  int process_group(ObAiColumnTaskGroup &group);

  bool is_inited() const { return is_inited_; }
  int64_t get_poll_count() const { return ATOMIC_LOAD(&poll_count_); }
  int64_t get_handled_group_count() const { return ATOMIC_LOAD(&handled_group_count_); }
  int64_t get_poll_interval_us() const;
  int64_t get_worker_thread_count() const;

private:
  int poll_once();
  int heartbeat_if_due();
  // Inner SQL must not run before the server finishes bootstrap (the worker
  // module starts before local management services are brought up).
  bool is_server_serving() const;

  bool is_inited_;
  volatile bool stop_requested_;
  volatile bool is_paused_;
  volatile int64_t poll_count_;
  volatile int64_t handled_group_count_;
  bool self_test_sent_;
  bool stale_claims_recovered_;
  int64_t last_heartbeat_ts_;
  ObAiColumnWorkerPool *pool_;
  ObAiColumnTaskOperator task_operator_;
  ObAiColumnWorkerProcessor processor_;
  DISALLOW_COPY_AND_ASSIGN(ObAiColumnWorkerService);
};

}  // namespace observer
}  // namespace oceanbase
