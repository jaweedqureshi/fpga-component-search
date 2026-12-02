#include "demo_dataset.h"
#include "dma_contract.h"
#include "record_codec.hpp"

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fcntl.h>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <unordered_map>
#include <vector>

namespace {

using Json = nlohmann::json;
constexpr std::size_t kMaxHttpBodyBytes = 1024 * 1024;
constexpr std::uint32_t kDefaultBatchSize = 256;
constexpr std::uint32_t kDefaultDmaLatency = 8;
constexpr std::size_t kDefaultFifoCapacity = 64;
constexpr std::size_t kDefaultCoalesceBatchCap = 8;
constexpr std::size_t kDefaultSearchQueueCap = 256;
constexpr std::uint32_t kDefaultCoalesceWindowMs = 3;
constexpr std::size_t kMaxWorkerResponseBytes = 128 * 1024 * 1024;

volatile std::sig_atomic_t shutdown_requested = 0;

struct HttpRequest {
    std::string method;
    std::string path;
    std::map<std::string, std::string> headers;
    std::string body;
};

struct HttpResponse {
    int status = 200;
    Json body;
};

struct ServerOptions {
    std::uint16_t port = 8080;
    std::string worker8 = "build/obj_dir/demo8/Vmulti_lane_engine";
    std::string worker16 = "build/obj_dir/demo16/Vmulti_lane_engine";
    std::size_t coalesce_batch_cap = kDefaultCoalesceBatchCap;
    std::size_t search_queue_cap = kDefaultSearchQueueCap;
    std::uint32_t coalesce_window_ms = kDefaultCoalesceWindowMs;
};

struct SearchJob {
    std::shared_ptr<const phase1::demo::DemoDataset> dataset;
    phase1::Query query;
    phase1::dma::SearchMode mode = phase1::dma::SearchMode::FullSweep;
    std::string selection_reason;
    std::string query_id;
    std::string dedupe_key;
    std::size_t lanes = 8;
    std::uint32_t batch_size = kDefaultBatchSize;
    std::uint32_t dma_latency = kDefaultDmaLatency;
    std::size_t fifo_capacity = kDefaultFifoCapacity;
    std::uint32_t scan_records = 0;
    bool include_matches = true;
    std::chrono::steady_clock::time_point queued_at;
    double queue_wait_ms = 0;
    std::promise<HttpResponse> response;
};

void handle_signal(int) {
    shutdown_requested = 1;
}

std::string lower(std::string value) {
    for (auto& ch : value) {
        ch = static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::string receive_http_request(int client) {
    std::string data;
    char buffer[8192];
    std::size_t total_needed = 0;
    while (true) {
        const auto count = ::recv(client, buffer, sizeof(buffer), 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            throw std::runtime_error("connection closed before request completed");
        }
        data.append(buffer, static_cast<std::size_t>(count));

        const auto header_end = data.find("\r\n\r\n");
        if (header_end != std::string::npos) {
            const auto first_line_end = data.find("\r\n");
            if (first_line_end == std::string::npos ||
                first_line_end > header_end) {
                throw std::runtime_error("malformed HTTP request line");
            }
            std::istringstream headers(
                data.substr(first_line_end + 2,
                            header_end - first_line_end - 2));
            std::string line;
            std::size_t content_length = 0;
            while (std::getline(headers, line)) {
                const auto colon = line.find(':');
                if (colon == std::string::npos) {
                    continue;
                }
                const auto key = lower(trim(line.substr(0, colon)));
                const auto value = trim(line.substr(colon + 1));
                if (key == "transfer-encoding") {
                    throw std::runtime_error(
                        "chunked transfer encoding is not supported");
                }
                if (key == "content-length") {
                    std::size_t parsed = 0;
                    const auto length = std::stoull(value, &parsed, 10);
                    if (parsed != value.size() ||
                        length > kMaxHttpBodyBytes) {
                        throw std::runtime_error("invalid Content-Length");
                    }
                    content_length = static_cast<std::size_t>(length);
                }
            }
            total_needed = header_end + 4 + content_length;
            if (data.size() >= total_needed) {
                return data.substr(0, total_needed);
            }
        }
        if (data.size() > kMaxHttpBodyBytes + 16384) {
            throw std::runtime_error("HTTP request exceeds the size limit");
        }
    }
}

HttpRequest parse_http_request(const std::string& raw) {
    const auto header_end = raw.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        throw std::runtime_error("malformed HTTP headers");
    }
    const auto line_end = raw.find("\r\n");
    std::istringstream request_line(raw.substr(0, line_end));
    std::string version;
    HttpRequest request;
    if (!(request_line >> request.method >> request.path >> version) ||
        version.rfind("HTTP/", 0) != 0) {
        throw std::runtime_error("malformed HTTP request line");
    }
    const auto query_start = request.path.find('?');
    if (query_start != std::string::npos) {
        request.path.erase(query_start);
    }
    std::istringstream headers(
        raw.substr(line_end + 2, header_end - line_end - 2));
    std::string line;
    while (std::getline(headers, line)) {
        const auto colon = line.find(':');
        if (colon != std::string::npos) {
            request.headers[lower(trim(line.substr(0, colon)))] =
                trim(line.substr(colon + 1));
        }
    }
    request.body = raw.substr(header_end + 4);
    return request;
}

void send_all(int socket_fd, const std::string& bytes) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
#ifdef MSG_NOSIGNAL
        const auto count = ::send(socket_fd, bytes.data() + sent,
                                  bytes.size() - sent, MSG_NOSIGNAL);
#else
        const auto count = ::send(socket_fd, bytes.data() + sent,
                                  bytes.size() - sent, 0);
#endif
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return;
        }
        sent += static_cast<std::size_t>(count);
    }
}

