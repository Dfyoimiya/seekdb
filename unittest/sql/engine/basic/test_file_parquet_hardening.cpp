/*
 * Copyright (c) 2026 OceanBase.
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

// Hardening tests for the self-contained Parquet reader used by file SQL.
//
// Everything here is built in-process from synthetic byte vectors so that the tests are
// self-contained (no pyarrow/parquet dependency): a tiny Thrift Compact Protocol writer
// assembles Parquet file footers/page headers and a tiny Snappy raw-block encoder assembles
// page payloads, including hand-crafted copy1/copy2/copy4/overlapping runs.
//
// Coverage:
//   * DATA_PAGE_V2 + DATA_PAGE_V1, UNCOMPRESSED + SNAPPY column chunks
//   * PLAIN / PLAIN_DICTIONARY / RLE_DICTIONARY + dictionary page
//   * INT96 -> DATETIME (microseconds), DATE, TIMESTAMP_MILLIS, BOOLEAN/INT32/INT64/FLOAT/
//     DOUBLE/BYTE_ARRAY type mapping + DESCRIBE names
//   * multi row group, OPTIONAL definition levels / NULL rows
//   * column pruning: an unprojected corrupt column must never be read
//   * corrupt magic/footer length/oversized sizes/truncation/mutation -> deterministic errors
//   * rescan + repeated get_next_row() after OB_ITER_END
//   * snapshot bounded by the inferred file size (append during scan is not observed)

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include <unistd.h>

#include "share/ob_errno.h"
#include "sql/engine/basic/ob_file_scan_utils.h"
#include "sql/engine/basic/ob_parquet_reader.h"

namespace oceanbase
{
namespace sql
{

namespace
{

// ---------------------------------------------------------------------------------------
// Temp file helper (same shape as the official test)
// ---------------------------------------------------------------------------------------
class TempFile
{
public:
  explicit TempFile(const char *suffix)
  {
    const int suffix_len = static_cast<int>(strlen(suffix));
    const std::string path_template = std::string("/tmp/seekdb_parquet_hard_XXXXXX") + suffix;
    std::vector<char> path(path_template.begin(), path_template.end());
    path.push_back('\0');
    const int fd = mkstemps(path.data(), suffix_len);
    EXPECT_GE(fd, 0);
    if (fd >= 0) {
      close(fd);
      path_ = path.data();
    }
  }
  ~TempFile()
  {
    if (!path_.empty()) {
      unlink(path_.c_str());
    }
  }
  void write(const std::string &content, bool append = false)
  {
    std::ofstream output(path_, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    ASSERT_TRUE(output.is_open());
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    output.close();
  }
  const std::string &path() const { return path_; }

private:
  std::string path_;
};

// ---------------------------------------------------------------------------------------
// Little endian / varint helpers
// ---------------------------------------------------------------------------------------
void append_le32(std::string &out, uint32_t value)
{
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
  }
}

void append_le64(std::string &out, uint64_t value)
{
  for (int i = 0; i < 8; ++i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
  }
}

void append_varint(std::string &out, uint64_t value)
{
  while (value >= 0x80) {
    out.push_back(static_cast<char>((value & 0x7f) | 0x80));
    value >>= 7;
  }
  out.push_back(static_cast<char>(value));
}

// ---------------------------------------------------------------------------------------
// Thrift Compact Protocol writer (parquet metadata/page headers)
// ---------------------------------------------------------------------------------------
enum CompactType : uint8_t
{
  CT_STOP = 0, CT_TRUE = 1, CT_FALSE = 2, CT_BYTE = 3, CT_I16 = 4,
  CT_I32 = 5, CT_I64 = 6, CT_DOUBLE = 7, CT_BINARY = 8, CT_LIST = 9,
  CT_SET = 10, CT_MAP = 11, CT_STRUCT = 12
};

class ThriftWriter
{
public:
  std::string buf;

  void bytes(const std::string &value) { buf += value; }
  void put(uint8_t value) { buf.push_back(static_cast<char>(value)); }
  void var(uint64_t value) { append_varint(buf, value); }
  void zz(int64_t value)
  {
    const uint64_t encoded = (static_cast<uint64_t>(value) << 1)
                           ^ static_cast<uint64_t>(value >> 63);
    var(encoded);
  }
  void struct_begin() { last_ids_.push_back(0); }
  void struct_end()
  {
    put(CT_STOP);
    if (!last_ids_.empty()) {
      last_ids_.pop_back();
    }
  }
  void field_header(int16_t id, uint8_t type)
  {
    const int16_t last = last_ids_.empty() ? 0 : last_ids_.back();
    const int32_t delta = static_cast<int32_t>(id) - last;
    if (delta > 0 && delta <= 15) {
      put(static_cast<uint8_t>((delta << 4) | type));
    } else {
      put(type);
      zz(id);
    }
    if (!last_ids_.empty()) {
      last_ids_.back() = id;
    }
  }
  void f_i32(int16_t id, int32_t value)
  {
    field_header(id, CT_I32);
    zz(value);
  }
  void f_i64(int16_t id, int64_t value)
  {
    field_header(id, CT_I64);
    zz(value);
  }
  void f_bool(int16_t id, bool value) { field_header(id, value ? CT_TRUE : CT_FALSE); }
  void f_binary(int16_t id, const std::string &value)
  {
    field_header(id, CT_BINARY);
    var(value.size());
    bytes(value);
  }
  void f_struct(int16_t id)
  {
    field_header(id, CT_STRUCT);
    struct_begin();
  }
  void list_header(int16_t id, uint8_t element_type, size_t count)
  {
    field_header(id, CT_LIST);
    if (count < 15) {
      put(static_cast<uint8_t>((count << 4) | element_type));
    } else {
      put(static_cast<uint8_t>(0xf0 | element_type));
      var(count);
    }
  }
  void f_list_i32(int16_t id, const std::vector<int32_t> &values)
  {
    list_header(id, CT_I32, values.size());
    for (int32_t value : values) {
      zz(value);
    }
  }
  void f_list_binary(int16_t id, const std::vector<std::string> &values)
  {
    list_header(id, CT_BINARY, values.size());
    for (const std::string &value : values) {
      var(value.size());
      bytes(value);
    }
  }
  void f_list_struct(int16_t id, size_t count)
  {
    list_header(id, CT_STRUCT, count);
  }

private:
  std::vector<int16_t> last_ids_;
};

// ---------------------------------------------------------------------------------------
// Snappy raw block encoders (literal-only + hand crafted copies)
// ---------------------------------------------------------------------------------------
std::string snappy_literal(const std::string &raw)
{
  std::string out;
  append_varint(out, raw.size());
  size_t pos = 0;
  while (pos < raw.size()) {
    const size_t chunk = std::min<size_t>(raw.size() - pos, 60);
    out.push_back(static_cast<char>((chunk - 1) << 2));
    out.append(raw, pos, chunk);
    pos += chunk;
  }
  return out;
}

void snappy_add_literal(std::string &out, const std::string &literal)
{
  EXPECT_LE(literal.size(), 60U);
  out.push_back(static_cast<char>((literal.size() - 1) << 2));
  out += literal;
}

void snappy_add_copy1(std::string &out, int length, int offset)
{
  EXPECT_GE(length, 4);
  EXPECT_LE(length, 11);
  EXPECT_LE(offset, 2047);
  const uint8_t tag = static_cast<uint8_t>(((length - 4) << 2) | 1U
                                           | (((offset >> 8) & 0x07) << 5));
  out.push_back(static_cast<char>(tag));
  out.push_back(static_cast<char>(offset & 0xff));
}

void snappy_add_copy2(std::string &out, int length, int offset)
{
  EXPECT_GE(length, 1);
  EXPECT_LE(length, 64);
  EXPECT_LE(offset, 65535);
  out.push_back(static_cast<char>(((length - 1) << 2) | 2));
  out.push_back(static_cast<char>(offset & 0xff));
  out.push_back(static_cast<char>((offset >> 8) & 0xff));
}

void snappy_add_copy4(std::string &out, int length, uint32_t offset)
{
  EXPECT_GE(length, 1);
  EXPECT_LE(length, 64);
  out.push_back(static_cast<char>(((length - 1) << 2) | 3));
  append_le32(out, offset);
}

// ---------------------------------------------------------------------------------------
// PLAIN encoders
// ---------------------------------------------------------------------------------------
std::string plain_int32(const std::vector<int32_t> &values)
{
  std::string out;
  for (int32_t value : values) {
    append_le32(out, static_cast<uint32_t>(value));
  }
  return out;
}

std::string plain_int64(const std::vector<int64_t> &values)
{
  std::string out;
  for (int64_t value : values) {
    append_le64(out, static_cast<uint64_t>(value));
  }
  return out;
}

std::string plain_float(const std::vector<float> &values)
{
  std::string out;
  for (float value : values) {
    uint32_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    append_le32(out, bits);
  }
  return out;
}

std::string plain_double(const std::vector<double> &values)
{
  std::string out;
  for (double value : values) {
    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    append_le64(out, bits);
  }
  return out;
}

std::string plain_bool(const std::vector<uint8_t> &bits)
{
  std::string out((bits.size() + 7) / 8, '\0');
  for (size_t i = 0; i < bits.size(); ++i) {
    if (0 != bits[i]) {
      out[i / 8] = static_cast<char>(static_cast<uint8_t>(out[i / 8]) | (1U << (i % 8)));
    }
  }
  return out;
}

std::string plain_binary(const std::vector<std::string> &values)
{
  std::string out;
  for (const std::string &value : values) {
    append_le32(out, static_cast<uint32_t>(value.size()));
    out += value;
  }
  return out;
}

std::string int96_value(int64_t epoch_seconds)
{
  int64_t days = epoch_seconds / 86400;
  int64_t rest = epoch_seconds % 86400;
  if (rest < 0) {
    rest += 86400;
    --days;
  }
  const int64_t julian_day = days + 2440588;
  const int64_t nanos = rest * 1000000000LL;
  std::string out;
  append_le64(out, static_cast<uint64_t>(nanos));
  append_le32(out, static_cast<uint32_t>(julian_day));
  return out;
}

// ---------------------------------------------------------------------------------------
// RLE / bit-packed hybrid encoders for definition levels and dictionary indices
// ---------------------------------------------------------------------------------------
std::string encode_bit_packed_run(const std::vector<uint8_t> &bits)
{
  std::string out;
  const size_t groups = bits.empty() ? 0 : (bits.size() + 7) / 8;
  if (0 == groups) {
    return out;
  }
  append_varint(out, (groups << 1) | 1);
  std::string packed(groups, '\0');
  for (size_t i = 0; i < bits.size(); ++i) {
    if (0 != bits[i]) {
      packed[i / 8] = static_cast<char>(static_cast<uint8_t>(packed[i / 8]) | (1U << (i % 8)));
    }
  }
  out += packed;
  return out;
}

int bit_width_of(uint32_t max_value)
{
  int width = 0;
  while (max_value > 0) {
    ++width;
    max_value >>= 1;
  }
  return width;
}

std::string encode_hybrid_values(const std::vector<uint32_t> &values, int width)
{
  std::string out;
  if (values.empty()) {
    return out;
  }
  const size_t groups = (values.size() + 7) / 8;
  append_varint(out, (groups << 1) | 1);
  std::string packed((groups * static_cast<size_t>(width) * 8 + 7) / 8, '\0');
  for (size_t i = 0; i < values.size(); ++i) {
    for (int bit = 0; bit < width; ++bit) {
      if (0 != ((values[i] >> bit) & 1U)) {
        const size_t absolute = i * static_cast<size_t>(width) + bit;
        packed[absolute / 8] = static_cast<char>(
            static_cast<uint8_t>(packed[absolute / 8]) | (1U << (absolute % 8)));
      }
    }
  }
  out += packed;
  return out;
}

// ---------------------------------------------------------------------------------------
// Page header builders
// ---------------------------------------------------------------------------------------
const int32_t PT_BOOLEAN = 0;
const int32_t PT_INT32 = 1;
const int32_t PT_INT64 = 2;
const int32_t PT_INT96 = 3;
const int32_t PT_FLOAT = 4;
const int32_t PT_DOUBLE = 5;
const int32_t PT_BYTE_ARRAY = 6;
const int32_t PE_PLAIN = 0;
const int32_t PE_PLAIN_DICTIONARY = 2;
const int32_t PE_RLE_DICTIONARY = 8;
const int32_t PAGE_V1 = 0;
const int32_t PAGE_DICTIONARY = 2;
const int32_t PAGE_V2 = 3;

std::string build_data_page_header_v1(int32_t num_values, int32_t encoding,
                                      int32_t uncompressed_size, int32_t compressed_size)
{
  ThriftWriter writer;
  writer.struct_begin();
  writer.f_i32(1, PAGE_V1);
  writer.f_i32(2, uncompressed_size);
  writer.f_i32(3, compressed_size);
  writer.f_struct(5);
  writer.f_i32(1, num_values);
  writer.f_i32(2, encoding);
  writer.f_i32(3, 3 /* RLE */);
  writer.f_i32(4, 3 /* RLE */);
  writer.struct_end();
  writer.struct_end();
  return writer.buf;
}

