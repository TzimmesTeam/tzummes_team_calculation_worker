#include "cashflow/adapters/s3/parquet_source.hpp"

#include <arrow/io/memory.h>
#include <curl/curl.h>
#include <parquet/arrow/reader.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <limits>
#include <numeric>
#include <optional>
#include <unordered_set>

namespace service {
namespace {

constexpr int64_t max_footer_bytes = 16 << 20;
constexpr int64_t max_curves_bytes = 2 << 20;

std::string url_path(std::string_view value, bool keep_slash) {
  constexpr char hex[] = "0123456789ABCDEF";
  std::string result;
  for (const unsigned char ch : value) {
    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
        ch == '-' || ch == '.' || ch == '_' || ch == '~' || (keep_slash && ch == '/')) {
      result += static_cast<char>(ch);
    } else {
      result += '%';
      result += hex[ch >> 4];
      result += hex[ch & 15];
    }
  }
  return result;
}

std::string object_url(const S3Config &config, const ObjectRevision &object) {
  if (!object.uri.starts_with("s3://"))
    throw InputError("invalid S3 URI");
  std::string_view path(object.uri);
  path.remove_prefix(5);
  const auto separator = path.find('/');
  if (separator == std::string_view::npos || separator == 0 || separator + 1 == path.size() ||
      path.substr(0, separator).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.") !=
          std::string_view::npos)
    throw InputError("invalid S3 bucket or key");
  auto url = config.endpoint + "/" + url_path(path, true);
  if (!object.version.empty())
    url += "?versionId=" + url_path(object.version, false);
  return url;
}

std::string_view unquote_etag(std::string_view tag) {
  if (tag.size() >= 2 && tag.front() == '"' && tag.back() == '"')
    return tag.substr(1, tag.size() - 2);
  return tag;
}

struct Response {
  uint8_t *destination;
  size_t capacity;
  size_t copied = 0;
  std::string content_range;
  std::string etag;
  std::string version;
  bool overflow = false;
};

size_t write_response(char *bytes, size_t size, size_t count, void *opaque) {
  auto &response = *static_cast<Response *>(opaque);
  const auto length = size * count;
  if (length > response.capacity - response.copied) {
    response.overflow = true;
    return 0;
  }
  if (length)
    std::memcpy(response.destination + response.copied, bytes, length);
  response.copied += length;
  return length;
}

size_t read_header(char *bytes, size_t size, size_t count, void *opaque) {
  try {
    auto &response = *static_cast<Response *>(opaque);
    const auto length = size * count;
    std::string_view text(bytes, length);
    const auto split = text.find(':');
    if (split != std::string_view::npos) {
      std::string name(text.substr(0, split));
      std::ranges::transform(name, name.begin(),
                             [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
      text.remove_prefix(split + 1);
      const auto first = text.find_first_not_of(" \t\r\n");
      if (first != std::string_view::npos) {
        text = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
        if (name == "content-range")
          response.content_range = text;
        else if (name == "etag")
          response.etag = text;
        else if (name == "x-amz-version-id")
          response.version = text;
      }
    }
    return length;
  } catch (...) {
    return 0;
  }
}

void validate_response(CURLcode result, long status, const Response &response) {
  if (status == 404 || status == 412 || status == 416)
    throw InputError("S3 object or pinned byte range is unavailable (" + std::to_string(status) +
                     ")");
  if (response.overflow && (status == 200 || status == 206))
    throw InputError("S3 response exceeds requested byte range");
  if (result != CURLE_OK || status < 200 || status >= 300)
    throw std::runtime_error("S3 request failed: HTTP " + std::to_string(status) + ", " +
                             curl_easy_strerror(result));
}

class HttpRequest {
public:
  explicit HttpRequest(const S3Config &config)
      : handle_(curl_easy_init(), curl_easy_cleanup),
        credentials_(config.access_key + ":" + config.secret_key),
        sigv4_("aws:amz:" + config.region + ":s3"), token_(config.session_token),
        timeout_(config.timeout_ms) {
    if (!handle_)
      throw std::runtime_error("curl_easy_init failed");
  }

  int64_t get(const std::string &url, const ObjectRevision &object, Response &response,
              const std::string &range, bool head, std::string_view upload = {}) {
    CURL *curl = handle_.get();
    curl_easy_reset(curl);
    curl_slist *headers = nullptr;
    auto append = [&headers](const std::string &value) {
      auto *next = curl_slist_append(headers, value.c_str());
      if (!next) {
        curl_slist_free_all(headers);
        throw std::bad_alloc();
      }
      headers = next;
    };
    append("x-amz-content-sha256: UNSIGNED-PAYLOAD");
    if (!object.etag.empty())
      append("If-Match: \"" + std::string(unquote_etag(object.etag)) + "\"");
    if (!token_.empty())
      append("x-amz-security-token: " + token_);
    const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> guard(headers,
                                                                            curl_slist_free_all);

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_PATH_AS_IS, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_USERPWD, credentials_.c_str());
    curl_easy_setopt(curl, CURLOPT_AWS_SIGV4, sigv4_.c_str());
    curl_easy_setopt(curl, CURLOPT_NOBODY, head ? 1L : 0L);
    if (!upload.empty()) {
      curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
      curl_easy_setopt(curl, CURLOPT_POSTFIELDS, upload.data());
      curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(upload.size()));
    }
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, std::min(timeout_, 5000L));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_);
    if (!range.empty())
      curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_response);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, read_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &response);

    const auto result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    validate_response(result, status, response);
    if (!upload.empty())
      return static_cast<int64_t>(upload.size());
    if ((!head && status != 206) || (head && status != 200))
      throw InputError("S3 did not honor the requested transfer");
    if ((!object.etag.empty() && unquote_etag(response.etag) != unquote_etag(object.etag)) ||
        (!object.version.empty() && object.version != response.version))
      throw InputError("S3 object revision differs from the task");
    curl_off_t length = -1;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
    return length;
  }

