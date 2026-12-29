#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <numeric>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>
#include <sys/wait.h>

#include <curl/curl.h>

namespace fs = std::filesystem;

namespace {

constexpr std::int64_t SPACEV_TOTAL = 1'402'020'720LL;
constexpr int SPACEV_DIM = 100;
constexpr int DEFAULT_TIMEOUT = 300;

const fs::path DEFAULT_DATA_ROOT = ".";
const fs::path DEFAULT_QDRANT_ROOT = "qdrant-spacev1b";
const std::string DEFAULT_COLLECTION = "spacev1b_uint8_mmap";

struct Args {
    fs::path data_root = DEFAULT_DATA_ROOT;
    fs::path qdrant_root = DEFAULT_QDRANT_ROOT;
    fs::path config;
    std::string base_url = "http://127.0.0.1:6333";
    std::string collection = DEFAULT_COLLECTION;
    double fraction = 1.0;
    std::optional<std::int64_t> max_points;
    int batch_size = 10'000;
    int timeout = DEFAULT_TIMEOUT;
    std::string header_mode = "auto";
    bool force_low_space = false;
    bool recreate = false;
    bool no_start = false;
    bool keep_running = false;
    bool skip_create = false;
    bool import_data = false;
    bool query = false;
    int queries = 1000;
    int warmup = 100;
    int topk = 10;
    int ef = 128;
    int concurrency = 1;
    double duration_sec = 30.0;
};

struct HttpResponse {
    long status = 0;
    std::string body;
};

struct HttpError : std::runtime_error {
    long status;
    std::string body;

    HttpError(long status_, std::string body_)
        : std::runtime_error("HTTP " + std::to_string(status_) + ": " + body_), status(status_), body(std::move(body_)) {}
};

struct ChildProcess {
    pid_t pid = -1;
};

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char ch : s) {
        switch (ch) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", ch);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
        }
    }
    return out;
}

void print_usage(const char* argv0) {
    std::cout
        << "Usage: " << argv0 << " [options]\n\n"
        << "SPACEV1B full uint8 mmap Qdrant experiment.\n\n"
        << "Setup options:\n"
        << "  --data-root PATH       SPACEV1B root parent [default: .]\n"
        << "  --qdrant-root PATH     Qdrant storage root [default: qdrant-spacev1b]\n"
        << "  --config PATH          Qdrant config path\n"
        << "  --base-url URL         Qdrant HTTP endpoint [default: http://127.0.0.1:6333]\n"
        << "  --collection NAME      Collection name\n"
        << "  --fraction FLOAT       Fraction of SPACEV1B base vectors [default: 1.0]\n"
        << "  --max-points N         Override imported base size for smoke tests\n"
        << "  --batch-size N         Import batch size [default: 10000]\n"
        << "  --timeout SEC          HTTP timeout [default: 300]\n"
        << "  --header-mode MODE     auto|first|all|none [default: auto]\n"
        << "  --force-low-space      Continue if preflight free-space check fails\n"
        << "  --recreate             Delete and recreate collection\n"
        << "  --no-start             Use an already running Qdrant server\n"
        << "  --keep-running         Do not stop a Qdrant process started by this tool\n"
        << "  --skip-create          Do not create/check the collection\n"
        << "  --import-data          Import base vectors\n"
        << "  --query                Run official query.bin queries\n\n"
        << "Query client options:\n"
        << "  --queries N            Number of official query vectors to load [default: 1000]\n"
        << "  --warmup N             Warmup search requests before measurement [default: 100]\n"
        << "  --topk N               Search limit [default: 10]\n"
        << "  --ef N                 hnsw_ef [default: 128]\n"
        << "  --concurrency N        Closed-loop query threads [default: 1]\n"
        << "  --duration-sec SEC     Timed run duration; use 0 for exactly --queries measured requests [default: 30]\n"
        << "  -h, --help             Show this help\n";
}

std::string require_value(int& i, int argc, char** argv) {
    if (i + 1 >= argc) {
        throw std::runtime_error(std::string("missing value for ") + argv[i]);
    }
    return argv[++i];
}

std::int64_t parse_i64(const std::string& value, const std::string& name) {
    size_t pos = 0;
    long long parsed = std::stoll(value, &pos);
    if (pos != value.size()) {
        throw std::runtime_error("invalid integer for " + name + ": " + value);
    }
    return parsed;
}

int parse_int(const std::string& value, const std::string& name) {
    std::int64_t parsed = parse_i64(value, name);
    if (parsed < std::numeric_limits<int>::min() || parsed > std::numeric_limits<int>::max()) {
        throw std::runtime_error("integer out of range for " + name + ": " + value);
    }
    return static_cast<int>(parsed);
}