const char* reason_phrase(int status) {
    switch (status) {
        case 200:
            return "OK";
        case 400:
            return "Bad Request";
        case 404:
            return "Not Found";
        case 409:
            return "Conflict";
        case 413:
            return "Payload Too Large";
        case 500:
            return "Internal Server Error";
        case 503:
            return "Service Unavailable";
        default:
            return "Error";
    }
}

void send_response(int client, const HttpResponse& response) {
    const auto body = response.body.dump();
    std::ostringstream header;
    header << "HTTP/1.1 " << response.status << ' '
           << reason_phrase(response.status) << "\r\n"
           << "Content-Type: application/json\r\n"
           << "Content-Length: " << body.size() << "\r\n"
           << "Connection: close\r\n\r\n";
    send_all(client, header.str() + body);
}

std::uint64_t parse_hex_value(const std::string& text,
                              const std::string& field,
                              std::size_t max_digits) {
    auto digits = text;
    if (digits.rfind("0x", 0) == 0 || digits.rfind("0X", 0) == 0) {
        digits.erase(0, 2);
    }
    if (digits.empty() || digits.size() > max_digits) {
        throw std::runtime_error(field + " has an invalid hexadecimal width");
    }
    if (!std::all_of(digits.begin(), digits.end(), [](unsigned char digit) {
            return std::isxdigit(digit) != 0;
        })) {
        throw std::runtime_error(field + " must be hexadecimal");
    }
    std::size_t parsed = 0;
    const auto number = std::stoull(digits, &parsed, 16);
    if (parsed != digits.size()) {
        throw std::runtime_error(field + " must be hexadecimal");
    }
    return number;
}

std::vector<std::uint8_t> parse_little_hex_bytes(
    std::string text, std::size_t byte_count, const std::string& field) {
    if (text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0) {
        text.erase(0, 2);
    }
    if (text.size() > byte_count * 2) {
        throw std::runtime_error(field + " exceeds its maximum bit width");
    }
    if (text.size() % 2 != 0) {
        text.insert(text.begin(), '0');
    }
    std::vector<std::uint8_t> result(byte_count, 0);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const auto source = text.size() - i - 2;
        result[i / 2] = static_cast<std::uint8_t>(
            parse_hex_value(text.substr(source, 2), field, 2));
    }
    return result;
}

std::array<std::uint8_t, 14> parse_mpn_mask(const std::string& text) {
    auto digits = text;
    if (digits.rfind("0x", 0) == 0 || digits.rfind("0X", 0) == 0) {
        digits.erase(0, 2);
    }
    if (digits.size() > 28) {
        throw std::runtime_error("mpn_mask exceeds 112 bits");
    }
    if (digits.size() % 2 != 0) {
        digits.insert(digits.begin(), '0');
    }
    std::array<std::uint8_t, 14> result{};
    const auto byte_count = digits.size() / 2;
    for (std::size_t i = 0; i < byte_count; ++i) {
        result[13 - i] = static_cast<std::uint8_t>(
            parse_hex_value(digits.substr(i * 2, 2), "mpn_mask", 2));
    }
    return result;
}

std::uint64_t parse_unsigned(const Json& value, const std::string& field,
                             std::uint64_t maximum) {
    std::uint64_t number = 0;
    if (value.is_number_unsigned()) {
        number = value.get<std::uint64_t>();
    } else if (value.is_number_integer()) {
        const auto signed_number = value.get<std::int64_t>();
        if (signed_number < 0) {
            throw std::runtime_error(field + " cannot be negative");
        }
        number = static_cast<std::uint64_t>(signed_number);
    } else {
        throw std::runtime_error(field + " must be an integer");
    }
    if (number > maximum) {
        throw std::runtime_error(field + " exceeds its allowed range");
    }
    return number;
}

double parse_threshold(const Json& value, const std::string& field) {
    if (!value.is_number()) {
        throw std::runtime_error(field + " must be a JSON number");
    }
    const auto number = value.get<double>();
    if (!std::isfinite(number)) {
        throw std::runtime_error(field + " must be finite");
    }
    return number;
}

std::array<std::uint8_t, 14> parse_mpn(const std::string& value) {
    if (value.size() > 14) {
        throw std::runtime_error("mpn must contain at most 14 ASCII bytes");
    }
    std::array<std::uint8_t, 14> result{};
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto byte = static_cast<unsigned char>(value[i]);
        if (byte > 0x7f) {
            throw std::runtime_error("mpn must contain ASCII only");
        }
        result[13 - i] = byte;
    }
    return result;
}

