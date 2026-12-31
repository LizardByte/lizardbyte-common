/**
 * @file src/common/logging.cpp
 * @brief Common policy layered over spdlog's formatters and sinks.
 */

// standard includes
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

// lib includes
#include <spdlog/sinks/base_sink.h>

// local includes
#include <lizardbyte/common/logging.h>

namespace lizardbyte::common::logging {
  namespace {
    namespace fs = std::filesystem;
    constexpr std::array<std::string_view, 7> names {"TRACE", "DEBUG", "INFO", "WARN", "ERROR", "CRITICAL", "OFF"};

    bool regular_file_exists(const fs::path &path) {
      const auto status = fs::symlink_status(path);
      if (!fs::exists(status)) {
        return false;
      }
      if (!fs::is_regular_file(status)) {
        throw std::runtime_error("Expected a regular log rotation file");
      }
      return true;
    }

    void move_to_empty_slot(const fs::path &source, const fs::path &destination) {
      if (fs::exists(fs::symlink_status(destination))) {
        throw std::runtime_error("Log rotation destination is occupied");
      }
      fs::rename(source, destination);
    }

    class RollingFileSink final: public spdlog::sinks::base_sink<std::mutex> {
    public:
      RollingFileSink(const fs::path &path, std::size_t max_bytes, std::size_t backup_count):
          path_(fs::absolute(path)),
          max_bytes_(max_bytes),
          backup_count_(backup_count) {
        fs::create_directories(path_.parent_path());
        stream_.exceptions(std::ios::badbit | std::ios::failbit);
        open();
      }

    protected:
      void sink_it_(const spdlog::details::log_msg &record) override {
        spdlog::memory_buf_t text;
        formatter_->format(record, text);
        if (!stream_.is_open()) {
          open();
        }
        if (current_size_ != 0 && current_size_ + text.size() > max_bytes_) {
          rotate();
        }
        stream_.write(text.data(), static_cast<std::streamsize>(text.size()));
        current_size_ += text.size();
      }

      void flush_() override {
        if (stream_.is_open()) {
          stream_.flush();
        }
      }

    private:
      void open() {
        finish_rotation();
        stream_.open(path_, std::ios::binary | std::ios::app);
        current_size_ = fs::file_size(path_);
      }

      [[nodiscard]] fs::path backup_path(std::size_t index) const {
        auto filename = path_.stem();
        filename += "." + std::to_string(index);
        filename += path_.extension();
        return path_.parent_path() / filename;
      }

      void rotate() {
        regular_file_exists(path_);
        for (std::size_t index = 1; index <= backup_count_; ++index) {
          regular_file_exists(backup_path(index));
        }
        stream_.close();
        auto stage = rotation_path();
        if (!fs::create_directory(stage)) {
          throw std::runtime_error("Could not reserve log rotation directory");
        }
        fs::rename(path_, stage / "0");
        open();
      }

      [[nodiscard]] fs::path rotation_path() const {
        auto stage = path_;
        stage += ".rotation";
        return stage;
      }

      void finish_rotation() const {
        const auto stage = rotation_path();
        const auto status = fs::symlink_status(stage);
        if (!fs::exists(status)) {
          return;
        }
        if (!fs::is_directory(status)) {
          throw std::runtime_error("Expected a log rotation directory");
        }
        // An existing active log permits only an empty staging directory.
        if (fs::exists(fs::symlink_status(path_))) {
          fs::remove(stage);
          return;
        }

        const auto ready = stage / "ready";
        if (regular_file_exists(stage / "0")) {
          for (std::size_t index = 1; index <= backup_count_; ++index) {
            const auto backup = backup_path(index);
            if (regular_file_exists(backup)) {
              move_to_empty_slot(backup, stage / std::to_string(index));
            }
          }
          // The active record changes names only after every backup is staged.
          move_to_empty_slot(stage / "0", ready);
        }
        if (regular_file_exists(ready)) {
          for (std::size_t index = 1; index < backup_count_; ++index) {
            const auto previous = stage / std::to_string(index);
            if (regular_file_exists(previous)) {
              move_to_empty_slot(previous, backup_path(index + 1));
            }
          }
          const auto expired = stage / std::to_string(backup_count_);
          if (regular_file_exists(expired)) {
            fs::remove(expired);
          }
          move_to_empty_slot(ready, backup_path(1));
        }
        // Removing a directory fails if anything remains in it.
        fs::remove(stage);
      }