private:
  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle_;
  std::string credentials_;
  std::string sigv4_;
  std::string token_;
  long timeout_;
};

void check(const arrow::Status &status) {
  if (!status.ok())
    throw std::runtime_error(status.ToString());
}

template <class T> T get(arrow::Result<T> result) {
  check(result.status());
  return std::move(result).ValueUnsafe();
}

} // namespace

std::string upload_object(const S3Config &config, const std::string &uri, std::string_view data) {
  ObjectRevision object{uri, {}, {}};
  Response response{nullptr, 0, 0, {}, {}, {}};
  HttpRequest(config).get(object_url(config, object), object, response, {}, false, data);
  if (response.version.empty() || response.version == "null")
    throw InputError("S3 output bucket requires versioning");
  return response.version;
}

class S3File final : public arrow::io::RandomAccessFile {
public:
  S3File(const S3Config &config, ObjectRevision object, arrow::MemoryPool *pool,
         std::atomic<uint64_t> &requests, std::atomic<uint64_t> &bytes,
         std::shared_ptr<std::exception_ptr> input_failure = {})
      : object_(std::move(object)), url_(object_url(config, object_)), request_(config),
        pool_(pool), requests_(requests), bytes_(bytes),
        // Shared storage for deferred Arrow errors, not an exception to throw here.
        // NOLINTNEXTLINE(bugprone-throw-keyword-missing)
        input_failure_{std::move(input_failure)} {
    if (object_.size == 0) {
      Response response{nullptr, 0, 0, {}, {}, {}, false};
      ++requests_;
      object_.size = request_.get(url_, object_, response, {}, true);
      if (object_.size < 12 || object_.size > max_curves_bytes)
        throw InputError("invalid curve artifact size");
    }
  }

  arrow::Status Close() override {
    closed_ = true;
    return arrow::Status::OK();
  }
  bool closed() const override { return closed_; }
  arrow::Result<int64_t> Tell() const override { return position_; }
  arrow::Result<int64_t> GetSize() override { return object_.size; }

  arrow::Status Seek(int64_t position) override {
    if (position < 0 || position > object_.size)
      return arrow::Status::Invalid("seek outside S3 object");
    position_ = position;
    return arrow::Status::OK();
  }

  arrow::Result<int64_t> Read(int64_t nbytes, void *out) override {
    ARROW_ASSIGN_OR_RAISE(const auto actual, ReadAt(position_, nbytes, out));
    position_ += actual;
    return actual;
  }

  arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t nbytes) override {
    ARROW_ASSIGN_OR_RAISE(auto result, ReadAt(position_, nbytes));
    position_ += result->size();
    return result;
  }

  arrow::Result<std::shared_ptr<arrow::Buffer>> ReadAt(int64_t position, int64_t nbytes) override {
    if (position < 0 || position > object_.size || nbytes < 0)
      return arrow::Status::Invalid("invalid S3 buffer range");
    int64_t length = std::min(nbytes, object_.size - position);
    ARROW_ASSIGN_OR_RAISE(auto buffer, arrow::AllocateBuffer(length, pool_));
    ARROW_ASSIGN_OR_RAISE(const auto actual, ReadAt(position, length, buffer->mutable_data()));
    if (length != actual)
      return arrow::Status::IOError("short S3 read");
    return std::shared_ptr<arrow::Buffer>(std::move(buffer));
  }

  arrow::Result<int64_t> ReadAt(int64_t position, int64_t nbytes, void *out) override {
    if (closed_ || position < 0 || position > object_.size || nbytes < 0)
      return arrow::Status::Invalid("invalid S3 range");
    const int64_t length = std::min(nbytes, object_.size - position);
    if (length == 0)
      return 0;
    std::lock_guard lock(request_mutex_);
    const auto end = position + length - 1;
    const auto range = std::to_string(position) + "-" + std::to_string(end);
    Response response{
        static_cast<uint8_t *>(out), static_cast<size_t>(length), 0, {}, {}, {}, false};
    ++requests_;
    try {
      request_.get(url_, object_, response, range, false);
      if (response.copied != static_cast<size_t>(length) ||
          response.content_range != "bytes " + range + "/" + std::to_string(object_.size))
        throw InputError("S3 range length or object size differs from the task");
      bytes_ += response.copied;
      return length;
    } catch (const InputError &error) {
      if (input_failure_)
        *input_failure_ = std::current_exception();
      return arrow::Status::Invalid(error.what());
    } catch (const std::exception &error) {
      return arrow::Status::IOError(error.what());
    }
  }