phase1::Query translate_query(const Json& request, std::uint64_t query_id) {
    if (request.contains("approach")) {
        throw std::runtime_error(
            "approach is selected automatically and cannot be specified");
    }
    if (request.contains("queries")) {
        throw std::runtime_error(
            "POST /v1/search accepts one query per request");
    }
    phase1::Query query;
    query.query_id = "HTTP-" + std::to_string(query_id);
    query.description = "Local HTTP demo search";
    query.category_en = false;
    query.sku_en = false;
    query.supplier_en = false;
    query.sku_mask = 0;
    query.param_en.fill(false);
    query.dual_hit_en = false;
    query.mpn_mask.fill(0);
    query.flags_mask.fill(0);

    if (request.contains("category_id")) {
        query.category_en = true;
        query.category_query = static_cast<std::uint16_t>(parse_unsigned(
            request.at("category_id"), "category_id",
            std::numeric_limits<std::uint16_t>::max()));
    }
    if (request.contains("min_price") || request.contains("max_price")) {
        query.param_en[0] = true;
        query.param_min[0] =
            request.contains("min_price")
                ? parse_threshold(request.at("min_price"), "min_price")
                : -std::numeric_limits<double>::infinity();
        query.param_max[0] =
            request.contains("max_price")
                ? parse_threshold(request.at("max_price"), "max_price")
                : std::numeric_limits<double>::infinity();
    }
    if (request.contains("mpn")) {
        query.mpn_query = parse_mpn(request.at("mpn").get<std::string>());
        if (request.contains("mpn_mask")) {
            query.mpn_mask = parse_mpn_mask(
                request.at("mpn_mask").get<std::string>());
        } else {
            const auto& mpn = request.at("mpn").get_ref<const std::string&>();
            for (std::size_t i = 0; i < mpn.size(); ++i) {
                query.mpn_mask[13 - i] = 0xFF;
            }
        }
    } else if (request.contains("mpn_mask")) {
        throw std::runtime_error("mpn_mask requires an mpn query string");
    }
    if (request.contains("sku_prefix")) {
        if (request.contains("sku_query") || request.contains("sku_mask")) {
            throw std::runtime_error(
                "sku_prefix cannot be combined with sku_query or sku_mask");
        }
        if (!request.at("sku_prefix").is_string()) {
            throw std::runtime_error("sku_prefix must be a hexadecimal string");
        }
        const auto prefix = request.at("sku_prefix").get<std::string>();
        if (prefix.empty() || prefix.size() > 8 ||
            !std::all_of(prefix.begin(), prefix.end(),
                         [](unsigned char digit) {
                             return std::isxdigit(digit) != 0;
                         })) {
            throw std::runtime_error(
                "sku_prefix must contain 1 to 8 hex digits");
        }
        const auto shift =
            static_cast<unsigned int>((8 - prefix.size()) * 4);
        const auto pattern =
            static_cast<std::uint32_t>(
                parse_hex_value(prefix, "sku_prefix", 8)
                << shift);
        query.sku_query = pattern;
        query.sku_mask =
            std::numeric_limits<std::uint32_t>::max() << shift;
        query.sku_en = true;
    }
    if (request.contains("sku_query")) {
        const auto& value = request.at("sku_query");
        if (value.is_string()) {
            query.sku_query = static_cast<std::uint32_t>(
                parse_hex_value(value.get<std::string>(), "sku_query", 8));
        } else {
            query.sku_query = static_cast<std::uint32_t>(parse_unsigned(
                value, "sku_query",
                std::numeric_limits<std::uint32_t>::max()));
        }
        if (request.contains("sku_mask")) {
            const auto& mask = request.at("sku_mask");
            if (mask.is_string()) {
                query.sku_mask = static_cast<std::uint32_t>(
                    parse_hex_value(mask.get<std::string>(), "sku_mask", 8));
            } else {
                query.sku_mask = static_cast<std::uint32_t>(parse_unsigned(
                    mask, "sku_mask",
                    std::numeric_limits<std::uint32_t>::max()));
            }
        } else {
            query.sku_mask = std::numeric_limits<std::uint32_t>::max();
        }
        query.sku_en = true;
    } else if (request.contains("sku_mask")) {
        throw std::runtime_error("sku_mask requires sku_query");
    }
    if (request.contains("supplier_id")) {
        query.supplier_query = static_cast<std::uint16_t>(parse_unsigned(
            request.at("supplier_id"), "supplier_id",
            std::numeric_limits<std::uint16_t>::max()));
        query.supplier_en = true;
    }
    if (request.contains("flags_value")) {
        const auto bytes = parse_little_hex_bytes(
            request.at("flags_value").get<std::string>(), 18, "flags_value");
        std::copy(bytes.begin(), bytes.end(), query.flags_value.begin());
        if (!request.contains("flags_mask")) {
            query.flags_mask.fill(0xFF);
        }
    }
    if (request.contains("flags_mask")) {
        const auto bytes = parse_little_hex_bytes(
            request.at("flags_mask").get<std::string>(), 18, "flags_mask");
        std::copy(bytes.begin(), bytes.end(), query.flags_mask.begin());
    }
    return query;
}

const char* approach_name(phase1::dma::SearchMode mode) {
    switch (mode) {
        case phase1::dma::SearchMode::FullSweep:
            return "A";
        case phase1::dma::SearchMode::MicroBatch:
            return "B";
        case phase1::dma::SearchMode::CategorySlice:
            return "C";
    }
    return "?";
}