      fs::path path_;
      std::size_t max_bytes_;
      std::size_t backup_count_;
      std::ofstream stream_;
      std::uintmax_t current_size_ = 0;
    };

    class FormattedCallbackSink final: public spdlog::sinks::base_sink<std::mutex> {
    public:
      explicit FormattedCallbackSink(std::function<void(const std::string &)> callback):
          callback_(std::move(callback)) {
        if (!callback_) {
          throw std::invalid_argument("A logging callback is required");
        }
      }

    protected:
      void sink_it_(const spdlog::details::log_msg &record) override {
        spdlog::memory_buf_t text;
        formatter_->format(record, text);
        callback_(std::string(text.data(), text.size()));
      }

      void flush_() override {}

    private:
      std::function<void(const std::string &)> callback_;
    };

    std::string escaped(std::string_view value, bool field) {
      constexpr std::string_view hex = "0123456789abcdef";
      std::string result;
      for (const unsigned char c : value) {
        if (c < 32 || c == 127 || (field && (c == '[' || c == ']'))) {
          result += "\\x";
          result += hex[c >> 4];
          result += hex[c & 15];
        } else {
          result += static_cast<char>(c);
        }
      }
      return result;
    }

    std::string normalized(std::string path) {
      std::replace(path.begin(), path.end(), '\\', '/');
      while (path.size() > 1 && path.back() == '/') {
        path.pop_back();
      }
      while (path.compare(0, 2, "./") == 0) {
        path.erase(0, 2);
      }
      return path;
    }

    std::string timestamp_text(spdlog::log_clock::time_point timestamp) {
      const auto millis = std::chrono::floor<std::chrono::milliseconds>(timestamp.time_since_epoch());
      const auto seconds = std::chrono::floor<std::chrono::seconds>(millis);
      const auto time = spdlog::log_clock::to_time_t(spdlog::log_clock::time_point(seconds));
      std::tm utc {};
#ifdef _WIN32
      const bool valid = gmtime_s(&utc, &time) == 0;
#else
      const bool valid = gmtime_r(&time, &utc) != nullptr;
#endif
      if (!valid) {
        throw std::out_of_range("Logging timestamp is outside the platform range");
      }
      std::ostringstream output;
      output.imbue(std::locale::classic());
      output << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S") << '.' << std::setfill('0') << std::setw(3) << (millis - seconds).count() << 'Z';
      return output.str();
    }
  }  // namespace

  std::string source_path(std::string file, std::string project_root) {
    file = normalized(std::move(file));
    project_root = normalized(std::move(project_root));
    auto comparable_file = file;
    auto comparable_root = project_root;
    if (project_root.size() > 1 && project_root[1] == ':') {
      const auto lower = [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
      };
      std::transform(comparable_file.begin(), comparable_file.end(), comparable_file.begin(), lower);
      std::transform(comparable_root.begin(), comparable_root.end(), comparable_root.begin(), lower);
    }
    const auto prefix = comparable_root == "/" ? "/" : comparable_root + '/';
    if (!project_root.empty() && comparable_file.compare(0, prefix.size(), prefix) == 0) {
      file.erase(0, prefix.size());
    }
    return file.empty() ? "unknown" : file;
  }

  Formatter::Formatter(Options options):
      options_(std::move(options)) {
    auto &secrets = options_.secrets;
    secrets.erase(std::remove(secrets.begin(), secrets.end(), ""), secrets.end());
    std::stable_sort(secrets.begin(), secrets.end(), [](const auto &left, const auto &right) {
      return left.size() > right.size();
    });
  }

  std::string Formatter::redact(std::string text) const {
    for (const auto &secret : options_.secrets) {
      std::size_t offset = 0;
      while ((offset = text.find(secret, offset)) != std::string::npos) {
        text.replace(offset, secret.size(), "***");
        offset += 3;
      }
    }
    return text;
  }