std::string build_data_page_header_v2(int32_t num_values, int32_t num_nulls, int32_t num_rows,
                                      int32_t encoding, int32_t definition_length,
                                      int32_t repetition_length, int32_t uncompressed_size,
                                      int32_t compressed_size, bool large_statistics)
{
  ThriftWriter writer;
  writer.struct_begin();
  writer.f_i32(1, PAGE_V2);
  writer.f_i32(2, uncompressed_size);
  writer.f_i32(3, compressed_size);
  writer.f_struct(8);
  writer.f_i32(1, num_values);
  writer.f_i32(2, num_nulls);
  writer.f_i32(3, num_rows);
  writer.f_i32(4, encoding);
  writer.f_i32(5, definition_length);
  writer.f_i32(6, repetition_length);
  if (large_statistics) {
    // Force the page header well above the first 256-byte probe so that the reader has to
    // grow its header buffer while still skipping the (unsupported) statistics field.
    writer.f_struct(8);
    const std::string big_value(3000, 'x');
    writer.f_binary(5, big_value);
    writer.f_binary(6, big_value);
    writer.struct_end();
  }
  writer.struct_end();
  writer.struct_end();
  return writer.buf;
}

std::string build_dictionary_page_header(int32_t num_entries, int32_t encoding,
                                         int32_t uncompressed_size, int32_t compressed_size)
{
  ThriftWriter writer;
  writer.struct_begin();
  writer.f_i32(1, PAGE_DICTIONARY);
  writer.f_i32(2, uncompressed_size);
  writer.f_i32(3, compressed_size);
  writer.f_struct(7);
  writer.f_i32(1, num_entries);
  writer.f_i32(2, encoding);
  writer.struct_end();
  writer.struct_end();
  return writer.buf;
}

// ---------------------------------------------------------------------------------------
// Synthetic parquet file builder
// ---------------------------------------------------------------------------------------
struct ColumnPlan
{
  ColumnPlan()
    : name_(), physical_type_(PT_INT32), converted_type_(-1), optional_(false), codec_(1),
      page_version_(PAGE_V2), dictionary_(false), large_statistics_(false),
      rg_present_values_(), rg_nulls_(), rg_dictionary_entries_(), rg_dictionary_indices_(),
      rg_snappy_override_(), override_total_compressed_size_(-1),
      override_page_compressed_size_(-1), override_v2_definition_length_(-1),
      override_data_page_offset_(-1)
  {}
  std::string name_;
  int32_t physical_type_;
  int32_t converted_type_;
  bool optional_;
  int32_t codec_;        // 0 = UNCOMPRESSED, 1 = SNAPPY
  int32_t page_version_; // PAGE_V1 / PAGE_V2
  bool dictionary_;
  bool large_statistics_;
  std::vector<std::string> rg_present_values_;   // PLAIN bytes of the non-null values per row group
  std::vector<std::string> rg_nulls_;            // one byte per row: 1 = NULL (empty for required)
  std::vector<std::vector<std::string> > rg_dictionary_entries_;  // PLAIN bytes per dictionary entry
  std::vector<std::vector<uint32_t> > rg_dictionary_indices_;     // index per non-null value
  std::vector<std::string> rg_snappy_override_;  // pre-built raw snappy value stream per row group
  int64_t override_total_compressed_size_;
  int32_t override_page_compressed_size_;
  int32_t override_v2_definition_length_;
  int64_t override_data_page_offset_;
};

struct FilePlan
{
  std::vector<ColumnPlan> columns_;
  std::vector<int64_t> row_group_rows_;
};

struct BuiltFile
{
  std::string data_;
  std::vector<std::vector<int64_t> > data_page_offsets_;  // [row group][column]
  std::vector<std::vector<int64_t> > chunk_starts_;
};

struct ChunkInfo
{
  int64_t start_ = 0;
  int64_t dictionary_offset_ = -1;
  int64_t data_offset_ = 0;
  int64_t end_ = 0;
  int64_t uncompressed_ = 0;
  int64_t compressed_ = 0;
};