std::filesystem::path resolve_data_path(const std::string& relative_path) {
    const std::filesystem::path requested(relative_path);
    if (requested.is_absolute()) {
        throw std::runtime_error("dataset path must be relative to the workspace");
    }
    std::error_code error;
    const auto data_root =
        std::filesystem::weakly_canonical("data", error);
    if (error) {
        throw std::runtime_error("cannot resolve workspace data directory");
    }
    const auto resolved =
        std::filesystem::weakly_canonical(requested, error);
    if (error || !std::filesystem::is_regular_file(resolved)) {
        throw std::runtime_error("dataset file does not exist: " +
                                 relative_path);
    }
    const auto relative = resolved.lexically_relative(data_root);
    if (relative.empty() || relative.native().rfind("..", 0) == 0) {
        throw std::runtime_error("dataset path must be inside the data directory");
    }
    return resolved;
}

Json pack_query(const phase1::Query& query) {
    Json min_bits = Json::array();
    Json max_bits = Json::array();
    for (std::size_t i = 0; i < query.param_min.size(); ++i) {
        min_bits.push_back(phase1::double_to_bits(query.param_min[i]));
        max_bits.push_back(phase1::double_to_bits(query.param_max[i]));
    }
    return {{"query_id", query.query_id},
            {"category_en", query.category_en},
            {"category_query", query.category_query},
            {"mpn_query", query.mpn_query},
            {"mpn_mask", query.mpn_mask},
            {"param_en", query.param_en},
            {"param_min_bits", std::move(min_bits)},
            {"param_max_bits", std::move(max_bits)},
            {"sku_en", query.sku_en},
            {"sku_query", query.sku_query},
            {"sku_mask", query.sku_mask},
            {"flags_value", query.flags_value},
            {"flags_mask", query.flags_mask},
            {"supplier_en", query.supplier_en},
            {"supplier_query", query.supplier_query},
            {"dual_hit_en", query.dual_hit_en}};
}

std::string encode_packed_record(const phase1::PackedRecord& packed) {
    constexpr char digits[] = "0123456789abcdef";
    std::string encoded;
    encoded.resize(packed.size() * 2);
    for (std::size_t i = 0; i < packed.size(); ++i) {
        encoded[i * 2] = digits[packed[i] >> 4];
        encoded[i * 2 + 1] = digits[packed[i] & 0x0F];
    }
    return encoded;
}

std::string encode_bytes_hex(const std::uint8_t* bytes, std::size_t count) {
    constexpr char digits[] = "0123456789abcdef";
    std::string encoded;
    encoded.reserve(count * 2);
    for (std::size_t i = count; i > 0; --i) {
        encoded.push_back(digits[bytes[i - 1] >> 4]);
        encoded.push_back(digits[bytes[i - 1] & 0x0F]);
    }
    return encoded;
}

struct WorkerQuery {
    phase1::Query query;
    phase1::dma::SearchMode mode = phase1::dma::SearchMode::FullSweep;
    std::uint32_t batch_size = kDefaultBatchSize;
    bool include_matches = false;
};

Json make_worker_request(const phase1::demo::DemoDataset& dataset,
                         const std::vector<WorkerQuery>& queries,
                         std::uint32_t load_batch_size,
                         std::uint32_t dma_latency,
                         std::size_t fifo_capacity, std::size_t lanes) {
    Json rows = Json::array();
    for (const auto& record : dataset.records()) {
        rows.push_back({{"record_id", record.record_id},
                        {"packed",
                         encode_packed_record(phase1::pack_record(record))}});
    }
    Json encoded_queries = Json::array();
    for (const auto& entry : queries) {
        encoded_queries.push_back(
            {{"query", pack_query(entry.query)},
             {"mode", static_cast<std::uint8_t>(entry.mode)},
             {"batch_size", entry.batch_size},
             {"include_matches", entry.include_matches}});
    }
    return {{"records", std::move(rows)},
            {"queries", std::move(encoded_queries)},
            {"load_batch_size", load_batch_size},
            {"dma_latency", dma_latency},
            {"hit_fifo_capacity", fifo_capacity},
            {"lanes", lanes}};
}

void write_pipe(int fd, const std::string& payload) {
    std::size_t written = 0;
    while (written < payload.size()) {
        const auto count = ::write(fd, payload.data() + written,
                                   payload.size() - written);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            throw std::runtime_error("failed to send request to DMA worker");
        }
        written += static_cast<std::size_t>(count);
    }
}