double parse_double(const std::string& value, const std::string& name) {
    size_t pos = 0;
    double parsed = std::stod(value, &pos);
    if (pos != value.size()) {
        throw std::runtime_error("invalid float for " + name + ": " + value);
    }
    return parsed;
}

Args parse_args(int argc, char** argv, const fs::path& root) {
    Args args;
    args.config = root / "mmap-demo" / "spacev1b" / "config-spacev1b.yaml";

    for (int i = 1; i < argc; ++i) {
        std::string opt = argv[i];
        if (opt == "-h" || opt == "--help") {
            print_usage(argv[0]);
            std::exit(0);
        } else if (opt == "--data-root") {
            args.data_root = require_value(i, argc, argv);
        } else if (opt == "--qdrant-root") {
            args.qdrant_root = require_value(i, argc, argv);
        } else if (opt == "--config") {
            args.config = require_value(i, argc, argv);
        } else if (opt == "--base-url") {
            args.base_url = require_value(i, argc, argv);
        } else if (opt == "--collection") {
            args.collection = require_value(i, argc, argv);
        } else if (opt == "--fraction") {
            args.fraction = parse_double(require_value(i, argc, argv), opt);
        } else if (opt == "--max-points") {
            args.max_points = parse_i64(require_value(i, argc, argv), opt);
        } else if (opt == "--batch-size") {
            args.batch_size = parse_int(require_value(i, argc, argv), opt);
        } else if (opt == "--timeout") {
            args.timeout = parse_int(require_value(i, argc, argv), opt);
        } else if (opt == "--header-mode") {
            args.header_mode = require_value(i, argc, argv);
        } else if (opt == "--force-low-space") {
            args.force_low_space = true;
        } else if (opt == "--recreate") {
            args.recreate = true;
        } else if (opt == "--no-start") {
            args.no_start = true;
        } else if (opt == "--keep-running") {
            args.keep_running = true;
        } else if (opt == "--skip-create") {
            args.skip_create = true;
        } else if (opt == "--import-data") {
            args.import_data = true;
        } else if (opt == "--query") {
            args.query = true;
        } else if (opt == "--queries") {
            args.queries = parse_int(require_value(i, argc, argv), opt);
        } else if (opt == "--warmup") {
            args.warmup = parse_int(require_value(i, argc, argv), opt);
        } else if (opt == "--topk") {
            args.topk = parse_int(require_value(i, argc, argv), opt);
        } else if (opt == "--ef") {
            args.ef = parse_int(require_value(i, argc, argv), opt);
        } else if (opt == "--concurrency") {
            args.concurrency = parse_int(require_value(i, argc, argv), opt);
        } else if (opt == "--duration-sec") {
            args.duration_sec = parse_double(require_value(i, argc, argv), opt);
        } else {
            throw std::runtime_error("unknown argument: " + opt);
        }
    }

    if (args.batch_size <= 0 || args.timeout <= 0 || args.queries <= 0 || args.warmup < 0 || args.topk <= 0 ||
        args.ef <= 0 || args.concurrency <= 0 || args.duration_sec < 0.0) {
        throw std::runtime_error("numeric arguments must be positive, except --warmup and --duration-sec may be zero");
    }
    if (args.header_mode != "auto" && args.header_mode != "first" && args.header_mode != "all" && args.header_mode != "none") {
        throw std::runtime_error("--header-mode must be one of auto, first, all, none");
    }
    return args;
}

size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

HttpResponse http_request(const std::string& method, const std::string& base_url, const std::string& path,
                          const std::string& body = "", long timeout_sec = DEFAULT_TIMEOUT, bool allow_error = false) {
    CURL* curl = curl_easy_init();
    if (!curl) {
        throw std::runtime_error("curl_easy_init failed");
    }

    std::string response_body;
    std::string url = base_url + path;
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_sec);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    if (!body.empty() || method == "POST" || method == "PUT") {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    }

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        throw std::runtime_error(std::string("curl request failed: ") + curl_easy_strerror(rc) + " url=" + url);
    }
    if (!allow_error && status >= 400) {
        throw HttpError(status, response_body);
    }
    return {status, std::move(response_body)};
}

std::uint32_t read_le_u32(std::istream& in) {
    unsigned char b[4];
    in.read(reinterpret_cast<char*>(b), 4);
    if (in.gcount() != 4) {
        throw std::runtime_error("unexpected EOF while reading int32");
    }
    return static_cast<std::uint32_t>(b[0]) |
           (static_cast<std::uint32_t>(b[1]) << 8) |
           (static_cast<std::uint32_t>(b[2]) << 16) |
           (static_cast<std::uint32_t>(b[3]) << 24);
}