bool build_parquet_file(const FilePlan &plan, BuiltFile &built, std::string &error)
{
  built = BuiltFile();
  std::string data = "PAR1";
  const size_t row_group_count = plan.row_group_rows_.size();
  const size_t column_count = plan.columns_.size();
  std::vector<std::vector<ChunkInfo> > chunks(
      row_group_count, std::vector<ChunkInfo>(column_count));
  built.data_page_offsets_.assign(row_group_count, std::vector<int64_t>(column_count, 0));
  built.chunk_starts_.assign(row_group_count, std::vector<int64_t>(column_count, 0));

  for (size_t rg = 0; rg < row_group_count; ++rg) {
    const int64_t rows = plan.row_group_rows_[rg];
    for (size_t col = 0; col < column_count; ++col) {
      const ColumnPlan &column = plan.columns_[col];
      if (rg >= column.rg_present_values_.size() && !column.rg_snappy_override_.empty()) {
        // fallthrough: optional vectors are indexed defensively below
      }
      ChunkInfo info;
      info.start_ = static_cast<int64_t>(data.size());
      // ---- dictionary page (optional) ----
      std::string values_plain;
      if (column.dictionary_) {
        if (rg >= column.rg_dictionary_entries_.size()
            || rg >= column.rg_dictionary_indices_.size()) {
          error = "dictionary plan is missing row group data";
          return false;
        }
        std::string dictionary_plain;
        for (const std::string &entry : column.rg_dictionary_entries_[rg]) {
          dictionary_plain += entry;
        }
        const std::string dictionary_body =
            (1 == column.codec_) ? snappy_literal(dictionary_plain) : dictionary_plain;
        const std::string dictionary_header =
            build_dictionary_page_header(static_cast<int32_t>(column.rg_dictionary_entries_[rg].size()),
                                         PE_PLAIN,
                                         static_cast<int32_t>(dictionary_plain.size()),
                                         static_cast<int32_t>(dictionary_body.size()));
        info.dictionary_offset_ = static_cast<int64_t>(data.size());
        data += dictionary_header;
        data += dictionary_body;
        const int width = bit_width_of(
            static_cast<uint32_t>(column.rg_dictionary_entries_[rg].size() - 1));
        std::string indices;
        indices.push_back(static_cast<char>(width));
        indices += encode_hybrid_values(column.rg_dictionary_indices_[rg], width);
        values_plain = indices;
      } else {
        if (rg >= column.rg_present_values_.size()) {
          error = "column plan is missing row group values";
          return false;
        }
        values_plain = column.rg_present_values_[rg];
      }
      // ---- definition levels ----
      std::string levels;
      int32_t num_nulls = 0;
      if (column.optional_) {
        if (rg >= column.rg_nulls_.size()
            || column.rg_nulls_[rg].size() != static_cast<size_t>(rows)) {
          error = "optional column plan is missing null flags";
          return false;
        }
        std::vector<uint8_t> bits(static_cast<size_t>(rows));
        for (int64_t i = 0; i < rows; ++i) {
          const bool is_null = 0 != static_cast<uint8_t>(column.rg_nulls_[rg][i]);
          bits[static_cast<size_t>(i)] = is_null ? 0 : 1;
          if (is_null) {
            ++num_nulls;
          }
        }
        levels = encode_bit_packed_run(bits);
      }
      // ---- data page ----
      const int32_t encoding = column.dictionary_
          ? (PAGE_V2 == column.page_version_ ? PE_RLE_DICTIONARY : PE_PLAIN_DICTIONARY)
          : PE_PLAIN;
      std::string values_body;
      if (rg < column.rg_snappy_override_.size()
          && !column.rg_snappy_override_[rg].empty()) {
        values_body = column.rg_snappy_override_[rg];
      } else if (1 == column.codec_) {
        values_body = snappy_literal(values_plain);
      } else {
        values_body = values_plain;
      }
      info.data_offset_ = static_cast<int64_t>(data.size());
      built.data_page_offsets_[rg][col] = info.data_offset_;
      built.chunk_starts_[rg][col] = info.start_;
      if (PAGE_V2 == column.page_version_) {
        std::string page_body = levels + values_body;
        int32_t definition_length = static_cast<int32_t>(levels.size());
        if (column.override_v2_definition_length_ >= 0) {
          definition_length = column.override_v2_definition_length_;
        }
        int32_t compressed_size = static_cast<int32_t>(page_body.size());
        if (column.override_page_compressed_size_ >= 0) {
          compressed_size = column.override_page_compressed_size_;
        }
        const int32_t uncompressed_size =
            static_cast<int32_t>(levels.size() + values_plain.size());
        const std::string header = build_data_page_header_v2(
            static_cast<int32_t>(rows), num_nulls, static_cast<int32_t>(rows), encoding,
            definition_length, 0, uncompressed_size, compressed_size,
            column.large_statistics_);
        data += header;
        data += page_body;
        info.uncompressed_ = header.size() + uncompressed_size;
      } else {
        std::string page_body;
        if (!levels.empty()) {
          append_le32(page_body, static_cast<uint32_t>(levels.size()));
          page_body += levels;
        }
        page_body += values_plain;
        const int32_t uncompressed_size = static_cast<int32_t>(page_body.size());
        std::string stored = (1 == column.codec_) ? snappy_literal(page_body) : page_body;
        const std::string header = build_data_page_header_v1(
            static_cast<int32_t>(rows), encoding, uncompressed_size,
            static_cast<int32_t>(stored.size()));
        data += header;
        data += stored;
        info.uncompressed_ = header.size() + uncompressed_size;
      }
      info.end_ = static_cast<int64_t>(data.size());
      info.compressed_ = info.end_ - info.start_;
      chunks[rg][col] = info;
    }
  }

  int64_t total_rows = 0;
  for (int64_t rows : plan.row_group_rows_) {
    total_rows += rows;
  }

  // ---- footer ----
  ThriftWriter writer;
  writer.struct_begin();
  writer.f_i32(1, 2);  // version
  writer.f_list_struct(2, 1 + column_count);
  writer.struct_begin();  // root
  writer.f_binary(4, "root");
  writer.f_i32(5, static_cast<int32_t>(column_count));
  writer.struct_end();
  for (const ColumnPlan &column : plan.columns_) {
    writer.struct_begin();
    writer.f_i32(1, column.physical_type_);
    writer.f_i32(3, column.optional_ ? 1 : 0);
    writer.f_binary(4, column.name_);
    if (column.converted_type_ >= 0) {
      writer.f_i32(6, column.converted_type_);
    }
    writer.struct_end();
  }
  writer.f_i64(3, total_rows);
  writer.f_list_struct(4, row_group_count);
  for (size_t rg = 0; rg < row_group_count; ++rg) {
    writer.struct_begin();
    writer.f_list_struct(1, column_count);
    for (size_t col = 0; col < column_count; ++col) {
      const ColumnPlan &column = plan.columns_[col];
      const ChunkInfo &info = chunks[rg][col];
      writer.struct_begin();  // ColumnChunk
      writer.f_i64(2, info.start_);  // file_offset (not trusted by the reader)
      writer.f_struct(3);            // ColumnMetaData
      writer.f_i32(1, column.physical_type_);
      writer.f_list_i32(2, std::vector<int32_t>{column.dictionary_
                                                    ? (PAGE_V2 == column.page_version_
                                                           ? PE_RLE_DICTIONARY : PE_PLAIN_DICTIONARY)
                                                    : PE_PLAIN});
      writer.f_list_binary(3, std::vector<std::string>{column.name_});
      writer.f_i32(4, column.codec_);
      writer.f_i64(5, plan.row_group_rows_[rg]);
      writer.f_i64(6, info.uncompressed_);
      writer.f_i64(7, column.override_total_compressed_size_ >= 0
                          ? column.override_total_compressed_size_ : info.compressed_);
      writer.f_i64(9, column.override_data_page_offset_ >= 0
                          ? column.override_data_page_offset_ : info.data_offset_);
      if (info.dictionary_offset_ >= 0) {
        writer.f_i64(11, info.dictionary_offset_);
      }
      writer.struct_end();  // ColumnMetaData
      writer.struct_end();  // ColumnChunk
    }
    writer.f_i64(2, 0);  // total_byte_size (unused)
    writer.f_i64(3, plan.row_group_rows_[rg]);
    writer.struct_end();  // RowGroup
  }
  writer.f_binary(6, "hardening-test");
  writer.struct_end();  // FileMetaData

  const std::string footer = writer.buf;
  data += footer;
  append_le32(data, static_cast<uint32_t>(footer.size()));
  data += "PAR1";
  built.data_ = data;
  return true;
}

// ---------------------------------------------------------------------------------------
// Reader helpers
// ---------------------------------------------------------------------------------------
int write_plan(const FilePlan &plan, TempFile &file, BuiltFile &built)
{
  std::string error;
  if (!build_parquet_file(plan, built, error)) {
    ADD_FAILURE() << "cannot build synthetic parquet file: " << error;
    return OB_INVALID_DATA;
  }
  file.write(built.data_);
  return OB_SUCCESS;
}