Json run_worker(const std::string& worker_path, const Json& request) {
    int input_pipe[2];
    int output_pipe[2];
    if (::pipe(input_pipe) != 0) {
        throw std::runtime_error("failed to create DMA worker pipes");
    }
    if (::pipe(output_pipe) != 0) {
        ::close(input_pipe[0]);
        ::close(input_pipe[1]);
        throw std::runtime_error("failed to create DMA worker pipes");
    }
    const auto child = ::fork();
    if (child < 0) {
        ::close(input_pipe[0]);
        ::close(input_pipe[1]);
        ::close(output_pipe[0]);
        ::close(output_pipe[1]);
        throw std::runtime_error("failed to start DMA worker");
    }
    if (child == 0) {
        if (::dup2(input_pipe[0], STDIN_FILENO) < 0 ||
            ::dup2(output_pipe[1], STDOUT_FILENO) < 0) {
            _exit(126);
        }
        ::close(input_pipe[0]);
        ::close(input_pipe[1]);
        ::close(output_pipe[0]);
        ::close(output_pipe[1]);
        ::execl(worker_path.c_str(), worker_path.c_str(),
                static_cast<char*>(nullptr));
        _exit(127);
    }

    ::close(input_pipe[0]);
    ::close(output_pipe[1]);
    try {
        auto payload = request.dump();
        payload.push_back('\n');
        write_pipe(input_pipe[1], payload);
    } catch (...) {
        ::close(input_pipe[1]);
        ::close(output_pipe[0]);
        ::kill(child, SIGTERM);
        int status = 0;
        ::waitpid(child, &status, 0);
        throw;
    }
    ::close(input_pipe[1]);

    std::string output;
    char buffer[8192];
    while (true) {
        const auto count = ::read(output_pipe[0], buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0) {
            ::close(output_pipe[0]);
            ::kill(child, SIGTERM);
            int status = 0;
            ::waitpid(child, &status, 0);
            throw std::runtime_error("failed to read DMA worker response");
        }
        if (count <= 0) {
            break;
        }
        output.append(buffer, static_cast<std::size_t>(count));
        if (output.size() > kMaxWorkerResponseBytes) {
            ::close(output_pipe[0]);
            ::kill(child, SIGTERM);
            int status = 0;
            ::waitpid(child, &status, 0);
            throw std::runtime_error("DMA worker response exceeded the size limit");
        }
    }
    ::close(output_pipe[0]);
    int status = 0;
    pid_t waited = -1;
    do {
        waited = ::waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited < 0) {
        throw std::runtime_error("failed waiting for DMA worker");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        throw std::runtime_error("DMA worker failed; inspect server stderr");
    }
    return Json::parse(output);
}

std::string mpn_text(const std::array<std::uint8_t, 14>& mpn) {
    std::string value;
    for (std::size_t i = mpn.size(); i > 0 && mpn[i - 1] != 0; --i) {
        value.push_back(static_cast<char>(mpn[i - 1]));
    }
    return value;
}

Json parameter_json(double value) {
    if (std::isfinite(value)) {
        return value;
    }
    std::ostringstream encoded;
    encoded << "bits:" << std::hex << std::setw(16) << std::setfill('0')
            << phase1::double_to_bits(value);
    return encoded.str();
}

std::uint32_t get_bounded_u32(const Json& body, const char* field,
                              std::uint32_t fallback,
                              std::uint32_t maximum) {
    if (!body.contains(field)) {
        return fallback;
    }
    return static_cast<std::uint32_t>(
        parse_unsigned(body.at(field), field, maximum));
}

HttpResponse handle_load(
    const Json& body,
    std::shared_ptr<const phase1::demo::DemoDataset>& dataset,
    std::mutex& dataset_mutex) {
    const auto started = std::chrono::steady_clock::now();
    const auto source = body.at("source").get<std::string>();
    auto new_dataset = std::make_shared<phase1::demo::DemoDataset>();
    if (source == "csv" || source == "json") {
        const auto path =
            resolve_data_path(body.at("path").get<std::string>());
        const auto extension = path.extension().string();
        if ((source == "csv" && extension != ".csv") ||
            (source == "json" && extension != ".json")) {
            throw std::runtime_error("source does not match the dataset extension");
        }
        new_dataset->load_file(path.string());
    } else if (source == "generate") {
        const auto count = static_cast<std::size_t>(parse_unsigned(
            body.at("count"), "count",
            phase1::dma::kEngineMemoryDepth));
        const auto seed = body.contains("seed_path")
                              ? body.at("seed_path").get<std::string>()
                              : "data/records_components.csv";
        new_dataset->generate(count, resolve_data_path(seed).string());
    } else {
        throw std::runtime_error("source must be csv, json, or generate");
    }
    {
        std::lock_guard<std::mutex> lock(dataset_mutex);
        dataset = new_dataset;
    }
    const auto elapsed_ms =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started)
            .count();
    Json categories = Json::array();
    for (const auto& [category_id, slice] : new_dataset->category_slices()) {
        categories.push_back({{"category_id", category_id},
                              {"start", slice.start},
                              {"end", slice.end}});
    }
    std::cout << "Loaded " << new_dataset->records().size()
              << " records across " << categories.size()
              << " indexed categories in " << elapsed_ms << " ms\n";
    return {200,
            {{"loaded", true},
             {"record_count", new_dataset->records().size()},
             {"record_width_bits", 512},
             {"category_count", categories.size()},
             {"load_duration_ms", elapsed_ms},
             {"categories", std::move(categories)}}};
}