std::int32_t read_le_i32(std::istream& in) {
    return static_cast<std::int32_t>(read_le_u32(in));
}

std::vector<std::uint8_t> translate_int8_to_uint8(const std::vector<char>& raw) {
    std::vector<std::uint8_t> out;
    out.reserve(raw.size());
    for (char ch : raw) {
        out.push_back(static_cast<std::uint8_t>(static_cast<unsigned char>(ch) + 128U));
    }
    return out;
}

// Queries need only query.bin; the import also needs the base vectors.
fs::path find_spacev_root(const fs::path& data_root, bool need_vectors) {
    std::vector<fs::path> candidates = {
        data_root,
        data_root / "SPACEV1B",
        data_root / "spacev1b",
        data_root / "SPACEV1B_BIGANN",
    };
    for (const auto& cand : candidates) {
        if (fs::exists(cand / "query.bin") && (!need_vectors || fs::exists(cand / "vectors.bin"))) {
            return cand;
        }
    }
    std::ostringstream oss;
    oss << "Could not find SPACEV1B " << (need_vectors ? "vectors.bin/query.bin" : "query.bin") << " under:";
    for (const auto& cand : candidates) {
        oss << " " << cand;
    }
    throw std::runtime_error(oss.str());
}

int numeric_suffix(const fs::path& path) {
    static const std::regex re("(\\d+)");
    std::smatch match;
    std::string name = path.filename().string();
    if (std::regex_search(name, match, re)) {
        return std::stoi(match[1].str());
    }
    return 0;
}

std::vector<fs::path> vector_part_files(const fs::path& vectors_dir) {
    if (fs::is_regular_file(vectors_dir)) {
        return {vectors_dir};
    }
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(vectors_dir)) {
        if (entry.is_regular_file()) {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
        int an = numeric_suffix(a);
        int bn = numeric_suffix(b);
        if (an != bn) {
            return an < bn;
        }
        return a.filename().string() < b.filename().string();
    });
    if (files.empty()) {
        throw std::runtime_error("No vector part files in " + vectors_dir.string());
    }
    return files;
}

void skip_optional_spacev_header(std::ifstream& in, std::uintmax_t file_size, int dim, const std::string& mode, bool is_first) {
    if (mode == "none" || (mode == "first" && !is_first)) {
        return;
    }

    std::streampos start = in.tellg();
    std::int32_t count = 0;
    std::int32_t maybe_dim = 0;
    try {
        count = read_le_i32(in);
        maybe_dim = read_le_i32(in);
    } catch (...) {
        in.clear();
        in.seekg(start);
        return;
    }

    if (mode == "all" || mode == "first") {
        if (maybe_dim != dim) {
            throw std::runtime_error("Expected dimension " + std::to_string(dim) + ", got " + std::to_string(maybe_dim));
        }
        return;
    }

    if (count > 0 && maybe_dim == dim && (file_size - 8) % dim == 0) {
        return;
    }
    in.clear();
    in.seekg(start);
}

std::vector<std::vector<std::uint8_t>> read_queries(const fs::path& spacev_root, int limit, int dim) {
    fs::path query_path = spacev_root / "query.bin";
    std::ifstream in(query_path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("failed to open " + query_path.string());
    }

    std::int32_t count = read_le_i32(in);
    std::int32_t qdim = read_le_i32(in);
    if (qdim != dim) {
        throw std::runtime_error("query.bin dimension " + std::to_string(qdim) + ", expected " + std::to_string(dim));
    }

    int n = std::min(limit, count);
    std::vector<std::vector<std::uint8_t>> queries;
    queries.reserve(n);
    std::vector<char> raw(dim);
    for (int i = 0; i < n; ++i) {
        in.read(raw.data(), dim);
        if (in.gcount() != dim) {
            throw std::runtime_error("query.bin ended early");
        }
        queries.push_back(translate_int8_to_uint8(raw));
    }
    return queries;
}

std::string append_vector_json(const std::vector<std::uint8_t>& vec) {
    std::string out;
    out.reserve(vec.size() * 4 + 2);
    out.push_back('[');
    for (size_t i = 0; i < vec.size(); ++i) {
        if (i != 0) {
            out.push_back(',');
        }
        out += std::to_string(static_cast<int>(vec[i]));
    }
    out.push_back(']');
    return out;
}

std::string build_search_body(const std::vector<std::uint8_t>& q, int topk, int ef) {
    std::string body;
    body.reserve(q.size() * 4 + 96);
    body += "{\"vector\":";
    body += append_vector_json(q);
    body += ",\"limit\":";
    body += std::to_string(topk);
    body += ",\"with_payload\":false,\"params\":{\"hnsw_ef\":";
    body += std::to_string(ef);
    body += "}}";
    return body;
}