int infer_and_open(const std::string &path, std::unique_ptr<ObParquetReader> &reader,
                   std::vector<ObFileColumnSchema> &columns, int64_t &row_count)
{
  int ret = OB_SUCCESS;
  columns.clear();
  row_count = 0;
  if (OB_FAIL(ObParquetReader::infer_schema(path, columns, row_count))) {
  } else {
    std::string canonical_path;
    uint64_t device = 0;
    uint64_t inode = 0;
    int64_t file_size = 0;
    int64_t modified_time_ns = 0;
    if (OB_FAIL(ObFileScanUtils::get_file_fingerprint(path, canonical_path, device, inode,
                                                      file_size, modified_time_ns))) {
    } else {
      std::vector<bool> projected(columns.size(), true);
      reader.reset(new (std::nothrow) ObParquetReader());
      if (nullptr == reader.get()) {
        ret = OB_ALLOCATE_MEMORY_FAILED;
      } else {
        ret = reader->open(canonical_path, columns, device, inode, file_size,
                           modified_time_ns, projected);
      }
    }
  }
  return ret;
}

int open_with_projection(const std::string &path,
                         const std::vector<ObFileColumnSchema> &columns,
                         const std::vector<bool> &projected,
                         std::unique_ptr<ObParquetReader> &reader)
{
  int ret = OB_SUCCESS;
  std::string canonical_path;
  uint64_t device = 0;
  uint64_t inode = 0;
  int64_t file_size = 0;
  int64_t modified_time_ns = 0;
  if (OB_FAIL(ObFileScanUtils::get_file_fingerprint(path, canonical_path, device, inode,
                                                    file_size, modified_time_ns))) {
  } else {
    reader.reset(new (std::nothrow) ObParquetReader());
    if (nullptr == reader.get()) {
      ret = OB_ALLOCATE_MEMORY_FAILED;
    } else {
      ret = reader->open(canonical_path, columns, device, inode, file_size,
                         modified_time_ns, projected);
    }
  }
  return ret;
}

int read_all_rows(ObParquetReader &reader, std::vector<std::vector<ObFileCell> > &rows,
                  int64_t max_rows = 10000)
{
  int ret = OB_SUCCESS;
  rows.clear();
  std::vector<ObFileCell> cells;
  while (OB_SUCC(ret) && static_cast<int64_t>(rows.size()) < max_rows) {
    ret = reader.get_next_row(cells);
    if (OB_SUCCESS == ret) {
      rows.push_back(cells);
    }
  }
  return ret;
}

// The official Arrow2 fixture (461 bytes): one OPTIONAL INT32 column c1 = 0..6,
// DATA_PAGE_V2 + SNAPPY. Used for truncation/mutation fuzzing.
std::string arrow2_fixture()
{
  static const unsigned char kFixture[] = {
    0x50, 0x41, 0x52, 0x31, 0x15, 0x06, 0x15, 0x3c, 0x15, 0x40, 0x5c, 0x15,
    0x0e, 0x15, 0x00, 0x15, 0x0e, 0x15, 0x00, 0x15, 0x04, 0x15, 0x00, 0x11,
    0x1c, 0x36, 0x00, 0x28, 0x04, 0x06, 0x00, 0x00, 0x00, 0x18, 0x04, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x7f, 0x1c, 0x6c, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00,
    0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x06, 0x00,
    0x00, 0x00, 0x26, 0x94, 0x01, 0x1c, 0x15, 0x02, 0x19, 0x25, 0x06, 0x00,
    0x19, 0x18, 0x02, 0x63, 0x31, 0x15, 0x02, 0x16, 0x0e, 0x16, 0x88, 0x01,
    0x16, 0x8c, 0x01, 0x26, 0x08, 0x3c, 0x36, 0x00, 0x28, 0x04, 0x06, 0x00,
    0x00, 0x00, 0x18, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x15,
    0x04, 0x19, 0x2c, 0x48, 0x04, 0x72, 0x6f, 0x6f, 0x74, 0x15, 0x02, 0x00,
    0x15, 0x02, 0x25, 0x02, 0x18, 0x02, 0x63, 0x31, 0x00, 0x16, 0x0e, 0x19,
    0x1c, 0x19, 0x1c, 0x26, 0x94, 0x01, 0x1c, 0x15, 0x02, 0x19, 0x25, 0x06,
    0x00, 0x19, 0x18, 0x02, 0x63, 0x31, 0x15, 0x02, 0x16, 0x0e, 0x16, 0x88,
    0x01, 0x16, 0x8c, 0x01, 0x26, 0x08, 0x3c, 0x36, 0x00, 0x28, 0x04, 0x06,
    0x00, 0x00, 0x00, 0x18, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x16, 0x8c, 0x01, 0x16, 0x0e, 0x00, 0x19, 0x1c, 0x18, 0x0c, 0x41, 0x52,
    0x52, 0x4f, 0x57, 0x3a, 0x73, 0x63, 0x68, 0x65, 0x6d, 0x61, 0x18, 0xbc,
    0x01, 0x2f, 0x2f, 0x2f, 0x2f, 0x2f, 0x34, 0x51, 0x41, 0x41, 0x41, 0x41,
    0x51, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x4b, 0x41, 0x41, 0x34,
    0x41, 0x44, 0x41, 0x41, 0x4c, 0x41, 0x41, 0x51, 0x41, 0x43, 0x67, 0x41,
    0x41, 0x41, 0x42, 0x51, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
    0x42, 0x42, 0x41, 0x41, 0x4b, 0x41, 0x41, 0x77, 0x41, 0x41, 0x41, 0x41,
    0x49, 0x41, 0x41, 0x51, 0x41, 0x43, 0x67, 0x41, 0x41, 0x41, 0x41, 0x67,
    0x41, 0x41, 0x41, 0x41, 0x49, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
    0x41, 0x41, 0x41, 0x45, 0x41, 0x41, 0x41, 0x41, 0x55, 0x41, 0x41, 0x41,
    0x41, 0x45, 0x41, 0x41, 0x55, 0x41, 0x42, 0x41, 0x41, 0x44, 0x67, 0x41,
    0x50, 0x41, 0x41, 0x51, 0x41, 0x41, 0x41, 0x41, 0x49, 0x41, 0x42, 0x41,
    0x41, 0x41, 0x41, 0x41, 0x59, 0x41, 0x41, 0x41, 0x41, 0x49, 0x41, 0x41,
    0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x51, 0x49, 0x63, 0x41, 0x41, 0x41,
    0x41, 0x43, 0x41, 0x41, 0x4d, 0x41, 0x41, 0x51, 0x41, 0x43, 0x77, 0x41,
    0x49, 0x41, 0x41, 0x41, 0x41, 0x49, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41,
    0x41, 0x41, 0x41, 0x45, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x67, 0x41,
    0x41, 0x41, 0x47, 0x4d, 0x78, 0x41, 0x41, 0x41, 0x3d, 0x00, 0x18, 0x2c,
    0x41, 0x72, 0x72, 0x6f, 0x77, 0x32, 0x20, 0x2d, 0x20, 0x4e, 0x61, 0x74,
    0x69, 0x76, 0x65, 0x20, 0x52, 0x75, 0x73, 0x74, 0x20, 0x69, 0x6d, 0x70,
    0x6c, 0x65, 0x6d, 0x65, 0x6e, 0x74, 0x61, 0x74, 0x69, 0x6f, 0x6e, 0x20,
    0x6f, 0x66, 0x20, 0x41, 0x72, 0x72, 0x6f, 0x77, 0x00, 0x4e, 0x01, 0x00,
    0x00, 0x50, 0x41, 0x52, 0x31,
  };
  return std::string(reinterpret_cast<const char *>(kFixture), sizeof(kFixture));
}

} // namespace