std::shared_ptr<SearchJob> prepare_search(
    const Json& body,
    std::shared_ptr<const phase1::demo::DemoDataset> dataset,
    std::uint64_t query_id) {
    if (!dataset || !dataset->loaded()) {
        throw std::runtime_error("load a dataset before searching");
    }
    const auto lanes = static_cast<std::size_t>(
        get_bounded_u32(body, "lanes", 8, 16));
    if (lanes != 8 && lanes != 16) {
        throw std::runtime_error("lanes must be 8 or 16");
    }
    const auto batch_size =
        get_bounded_u32(body, "batch_size", kDefaultBatchSize,
                        phase1::dma::kEngineMemoryDepth);
    if (batch_size == 0) {
        throw std::runtime_error("batch_size must be greater than zero");
    }
    const auto dma_latency =
        get_bounded_u32(body, "dma_latency", kDefaultDmaLatency, 1000000);
    const auto fifo_capacity = static_cast<std::size_t>(
        get_bounded_u32(body, "hit_fifo_capacity",
                        static_cast<std::uint32_t>(
                            std::max<std::size_t>(kDefaultFifoCapacity, lanes)),
                        1000000));
    if (fifo_capacity < lanes) {
        throw std::runtime_error(
            "hit_fifo_capacity must be at least the requested lane count");
    }
    bool include_matches = true;
    if (body.contains("include_matches")) {
        if (!body.at("include_matches").is_boolean()) {
            throw std::runtime_error("include_matches must be a boolean");
        }
        include_matches = body.at("include_matches").get<bool>();
    }

    auto query = translate_query(body, query_id);
    phase1::dma::SearchMode mode;
    std::string reason;
    std::uint32_t scan_records =
        static_cast<std::uint32_t>(dataset->records().size());
    if (query.category_en &&
        dataset->category_slice(query.category_query) != nullptr) {
        mode = phase1::dma::SearchMode::CategorySlice;
        const auto* slice = dataset->category_slice(query.category_query);
        scan_records = slice->end - slice->start;
        reason = "category_id matches an indexed contiguous category slice";
    } else if (batch_size < dataset->records().size()) {
        mode = phase1::dma::SearchMode::MicroBatch;
        reason = query.category_en
                     ? "category_id is not indexed; use configured DMA batches"
                     : "batch_size is smaller than the dataset";
    } else {
        mode = phase1::dma::SearchMode::FullSweep;
        reason = query.category_en
                     ? "category_id is not indexed; scan the dataset with its exact filter"
                     : "dataset fits in one configured batch";
    }
    if (body.contains("sku_prefix") || body.contains("sku_mask")) {
        reason += "; SKU pattern and mask are compared in the RTL";
    }

    Json canonical_query = pack_query(query);
    canonical_query["query_id"] = "";
    auto job = std::make_shared<SearchJob>();
    job->dataset = std::move(dataset);
    job->query = std::move(query);
    job->mode = mode;
    job->selection_reason = std::move(reason);
    job->query_id = "HTTP-" + std::to_string(query_id);
    job->lanes = lanes;
    job->batch_size = batch_size;
    job->dma_latency = dma_latency;
    job->fifo_capacity = fifo_capacity;
    job->scan_records = scan_records;
    job->include_matches = include_matches;
    job->dedupe_key = canonical_query.dump() + "|" +
                      std::to_string(static_cast<unsigned int>(mode)) + "|" +
                      std::to_string(batch_size);
    return job;
}

HttpResponse make_search_response(const SearchJob& job,
                                  const Json& worker_result,
                                  std::size_t coalesced_batch_size,
                                  std::size_t unique_query_count,
                                  bool scan_reused,
                                  double queue_wait_ms) {
    if (!worker_result.at("golden_model_match").get<bool>()) {
        return {500,
                {{"error", worker_result.value(
                              "error", std::string("golden-model mismatch"))},
                 {"worker_result", worker_result}}};
    }
    Json matches = Json::array();
    Json indices = Json::array();
    if (job.include_matches) {
        for (const auto& hit : worker_result.at("hits")) {
            const auto index = hit.at("index").get<std::size_t>();
            if (index >= job.dataset->records().size()) {
                throw std::runtime_error(
                    "worker returned an invalid record index");
            }
            const auto& record = job.dataset->records()[index];
            indices.push_back(index);
            Json params = Json::array();
            for (const auto value : record.params) {
                params.push_back(parameter_json(value));
            }
            matches.push_back(
                {{"index", index},
                 {"record_id", record.record_id},
                 {"lane", hit.at("lane")},
                 {"batch_index", hit.at("batch_index")},
                 {"mpn", mpn_text(record.mpn)},
                 {"sku", record.sku},
                 {"category_id", record.category_id},
                 {"supplier_id", record.supplier_id},
                 {"flags_hex",
                  encode_bytes_hex(record.flags.data(), record.flags.size())},
                 {"params", std::move(params)}});
        }
    }
    return {200,
            {{"query_id", job.query_id},
             {"matches", std::move(matches)},
             {"matching_indices", std::move(indices)},
             {"matches_included", job.include_matches},
             {"selected_approach", approach_name(job.mode)},
             {"selection_reason", job.selection_reason},
             {"golden_model_match", true},
             {"hit_set_mismatches", 0},
             {"telemetry",
              {{"lanes", job.lanes},
               {"total_records", job.dataset->records().size()},
               {"scan_records", job.scan_records},
               {"records_scanned", scan_reused ? 0 : job.scan_records},
               {"hit_count", worker_result.at("hit_count")},
               {"scan_reused", scan_reused},
               {"coalesced_batch_size", coalesced_batch_size},
               {"coalesced_unique_queries", unique_query_count},
               {"coalesced_identical_query",
                unique_query_count < coalesced_batch_size},
               {"queue_wait_ms", queue_wait_ms},
               {"batches_completed", worker_result.at("batches_completed")},
               {"active_cycles", worker_result.at("active_cycles")},
               {"compute_cycles", worker_result.at("compute_cycles")},
               {"dma_transfer_cycles",
                worker_result.at("dma_transfer_cycles")},
               {"dma_stall_cycles", worker_result.at("dma_stall_cycles")},
               {"wall_cycles", worker_result.at("wall_cycles")},
               {"hit_fifo_high_watermark",
                worker_result.at("fifo_high_watermark")},
               {"record_load", worker_result.at("record_load")}}}}};
}

