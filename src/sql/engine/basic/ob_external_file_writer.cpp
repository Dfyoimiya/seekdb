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

#define USING_LOG_PREFIX SQL_ENG

#include "ob_external_file_writer.h"
#include "ob_select_into_basic.h"
#include "lib/alloc/alloc_struct.h"
#include <unistd.h>
#include <errno.h>
#include <stdio.h>

namespace oceanbase
{
using namespace common;
namespace sql
{

namespace
{
// Number of temp file names tried when a stale "<target>.tmp.<pid>.<tid>[.n]"
// is left behind by a crashed observer.
const int64_t MAX_COPY_TEMP_RETRY = 8;
}

int ObExternalFileWriter::open_file()
{
  int ret = OB_SUCCESS;
  if (OB_FAIL(file_appender_.create(url_, true))) {
  } else {
    is_file_opened_ = true;
  }
  return ret;
}

int ObExternalFileWriter::close_file()
{
  int ret = OB_SUCCESS;
  if (file_appender_.is_opened() && OB_FAIL(file_appender_.fsync())) {
    LOG_WARN("failed to do fsync", K(ret));
  } else {
    file_appender_.close();
  }
  if (OB_SUCC(ret)) {
    is_file_opened_ = false;
  }
  return ret;
}

int ObExternalFileWriter::close_data_writer()
{
  int ret = OB_SUCCESS;
  OZ(write_file());
  OZ(close_file());
  return ret;
}

int ObExternalFileWriter::sys_errno_to_ob_error(const int sys_err)
{
  int ret = OB_IO_ERROR;
  switch (sys_err) {
    case ENOENT:
      ret = OB_FILE_NOT_EXIST;
      break;
    case EEXIST:
      ret = OB_FILE_ALREADY_EXIST;
      break;
    case ENOSPC:
      ret = OB_SERVER_OUTOF_DISK_SPACE;
      break;
    case EACCES:
    case EPERM:
      ret = OB_ERR_NO_PRIV_DIRECT_PATH_ACCESS;
      break;
    default:
      ret = OB_IO_ERROR;
      break;
  }
  return ret;
}

int ObExternalFileWriter::check_target_not_exist(const common::ObString &url)
{
  int ret = OB_SUCCESS;
  if (OB_UNLIKELY(url.empty()) || OB_ISNULL(url.ptr())) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("invalid target url", K(ret), K(url));
  } else {
    errno = 0;
    if (0 == ::access(url.ptr(), F_OK)) {
      ret = OB_FILE_ALREADY_EXIST;
      LOG_WARN("target file already exists, refuse to overwrite", K(ret), K(url));
    } else if (ENOENT != errno) {
      ret = sys_errno_to_ob_error(errno);
      LOG_WARN("failed to check whether target file exists", K(ret), K(url), K(errno));
    }
  }
  return ret;
}

int ObExternalFileWriter::build_copy_temp_path(const common::ObString &target_url,
                                               const int64_t retry_id,
                                               common::ObIAllocator &allocator,
                                               common::ObString &temp_url)
{
  int ret = OB_SUCCESS;
  char suffix[64] = {0};
  const int suffix_len = snprintf(suffix, sizeof(suffix), ".tmp.%d.%ld",
                                  static_cast<int>(::getpid()),
                                  static_cast<long>(GETTID()));
  if (OB_UNLIKELY(target_url.empty()) || OB_ISNULL(target_url.ptr())) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("invalid target url", K(ret), K(target_url));
  } else if (OB_UNLIKELY(suffix_len <= 0)
             || OB_UNLIKELY(suffix_len >= static_cast<int>(sizeof(suffix)))) {
    ret = OB_ERR_UNEXPECTED;
    LOG_WARN("failed to format copy temp file suffix", K(ret), K(suffix_len));
  } else {
    const int64_t buf_len = target_url.length() + suffix_len + 24;
    char *buf = static_cast<char *>(allocator.alloc(buf_len));
    if (OB_ISNULL(buf)) {
      ret = OB_ALLOCATE_MEMORY_FAILED;
      LOG_WARN("failed to allocate copy temp path buffer", K(ret), K(buf_len));
    } else {
      int64_t pos = 0;
      MEMCPY(buf + pos, target_url.ptr(), target_url.length());
      pos += target_url.length();
      MEMCPY(buf + pos, suffix, suffix_len);
      pos += suffix_len;
      if (retry_id > 0) {
        const int n = snprintf(buf + pos, static_cast<size_t>(buf_len - pos),
                               ".%ld", static_cast<long>(retry_id));
        if (OB_UNLIKELY(n <= 0) || OB_UNLIKELY(n >= buf_len - pos)) {
          ret = OB_ERR_UNEXPECTED;
          LOG_WARN("failed to format copy temp file retry suffix", K(ret), K(retry_id));
        } else {
          pos += n;
        }
      }
      if (OB_SUCC(ret)) {
        buf[pos] = '\0';
        temp_url.assign_ptr(buf, static_cast<int32_t>(pos));
      }
    }
  }
  return ret;
}