// =======================================================================================
// 1) Type mapping, INT96/DATE/TIMESTAMP conversion and DESCRIBE names
// =======================================================================================
TEST(TestFileParquetHardening, types_and_datetime_conversion)
{
  const int64_t epoch_ts = 1785588672LL;  // 2026-08-01 10:11:12 UTC
  FilePlan plan;
  plan.row_group_rows_.push_back(2);

  ColumnPlan bool_col;
  bool_col.name_ = "b";
  bool_col.physical_type_ = PT_BOOLEAN;
  bool_col.rg_present_values_.push_back(plain_bool({1, 0}));
  plan.columns_.push_back(bool_col);

  ColumnPlan i32_col;
  i32_col.name_ = "i32";
  i32_col.physical_type_ = PT_INT32;
  i32_col.rg_present_values_.push_back(plain_int32({100, -5}));
  plan.columns_.push_back(i32_col);

  ColumnPlan i64_col;
  i64_col.name_ = "i64";
  i64_col.physical_type_ = PT_INT64;
  i64_col.rg_present_values_.push_back(plain_int64({1099511627776LL, -2}));
  plan.columns_.push_back(i64_col);

  ColumnPlan float_col;
  float_col.name_ = "f";
  float_col.physical_type_ = PT_FLOAT;
  float_col.rg_present_values_.push_back(plain_float({1.5f, -2.25f}));
  plan.columns_.push_back(float_col);

  ColumnPlan double_col;
  double_col.name_ = "d";
  double_col.physical_type_ = PT_DOUBLE;
  double_col.rg_present_values_.push_back(plain_double({3.5, 4.5}));
  plan.columns_.push_back(double_col);

  ColumnPlan string_col;
  string_col.name_ = "s";
  string_col.physical_type_ = PT_BYTE_ARRAY;
  string_col.converted_type_ = 0;  // UTF8
  string_col.rg_present_values_.push_back(plain_binary({"abc", "de"}));
  plan.columns_.push_back(string_col);

  ColumnPlan date_col;
  date_col.name_ = "day";
  date_col.physical_type_ = PT_INT32;
  date_col.converted_type_ = 6;  // DATE
  date_col.rg_present_values_.push_back(plain_int32({20000, 20001}));
  plan.columns_.push_back(date_col);

  ColumnPlan ts_col;
  ts_col.name_ = "ts";
  ts_col.physical_type_ = PT_INT64;
  ts_col.converted_type_ = 9;  // TIMESTAMP_MILLIS
  ts_col.rg_present_values_.push_back(
      plain_int64({epoch_ts * 1000LL, epoch_ts * 1000LL + 1000}));
  plan.columns_.push_back(ts_col);

  ColumnPlan int96_col;
  int96_col.name_ = "t96";
  int96_col.physical_type_ = PT_INT96;
  int96_col.rg_present_values_.push_back(int96_value(epoch_ts) + int96_value(epoch_ts + 86400));
  plan.columns_.push_back(int96_col);

  TempFile file(".parquet");
  BuiltFile built;
  ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));

  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, ObParquetReader::infer_schema(file.path(), columns, rows));
  ASSERT_EQ(2, rows);
  ASSERT_EQ(9U, columns.size());
  EXPECT_EQ("b", columns[0].source_name_);
  EXPECT_EQ(ObFileColumnType::BOOLEAN, columns[0].type_);
  EXPECT_EQ("BOOLEAN", ObFileScanUtils::column_type_name(columns[0].type_));
  EXPECT_EQ(ObFileColumnType::BIGINT, columns[1].type_);
  EXPECT_EQ("INT32", columns[1].source_type_name_);
  EXPECT_EQ("BIGINT", ObFileScanUtils::column_type_name(columns[1].type_));
  EXPECT_EQ(ObFileColumnType::BIGINT, columns[2].type_);
  EXPECT_EQ("BIGINT", ObFileScanUtils::column_type_name(columns[2].type_));
  EXPECT_EQ(ObFileColumnType::DOUBLE, columns[3].type_);
  EXPECT_EQ(ObFileColumnType::DOUBLE, columns[4].type_);
  EXPECT_EQ("DOUBLE", ObFileScanUtils::column_type_name(columns[4].type_));
  EXPECT_EQ(ObFileColumnType::VARCHAR, columns[5].type_);
  EXPECT_EQ("VARCHAR", ObFileScanUtils::column_type_name(columns[5].type_));
  EXPECT_EQ(ObFileColumnType::DATE, columns[6].type_);
  EXPECT_EQ("DATE", ObFileScanUtils::column_type_name(columns[6].type_));
  EXPECT_EQ(ObFileColumnType::DATETIME, columns[7].type_);
  EXPECT_EQ("DATETIME", ObFileScanUtils::column_type_name(columns[7].type_));
  EXPECT_EQ("INT64/TIMESTAMP_MILLIS", columns[7].source_type_name_);
  EXPECT_EQ(ObFileColumnType::DATETIME, columns[8].type_);
  EXPECT_EQ("INT96", columns[8].source_type_name_);
  EXPECT_EQ("DATETIME", ObFileScanUtils::column_type_name(columns[8].type_));

  std::unique_ptr<ObParquetReader> reader;
  int64_t inferred_rows = 0;
  std::vector<ObFileColumnSchema> inferred_columns;
  ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, inferred_columns, inferred_rows));
  std::vector<std::vector<ObFileCell> > rows_data;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*reader, rows_data));
  ASSERT_EQ(2U, rows_data.size());
  EXPECT_FALSE(rows_data[0][0].is_null_);
  EXPECT_TRUE(rows_data[0][0].bool_value_);
  EXPECT_FALSE(rows_data[1][0].bool_value_);
  EXPECT_EQ(100, rows_data[0][1].int_value_);
  EXPECT_EQ(-5, rows_data[1][1].int_value_);
  EXPECT_EQ(1099511627776LL, rows_data[0][2].int_value_);
  EXPECT_DOUBLE_EQ(1.5, rows_data[0][3].double_value_);
  EXPECT_DOUBLE_EQ(-2.25, rows_data[1][3].double_value_);
  EXPECT_DOUBLE_EQ(3.5, rows_data[0][4].double_value_);
  EXPECT_EQ("abc", rows_data[0][5].string_value_);
  EXPECT_EQ("de", rows_data[1][5].string_value_);
  EXPECT_EQ(20000, rows_data[0][6].date_value_);
  // DATETIME cells use microseconds since the Unix epoch (also ObDateTimeType's unit).
  EXPECT_EQ(epoch_ts * 1000000LL, rows_data[0][7].datetime_value_);
  EXPECT_EQ((epoch_ts + 1) * 1000000LL, rows_data[1][7].datetime_value_);
  EXPECT_EQ(epoch_ts * 1000000LL, rows_data[0][8].datetime_value_);
  EXPECT_EQ((epoch_ts + 86400) * 1000000LL, rows_data[1][8].datetime_value_);
}

// =======================================================================================
// 2) DATA_PAGE_V1, both UNCOMPRESSED and SNAPPY column chunks
// =======================================================================================
TEST(TestFileParquetHardening, data_page_v1_uncompressed_and_snappy)
{
  for (int32_t codec = 0; codec <= 1; ++codec) {
    FilePlan plan;
    plan.row_group_rows_.push_back(3);
    ColumnPlan column;
    column.name_ = "v1";
    column.physical_type_ = PT_INT32;
    column.codec_ = codec;
    column.page_version_ = PAGE_V1;
    column.rg_present_values_.push_back(plain_int32({7, 8, 9}));
    plan.columns_.push_back(column);

    TempFile file(".parquet");
    BuiltFile built;
    ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
    std::unique_ptr<ObParquetReader> reader;
    std::vector<ObFileColumnSchema> columns;
    int64_t rows = 0;
    ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, columns, rows)) << "codec=" << codec;
    std::vector<std::vector<ObFileCell> > data;
    ASSERT_EQ(OB_ITER_END, read_all_rows(*reader, data)) << "codec=" << codec;
    ASSERT_EQ(3U, data.size());
    for (int i = 0; i < 3; ++i) {
      EXPECT_EQ(7 + i, data[static_cast<size_t>(i)][0].int_value_);
    }
  }
}

// =======================================================================================
// 3) dictionary page + RLE_DICTIONARY (V2) with OPTIONAL definition levels (NULL rows)
// =======================================================================================
TEST(TestFileParquetHardening, dictionary_page_with_nulls)
{
  FilePlan plan;
  plan.row_group_rows_.push_back(3);
  ColumnPlan column;
  column.name_ = "s";
  column.physical_type_ = PT_BYTE_ARRAY;
  column.converted_type_ = 0;
  column.optional_ = true;
  column.page_version_ = PAGE_V2;
  column.dictionary_ = true;
  column.rg_nulls_.push_back(std::string("\x00\x01\x00", 3));  // middle row is NULL
  column.rg_dictionary_entries_.push_back(
      std::vector<std::string>{plain_binary({"alpha"}), plain_binary({"beta"})});
  column.rg_dictionary_indices_.push_back(std::vector<uint32_t>{1, 0});
  plan.columns_.push_back(column);

  TempFile file(".parquet");
  BuiltFile built;
  ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
  std::unique_ptr<ObParquetReader> reader;
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, columns, rows));
  ASSERT_EQ(3, rows);
  EXPECT_TRUE(columns[0].nullable_);
  std::vector<std::vector<ObFileCell> > data;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*reader, data));
  ASSERT_EQ(3U, data.size());
  EXPECT_EQ("beta", data[0][0].string_value_);
  EXPECT_TRUE(data[1][0].is_null_);
  EXPECT_EQ("alpha", data[2][0].string_value_);
}

TEST(TestFileParquetHardening, plain_dictionary_v1_encoding)
{
  FilePlan plan;
  plan.row_group_rows_.push_back(2);
  ColumnPlan column;
  column.name_ = "d";
  column.physical_type_ = PT_INT32;
  column.page_version_ = PAGE_V1;
  column.dictionary_ = true;
  column.rg_dictionary_entries_.push_back(
      std::vector<std::string>{plain_int32({42}), plain_int32({43})});
  column.rg_dictionary_indices_.push_back(std::vector<uint32_t>{1, 0});
  plan.columns_.push_back(column);

  TempFile file(".parquet");
  BuiltFile built;
  ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
  std::unique_ptr<ObParquetReader> reader;
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, columns, rows));
  std::vector<std::vector<ObFileCell> > data;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*reader, data));
  ASSERT_EQ(2U, data.size());
  EXPECT_EQ(43, data[0][0].int_value_);
  EXPECT_EQ(42, data[1][0].int_value_);
}

