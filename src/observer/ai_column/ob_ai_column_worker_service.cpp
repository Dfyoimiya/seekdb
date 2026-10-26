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

#define USING_LOG_PREFIX SERVER

#include "observer/ai_column/ob_ai_column_worker_service.h"

#include "config_bridge.h"                // config::_ai_column_worker_*
#include "lib/allocator/ob_malloc.h"      // OB_NEW / OB_DELETE
#include "lib/time/ob_time_utility.h"     // ObTimeUtility
#include "share/ob_server_status.h"       // SS_SERVING
#include "share/ob_server_struct.h"        // GCTX
#include "share/rc/ob_server_runtime.h"   // server_service / SERVER_MODULE_SCOPE

namespace oceanbase
{
namespace observer
{
using namespace common;
using namespace share;

const char *const ObAiColumnWorkerPool::POOL_THREAD_NAME = "AiColWkrPool";
const int64_t ObAiColumnWorkerPool::MAX_QUEUE_SIZE;
const char *const ObAiColumnWorkerService::WORKER_THREAD_NAME = "AIColWorker";

// ---------------------------------- ObAiColumnWorkerPool ---------------------------------- //

int ObAiColumnWorkerPool::init(ObAiColumnWorkerService *owner, const int64_t thread_cnt)
{
  int ret = OB_SUCCESS;
  if (OB_ISNULL(owner) || thread_cnt < ObAiColumnWorkerService::MIN_WORKER_THREADS) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("[AI_COLUMN_WORKER] invalid pool init args", KR(ret), KP(owner), K(thread_cnt));
  } else if (OB_FAIL(common::ObSimpleThreadPool::init(
                 thread_cnt, MAX_QUEUE_SIZE, POOL_THREAD_NAME))) {
    LOG_WARN("[AI_COLUMN_WORKER] init worker pool failed", KR(ret), K(thread_cnt));
  } else if (OB_FAIL(common::ObSimpleThreadPool::set_adaptive_thread(thread_cnt, thread_cnt))) {
    LOG_WARN("[AI_COLUMN_WORKER] set pool thread range failed", KR(ret), K(thread_cnt));
  } else {
    owner_ = owner;
    thread_cnt_ = thread_cnt;
    is_inited_ = true;
    LOG_INFO("[AI_COLUMN_WORKER] worker pool inited", K(thread_cnt), "queue_limit", MAX_QUEUE_SIZE);
  }
  if (OB_FAIL(ret)) {
    common::ObSimpleThreadPool::destroy();
  }
  return ret;
}

int ObAiColumnWorkerPool::start()
{
  int ret = OB_SUCCESS;
  if (!is_inited_) {
    ret = OB_NOT_INIT;
  } else {
    // ObSimpleThreadPool spawns workers on demand; pre-spawn the configured
    // number so the first dispatched group never waits for a cold worker.
    for (int64_t i = 0; i < thread_cnt_; ++i) {
      if (!common::ObSimpleThreadPool::try_expand_one(thread_cnt_)) {
        break;
      }
    }
    stopped_ = false;
    LOG_INFO("[AI_COLUMN_WORKER] worker pool started",
             "thread_cnt", thread_cnt_, "workers", get_thread_count());
  }
  return ret;
}

void ObAiColumnWorkerPool::stop()
{
  if (is_inited_ && !stopped_) {
    stopped_ = true;
    common::ObSimpleThreadPool::stop();
  }
}

void ObAiColumnWorkerPool::wait()
{
  if (is_inited_) {
    common::ObSimpleThreadPool::wait();
  }
}

void ObAiColumnWorkerPool::destroy()
{
  if (is_inited_) {
    is_inited_ = false;
    owner_ = nullptr;
    common::ObSimpleThreadPool::destroy();
  }
}

int ObAiColumnWorkerPool::push_group(ObAiColumnTaskGroup *group)
{
  int ret = OB_SUCCESS;
  if (!is_inited_) {
    ret = OB_NOT_INIT;
  } else if (OB_ISNULL(group)) {
    ret = OB_INVALID_ARGUMENT;
  } else if (OB_FAIL(common::ObSimpleThreadPool::push(group))) {
    LOG_WARN("[AI_COLUMN_WORKER] push task group failed", KR(ret), KPC(group));
  }
  return ret;
}

void ObAiColumnWorkerPool::handle(void *task)
{
  int ret = OB_SUCCESS;
  ObAiColumnTaskGroup *group = static_cast<ObAiColumnTaskGroup *>(task);
  if (OB_ISNULL(group)) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("[AI_COLUMN_WORKER] null task in worker pool", KR(ret));
  } else if (OB_ISNULL(owner_)) {
    ret = OB_NOT_INIT;
    LOG_WARN("[AI_COLUMN_WORKER] worker pool has no owner", KR(ret), KPC(group));
  } else if (group->get_request_id() == 0) {
    // Start-up self test: proves poller -> pool -> handler wiring.
    LOG_INFO("[AI_COLUMN_WORKER] pool self-test task executed (dispatcher/pool wiring ok)");
  } else if (OB_FAIL(owner_->process_group(*group))) {
    LOG_WARN("[AI_COLUMN_WORKER] process group failed", KR(ret), KPC(group));
  }
  OB_DELETE(ObAiColumnTaskGroup, "AiColTaskGroup", group);
}