private:
  ObjectRevision object_;
  std::string url_;
  HttpRequest request_;
  arrow::MemoryPool *pool_;
  std::atomic<uint64_t> &requests_;
  std::atomic<uint64_t> &bytes_;
  std::shared_ptr<std::exception_ptr> input_failure_;
  std::mutex request_mutex_;
  bool closed_ = false;
  int64_t position_ = 0;
};

ParquetSource::ParquetSource(S3Config config, int64_t footer_cache_bytes)
    : config_(std::move(config)), cache_limit_(footer_cache_bytes) {}

std::shared_ptr<parquet::FileMetaData> ParquetSource::footer(S3File &file,
                                                             const ObjectRevision &object) {
  const auto size = get(file.GetSize());
  const auto key =
      object.uri + "\n" + object.version + "\n" + object.etag + "\n" + std::to_string(size);
  std::optional<std::promise<std::shared_ptr<parquet::FileMetaData>>> producer;
  std::shared_future<std::shared_ptr<parquet::FileMetaData>> pending;
  {
    std::lock_guard lock(cache_mutex_);
    if (auto found = cache_.find(key); found != cache_.end()) {
      cache_order_.splice(cache_order_.begin(), cache_order_, found->second.position);
      return found->second.metadata;
    }
    if (auto found = pending_.find(key); found != pending_.end()) {
      pending = found->second;
    } else {
      producer.emplace();
      pending_.emplace(key, producer->get_future().share());
    }
  }
  if (!producer)
    return pending.get();

  try {
    auto read = [&file](int64_t start, int64_t length) {
      auto result = file.ReadAt(start, length);
      if (result.status().IsInvalid() || result.status().IsOutOfMemory())
        throw InputError(result.status().ToString());
      return get(std::move(result));
    };
    auto trailer = read(size - 8, 8);
    if (std::memcmp(trailer->data() + 4, "PAR1", 4) != 0)
      throw InputError("invalid parquet trailer");
    uint32_t length = 0;
    for (int i = 3; i >= 0; --i)
      length = (length << 8) | trailer->data()[i];
    if (!length || length > max_footer_bytes || length > size - 12)
      throw InputError("invalid or oversized parquet footer");
    auto buffer = read(size - 8 - length, length);
    auto metadata = parquet::FileMetaData::Make(buffer->data(), static_cast<int64_t>(length));
    if (metadata->size() != length)
      throw InputError("invalid parquet metadata length");

    // Include a conservative allowance for the decoded metadata objects and strings.
    const int64_t weight = length * 4LL;
    std::lock_guard lock(cache_mutex_);
    if (weight <= cache_limit_) {
      while (weight + cache_used_ > cache_limit_) {
        auto old = cache_.find(cache_order_.back());
        cache_used_ -= old->second.size;
        cache_.erase(old);
        cache_order_.pop_back();
      }
      cache_order_.push_front(key);
      try {
        cache_.emplace(key, FooterEntry{metadata, weight, cache_order_.begin()});
      } catch (...) {
        cache_order_.pop_front();
        throw;
      }
      cache_used_ += weight;
    }
    producer->set_value(metadata);
    pending_.erase(key);
    return metadata;
  } catch (...) {
    std::lock_guard lock(cache_mutex_);
    producer->set_exception(std::current_exception());
    pending_.erase(key);
    throw;
  }
}