// =======================================================================================
// 4) Snappy raw block copy1/copy2/copy4 + overlapping copy
// =======================================================================================
namespace
{

void check_snappy_page(const std::string &snappy_stream, const std::string &raw_values,
                       const std::vector<int32_t> &expected)
{
  FilePlan plan;
  plan.row_group_rows_.push_back(static_cast<int64_t>(expected.size()));
  ColumnPlan column;
  column.name_ = "c";
  column.physical_type_ = PT_INT32;
  column.page_version_ = PAGE_V2;
  column.codec_ = 1;
  column.rg_present_values_.push_back(raw_values);
  column.rg_snappy_override_.push_back(snappy_stream);
  plan.columns_.push_back(column);

  TempFile file(".parquet");
  BuiltFile built;
  ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
  std::unique_ptr<ObParquetReader> reader;
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, columns, rows));
  std::vector<std::vector<ObFileCell> > data;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*reader, data));
  ASSERT_EQ(expected.size(), data.size());
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(expected[i], data[i][0].int_value_) << "at row " << i;
  }
}

} // namespace

TEST(TestFileParquetHardening, snappy_copy1_overlapping)
{
  // 12 raw bytes "AAAAAAAAAAAA" -> three INT32 values 0x41414141; decode with
  // literal('A') + copy1(len=11, offset=1) which must expand byte by byte.
  const std::string raw = std::string(12, 'A');
  std::string stream;
  append_varint(stream, raw.size());
  snappy_add_literal(stream, std::string("A"));
  snappy_add_copy1(stream, 11, 1);
  check_snappy_page(stream, raw, std::vector<int32_t>{0x41414141, 0x41414141, 0x41414141});
}

TEST(TestFileParquetHardening, snappy_copy2)
{
  // 16 raw bytes "ABCD" x4 -> four INT32 values; literal + copy2(len=12, offset=4).
  const std::string raw = "ABCDABCDABCDABCD";
  std::string stream;
  append_varint(stream, raw.size());
  snappy_add_literal(stream, std::string("ABCD"));
  snappy_add_copy2(stream, 12, 4);
  check_snappy_page(stream, raw,
                    std::vector<int32_t>{0x44434241, 0x44434241, 0x44434241, 0x44434241});
}

TEST(TestFileParquetHardening, snappy_copy4_far_offset)
{
  // 4096 raw bytes: literal first 4000 bytes, then two long-offset copies (offset 4000).
  // The tail is defined as raw[i] == raw[i - 4000] so the copy ops reproduce the payload.
  std::string raw(4096, '\0');
  for (size_t i = 0; i < raw.size(); ++i) {
    raw[i] = static_cast<char>((i * 131 + 17) & 0xff);
  }
  for (size_t i = 4000; i < raw.size(); ++i) {
    raw[i] = raw[i - 4000];
  }
  std::string stream;
  append_varint(stream, raw.size());
  snappy_add_literal(stream, raw.substr(0, 60));
  // The encoder helper only supports a 60-byte literal, so emit several literals.
  for (size_t pos = 60; pos < 4000; pos += 60) {
    const size_t chunk = std::min<size_t>(4000 - pos, 60);
    snappy_add_literal(stream, raw.substr(pos, chunk));
  }
  snappy_add_copy4(stream, 64, 4000);
  snappy_add_copy4(stream, 32, 4000);
  std::vector<int32_t> expected(1024);
  for (size_t i = 0; i < expected.size(); ++i) {
    int32_t value = 0;
    memcpy(&value, raw.data() + i * 4, 4);
    expected[i] = value;
  }
  check_snappy_page(stream, raw, expected);
}

TEST(TestFileParquetHardening, snappy_corrupt_streams_are_deterministic_errors)
{
  const std::string raw = std::string(12, 'A');
  // copy with zero window offset
  std::string bad_offset;
  append_varint(bad_offset, raw.size());
  snappy_add_literal(bad_offset, std::string("A"));
  snappy_add_copy1(bad_offset, 11, 0);
  // truncated literal stream
  std::string truncated;
  append_varint(truncated, raw.size());
  snappy_add_literal(truncated, std::string("A"));
  // declared length mismatch
  std::string bad_declared;
  append_varint(bad_declared, 4096);
  snappy_add_literal(bad_declared, std::string("A"));

  for (const std::string &stream : {bad_offset, truncated, bad_declared}) {
    FilePlan plan;
    plan.row_group_rows_.push_back(3);
    ColumnPlan column;
    column.name_ = "c";
    column.physical_type_ = PT_INT32;
    column.page_version_ = PAGE_V2;
    column.codec_ = 1;
    column.rg_present_values_.push_back(raw);
    column.rg_snappy_override_.push_back(stream);
    plan.columns_.push_back(column);
    TempFile file(".parquet");
    BuiltFile built;
    ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
    std::unique_ptr<ObParquetReader> reader;
    std::vector<ObFileColumnSchema> columns;
    int64_t rows = 0;
    const int open_ret = infer_and_open(file.path(), reader, columns, rows);
    if (OB_SUCCESS == open_ret) {
      std::vector<std::vector<ObFileCell> > data;
      const int read_ret = read_all_rows(*reader, data);
      EXPECT_NE(OB_SUCCESS, read_ret);
      EXPECT_NE(OB_ITER_END, read_ret);
    } else {
      EXPECT_NE(OB_SUCCESS, open_ret);
    }
  }
}

// =======================================================================================
// 5) multi row group + nullable + rescan + repeated ITER_END
// =======================================================================================
TEST(TestFileParquetHardening, multi_row_group_nullable_rescan)
{
  FilePlan plan;
  plan.row_group_rows_.push_back(3);
  plan.row_group_rows_.push_back(2);
  ColumnPlan column;
  column.name_ = "n";
  column.physical_type_ = PT_INT32;
  column.optional_ = true;
  column.page_version_ = PAGE_V2;
  column.rg_nulls_.push_back(std::string("\x00\x00\x01", 3));
  column.rg_nulls_.push_back(std::string("\x01\x00", 2));
  column.rg_present_values_.push_back(plain_int32({10, 11}));
  column.rg_present_values_.push_back(plain_int32({12}));
  plan.columns_.push_back(column);

  TempFile file(".parquet");
  BuiltFile built;
  ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
  std::unique_ptr<ObParquetReader> reader;
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, columns, rows));
  ASSERT_EQ(5, rows);
  std::vector<std::vector<ObFileCell> > data;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*reader, data));
  ASSERT_EQ(5U, data.size());
  EXPECT_EQ(10, data[0][0].int_value_);
  EXPECT_EQ(11, data[1][0].int_value_);
  EXPECT_TRUE(data[2][0].is_null_);
  EXPECT_TRUE(data[3][0].is_null_);
  EXPECT_EQ(12, data[4][0].int_value_);
  // repeated calls after OB_ITER_END must keep returning OB_ITER_END (no OOB cursor use)
  std::vector<ObFileCell> cells;
  EXPECT_EQ(OB_ITER_END, reader->get_next_row(cells));
  EXPECT_EQ(OB_ITER_END, reader->get_next_row(cells));
  // rescan replays the same 5 rows
  ASSERT_EQ(OB_SUCCESS, reader->rescan());
  std::vector<std::vector<ObFileCell> > again;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*reader, again));
  ASSERT_EQ(5U, again.size());
  EXPECT_EQ(10, again[0][0].int_value_);
  EXPECT_EQ(12, again[4][0].int_value_);
}

// =======================================================================================
// 6) corrupt metadata / oversized lengths -> deterministic errors
// =======================================================================================
TEST(TestFileParquetHardening, corrupt_magic_and_footer_length)
{
  TempFile file(".parquet");
  std::string data = arrow2_fixture();
  data[0] = 'X';
  file.write(data);
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  EXPECT_EQ(OB_INVALID_DATA, ObParquetReader::infer_schema(file.path(), columns, rows));

  TempFile bad_footer(".parquet");
  std::string footer_data = arrow2_fixture();
  ASSERT_GE(footer_data.size(), 8U);
  footer_data[footer_data.size() - 8] = static_cast<char>(0xff);
  footer_data[footer_data.size() - 7] = static_cast<char>(0xff);
  footer_data[footer_data.size() - 6] = static_cast<char>(0xff);
  footer_data[footer_data.size() - 5] = static_cast<char>(0xff);
  bad_footer.write(footer_data);
  const int footer_ret = ObParquetReader::infer_schema(bad_footer.path(), columns, rows);
  EXPECT_NE(OB_SUCCESS, footer_ret);
  EXPECT_EQ(footer_ret, ObParquetReader::infer_schema(bad_footer.path(), columns, rows));
}