int ObExternalFileWriter::open_copy_file(const common::ObString &target_url,
                                         common::ObIAllocator &allocator)
{
  int ret = OB_SUCCESS;
  if (OB_UNLIKELY(target_url.empty()) || OB_ISNULL(target_url.ptr())) {
    ret = OB_INVALID_ARGUMENT;
    LOG_WARN("invalid copy target url", K(ret), K(target_url));
  } else if (OB_UNLIKELY(is_file_opened_ || copy_pending_)) {
    ret = OB_INIT_TWICE;
    LOG_WARN("copy temp file has already been opened", K(ret), K_(url), K_(copy_temp_url));
  } else if (OB_FAIL(check_target_not_exist(target_url))) {
    LOG_WARN("copy target already exists, refuse to overwrite", K(ret), K(target_url));
  } else if (OB_FAIL(ob_write_string(allocator, target_url, copy_target_url_, true))) {
    LOG_WARN("failed to copy copy target url", K(ret), K(target_url));
  } else {
    for (int64_t i = 0; OB_SUCC(ret) && i < MAX_COPY_TEMP_RETRY; ++i) {
      ObString temp_url;
      if (OB_FAIL(build_copy_temp_path(target_url, i, allocator, temp_url))) {
      } else if (OB_FALSE_IT(url_ = temp_url)) {
      } else if (OB_FAIL(open_file())) {
        // release the appender so that the next attempt with another suffix works.
        file_appender_.close();
        is_file_opened_ = false;
        url_.reset();
        if (OB_FILE_ALREADY_EXIST != ret) {
          LOG_WARN("failed to create copy temp file", K(ret), K(temp_url));
        } else if (i + 1 >= MAX_COPY_TEMP_RETRY) {
          ret = OB_IO_ERROR;
          LOG_WARN("failed to create copy temp file after retries", K(ret), K(target_url));
        }
      } else {
        copy_temp_url_ = temp_url;
        copy_pending_ = true;
        // The temp file is created: stop retrying. Continuing the loop would try to
        // create another temp file on an already opened appender (OB_INIT_TWICE).
        break;
      }
    }
  }
  return ret;
}

int ObExternalFileWriter::commit_copy_file()
{
  int ret = OB_SUCCESS;
  if (!copy_pending_) {
    // nothing to commit, keep the legacy close path untouched.
  } else if (OB_FAIL(write_file())) {
    LOG_WARN("failed to write copy temp file", K(ret), K_(copy_temp_url));
  } else if (OB_FAIL(close_file())) {
    LOG_WARN("failed to flush/close copy temp file", K(ret), K_(copy_temp_url));
  } else if (OB_FAIL(check_target_not_exist(copy_target_url_))) {
    LOG_WARN("copy target exists before rename", K(ret), K_(copy_target_url));
  } else {
    // `rename()` replaces an existing target on POSIX. A target can appear after
    // check_target_not_exist(), so publish with link()'s atomic no-replace semantics.
    errno = 0;
    if (0 != ::link(copy_temp_url_.ptr(), copy_target_url_.ptr())) {
      ret = sys_errno_to_ob_error(errno);
      LOG_WARN("failed to publish copy temp file without replacing target", K(ret), K_(copy_temp_url),
               K_(copy_target_url), K(errno));
    } else {
      copy_pending_ = false;
      if (0 != ::unlink(copy_temp_url_.ptr()) && ENOENT != errno) {
        LOG_WARN("failed to remove linked copy temp file", K(errno), K_(copy_temp_url));
      }
    }
  }
  if (OB_FAIL(ret) && copy_pending_) {
    const int tmp_ret = abort_copy_file();
    if (OB_SUCCESS != tmp_ret) {
      LOG_WARN("failed to abort copy file after error", K(tmp_ret), K(ret));
    }
  }
  return ret;
}

int ObExternalFileWriter::abort_copy_file()
{
  int ret = OB_SUCCESS;
  if (!copy_pending_) {
    // idempotent: nothing to abort.
  } else {
    // close the fd without fsync, the content is going to be discarded.
    if (is_file_opened_) {
      file_appender_.close();
      is_file_opened_ = false;
    }
    if (!copy_temp_url_.empty() && OB_NOT_NULL(copy_temp_url_.ptr())) {
      errno = 0;
      if (0 != ::unlink(copy_temp_url_.ptr()) && ENOENT != errno) {
        LOG_WARN("failed to remove copy temp file", K(errno), K_(copy_temp_url));
      }
    }
    copy_pending_ = false;
  }
  return ret;
}

int ObCsvFileWriter::alloc_buf(common::ObIAllocator &allocator, int64_t buf_len)
{
  int ret = OB_SUCCESS;
  char *buf = NULL;
  if (OB_ISNULL(buf = static_cast<char*>(allocator.alloc(buf_len)))) {
    ret = OB_ALLOCATE_MEMORY_FAILED;
  } else {
    buf_ = buf;
    buf_len_ = buf_len;
  }
  return ret;
}