void ObAiColumnWorkerPool::handle_drop(void *task)
{
  int ret = OB_SUCCESS;
  ObAiColumnTaskGroup *group = static_cast<ObAiColumnTaskGroup *>(task);
  LOG_WARN("[AI_COLUMN_WORKER] drop task group", KPC(group));
  OB_DELETE(ObAiColumnTaskGroup, "AiColTaskGroup", group);
}

// ---------------------------------- ObAiColumnWorkerService ---------------------------------- //

ObAiColumnWorkerService::ObAiColumnWorkerService()
    : is_inited_(false),
      stop_requested_(false),
      is_paused_(false),
      poll_count_(0),
      handled_group_count_(0),
      self_test_sent_(false),
      stale_claims_recovered_(false),
      last_heartbeat_ts_(0),
      pool_(nullptr),
      task_operator_(),
      processor_()
{}

ObAiColumnWorkerService::~ObAiColumnWorkerService()
{
  destroy();
}

int ObAiColumnWorkerService::server_module_init(ObAiColumnWorkerService *&service)
{
  int ret = OB_SUCCESS;
  if (OB_ISNULL(service)) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("[AI_COLUMN_WORKER] null service", KR(ret));
  } else if (OB_FAIL(service->init())) {
    LOG_WARN("[AI_COLUMN_WORKER] init service failed", KR(ret));
  }
  return ret;
}

void ObAiColumnWorkerService::wakeup_worker()
{
  SERVER_MODULE_SCOPE {
    ObAiColumnWorkerService *service =
        ::oceanbase::share::server_service<ObAiColumnWorkerService>();
    if (OB_NOT_NULL(service)) {
      service->notify();
    }
  }
}

int ObAiColumnWorkerService::init()
{
  int ret = OB_SUCCESS;
  if (is_inited_) {
    ret = OB_INIT_TWICE;
  } else if (OB_FAIL(ObServerThreadHelper::create(WORKER_THREAD_NAME, 1))) {
    LOG_WARN("[AI_COLUMN_WORKER] create poller thread failed", KR(ret));
  } else if (OB_ISNULL(pool_ = OB_NEW(ObAiColumnWorkerPool, ObMemAttr("AiColWkrPool")))) {
    ret = OB_ALLOCATE_MEMORY_FAILED;
    LOG_WARN("[AI_COLUMN_WORKER] allocate worker pool failed", KR(ret));
  } else if (OB_FAIL(pool_->init(this, get_worker_thread_count()))) {
    LOG_WARN("[AI_COLUMN_WORKER] init worker pool failed", KR(ret));
  } else if (OB_FAIL(task_operator_.init(GCTX.sql_proxy_))) {
    LOG_WARN("[AI_COLUMN_WORKER] init task operator failed", KR(ret));
  } else if (OB_FAIL(processor_.init(GCTX.sql_proxy_, &task_operator_))) {
    LOG_WARN("[AI_COLUMN_WORKER] init processor failed", KR(ret));
  } else {
    is_inited_ = true;
    LOG_INFO("[AI_COLUMN_WORKER] service inited",
             "poll_interval_us", get_poll_interval_us(),
             "worker_threads", get_worker_thread_count());
  }
  if (OB_FAIL(ret) && OB_NOT_NULL(pool_)) {
    pool_->destroy();
    OB_DELETE(ObAiColumnWorkerPool, "AiColWkrPool", pool_);
  }
  return ret;
}