std::string create_collection_body() {
    return R"({"vectors":{"size":100,"distance":"Euclid","on_disk":true,"datatype":"uint8"},"hnsw_config":{"m":16,"ef_construct":100,"full_scan_threshold":10000,"on_disk":true},"optimizers_config":{"default_segment_number":16,"indexing_threshold":20000,"flush_interval_sec":30},"wal_config":{"wal_capacity_mb":64,"wal_segments_ahead":0},"on_disk_payload":true})";
}

std::string build_points_body(const std::vector<std::pair<std::int64_t, std::vector<std::uint8_t>>>& batch) {
    std::string body;
    body.reserve(batch.size() * (SPACEV_DIM * 4 + 40) + 16);
    body += "{\"points\":[";
    for (size_t i = 0; i < batch.size(); ++i) {
        if (i != 0) {
            body.push_back(',');
        }
        body += "{\"id\":";
        body += std::to_string(batch[i].first);
        body += ",\"vector\":";
        body += append_vector_json(batch[i].second);
        body += "}";
    }
    body += "]}";
    return body;
}

void create_collection(const Args& args) {
    if (args.recreate) {
        auto res = http_request("DELETE", args.base_url, "/collections/" + args.collection + "?timeout=" + std::to_string(args.timeout),
                                "", args.timeout + 5, true);
        if (res.status >= 400 && res.status != 404) {
            throw HttpError(res.status, res.body);
        }
    }

    auto existing = http_request("GET", args.base_url, "/collections/" + args.collection, "", 10, true);
    if (existing.status == 200) {
        std::cout << "Collection already exists: " << args.collection << "\n";
        std::cout << existing.body.substr(0, 2000) << "\n";
        return;
    }
    if (existing.status != 404) {
        throw HttpError(existing.status, existing.body);
    }

    std::cout << "Creating collection " << args.collection << "\n";
    auto created = http_request("PUT", args.base_url, "/collections/" + args.collection + "?timeout=" + std::to_string(args.timeout),
                                create_collection_body(), args.timeout + 5);
    std::cout << created.body << "\n";
}

void preflight(const Args& args, std::int64_t target_points) {
    fs::create_directories(args.qdrant_root);
    auto space = fs::space(args.qdrant_root);
    long double raw_uint8 = static_cast<long double>(target_points) * SPACEV_DIM;
    std::uintmax_t min_required = std::max<std::uintmax_t>(300ULL * 1024 * 1024 * 1024,
                                                           static_cast<std::uintmax_t>(raw_uint8 * 8));

    std::cout << "{\n"
              << "  \"target_points\": " << target_points << ",\n"
              << "  \"raw_uint8_vector_bytes\": " << static_cast<std::uintmax_t>(raw_uint8) << ",\n"
              << "  \"raw_uint8_vector_gib\": " << std::fixed << std::setprecision(6) << static_cast<double>(raw_uint8 / (1024.0L * 1024 * 1024)) << ",\n"
              << "  \"recommended_free_bytes\": " << min_required << ",\n"
              << "  \"recommended_free_gib\": " << static_cast<double>(static_cast<long double>(min_required) / (1024.0L * 1024 * 1024)) << ",\n"
              << "  \"available_bytes\": " << space.available << ",\n"
              << "  \"available_gib\": " << static_cast<double>(static_cast<long double>(space.available) / (1024.0L * 1024 * 1024)) << ",\n"
              << "  \"qdrant_root\": \"" << json_escape(args.qdrant_root.string()) << "\"\n"
              << "}\n";

    if (space.available < min_required && !args.force_low_space) {
        throw std::runtime_error("Not enough free space for a safe full SPACEV1B run. Use --force-low-space to override.");
    }
}