int ObCsvFileWriter::init_compress_writer(ObIAllocator &allocator,
                                          const ObCSVGeneralFormat::ObCSVCompression &compression_algorithm,
                                          const int64_t &buffer_size)
{
  int ret = OB_SUCCESS;
  void *ptr = NULL;
  if (OB_ISNULL(ptr = allocator.alloc(sizeof(ObCompressStreamWriter)))) {
    ret = OB_ALLOCATE_MEMORY_FAILED;
  } else {
    compress_stream_writer_ = new(ptr) ObCompressStreamWriter();
  }
  if (OB_SUCC(ret)
      && OB_FAIL(compress_stream_writer_->init(&file_appender_,
                                               compression_algorithm,
                                               allocator,
                                               buffer_size))) {
  }
  return ret;
}

int ObCsvFileWriter::flush_buf()
{
  int ret = OB_SUCCESS;
  if (use_shared_buf_) {
    // do nothing
  } else if (last_line_pos_ > 0 && OB_NOT_NULL(buf_)) {
    if (OB_FAIL(flush_data(buf_, last_line_pos_))) {
    } else {
      MEMMOVE(buf_, buf_ + last_line_pos_, curr_pos_ - last_line_pos_);
      curr_pos_ = curr_pos_ - last_line_pos_;
      last_line_pos_ = 0;
    }
  }
  return ret;
}

int ObCsvFileWriter::flush_shared_buf(const char *shared_buf, bool continue_use_shared_buf) {
  int ret = common::OB_SUCCESS;
  if (get_curr_pos() > 0 && use_shared_buf_) {
    if (OB_FAIL(flush_data(shared_buf, get_curr_pos()))) {
    } else {
      if (has_lob_) {
        increase_curr_line_len();
      }
      set_curr_pos(0);
      update_last_line_pos();
      use_shared_buf_ = continue_use_shared_buf;
    }
  }
  return ret;
}

int ObCsvFileWriter::flush_data(const char * data, int64_t data_len)
{
  int ret = OB_SUCCESS;
  if (has_compress_) {
    if (OB_FAIL(flush_to_compress_stream(data, data_len))) {
    }
  } else {
    if (OB_FAIL(flush_to_storage(data, data_len))) {
    }
  }
  return ret;
}

int ObCsvFileWriter::flush_to_compress_stream(const char *data, int64_t data_len)
{
  int ret = OB_SUCCESS;
  if (data == NULL || data_len == 0) {
  } else if (!has_compress_ || OB_ISNULL(compress_stream_writer_)) {
    ret = OB_ERR_UNEXPECTED;
  } else if (!is_file_opened_ && OB_FAIL(open_file())) {
  } else if (OB_FAIL(compress_stream_writer_->write(data, data_len))) {
  }
  return ret;
}

int ObCsvFileWriter::flush_to_storage(const char *data, int64_t data_len)
{
  int ret = OB_SUCCESS;
  if (data == NULL || data_len == 0) {
  } else if (!is_file_opened_ && OB_FAIL(open_file())) {
  } else if (OB_FAIL(file_appender_.append(data, data_len, false))) {
  }
  return ret;
}

int ObCsvFileWriter::write_file()
{
  return flush_buf();
}

int ObCsvFileWriter::close_file()
{
  int ret = OB_SUCCESS;
  if (has_compress_ && OB_NOT_NULL(compress_stream_writer_) && is_file_opened_
      && OB_FAIL(compress_stream_writer_->finish_file_compress())) {
  } else if (OB_FAIL(ObExternalFileWriter::close_file())) {
  }
  return ret;
}

int64_t ObCsvFileWriter::get_file_size()
{
  int64_t curr_line_len = 0;
  if (!has_lob_ || get_curr_line_len() == 0) {
    curr_line_len = get_curr_pos() - get_last_line_pos();
  } else {
    curr_line_len = get_curr_pos() + get_curr_line_len();
  }
  return get_curr_bytes_exclude_curr_line() + curr_line_len;
}

int64_t ObCsvFileWriter::get_curr_bytes_exclude_curr_line()
{
  int64_t curr_bytes_exclude_curr_line = 0;
  if (has_compress_) {
    if (compress_stream_writer_ == NULL) {
      // do nothing
    } else {
      // If export to compressed file, curr_bytes is estimated.
      // The compression algorithm has internal buffer,
      // so the size of the internal buffer needs to be taken into account
      // when enforcing the configured file size limit.
      // zstd: 128 KB, gzip: 64KB. use the maximum buffer size here.
      curr_bytes_exclude_curr_line = get_compress_stream_writer()->get_write_bytes();
    }
  } else {
    curr_bytes_exclude_curr_line = get_write_bytes();
  }
  return curr_bytes_exclude_curr_line;
}



}
}