  void Formatter::format(const spdlog::details::log_msg &record, spdlog::memory_buf_t &destination) {
    const auto label = names.at(static_cast<std::size_t>(record.level));
    const auto file = source_path(record.source.filename ? record.source.filename : "", options_.project_root);
    const auto category = record.logger_name.size() == 0 ? std::string("app") : std::string(record.logger_name.data(), record.logger_name.size());
    const auto time = timestamp_text(record.time);
    const auto thread = record.thread_id == 0 ? "?" : std::to_string(record.thread_id);
    auto prefix = time + " [" + std::string(label) + "] [" + escaped(redact(category), true) + "] [thread=" + thread + "] ";
    if (file != "unknown" && record.source.line > 0) {
      prefix += "[" + escaped(redact(file), true) + ":" + std::to_string(record.source.line) + "] ";
    } else if (record.source.line == external_source().line) {
      prefix += "[external] ";
    }
    const auto message = redact(std::string(record.payload.data(), record.payload.size()));
    record.color_range_start = destination.size() + time.size() + 2;
    record.color_range_end = record.color_range_start + label.size();
    std::size_t start = 0;
    const auto append_line = [&](std::size_t end) {
      const auto text = prefix + escaped(std::string_view(message).substr(start, end - start), false) + '\n';
      destination.append(text.data(), text.data() + text.size());
    };
    for (std::size_t i = 0; i < message.size(); ++i) {
      if (message[i] == '\r' || message[i] == '\n') {
        append_line(i);
        if (message[i] == '\r' && i + 1 < message.size() && message[i + 1] == '\n') {
          ++i;
        }
        start = i + 1;
      }
    }
    append_line(message.size());
  }

  std::unique_ptr<spdlog::formatter> Formatter::clone() const {
    return std::make_unique<Formatter>(options_);
  }

  std::shared_ptr<spdlog::logger> make_logger(std::string name, std::vector<spdlog::sink_ptr> sinks, const Options &options) {
    for (const auto &sink : sinks) {
      if (!sink) {
        throw std::invalid_argument("Logging sinks must not be null");
      }
    }
    auto logger = std::make_shared<spdlog::logger>(std::move(name), sinks.begin(), sinks.end());
    logger->set_level(spdlog::level::trace);
    logger->set_formatter(std::make_unique<Formatter>(options));
    logger->flush_on(spdlog::level::trace);
    return logger;
  }

  std::shared_ptr<spdlog::sinks::stdout_color_sink_mt> console_sink(spdlog::color_mode mode) {
    auto sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>(mode);
#ifdef _WIN32
    // Win32 foreground bits: blue=1, green=2, red=4, intensity=8.
    sink->set_color(spdlog::level::trace, 5);
    sink->set_color(spdlog::level::debug, 1);
    sink->set_color(spdlog::level::info, 2);
    sink->set_color(spdlog::level::warn, 6);
    sink->set_color(spdlog::level::err, 4);
    sink->set_color(spdlog::level::critical, 12);
#else
    sink->set_color(spdlog::level::trace, sink->magenta);
    sink->set_color(spdlog::level::debug, sink->blue);
    sink->set_color(spdlog::level::info, sink->green);
    sink->set_color(spdlog::level::warn, sink->yellow);
    sink->set_color(spdlog::level::err, sink->red);
    constexpr spdlog::string_view_t bright_red {"\033[91m", 5};
    sink->set_color(spdlog::level::critical, bright_red);
#endif
    return sink;
  }

  spdlog::sink_ptr rolling_file_sink(const std::filesystem::path &path, std::size_t max_bytes, std::size_t backup_count) {
    if (max_bytes == 0 || backup_count == 0 || backup_count > 200000) {
      throw std::invalid_argument("Positive logging limits and at most 200000 backups are required");
    }
    return std::make_shared<RollingFileSink>(path, max_bytes, backup_count);
  }

  spdlog::sink_ptr callback_sink(std::function<void(const std::string &)> callback) {
    return std::make_shared<FormattedCallbackSink>(std::move(callback));
  }
}  // namespace lizardbyte::common::logging