void import_points(const Args& args, const fs::path& spacev_root, std::int64_t target_points) {
    std::vector<std::pair<std::int64_t, std::vector<std::uint8_t>>> batch;
    batch.reserve(args.batch_size);
    auto start = std::chrono::steady_clock::now();
    auto last = start;
    std::int64_t imported = 0;
    std::int64_t current_id = 0;
    std::vector<char> raw(SPACEV_DIM);

    auto files = vector_part_files(spacev_root / "vectors.bin");
    for (size_t file_idx = 0; file_idx < files.size() && current_id < target_points; ++file_idx) {
        const auto& part = files[file_idx];
        std::ifstream in(part, std::ios::binary);
        if (!in) {
            throw std::runtime_error("failed to open " + part.string());
        }
        skip_optional_spacev_header(in, fs::file_size(part), SPACEV_DIM, args.header_mode, file_idx == 0);

        while (current_id < target_points) {
            in.read(raw.data(), SPACEV_DIM);
            if (in.gcount() == 0) {
                break;
            }
            if (in.gcount() != SPACEV_DIM) {
                throw std::runtime_error("Truncated vector in " + part.string() + ": got " + std::to_string(in.gcount()) +
                                         " bytes, expected " + std::to_string(SPACEV_DIM));
            }
            batch.emplace_back(current_id, translate_int8_to_uint8(raw));
            ++current_id;

            if (static_cast<int>(batch.size()) >= args.batch_size) {
                http_request("PUT", args.base_url, "/collections/" + args.collection + "/points?wait=false",
                             build_points_body(batch), args.timeout);
                imported += static_cast<std::int64_t>(batch.size());
                batch.clear();

                auto now = std::chrono::steady_clock::now();
                double since_last = std::chrono::duration<double>(now - last).count();
                if (since_last >= 10.0) {
                    double elapsed = std::chrono::duration<double>(now - start).count();
                    double rate = imported / std::max(elapsed, 1e-9);
                    std::cout << "imported=" << imported << "/" << target_points
                              << " rate=" << std::fixed << std::setprecision(0) << rate
                              << " points/s elapsed=" << std::setprecision(1) << elapsed << "s\n" << std::flush;
                    last = now;
                }
            }
        }
    }

    if (!batch.empty()) {
        http_request("PUT", args.base_url, "/collections/" + args.collection + "/points?wait=false",
                     build_points_body(batch), args.timeout);
        imported += static_cast<std::int64_t>(batch.size());
    }
    std::cout << "Import submitted: " << imported << " points\n";
}

class QueryHttpClient {
public:
    QueryHttpClient(std::string base_url, std::string path, long timeout_sec)
        : base_url_(std::move(base_url)), path_(std::move(path)), timeout_sec_(timeout_sec) {
        curl_ = curl_easy_init();
        if (!curl_) {
            throw std::runtime_error("curl_easy_init failed");
        }
        headers_ = curl_slist_append(headers_, "Content-Type: application/json");
        url_ = base_url_ + path_;
        curl_easy_setopt(curl_, CURLOPT_URL, url_.c_str());
        curl_easy_setopt(curl_, CURLOPT_CUSTOMREQUEST, "POST");
        curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, headers_);
        curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, curl_write_cb);
        curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &response_);
        curl_easy_setopt(curl_, CURLOPT_TIMEOUT, timeout_sec_);
        curl_easy_setopt(curl_, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl_, CURLOPT_TCP_KEEPALIVE, 1L);
    }

    QueryHttpClient(const QueryHttpClient&) = delete;
    QueryHttpClient& operator=(const QueryHttpClient&) = delete;

    ~QueryHttpClient() {
        if (headers_) {
            curl_slist_free_all(headers_);
        }
        if (curl_) {
            curl_easy_cleanup(curl_);
        }
    }

    std::string post(const std::string& body) {
        response_.clear();
        curl_easy_setopt(curl_, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl_, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        CURLcode rc = curl_easy_perform(curl_);
        if (rc != CURLE_OK) {
            throw std::runtime_error(std::string("curl query failed: ") + curl_easy_strerror(rc));
        }
        long status = 0;
        curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &status);
        if (status >= 400) {
            throw HttpError(status, response_);
        }
        return response_;
    }

private:
    std::string base_url_;
    std::string path_;
    std::string url_;
    long timeout_sec_;
    CURL* curl_ = nullptr;
    struct curl_slist* headers_ = nullptr;
    std::string response_;
};

double percentile(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    size_t idx = static_cast<size_t>(std::ceil(p * sorted.size()));
    if (idx == 0) {
        idx = 1;
    }
    idx = std::min(idx - 1, sorted.size() - 1);
    return sorted[idx];
}

std::string json_number_or_null(double value) {
    if (std::isnan(value)) {
        return "null";
    }
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(9) << value;
    return oss.str();
}

void run_warmup(const Args& args, const std::vector<std::vector<std::uint8_t>>& queries) {
    if (args.warmup == 0) {
        return;
    }
    std::atomic<int> next{0};
    std::atomic<bool> stop{false};
    std::mutex error_mu;
    std::string first_error;
    std::string path = "/collections/" + args.collection + "/points/search";

    auto worker = [&]() {
        QueryHttpClient client(args.base_url, path, args.timeout);
        while (!stop.load(std::memory_order_relaxed)) {
            int idx = next.fetch_add(1, std::memory_order_relaxed);
            if (idx >= args.warmup) {
                break;
            }
            try {
                client.post(build_search_body(queries[static_cast<size_t>(idx) % queries.size()], args.topk, args.ef));
            } catch (const std::exception& exc) {
                {
                    std::lock_guard<std::mutex> lock(error_mu);
                    if (first_error.empty()) {
                        first_error = exc.what();
                    }
                }
                stop.store(true, std::memory_order_relaxed);
                break;
            }
        }
    };

    std::vector<std::thread> threads;
    threads.reserve(args.concurrency);
    for (int i = 0; i < args.concurrency; ++i) {
        threads.emplace_back(worker);
    }
    for (auto& thread : threads) {
        thread.join();
    }
    if (!first_error.empty()) {
        throw std::runtime_error("warmup failed: " + first_error);
    }
}