int ObAiColumnWorkerService::start()
{
  int ret = OB_SUCCESS;
  if (!is_inited_) {
    ret = OB_NOT_INIT;
  } else if (OB_FAIL(pool_->start())) {
    LOG_WARN("[AI_COLUMN_WORKER] start worker pool failed", KR(ret));
  } else {
    ATOMIC_STORE(&stop_requested_, false);
    ATOMIC_STORE(&is_paused_, false);
    if (OB_FAIL(ObServerThreadHelper::start())) {
      LOG_WARN("[AI_COLUMN_WORKER] start poller thread failed", KR(ret));
      pool_->stop();
    } else {
      LOG_INFO("[AI_COLUMN_WORKER] service started",
               "poll_interval_us", get_poll_interval_us(),
               "worker_threads", get_worker_thread_count(),
               "poller_thread", WORKER_THREAD_NAME);
    }
  }
  return ret;
}

void ObAiColumnWorkerService::do_work()
{
  int ret = OB_SUCCESS;
  if (IS_NOT_INIT) {
    ret = OB_NOT_INIT;
    LOG_WARN("[AI_COLUMN_WORKER] poller runs before init", KR(ret));
  } else {
    LOG_INFO("[AI_COLUMN_WORKER] poller thread start",
             "poll_interval_us", get_poll_interval_us());
    while (OB_SUCC(ret) && !ATOMIC_LOAD(&stop_requested_)) {
      if (ATOMIC_LOAD(&is_paused_)) {
        idle(get_poll_interval_us());
        continue;
      }
      const int64_t start_ts = ObTimeUtility::current_time();
      if (OB_FAIL(poll_once())) {
        LOG_WARN("[AI_COLUMN_WORKER] poll once failed", KR(ret));
        ret = OB_SUCCESS;  // a failed poll must not kill the poller thread
      }
      heartbeat_if_due();
      const int64_t cost_us = ObTimeUtility::current_time() - start_ts;
      const int64_t interval_us = get_poll_interval_us();
      idle(cost_us < interval_us ? interval_us - cost_us : interval_us);
    }
    LOG_INFO("[AI_COLUMN_WORKER] poller thread exit", K(get_poll_count()));
  }
}

void ObAiColumnWorkerService::stop()
{
  if (is_inited_) {
    ATOMIC_STORE(&stop_requested_, true);
    wakeup();  // unblock idle() so the poller observes stop_requested_ promptly
    ObServerThreadHelper::stop();
    if (OB_NOT_NULL(pool_)) {
      pool_->stop();
    }
    LOG_INFO("[AI_COLUMN_WORKER] service stopped", K(get_poll_count()));
  }
}

void ObAiColumnWorkerService::wait()
{
  if (is_inited_) {
    ObServerThreadHelper::wait();
    if (OB_NOT_NULL(pool_)) {
      pool_->wait();
    }
    LOG_INFO("[AI_COLUMN_WORKER] service wait finished",
             K(get_poll_count()), K(get_handled_group_count()));
  }
}

void ObAiColumnWorkerService::destroy()
{
  if (is_inited_) {
    if (OB_NOT_NULL(pool_)) {
      pool_->destroy();
      OB_DELETE(ObAiColumnWorkerPool, "AiColWkrPool", pool_);
    }
    ObServerThreadHelper::destroy();
    is_inited_ = false;
    LOG_INFO("[AI_COLUMN_WORKER] service destroyed");
  }
}

int ObAiColumnWorkerService::activate()
{
  int ret = OB_SUCCESS;
  if (!is_inited_) {
    ret = OB_NOT_INIT;
  } else {
    ATOMIC_STORE(&is_paused_, false);
    wakeup();
    LOG_INFO("[AI_COLUMN_WORKER] service activated");
  }
  return ret;
}