TEST(TestFileParquetHardening, oversized_column_chunk_size_is_rejected)
{
  FilePlan plan;
  plan.row_group_rows_.push_back(2);
  ColumnPlan column;
  column.name_ = "c";
  column.physical_type_ = PT_INT32;
  column.rg_present_values_.push_back(plain_int32({1, 2}));
  column.override_total_compressed_size_ = std::numeric_limits<int64_t>::max();
  plan.columns_.push_back(column);

  TempFile file(".parquet");
  BuiltFile built;
  ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
  std::unique_ptr<ObParquetReader> reader;
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, columns, rows));
  std::vector<std::vector<ObFileCell> > data;
  const int ret = read_all_rows(*reader, data);
  EXPECT_NE(OB_SUCCESS, ret);
  EXPECT_NE(OB_ITER_END, ret);
}

TEST(TestFileParquetHardening, oversized_page_sizes_are_rejected)
{
  // page header claims a compressed size far beyond the column chunk
  {
    FilePlan plan;
    plan.row_group_rows_.push_back(2);
    ColumnPlan column;
    column.name_ = "c";
    column.physical_type_ = PT_INT32;
    column.rg_present_values_.push_back(plain_int32({1, 2}));
    column.override_page_compressed_size_ = std::numeric_limits<int32_t>::max();
    plan.columns_.push_back(column);
    TempFile file(".parquet");
    BuiltFile built;
    ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
    std::unique_ptr<ObParquetReader> reader;
    std::vector<ObFileColumnSchema> columns;
    int64_t rows = 0;
    ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, columns, rows));
    std::vector<std::vector<ObFileCell> > data;
    const int ret = read_all_rows(*reader, data);
    EXPECT_NE(OB_SUCCESS, ret);
  }
  // V2 page header claims a definition level section larger than the page body
  {
    FilePlan plan;
    plan.row_group_rows_.push_back(2);
    ColumnPlan column;
    column.name_ = "c";
    column.physical_type_ = PT_INT32;
    column.optional_ = true;
    column.page_version_ = PAGE_V2;
    column.rg_nulls_.push_back(std::string("\x00\x00", 2));
    column.rg_present_values_.push_back(plain_int32({1, 2}));
    column.override_v2_definition_length_ = std::numeric_limits<int32_t>::max();
    plan.columns_.push_back(column);
    TempFile file(".parquet");
    BuiltFile built;
    ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
    std::unique_ptr<ObParquetReader> reader;
    std::vector<ObFileColumnSchema> columns;
    int64_t rows = 0;
    ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, columns, rows));
    std::vector<std::vector<ObFileCell> > data;
    const int ret = read_all_rows(*reader, data);
    EXPECT_NE(OB_SUCCESS, ret);
  }
}

// =======================================================================================
// 7) truncation + single/two byte mutation fuzzing (no crash, deterministic)
// =======================================================================================
TEST(TestFileParquetHardening, truncation_and_mutation_do_not_crash)
{
  const std::string fixture = arrow2_fixture();
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;

  // every truncation prefix must be rejected and must be deterministic
  for (size_t len = 0; len < fixture.size(); ++len) {
    TempFile file(".parquet");
    file.write(fixture.substr(0, len));
    const int first = ObParquetReader::infer_schema(file.path(), columns, rows);
    const int second = ObParquetReader::infer_schema(file.path(), columns, rows);
    EXPECT_NE(OB_SUCCESS, first) << "truncated length " << len;
    EXPECT_EQ(first, second) << "non-deterministic error at length " << len;
  }

  // every single byte mutation: either a deterministic error or a readable file
  for (size_t pos = 0; pos < fixture.size(); ++pos) {
    std::string mutated = fixture;
    mutated[pos] = static_cast<char>(static_cast<unsigned char>(mutated[pos]) ^ 0xff);
    TempFile file(".parquet");
    file.write(mutated);
    const int first = ObParquetReader::infer_schema(file.path(), columns, rows);
    const int second = ObParquetReader::infer_schema(file.path(), columns, rows);
    EXPECT_EQ(first, second) << "non-deterministic error at byte " << pos;
    if (OB_SUCCESS == first) {
      std::unique_ptr<ObParquetReader> reader;
      std::vector<ObFileColumnSchema> inferred;
      int64_t inferred_rows = 0;
      const int open_ret = infer_and_open(file.path(), reader, inferred, inferred_rows);
      if (OB_SUCCESS == open_ret) {
        std::vector<std::vector<ObFileCell> > data;
        const int read_ret = read_all_rows(*reader, data, 100);
        // Any outcome is acceptable as long as the process does not crash/hang; the bounds
        // keep a corrupted footer from turning into an unbounded row count.
        (void)read_ret;
      }
    }
  }

  // deterministic pseudo random two byte mutations
  uint32_t state = 0x12345678U;
  for (int iter = 0; iter < 300; ++iter) {
    std::string mutated = fixture;
    for (int k = 0; k < 2; ++k) {
      state = state * 1103515245U + 12345U;
      const size_t pos = (state >> 8) % mutated.size();
      state = state * 1103515245U + 12345U;
      mutated[pos] = static_cast<char>((state >> 16) & 0xff);
    }
    TempFile file(".parquet");
    file.write(mutated);
    const int first = ObParquetReader::infer_schema(file.path(), columns, rows);
    const int second = ObParquetReader::infer_schema(file.path(), columns, rows);
    EXPECT_EQ(first, second) << "non-deterministic error at mutation " << iter;
  }
}

// =======================================================================================
// 8) column pruning: unprojected corrupt/unsupported columns must never be read
// =======================================================================================
namespace
{

bool build_two_column_file(TempFile &file, BuiltFile &built, std::string &error)
{
  FilePlan plan;
  plan.row_group_rows_.push_back(2);
  ColumnPlan id_column;
  id_column.name_ = "id";
  id_column.physical_type_ = PT_INT32;
  id_column.rg_present_values_.push_back(plain_int32({6, 7}));
  plan.columns_.push_back(id_column);
  ColumnPlan bool_column;
  bool_column.name_ = "flag";
  bool_column.physical_type_ = PT_BOOLEAN;
  bool_column.rg_present_values_.push_back(plain_bool({1, 0}));
  plan.columns_.push_back(bool_column);
  if (!build_parquet_file(plan, built, error)) {
    return false;
  }
  file.write(built.data_);
  return true;
}

} // namespace

TEST(TestFileParquetHardening, projection_skips_corrupt_column)
{
  TempFile file(".parquet");
  BuiltFile built;
  std::string error;
  ASSERT_TRUE(build_two_column_file(file, built, error)) << error;
  // Corrupt the first byte of the id column's first page header.
  const int64_t id_page_offset = built.data_page_offsets_[0][0];
  ASSERT_LT(id_page_offset, static_cast<int64_t>(built.data_.size()));
  std::string corrupted = built.data_;
  corrupted[static_cast<size_t>(id_page_offset)] = static_cast<char>(0xff);
  TempFile corrupted_file(".parquet");
  corrupted_file.write(corrupted);

  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, ObParquetReader::infer_schema(corrupted_file.path(), columns, rows));
  ASSERT_EQ(2U, columns.size());
  ASSERT_EQ(2, rows);

  // Project only the boolean column: the corrupt chunk is never touched.
  std::unique_ptr<ObParquetReader> projected_reader;
  ASSERT_EQ(OB_SUCCESS, open_with_projection(corrupted_file.path(), columns,
                                             std::vector<bool>{false, true}, projected_reader));
  std::vector<std::vector<ObFileCell> > data;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*projected_reader, data));
  ASSERT_EQ(2U, data.size());
  EXPECT_TRUE(data[0][0].is_null_);  // unprojected column stays NULL
  EXPECT_TRUE(data[0][1].bool_value_);
  EXPECT_FALSE(data[1][1].bool_value_);

  // Projecting the corrupted column must fail deterministically.
  std::unique_ptr<ObParquetReader> full_reader;
  ASSERT_EQ(OB_SUCCESS, open_with_projection(corrupted_file.path(), columns,
                                             std::vector<bool>{true, true}, full_reader));
  std::vector<std::vector<ObFileCell> > full_data;
  const int ret = read_all_rows(*full_reader, full_data);
  EXPECT_NE(OB_SUCCESS, ret);
}