namespace {
std::vector<int> validated_groups(const Task &task,
                                  const std::shared_ptr<parquet::FileMetaData> &metadata) {
  const auto end = task.first_row_group + task.row_group_count;
  if (end > metadata->num_row_groups())
    throw InputError("row group range exceeds source footer");
  std::vector<int> groups(end - task.first_row_group);
  std::iota(groups.begin(), groups.end(), task.first_row_group);
  auto remaining = task.deal_count;
  for (const auto i : groups) {
    const auto rows = metadata->RowGroup(i)->num_rows();
    if (rows < 0 || rows > remaining)
      throw InputError("declared deal count differs from source footer");
    remaining -= rows;
  }
  if (remaining)
    throw InputError("declared deal count differs from source footer");

  return groups;
}
std::vector<int> project_columns(const std::vector<std::string> &columns,
                                 const std::shared_ptr<parquet::FileMetaData> &metadata) {
  std::unordered_set<std::string> requested(columns.begin(), columns.end());
  std::vector<int> projection;
  for (int i = 0; i < metadata->schema()->num_columns(); ++i) {
    const auto path = metadata->schema()->Column(i)->path();
    const auto name = path->ToDotVector().front();
    if (requested.contains(name))
      projection.push_back(i);
  }
  if (projection.empty())
    throw InputError("no calculation columns in source parquet");

  return projection;
}
} // namespace
DealsReader ParquetSource::open_deals(const Task &task, const std::vector<std::string> &columns,
                                      int64_t batch_size, int64_t prebuffer_limit,
                                      arrow::MemoryPool *pool) {
  auto input_error = std::make_shared<std::exception_ptr>();
  auto file = std::make_shared<S3File>(config_, task.source, pool, requests_, bytes_, input_error);
  try {
    std::shared_ptr<arrow::io::RandomAccessFile> input = file;
    std::shared_ptr<parquet::FileMetaData> metadata;
    if (config_.full_read) {
      // Benchmark control. Use the same revision, projection and group assignment.
      auto bytes = get(file->ReadAt(0, task.source.size));
      input = std::make_shared<arrow::io::BufferReader>(bytes);
    } else {
      metadata = footer(*file, task.source);
    }
    parquet::arrow::FileReaderBuilder builder;
    parquet::ReaderProperties reader_properties(pool);
    reader_properties.enable_buffered_stream();
    reader_properties.set_buffer_size(64LL * 1024);
    check(builder.Open(input, reader_properties, metadata));
    if (!metadata)
      metadata = builder.raw_reader()->metadata();
    const auto groups = validated_groups(task, metadata);
    const auto projection = project_columns(columns, metadata);
    // Let Arrow merge adjacent projected column ranges when their compressed
    // bytes fit in the reserved cache. Large tasks keep streaming by page.
    auto prebuffer_remaining = prebuffer_limit;
    for (const int group : groups) {
      auto row_group = metadata->RowGroup(group);
      for (const int index : projection) {
        const auto bytes = row_group->ColumnChunk(index)->total_compressed_size();
        if (bytes < 0)
          throw InputError("invalid Parquet column chunk size");
        prebuffer_remaining -= std::min(bytes, prebuffer_remaining);
      }
    }

    parquet::ArrowReaderProperties properties(false);
    properties.set_batch_size(batch_size);
    properties.set_pre_buffer(prebuffer_remaining > 0);
    if (prebuffer_remaining > 0) {
      auto cache = arrow::io::CacheOptions::LazyDefaults();
      cache.hole_size_limit = 0;
      cache.range_size_limit = 4 << 20;
      cache.prefetch_limit = 0;
      properties.set_cache_options(cache);
    }
    builder.properties(properties)->memory_pool(pool);
    auto reader = get(builder.Build());
    auto batches = get(reader->GetRecordBatchReader(groups, projection));
    return {std::move(reader), std::move(batches), std::move(input_error)};
  } catch (const parquet::ParquetException &error) {
    if (*input_error)
      std::rethrow_exception(*input_error);
    throw InputError(error.what());
  } catch (...) {
    if (*input_error)
      std::rethrow_exception(*input_error);
    throw;
  }
}

std::shared_ptr<arrow::RecordBatch> DealsReader::next() {
  auto next = batches->Next();
  if (!next.ok()) {
    if (*input_failure)
      std::rethrow_exception(*input_failure);
    if (next.status().IsOutOfMemory() || next.status().IsInvalid())
      throw InputError(next.status().ToString());
  }
  return get(std::move(next));
}

std::shared_ptr<arrow::Table> ParquetSource::read_curves(const ObjectRevision &object,
                                                         arrow::MemoryPool *pool) {
  auto input_error = std::make_shared<std::exception_ptr>();
  auto file = std::make_shared<S3File>(config_, object, pool, requests_, bytes_, input_error);
  try {
    auto metadata = footer(*file, object);
    if (metadata->num_rows() != 133)
      throw InputError("curve artifact must contain 133 rows");
    auto reader = get(parquet::arrow::OpenFile(file, pool));
    return get(reader->ReadTable());
  } catch (...) {
    if (*input_error)
      std::rethrow_exception(*input_error);
    throw;
  }
}

uint64_t ParquetSource::requests() const { return requests_.load(); }
uint64_t ParquetSource::bytes() const { return bytes_.load(); }

} // namespace service