class SearchCoalescer {
public:
    SearchCoalescer(const ServerOptions& options) : options_(options) {
        worker_threads_.emplace_back(&SearchCoalescer::run, this);
        worker_threads_.emplace_back(&SearchCoalescer::run, this);
    }

    ~SearchCoalescer() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        changed_.notify_all();
        for (auto& worker : worker_threads_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    HttpResponse submit(const std::shared_ptr<SearchJob>& job) {
        auto future = job->response.get_future();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) {
                return {503, {{"error", "search queue is shutting down"}}};
            }
            if (queue_.size() >= options_.search_queue_cap) {
                return {503, {{"error", "search queue is full"}}};
            }
            job->queued_at = std::chrono::steady_clock::now();
            queue_.push_back(job);
        }
        changed_.notify_all();
        return future.get();
    }

private:
    static bool compatible(const SearchJob& left, const SearchJob& right) {
        return left.dataset == right.dataset && left.lanes == right.lanes &&
               left.dma_latency == right.dma_latency &&
               left.fifo_capacity == right.fifo_capacity;
    }

    std::size_t compatible_count(const SearchJob& first) const {
        return static_cast<std::size_t>(std::count_if(
            queue_.begin(), queue_.end(), [&first](const auto& job) {
                return compatible(first, *job);
            }));
    }

    void run() {
        while (true) {
            std::vector<std::shared_ptr<SearchJob>> batch;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                changed_.wait(lock,
                              [this] { return stopping_ || !queue_.empty(); });
                if (queue_.empty() && stopping_) {
                    return;
                }
                const auto first = queue_.front();
                queue_.pop_front();
                const auto deadline =
                    std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(options_.coalesce_window_ms);
                changed_.wait_until(lock, deadline, [this, &first] {
                    return stopping_ ||
                           compatible_count(*first) + 1 >=
                               options_.coalesce_batch_cap;
                });
                batch.push_back(first);
                for (auto current = queue_.begin();
                     current != queue_.end() &&
                     batch.size() < options_.coalesce_batch_cap;) {
                    if (compatible(*first, **current)) {
                        batch.push_back(*current);
                        current = queue_.erase(current);
                    } else {
                        ++current;
                    }
                }
                const auto dispatched_at = std::chrono::steady_clock::now();
                for (const auto& job : batch) {
                    job->queue_wait_ms =
                        std::chrono::duration<double, std::milli>(
                            dispatched_at - job->queued_at)
                            .count();
                }
            }
            process(batch);
        }
    }

    void process(const std::vector<std::shared_ptr<SearchJob>>& batch) {
        try {
            std::vector<WorkerQuery> queries;
            std::vector<std::size_t> result_indices;
            std::vector<std::size_t> first_request_indices;
            std::unordered_map<std::string, std::size_t> unique_by_key;
            for (std::size_t request_index = 0;
                 request_index < batch.size(); ++request_index) {
                const auto& job = batch[request_index];
                const auto found = unique_by_key.find(job->dedupe_key);
                if (found != unique_by_key.end()) {
                    queries[found->second].include_matches =
                        queries[found->second].include_matches ||
                        job->include_matches;
                    result_indices.push_back(found->second);
                    continue;
                }
                const auto index = queries.size();
                unique_by_key.emplace(job->dedupe_key, index);
                queries.push_back(
                    {job->query, job->mode, job->batch_size,
                     job->include_matches});
                result_indices.push_back(index);
                first_request_indices.push_back(request_index);
            }
            const auto& first = *batch.front();
            const auto worker_request = make_worker_request(
                *first.dataset, queries, first.batch_size, first.dma_latency,
                first.fifo_capacity, first.lanes);
            const auto worker_path =
                std::filesystem::absolute(first.lanes == 8
                                               ? options_.worker8
                                               : options_.worker16)
                    .string();
            const auto response = run_worker(worker_path, worker_request);
            const auto& worker_results = response.at("results");
            if (!worker_results.is_array() ||
                worker_results.size() != queries.size()) {
                throw std::runtime_error(
                    "worker returned an invalid result batch");
            }
            for (std::size_t i = 0; i < batch.size(); ++i) {
                batch[i]->response.set_value(make_search_response(
                    *batch[i], worker_results.at(result_indices[i]),
                    batch.size(), queries.size(),
                    first_request_indices[result_indices[i]] != i,
                    batch[i]->queue_wait_ms));
            }
        } catch (const std::exception& error) {
            for (const auto& job : batch) {
                try {
                    job->response.set_value(
                        {500, {{"error", error.what()}}});
                } catch (const std::future_error&) {
                }
            }
        }
    }

    const ServerOptions& options_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::shared_ptr<SearchJob>> queue_;
    bool stopping_ = false;
    std::vector<std::thread> worker_threads_;
};