void run_queries(const Args& args, const fs::path& spacev_root) {
    auto queries = read_queries(spacev_root, args.queries, SPACEV_DIM);
    if (queries.empty()) {
        throw std::runtime_error("no queries loaded");
    }

    std::cout << "Loaded query vectors: " << queries.size() << " from " << (spacev_root / "query.bin") << "\n";
    std::cout << "Warmup requests: " << args.warmup << " concurrency=" << args.concurrency << "\n";
    run_warmup(args, queries);

    const std::string path = "/collections/" + args.collection + "/points/search?timeout=" + std::to_string(args.timeout);
    const bool timed = args.duration_sec > 0.0;
    std::atomic<std::int64_t> next{0};
    std::atomic<std::int64_t> success{0};
    std::atomic<std::int64_t> failed{0};
    std::atomic<bool> stop{false};
    std::mutex error_mu;
    std::string first_error;
    std::mutex sample_mu;
    std::vector<std::string> samples;
    std::vector<std::vector<double>> per_thread_latencies(static_cast<size_t>(args.concurrency));

    auto start = std::chrono::steady_clock::now();
    auto wall_start = std::chrono::system_clock::now();
    auto deadline = start + std::chrono::duration<double>(args.duration_sec);

    const char* qps_csv_env = std::getenv("QDRANT_QPS_PROGRESS_CSV");
    const std::string qps_csv_path = qps_csv_env == nullptr ? "" : qps_csv_env;
    double qps_interval_sec = 1.0;
    if (const char* interval_env = std::getenv("QDRANT_QPS_PROGRESS_INTERVAL_SEC")) {
        qps_interval_sec = parse_double(interval_env, "QDRANT_QPS_PROGRESS_INTERVAL_SEC");
        if (qps_interval_sec <= 0.0) {
            throw std::runtime_error("QDRANT_QPS_PROGRESS_INTERVAL_SEC must be positive");
        }
    }
    std::atomic<bool> progress_stop{false};
    std::thread progress_thread;
    if (!qps_csv_path.empty()) {
        progress_thread = std::thread([&]() {
            std::ofstream out(qps_csv_path);
            if (!out) {
                throw std::runtime_error("failed to open QPS progress CSV: " + qps_csv_path);
            }
            const auto start_epoch_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                wall_start.time_since_epoch()).count();
            out << "# query_start_epoch_ns=" << start_epoch_ns << "\n";
            out << "timestamp_epoch_ns,elapsed_sec,window_sec,qps,completed_total\n";
            out << start_epoch_ns << ",0.000000,0.000000,0.000000,0\n";
            auto prev = start;
            std::int64_t prev_success = 0;
            while (!progress_stop.load(std::memory_order_relaxed)) {
                std::this_thread::sleep_for(std::chrono::duration<double>(qps_interval_sec));
                const auto now = std::chrono::steady_clock::now();
                const auto wall_now = wall_start + std::chrono::duration_cast<std::chrono::system_clock::duration>(now - start);
                const auto epoch_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    wall_now.time_since_epoch()).count();
                const std::int64_t current_success = success.load(std::memory_order_relaxed);
                const double elapsed_total = std::chrono::duration<double>(now - start).count();
                const double window_sec = std::chrono::duration<double>(now - prev).count();
                const double qps = (current_success - prev_success) / std::max(window_sec, 1e-9);
                out << std::fixed << std::setprecision(6)
                    << epoch_ns << "," << elapsed_total << "," << window_sec << "," << qps << "," << current_success << "\n";
                out.flush();
                prev = now;
                prev_success = current_success;
            }
            const auto now = std::chrono::steady_clock::now();
            const auto wall_now = wall_start + std::chrono::duration_cast<std::chrono::system_clock::duration>(now - start);
            const auto epoch_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                wall_now.time_since_epoch()).count();
            const std::int64_t current_success = success.load(std::memory_order_relaxed);
            const double elapsed_total = std::chrono::duration<double>(now - start).count();
            const double window_sec = std::chrono::duration<double>(now - prev).count();
            if (window_sec > 1e-6 && current_success != prev_success) {
                const double qps = (current_success - prev_success) / window_sec;
                out << std::fixed << std::setprecision(6)
                    << epoch_ns << "," << elapsed_total << "," << window_sec << "," << qps << "," << current_success << "\n";
            }
        });
    }

    auto worker = [&](int worker_id) {
        QueryHttpClient client(args.base_url, path, args.timeout);
        auto& latencies = per_thread_latencies[static_cast<size_t>(worker_id)];
        while (!stop.load(std::memory_order_relaxed)) {
            std::int64_t request_idx = next.fetch_add(1, std::memory_order_relaxed);
            if (!timed && request_idx >= args.queries) {
                break;
            }
            if (timed && std::chrono::steady_clock::now() >= deadline) {
                break;
            }

            const auto& q = queries[static_cast<size_t>(request_idx) % queries.size()];
            std::string body = build_search_body(q, args.topk, args.ef);
            auto t0 = std::chrono::steady_clock::now();
            try {
                std::string res = client.post(body);
                auto t1 = std::chrono::steady_clock::now();
                latencies.push_back(std::chrono::duration<double>(t1 - t0).count());
                success.fetch_add(1, std::memory_order_relaxed);

                std::lock_guard<std::mutex> lock(sample_mu);
                if (samples.size() < 5) {
                    if (res.size() > 500) {
                        res.resize(500);
                    }
                    samples.push_back(std::move(res));
                }
            } catch (const std::exception& exc) {
                failed.fetch_add(1, std::memory_order_relaxed);
                {
                    std::lock_guard<std::mutex> lock(error_mu);
                    if (first_error.empty()) {
                        first_error = exc.what();
                    }
                }
                stop.store(true, std::memory_order_relaxed);
                break;
            }
        }
    };

    std::vector<std::thread> threads;
    threads.reserve(args.concurrency);
    for (int i = 0; i < args.concurrency; ++i) {
        threads.emplace_back(worker, i);
    }
    for (auto& thread : threads) {
        thread.join();
    }
    auto end = std::chrono::steady_clock::now();
    progress_stop.store(true, std::memory_order_relaxed);
    if (progress_thread.joinable()) {
        progress_thread.join();
    }

    double elapsed = std::chrono::duration<double>(end - start).count();

    std::vector<double> latencies;
    size_t total_latency_count = 0;
    for (const auto& vec : per_thread_latencies) {
        total_latency_count += vec.size();
    }
    latencies.reserve(total_latency_count);
    for (auto& vec : per_thread_latencies) {
        latencies.insert(latencies.end(), vec.begin(), vec.end());
    }
    std::sort(latencies.begin(), latencies.end());
    double avg = latencies.empty() ? std::numeric_limits<double>::quiet_NaN()
                                   : std::accumulate(latencies.begin(), latencies.end(), 0.0) / latencies.size();

    std::cout << "{\n"
              << "  \"client_model\": \"closed_loop_threads\",\n"
              << "  \"query_vectors_loaded\": " << queries.size() << ",\n"
              << "  \"duration_sec_target\": " << std::fixed << std::setprecision(3) << args.duration_sec << ",\n"
              << "  \"duration_sec_actual\": " << std::setprecision(6) << elapsed << ",\n"
              << "  \"concurrency\": " << args.concurrency << ",\n"
              << "  \"queries_measured\": " << success.load() << ",\n"
              << "  \"queries_failed\": " << failed.load() << ",\n"
              << "  \"qps\": " << std::setprecision(6) << (success.load() / std::max(elapsed, 1e-9)) << ",\n"
              << "  \"warmup\": " << args.warmup << ",\n"
              << "  \"topk\": " << args.topk << ",\n"
              << "  \"hnsw_ef\": " << args.ef << ",\n"
              << "  \"latency_sec\": {\n"
              << "    \"p50\": " << json_number_or_null(percentile(latencies, 0.50)) << ",\n"
              << "    \"p95\": " << json_number_or_null(percentile(latencies, 0.95)) << ",\n"
              << "    \"p99\": " << json_number_or_null(percentile(latencies, 0.99)) << ",\n"
              << "    \"avg\": " << json_number_or_null(avg) << "\n"
              << "  },\n"
              << "  \"query_source\": \"" << json_escape((spacev_root / "query.bin").string()) << "\",\n"
              << "  \"sample_response_prefixes\": [";
    for (size_t i = 0; i < samples.size(); ++i) {
        if (i != 0) {
            std::cout << ", ";
        }
        std::cout << "\"" << json_escape(samples[i]) << "\"";
    }
    std::cout << "]\n"
              << "}\n";

    if (!first_error.empty()) {
        throw std::runtime_error("query failed: " + first_error);
    }
}