void ObAiColumnWorkerService::deactivate()
{
  if (is_inited_) {
    ATOMIC_STORE(&is_paused_, true);
    wakeup();
    LOG_INFO("[AI_COLUMN_WORKER] service deactivated (polling paused)");
  }
}

void ObAiColumnWorkerService::notify()
{
  if (is_inited_) {
    wakeup();
  }
}

bool ObAiColumnWorkerService::is_server_serving() const
{
  return share::SS_SERVING == GCTX.status_;
}

int ObAiColumnWorkerService::poll_once()
{
  int ret = OB_SUCCESS;
  ATOMIC_INC(&poll_count_);
  // The worker module starts with the server runtime, long before bootstrap and
  // local-management services are ready. Running inner SQL at that point races
  // the bootstrap path, so stay completely passive until the server is serving.
  if (!is_server_serving()) {
    return OB_SUCCESS;
  }
  if (!stale_claims_recovered_) {
    stale_claims_recovered_ = true;
    // Single-instance startup recovery: no RUNNING claim can survive a process
    // restart, so reset them to PENDING on the first serving poll.
    int tmp_ret = task_operator_.recover_stale_claims();
    if (OB_SUCCESS != tmp_ret) {
      LOG_WARN("[AI_COLUMN_WORKER] recover stale claims after bootstrap failed", K(tmp_ret));
    }
  }
  if (!self_test_sent_) {
    self_test_sent_ = true;
    // Start-up self test: dispatch exactly one empty group through the executor
    // pool so logs prove poller -> pool -> handler wiring before the task table
    // has any work.
    ObAiColumnTaskGroup *self_test =
        OB_NEW(ObAiColumnTaskGroup, ObMemAttr("AiColTaskGroup"));
    if (OB_ISNULL(self_test)) {
      ret = OB_ALLOCATE_MEMORY_FAILED;
      LOG_WARN("[AI_COLUMN_WORKER] allocate self-test group failed", KR(ret));
    } else if (OB_FAIL(pool_->push_group(self_test))) {
      LOG_WARN("[AI_COLUMN_WORKER] push self-test group failed", KR(ret));
      OB_DELETE(ObAiColumnTaskGroup, "AiColTaskGroup", self_test);
    }
  }
  if (OB_SUCC(ret)) {
    ObSEArray<ObAiColumnTaskGroup *, 8> groups;
    int64_t skipped_groups = 0;
    int tmp_ret = task_operator_.claim_groups(ObAiColumnTaskOperator::DEFAULT_CLAIM_ROW_LIMIT,
                                              groups, skipped_groups);
    if (OB_SUCCESS != tmp_ret) {
      // The task table/metadata may still be landing (or a transient inner-SQL
      // error): keep the poller alive and retry on the next tick. ERROR level +
      // rate limit: INFO/WARN are filtered in the golden build, but a persistent
      // claim failure must not be invisible.
      static volatile int64_t last_claim_err_log_us = 0;
      const int64_t now_us = ObTimeUtility::current_time();
      const int64_t last_us = ATOMIC_LOAD(&last_claim_err_log_us);
      if (now_us - last_us >= 5000000
          && ATOMIC_CAS(&last_claim_err_log_us, last_us, now_us)) {
        LOG_WARN("[AI_COLUMN_WORKER] claim task groups failed, retry next poll",
                  K(tmp_ret), K(now_us));
      }
    } else if (groups.count() > 0 || skipped_groups > 0) {
      static volatile int64_t last_claim_summary_us = 0;
      const int64_t now_us = ObTimeUtility::current_time();
      const int64_t last_us = ATOMIC_LOAD(&last_claim_summary_us);
      if (now_us - last_us >= 5000000
          && ATOMIC_CAS(&last_claim_summary_us, last_us, now_us)) {
        LOG_DEBUG("[AI_COLUMN_WORKER] claimed task groups", "claimed",
                  groups.count(), "skipped", skipped_groups);
      }
    }
    // Single-owner dispatch contract:
    //  - before a successful pool_->push_group(group) the poller owns the group and
    //    must exactly once either release+delete it or transfer it to the pool;
    //  - after a successful push the POOL owns it and deletes it exactly once in
    //    handle()/handle_drop(); the poller must never touch that pointer again.
    // The previous cleanup loop deleted every group again when one push failed
    // (including ones already transferred to the pool), which double-freed the
    // ObAiColumnTaskGroup (and its ObSEArray) in the worker destruction path.
    int dispatch_ret = OB_SUCCESS;
    for (int64_t i = 0; OB_SUCCESS == dispatch_ret && i < groups.count(); ++i) {
      ObAiColumnTaskGroup *group = groups.at(i);
      if (OB_ISNULL(group)) {
        continue;
      } else if (OB_FAIL(pool_->push_group(group))) {
        // Not enqueued: ownership stays with the poller for this and all later groups.
        dispatch_ret = ret;
        ret = OB_SUCCESS;  // a full pool is transient; poll_once itself stays healthy
        LOG_DEBUG("[AI_COLUMN_WORKER] dispatch claimed group failed, release claim",
                  KR(dispatch_ret), KPC(group));
        for (int64_t k = i; k < groups.count(); ++k) {
          ObAiColumnTaskGroup *undispatched = groups.at(k);
          if (OB_ISNULL(undispatched)) {
            continue;
          }
          int tmp_ret2 = task_operator_.release_group(*undispatched);
          if (OB_SUCCESS != tmp_ret2) {
            LOG_DEBUG("[AI_COLUMN_WORKER] release undispatched claim failed",
                      K(tmp_ret2), KPC(undispatched));
          }
          OB_DELETE(ObAiColumnTaskGroup, "AiColTaskGroup", undispatched);
          groups.at(k) = nullptr;
        }
      }
    }
    if (OB_FAIL(dispatch_ret)) {
      // A transient pool-full/stopped condition must not kill the poller; the
      // released groups become claimable again on the next tick.
      LOG_INFO("[AI_COLUMN_WORKER] poll dispatched partial batch, retry next poll",
                KR(dispatch_ret), "groups", groups.count());
    }
  }
  return ret;
}