HttpResponse handle_request(
    const HttpRequest& request,
    std::shared_ptr<const phase1::demo::DemoDataset>& dataset,
    std::mutex& dataset_mutex, SearchCoalescer& coalescer,
    std::atomic<std::uint64_t>& query_id) {
    if (request.method == "GET" && request.path == "/health") {
        std::shared_ptr<const phase1::demo::DemoDataset> snapshot;
        {
            std::lock_guard<std::mutex> lock(dataset_mutex);
            snapshot = dataset;
        }
        return {200,
                {{"status", "ok"},
                 {"dataset_loaded", snapshot && snapshot->loaded()},
                 {"record_count",
                  snapshot ? snapshot->records().size() : std::size_t{0}}}};
    }
    if (request.method != "POST") {
        return {404, {{"error", "route not found"}}};
    }
    Json body;
    try {
        body = Json::parse(request.body);
    } catch (const std::exception& error) {
        return {400, {{"error", std::string("invalid JSON: ") + error.what()}}};
    }
    if (!body.is_object()) {
        return {400, {{"error", "request body must be a JSON object"}}};
    }
    try {
        if (request.path == "/v1/load") {
            return handle_load(body, dataset, dataset_mutex);
        }
        if (request.path == "/v1/search") {
            std::shared_ptr<const phase1::demo::DemoDataset> snapshot;
            {
                std::lock_guard<std::mutex> lock(dataset_mutex);
                snapshot = dataset;
            }
            if (!snapshot || !snapshot->loaded()) {
                return {409, {{"error", "load a dataset before searching"}}};
            }
            const auto id = query_id.fetch_add(1) + 1;
            return coalescer.submit(prepare_search(body, std::move(snapshot), id));
        }
        return {404, {{"error", "route not found"}}};
    } catch (const std::exception& error) {
        return {400, {{"error", error.what()}}};
    }
}

ServerOptions parse_options(int argc, char** argv) {
    ServerOptions options;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (i + 1 >= argc) {
            throw std::runtime_error(option + " requires a value");
        }
        const std::string value = argv[++i];
        if (option == "--port") {
            const auto port = std::stoul(value);
            if (port == 0 || port > std::numeric_limits<std::uint16_t>::max()) {
                throw std::runtime_error("port must be between 1 and 65535");
            }
            options.port = static_cast<std::uint16_t>(port);
        } else if (option == "--worker8") {
            options.worker8 = value;
        } else if (option == "--worker16") {
            options.worker16 = value;
        } else if (option == "--coalesce-batch-cap") {
            const auto cap = std::stoul(value);
            if (cap == 0 || cap > 64) {
                throw std::runtime_error(
                    "--coalesce-batch-cap must be between 1 and 64");
            }
            options.coalesce_batch_cap = cap;
        } else if (option == "--search-queue-cap") {
            const auto cap = std::stoul(value);
            if (cap == 0 || cap > 4096) {
                throw std::runtime_error(
                    "--search-queue-cap must be between 1 and 4096");
            }
            options.search_queue_cap = cap;
        } else if (option == "--coalesce-window-ms") {
            const auto window = std::stoul(value);
            if (window > 100) {
                throw std::runtime_error(
                    "--coalesce-window-ms must be between 0 and 100");
            }
            options.coalesce_window_ms =
                static_cast<std::uint32_t>(window);
        } else {
            throw std::runtime_error("unknown option: " + option);
        }
    }
    return options;
}

int serve(const ServerOptions& options) {
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGPIPE, SIG_IGN);

    const int server = ::socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) {
        throw std::runtime_error("failed to create HTTP socket");
    }
    if (::fcntl(server, F_SETFD, FD_CLOEXEC) != 0) {
        ::close(server);
        throw std::runtime_error("failed to protect HTTP listener descriptor");
    }
    int reuse = 1;
    ::setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(options.port);
    if (::bind(server, reinterpret_cast<sockaddr*>(&address),
               sizeof(address)) != 0 ||
        ::listen(server, 16) != 0) {
        ::close(server);
        throw std::runtime_error("failed to bind HTTP port " +
                                 std::to_string(options.port));
    }

    std::cout << "Demo API listening on 0.0.0.0:" << options.port
              << " (lane workers 8 and 16, coalesce cap "
              << options.coalesce_batch_cap << ", window "
              << options.coalesce_window_ms << " ms)\n";
    SearchCoalescer coalescer(options);
    auto dataset =
        std::make_shared<const phase1::demo::DemoDataset>();
    std::mutex dataset_mutex;
    std::atomic<std::uint64_t> query_id{0};
    std::vector<std::thread> client_threads;
    while (!shutdown_requested) {
        pollfd event{server, POLLIN, 0};
        const auto ready = ::poll(&event, 1, 250);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready < 0) {
            throw std::runtime_error("failed waiting for HTTP client");
        }
        if (ready == 0 || !(event.revents & POLLIN)) {
            continue;
        }
        const int client = ::accept(server, nullptr, nullptr);
        if (client < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw std::runtime_error("failed to accept HTTP client");
        }
        if (::fcntl(client, F_SETFD, FD_CLOEXEC) != 0) {
            ::close(client);
            throw std::runtime_error("failed to protect client descriptor");
        }
        client_threads.emplace_back(
            [client, &dataset, &dataset_mutex, &coalescer, &query_id] {
                HttpResponse response;
                try {
                    const auto raw = receive_http_request(client);
                    const auto request = parse_http_request(raw);
                    response = handle_request(request, dataset,
                                              dataset_mutex, coalescer,
                                              query_id);
                } catch (const std::exception& error) {
                    response = {400, {{"error", error.what()}}};
                }
                send_response(client, response);
                ::close(client);
            });
    }
    ::close(server);
    for (auto& client_thread : client_threads) {
        if (client_thread.joinable()) {
            client_thread.join();
        }
    }
    std::cout << "Demo API stopped cleanly\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return serve(parse_options(argc, argv));
    } catch (const std::exception& error) {
        std::cerr << "demo API error: " << error.what() << '\n';
        return 1;
    }
}