void wait_ready(const ChildProcess& proc, const std::string& base_url, double timeout_sec = 120.0) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout_sec);
    std::string last;
    while (std::chrono::steady_clock::now() < deadline) {
        int status = 0;
        pid_t wait_result = waitpid(proc.pid, &status, WNOHANG);
        if (wait_result == proc.pid) {
            throw std::runtime_error("Qdrant exited early; check log");
        }
        try {
            http_request("GET", base_url, "/healthz", "", 2);
            return;
        } catch (const std::exception& exc) {
            last = exc.what();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
    throw std::runtime_error("Qdrant did not become ready: " + last);
}

ChildProcess start_qdrant(const Args& args, const fs::path& root) {
    fs::path qdrant_bin = root / "target" / "release" / "qdrant";
    if (!fs::exists(qdrant_bin)) {
        throw std::runtime_error("Missing " + qdrant_bin.string() + "; build with cargo build --release --bin qdrant");
    }
    fs::create_directories(args.qdrant_root / "logs");
    fs::path log_path = args.qdrant_root / "logs" / "qdrant-spacev1b.log";

    pid_t pid = fork();
    if (pid < 0) {
        throw std::runtime_error(std::string("fork failed: ") + std::strerror(errno));
    }
    if (pid == 0) {
        int fd = open(log_path.c_str(), O_CREAT | O_WRONLY | O_APPEND, 0644);
        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            close(fd);
        }
        setenv("RUN_MODE", "production", 1);
        if (chdir(root.c_str()) != 0) {
            _exit(126);
        }
        execl(qdrant_bin.c_str(), qdrant_bin.c_str(),
              "--config-path", args.config.c_str(),
              "--disable-telemetry",
              static_cast<char*>(nullptr));
        _exit(127);
    }

    ChildProcess proc{pid};
    wait_ready(proc, args.base_url);
    std::cout << "Qdrant started pid=" << proc.pid << ", log=" << log_path << "\n";
    return proc;
}