int ObAiColumnWorkerService::heartbeat_if_due()
{
  int ret = OB_SUCCESS;
  const int64_t now = ObTimeUtility::current_time();
  if (now - last_heartbeat_ts_ >= HEARTBEAT_LOG_INTERVAL_US) {
    last_heartbeat_ts_ = now;
    LOG_INFO("[AI_COLUMN_WORKER] heartbeat",
             "poll_count", ATOMIC_LOAD(&poll_count_),
             "handled_groups", ATOMIC_LOAD(&handled_group_count_),
             "poll_interval_us", get_poll_interval_us(),
             "worker_threads", get_worker_thread_count(),
             "pool_workers", OB_NOT_NULL(pool_) ? pool_->get_thread_count() : 0);
  }
  return ret;
}

int ObAiColumnWorkerService::process_group(ObAiColumnTaskGroup &group)
{
  int ret = OB_SUCCESS;
  ATOMIC_INC(&handled_group_count_);
  if (OB_FAIL(processor_.process_group(group))) {
    LOG_WARN("[AI_COLUMN_WORKER] process group failed", KR(ret), K(group));
  }
  return ret;
}

int64_t ObAiColumnWorkerService::get_poll_interval_us() const
{
  int64_t interval_us = config::_ai_column_worker_interval();
  if (interval_us < MIN_POLL_INTERVAL_US) {
    interval_us = MIN_POLL_INTERVAL_US;
  } else if (interval_us > MAX_POLL_INTERVAL_US) {
    interval_us = MAX_POLL_INTERVAL_US;
  }
  return interval_us;
}

int64_t ObAiColumnWorkerService::get_worker_thread_count() const
{
  int64_t thread_cnt = config::_ai_column_worker_threads();
  if (thread_cnt < MIN_WORKER_THREADS) {
    thread_cnt = MIN_WORKER_THREADS;
  } else if (thread_cnt > MAX_WORKER_THREADS) {
    thread_cnt = MAX_WORKER_THREADS;
  }
  return thread_cnt;
}

}  // namespace observer
}  // namespace oceanbase