TEST(TestFileParquetHardening, projection_skips_unsupported_codec_column)
{
  FilePlan plan;
  plan.row_group_rows_.push_back(2);
  ColumnPlan unsupported_column;
  unsupported_column.name_ = "bad";
  unsupported_column.physical_type_ = PT_INT32;
  unsupported_column.codec_ = 6;  // ZSTD: unsupported by this reader
  unsupported_column.rg_present_values_.push_back(plain_int32({1, 2}));
  plan.columns_.push_back(unsupported_column);
  ColumnPlan good_column;
  good_column.name_ = "good";
  good_column.physical_type_ = PT_INT32;
  good_column.rg_present_values_.push_back(plain_int32({3, 4}));
  plan.columns_.push_back(good_column);

  TempFile file(".parquet");
  BuiltFile built;
  ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, ObParquetReader::infer_schema(file.path(), columns, rows));
  // The unsupported codec is metadata only: inferring/pruning must still work.
  std::unique_ptr<ObParquetReader> projected_reader;
  ASSERT_EQ(OB_SUCCESS, open_with_projection(file.path(), columns,
                                             std::vector<bool>{false, true}, projected_reader));
  std::vector<std::vector<ObFileCell> > data;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*projected_reader, data));
  ASSERT_EQ(2U, data.size());
  EXPECT_EQ(3, data[0][1].int_value_);
  EXPECT_EQ(4, data[1][1].int_value_);

  std::unique_ptr<ObParquetReader> full_reader;
  ASSERT_EQ(OB_SUCCESS, open_with_projection(file.path(), columns,
                                             std::vector<bool>{true, true}, full_reader));
  std::vector<std::vector<ObFileCell> > full_data;
  EXPECT_EQ(OB_NOT_SUPPORTED, read_all_rows(*full_reader, full_data));
}

// =======================================================================================
// 8b) empty projection (COUNT(*)): only footer metadata is read, even if page bytes are corrupt
// =======================================================================================
TEST(TestFileParquetHardening, empty_projection_counts_rows_without_reading_pages)
{
  std::string corrupted = arrow2_fixture();
  ASSERT_GT(corrupted.size(), 5U);
  corrupted[4] = static_cast<char>(0xff);  // corrupt the first data page header
  TempFile file(".parquet");
  file.write(corrupted);
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, ObParquetReader::infer_schema(file.path(), columns, rows));
  ASSERT_EQ(7, rows);
  ASSERT_EQ(1U, columns.size());

  // COUNT(*) style: no projected columns, pages must never be touched.
  std::unique_ptr<ObParquetReader> count_reader;
  ASSERT_EQ(OB_SUCCESS, open_with_projection(file.path(), columns, std::vector<bool>{false},
                                             count_reader));
  std::vector<std::vector<ObFileCell> > data;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*count_reader, data));
  ASSERT_EQ(7U, data.size());
  for (const std::vector<ObFileCell> &row : data) {
    ASSERT_EQ(1U, row.size());
    EXPECT_TRUE(row[0].is_null_);
  }

  // Projecting the corrupted column must fail (the corruption is real, just never read).
  std::unique_ptr<ObParquetReader> full_reader;
  ASSERT_EQ(OB_SUCCESS, open_with_projection(file.path(), columns, std::vector<bool>{true},
                                             full_reader));
  std::vector<std::vector<ObFileCell> > full_data;
  EXPECT_NE(OB_SUCCESS, read_all_rows(*full_reader, full_data));
}

// =======================================================================================
// 9) snapshot semantics: append during scan is not observed; stale fingerprint rejected
// =======================================================================================
TEST(TestFileParquetHardening, snapshot_is_bounded_by_inferred_size)
{
  TempFile file(".parquet");
  std::string fixture = arrow2_fixture();
  file.write(fixture);
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, ObParquetReader::infer_schema(file.path(), columns, rows));
  std::unique_ptr<ObParquetReader> reader;
  int64_t inferred_rows = 0;
  std::vector<ObFileColumnSchema> inferred_columns;
  ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, inferred_columns, inferred_rows));
  std::vector<ObFileCell> cells;
  for (int i = 0; i < 3; ++i) {
    ASSERT_EQ(OB_SUCCESS, reader->get_next_row(cells));
    EXPECT_EQ(i, cells[0].int_value_);
  }
  // Append garbage after the footer: the snapshot must keep the original footer/size.
  file.write(std::string(128, 'X'), true);
  for (int i = 3; i < 7; ++i) {
    ASSERT_EQ(OB_SUCCESS, reader->get_next_row(cells));
    EXPECT_EQ(i, cells[0].int_value_);
  }
  EXPECT_EQ(OB_ITER_END, reader->get_next_row(cells));
}

TEST(TestFileParquetHardening, changed_file_fingerprint_is_rejected)
{
  TempFile file(".parquet");
  file.write(arrow2_fixture());
  std::vector<ObFileColumnSchema> columns;
  std::string canonical_path;
  ObFileFormat format = ObFileFormat::INVALID;
  uint64_t device = 0;
  uint64_t inode = 0;
  int64_t rows = 0;
  int64_t file_size = 0;
  int64_t modified_time_ns = 0;
  ASSERT_EQ(OB_SUCCESS, ObFileScanUtils::infer_schema(
      file.path(), ObFileFormat::PARQUET, columns, rows, canonical_path, format,
      device, inode, file_size, modified_time_ns));
  file.write(std::string(64, 'Y'), true);
  ObFileScanReader reader;
  EXPECT_EQ(OB_SCHEMA_EAGAIN,
            reader.open(canonical_path, format, columns, device, inode, file_size,
                        modified_time_ns));
}

// =======================================================================================
// 10) read_parquet integration path through ObFileScanUtils/ObFileScanReader and its
//     options contract. Note: sample_size/first-row options are validated in
//     ob_file_scan_utils.cpp (validate_scan_options rejects sample_size != -1) and by the
//     resolver before execution; the options-aware overload is newer than the prebuilt
//     sanity archive used by this harness, so the default-options path is covered here and
//     the option rejection itself is covered by the official mysqltest (`--error 1235` for
//     read_csv(..., sample_size = 10)). read_parquet accepts the same option syntax and
//     ignores CSV-only options (header/delimiter/quote/escape/all_varchar/nullstr).
// =======================================================================================
TEST(TestFileParquetHardening, integration_via_file_scan_reader)
{
  TempFile file(".parquet");
  file.write(arrow2_fixture());
  std::vector<ObFileColumnSchema> columns;
  std::string canonical_path;
  ObFileFormat format = ObFileFormat::INVALID;
  uint64_t device = 0;
  uint64_t inode = 0;
  int64_t rows = 0;
  int64_t file_size = 0;
  int64_t modified_time_ns = 0;
  ASSERT_EQ(OB_SUCCESS, ObFileScanUtils::infer_schema(
      file.path(), ObFileFormat::PARQUET, columns, rows, canonical_path, format,
      device, inode, file_size, modified_time_ns));
  EXPECT_EQ(ObFileFormat::PARQUET, format);
  EXPECT_EQ(7, rows);
  ASSERT_EQ(1U, columns.size());
  EXPECT_EQ("INT32", columns[0].source_type_name_);
  EXPECT_EQ("BIGINT", ObFileScanUtils::column_type_name(columns[0].type_));

  ObFileScanReader reader;
  ASSERT_EQ(OB_SUCCESS, reader.open(canonical_path, format, columns, device, inode,
                                    file_size, modified_time_ns));
  std::vector<ObFileCell> cells;
  for (int64_t expected = 0; expected < rows; ++expected) {
    ASSERT_EQ(OB_SUCCESS, reader.get_next_row(cells));
    ASSERT_EQ(1U, cells.size());
    EXPECT_EQ(expected, cells[0].int_value_);
  }
  EXPECT_EQ(OB_ITER_END, reader.get_next_row(cells));
  ASSERT_EQ(OB_SUCCESS, reader.rescan());
  ASSERT_EQ(OB_SUCCESS, reader.get_next_row(cells));
  EXPECT_EQ(0, cells[0].int_value_);
}

// =======================================================================================
// 11) large page header (statistics) requires header buffer growth
// =======================================================================================
TEST(TestFileParquetHardening, large_page_header_is_grown)
{
  FilePlan plan;
  plan.row_group_rows_.push_back(2);
  ColumnPlan column;
  column.name_ = "c";
  column.physical_type_ = PT_INT32;
  column.large_statistics_ = true;
  column.rg_present_values_.push_back(plain_int32({1, 2}));
  plan.columns_.push_back(column);

  TempFile file(".parquet");
  BuiltFile built;
  ASSERT_EQ(OB_SUCCESS, write_plan(plan, file, built));
  std::unique_ptr<ObParquetReader> reader;
  std::vector<ObFileColumnSchema> columns;
  int64_t rows = 0;
  ASSERT_EQ(OB_SUCCESS, infer_and_open(file.path(), reader, columns, rows));
  std::vector<std::vector<ObFileCell> > data;
  ASSERT_EQ(OB_ITER_END, read_all_rows(*reader, data));
  ASSERT_EQ(2U, data.size());
  EXPECT_EQ(1, data[0][0].int_value_);
  EXPECT_EQ(2, data[1][0].int_value_);
}

} // namespace sql
} // namespace oceanbase