void stop_qdrant(const ChildProcess& proc) {
    if (proc.pid <= 0) {
        return;
    }
    int status = 0;
    if (waitpid(proc.pid, &status, WNOHANG) == proc.pid) {
        return;
    }
    kill(proc.pid, SIGTERM);
    for (int i = 0; i < 30; ++i) {
        if (waitpid(proc.pid, &status, WNOHANG) == proc.pid) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    kill(proc.pid, SIGKILL);
    waitpid(proc.pid, &status, 0);
}

void mmap_map_count(pid_t pid, const fs::path& qdrant_root) {
    fs::path maps_path = fs::path("/proc") / std::to_string(pid) / "maps";
    std::string marker = (qdrant_root / "storage").string();
    std::ifstream in(maps_path);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (line.find(marker) != std::string::npos) {
            lines.push_back(line);
        }
    }
    std::cout << "{\n"
              << "  \"mmap_storage_mapping_count\": " << lines.size() << ",\n"
              << "  \"samples\": [";
    for (size_t i = 0; i < std::min<size_t>(20, lines.size()); ++i) {
        if (i != 0) {
            std::cout << ", ";
        }
        std::cout << "\"" << json_escape(lines[i]) << "\"";
    }
    std::cout << "]\n"
              << "}\n";
}

int real_main(int argc, char** argv) {
    fs::path root = fs::current_path();
    Args args = parse_args(argc, argv, root);
    curl_global_init(CURL_GLOBAL_ALL);

    std::int64_t target_points = args.max_points.value_or(static_cast<std::int64_t>(SPACEV_TOTAL * args.fraction));
    preflight(args, target_points);

    std::optional<fs::path> spacev_root;
    if (args.import_data || args.query) {
        spacev_root = find_spacev_root(args.data_root, args.import_data);
        std::cout << "SPACEV root: " << *spacev_root << "\n";
    }

    std::optional<ChildProcess> proc;
    try {
        if (!args.no_start) {
            proc = start_qdrant(args, root);
        }
        if (!args.skip_create) {
            create_collection(args);
        }
        if (args.import_data) {
            import_points(args, *spacev_root, target_points);
        }
        if (args.query) {
            run_queries(args, *spacev_root);
        }
        if (proc.has_value()) {
            mmap_map_count(proc->pid, args.qdrant_root);
        }
    } catch (...) {
        if (proc.has_value() && !args.keep_running) {
            stop_qdrant(*proc);
        }
        curl_global_cleanup();
        throw;
    }

    if (proc.has_value() && !args.keep_running) {
        stop_qdrant(*proc);
    }
    curl_global_cleanup();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return real_main(argc, argv);
    } catch (const std::exception& exc) {
        std::cerr << "error: " << exc.what() << "\n";
        return 1;
    }
}
