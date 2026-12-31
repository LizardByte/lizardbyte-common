/**
 * @file tests/cpp/test_logging.cpp
 * @brief Cross-language format and native spdlog integration tests.
 */

// standard includes
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <thread>

#ifdef _WIN32
  #include <spdlog/details/windows_include.h>
#endif

// lib includes
#include <spdlog/async.h>
#include <spdlog/details/os.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/ringbuffer_sink.h>

// local includes
#include <lizardbyte/common/logging.h>
#include <lizardbyte/common/testing.h>

namespace {
  namespace logging = lizardbyte::common::logging;
  using namespace std::chrono_literals;

  std::string read_file(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
  }

  std::string render(logging::Formatter &formatter, spdlog::level::level_enum level, const std::string &category, const std::string &message, spdlog::source_loc source = {"/workspace/project/src/client.cpp", 42, "test"}, std::size_t thread_id = 42) {
    spdlog::details::log_msg record {spdlog::log_clock::time_point(123ms), source, category, level, message};
    record.thread_id = thread_id;
    spdlog::memory_buf_t output;
    formatter.format(record, output);
    constexpr std::array<const char *, 6> labels {"TRACE", "DEBUG", "INFO", "WARN", "ERROR", "CRITICAL"};
    const auto label = labels.at(static_cast<std::size_t>(level));
    std::string rendered(output.data(), output.size());
    EXPECT_EQ(record.color_range_start, rendered.find(" [") + 2);
    EXPECT_EQ(rendered.substr(record.color_range_start, record.color_range_end - record.color_range_start), label);
    return rendered;
  }

  class LoggingTest: public testing::Test {
  protected:
    std::filesystem::path directory;

    void SetUp() override {
      directory = std::filesystem::temp_directory_path() / ("lb-logging-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
      std::filesystem::create_directories(directory);
    }

    void TearDown() override {
      std::filesystem::remove_all(directory);
    }
  };

  class WorkingDirectory {
  public:
    WorkingDirectory():
        path_(std::filesystem::current_path()) {}

    ~WorkingDirectory() {
      std::filesystem::current_path(path_);
    }

  private:
    std::filesystem::path path_;
  };

#ifdef _WIN32
  class LogReader {
  public:
    explicit LogReader(const std::filesystem::path &path):
        handle_(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {}

    ~LogReader() {
      if (is_open()) {
        CloseHandle(handle_);
      }
    }

    [[nodiscard]] bool is_open() const {
      return handle_ != INVALID_HANDLE_VALUE;
    }

  private:
    HANDLE handle_;
  };
#endif
}  // namespace

TEST(LoggingFormat, MatchesSharedGoldenBytes) {
  logging::Formatter formatter {{"/workspace/project", {"secret", "secret-long", ""}}};
  std::string actual;
  for (const auto level : {spdlog::level::trace, spdlog::level::debug, spdlog::level::info, spdlog::level::warn, spdlog::level::err, spdlog::level::critical}) {
    actual += render(formatter, level, "network", u8"héllo");
  }
  actual += render(formatter, spdlog::level::info, "net]\n", "secret-long\r\nnext\t\033[31m");
  actual += render(formatter, spdlog::level::info, "", "metadata absent", {}, 0);
  actual += render(formatter, spdlog::level::err, "codec", "no source", logging::external_source());
  actual += render(formatter, spdlog::level::warn, "codec", "original source", {"/deps/codec.cpp", 9, ""});
  EXPECT_EQ(actual, read_file(std::filesystem::path(LOGGING_FIXTURE_DIR) / "logging-format.txt"));
  auto cloned = formatter.clone();
  EXPECT_NE(cloned, nullptr);
}

TEST(LoggingFormat, PreservesEmptyMessagesAndTrailingNewlines) {
  logging::Formatter formatter;
  const std::string prefix = "1970-01-01T00:00:00.123Z [INFO] [app] [thread=42] ";
  EXPECT_EQ(render(formatter, spdlog::level::info, "", "", {}), prefix + '\n');
  EXPECT_EQ(render(formatter, spdlog::level::info, "", "x\r", {}), prefix + "x\n" + prefix + '\n');
}

TEST(LoggingFormat, ResolvesProjectRootWithoutWorkingDirectory) {
  EXPECT_EQ(logging::source_path("C:\\Projects\\App\\src\\main.cpp", "c:/projects/app/"), "src/main.cpp");
  EXPECT_EQ(logging::source_path("/app2/src/main.cpp", "/app"), "/app2/src/main.cpp");
  EXPECT_EQ(logging::source_path("./src/main.cpp", "/app"), "src/main.cpp");
  EXPECT_EQ(logging::source_path("/src/main.cpp", "/"), "src/main.cpp");
  EXPECT_EQ(logging::source_path("", ""), "unknown");
}

#ifdef _MSC_VER
TEST(LoggingFormat, RejectsTimestampsOutsideTheMsvcUtcRange) {
  logging::Formatter formatter;
  spdlog::details::log_msg record {spdlog::log_clock::time_point::max(), {}, "clock", spdlog::level::info, "invalid timestamp"};
  spdlog::memory_buf_t output;
  EXPECT_THROW(formatter.format(record, output), std::out_of_range);
  EXPECT_EQ(output.size(), 0);
}
#endif

TEST_F(LoggingTest, RotatesByUtf8BytesAndRetainsBackupsAcrossRestart) {
  const auto path = directory / "application.log";
  logging::Formatter formatter;
  const auto text = render(formatter, spdlog::level::info, "test", u8"é", {}, spdlog::details::os::thread_id());
  for (int i = 0; i < 7; ++i) {
    auto logger = logging::make_logger("test", {logging::rolling_file_sink(path, text.size() * 2, 2)});
    logger->log(spdlog::log_clock::time_point(123ms), {}, spdlog::level::info, u8"é");
    logger->flush();
  }
  EXPECT_EQ(read_file(path), text);
  EXPECT_EQ(read_file(directory / "application.1.log"), text + text);
  EXPECT_EQ(read_file(directory / "application.2.log"), text + text);
  EXPECT_FALSE(std::filesystem::exists(directory / "application.3.log"));
}

TEST_F(LoggingTest, OversizedRecordIsNotSplitOrRotatedFromEmptyFile) {
  auto logger = logging::make_logger("test", {logging::rolling_file_sink(directory / "large.log", 1, 1)});
  logger->info("complete record");
  EXPECT_FALSE(std::filesystem::exists(directory / "large.1.log"));
  logger->info("next record");
  EXPECT_NE(read_file(directory / "large.1.log").find("complete record"), std::string::npos);
}

TEST_F(LoggingTest, BlockedRotationPreservesActiveFileAndRetries) {
  for (const auto count : {1U, 5U}) {
    const auto parent = directory / std::filesystem::u8path(u8"\u65e5\u672c\u8a9e") / std::to_string(count);
    const auto path = parent / "app.log";
    const auto backup = parent / "app.1.log";
    auto logger = logging::make_logger("test", {logging::rolling_file_sink(path, 1, count)});
    int errors = 0;
    logger->set_error_handler([&](const auto &) {
      ++errors;
    });
    logger->info(u8"\u6700\u521d");
    const auto first = read_file(path);
    ASSERT_NE(first.find(u8"\u6700\u521d"), std::string::npos);
    ASSERT_TRUE(std::filesystem::create_directory(backup));
    std::ofstream(backup / "keep") << "occupied";
    logger->info("blocked");
    EXPECT_EQ(errors, 1);
    EXPECT_EQ(read_file(path), first);
    EXPECT_EQ(read_file(backup / "keep"), "occupied");
    EXPECT_FALSE(std::filesystem::exists(parent / "app.2.log"));
    ASSERT_TRUE(std::filesystem::remove(backup / "keep"));
    ASSERT_TRUE(std::filesystem::remove(backup));
    logger->info(u8"\u56de\u5fa9");
    EXPECT_EQ(read_file(backup), first);
    EXPECT_NE(read_file(path).find(u8"\u56de\u5fa9"), std::string::npos);
  }
}

TEST_F(LoggingTest, RotationStaysInTheOpeningDirectory) {
  const WorkingDirectory restore;
  const auto other = directory / "other";
  std::filesystem::create_directory(other);
  std::ofstream(other / "app.log") << "unrelated";
  std::filesystem::current_path(directory);
  auto logger = logging::make_logger("test", {logging::rolling_file_sink("app.log", 1)});
  logger->info("first");
  std::filesystem::current_path(other);
  logger->info("second");
  EXPECT_NE(read_file(directory / "app.1.log").find("first"), std::string::npos);
  EXPECT_NE(read_file(directory / "app.log").find("second"), std::string::npos);
  EXPECT_EQ(read_file(other / "app.log"), "unrelated");
  EXPECT_FALSE(std::filesystem::exists(other / "app.1.log"));
}

TEST_F(LoggingTest, ResumesAnInterruptedRotationWithoutRestagingPublishedBackups) {
  const auto path = directory / "app.log";
  const auto stage = directory / "app.log.rotation";
  ASSERT_TRUE(std::filesystem::create_directory(stage));
  std::ofstream(stage / "ready") << "active";
  std::ofstream(stage / "2") << "older";
  std::ofstream(directory / "app.2.log") << "newer";
  auto logger = logging::make_logger("test", {logging::rolling_file_sink(path)});
  logger->info("resumed");
  EXPECT_EQ(read_file(directory / "app.1.log"), "active");
  EXPECT_EQ(read_file(directory / "app.2.log"), "newer");
  EXPECT_EQ(read_file(directory / "app.3.log"), "older");
  EXPECT_NE(read_file(path).find("resumed"), std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(stage));
}

TEST_F(LoggingTest, RejectsOccupiedStagingPathsWithoutMovingHistory) {
  const auto path = directory / "app.log";
  const auto stage = directory / "app.log.rotation";
  auto logger = logging::make_logger("test", {logging::rolling_file_sink(path, 1)});
  int errors = 0;
  logger->set_error_handler([&](const auto &) {
    ++errors;
  });
  logger->info("first");
  const auto first = read_file(path);
  std::ofstream(stage) << "unrelated file";
  EXPECT_THROW((void) logging::rolling_file_sink(path), std::runtime_error);
  EXPECT_EQ(read_file(stage), "unrelated file");
  std::filesystem::remove(stage);
  std::filesystem::create_directory(stage);
  std::ofstream(stage / "unrelated") << "keep";
  logger->info("blocked");
  EXPECT_EQ(errors, 1);
  EXPECT_EQ(read_file(path), first);
  EXPECT_EQ(read_file(stage / "unrelated"), "keep");
  EXPECT_FALSE(std::filesystem::exists(directory / "app.1.log"));
  std::filesystem::remove(stage / "unrelated");
  logger->info("recovered");
  EXPECT_EQ(errors, 1);
  EXPECT_EQ(read_file(directory / "app.1.log"), first);
  EXPECT_FALSE(std::filesystem::exists(stage));
}

TEST_F(LoggingTest, PreservesAllFilesWhenTheActiveLogConflictsWithStaging) {
  const auto path = directory / "app.log";
  const auto backup = directory / "app.1.log";
  const auto stage = directory / "app.log.rotation";
  std::ofstream(path) << "active";
  std::ofstream(backup) << "history";
  ASSERT_TRUE(std::filesystem::create_directory(stage));
  std::ofstream(stage / "0") << "conflicting active";

  EXPECT_THROW((void) logging::rolling_file_sink(path, 1, 1), std::filesystem::filesystem_error);
  EXPECT_EQ(read_file(path), "active");
  EXPECT_EQ(read_file(backup), "history");
  EXPECT_EQ(read_file(stage / "0"), "conflicting active");
}

TEST_F(LoggingTest, PreservesAnExistingStagedBackupOnConflict) {
  const auto stage = directory / "app.log.rotation";
  std::filesystem::create_directory(stage);
  std::ofstream(stage / "0") << "active";
  std::ofstream(stage / "1") << "staged";
  const auto backup = directory / "app.1.log";
  std::ofstream(backup) << "conflict";
  EXPECT_THROW((void) logging::rolling_file_sink(directory / "app.log"), std::runtime_error);
  EXPECT_EQ(read_file(stage / "1"), "staged");
  EXPECT_EQ(read_file(backup), "conflict");
}

#ifdef _WIN32
TEST_F(LoggingTest, LockedActiveLogDoesNotAgeBackupsAndLockedBackupCanBeRetried) {
  const auto path = directory / "app.log";
  const auto backup = [&](int index) {
    return directory / ("app." + std::to_string(index) + ".log");
  };
  for (int index = 1; index <= 5; ++index) {
    std::ofstream(backup(index)) << index;
  }
  auto logger = logging::make_logger("test", {logging::rolling_file_sink(path, 1)});
  int errors = 0;
  logger->set_error_handler([&](const auto &) {
    ++errors;
  });
  logger->info("first");
  const auto first = read_file(path);
  {
    const LogReader reader(path);
    ASSERT_TRUE(reader.is_open());
    for (int attempt = 0; attempt < 5; ++attempt) {
      logger->info("blocked");
    }
    EXPECT_EQ(errors, 5);
    EXPECT_EQ(read_file(path), first);
    for (int index = 1; index <= 5; ++index) {
      EXPECT_EQ(read_file(backup(index)), std::to_string(index));
    }
  }
  {
    const LogReader reader(backup(3));
    ASSERT_TRUE(reader.is_open());
    logger->info("blocked backup");
    logger->info("still blocked");
    EXPECT_EQ(errors, 7);
  }
  logger->info("recovered");
  EXPECT_EQ(errors, 7);
  EXPECT_EQ(read_file(backup(1)), first);
  for (int index = 2; index <= 5; ++index) {
    EXPECT_EQ(read_file(backup(index)), std::to_string(index - 1));
  }
  EXPECT_NE(read_file(path).find("recovered"), std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(directory / "app.log.rotation"));
}
#endif

TEST(LoggingIntegration, MultipleNamedLoggersShareIndependentlyFilteredSinks) {
  std::ostringstream stream;
  auto output = std::make_shared<spdlog::sinks::ostream_sink_mt>(stream);
  output->set_level(spdlog::level::info);
  std::vector<std::string> received;
  auto callback = logging::callback_sink([&](const auto &text) {
    received.push_back(text);
  });
  callback->set_level(spdlog::level::warn);
  auto first = logging::make_logger("first", {output, callback}, {"", {"secret"}});
  auto second = logging::make_logger("second", {output, callback}, {"", {"secret"}});
  first->debug("ignored");
  LIZARDBYTE_LOG(first, spdlog::level::info, "hello {}", 1);
  second->warn("secret");
  first->flush();
  ASSERT_EQ(received.size(), 1);
  EXPECT_NE(received[0].find("[second]"), std::string::npos);
  EXPECT_NE(received[0].find("***"), std::string::npos);
  EXPECT_EQ(stream.str().find("ignored"), std::string::npos);
  EXPECT_NE(stream.str().find("test_logging.cpp:"), std::string::npos);
}

TEST(LoggingIntegration, FailuresUseNativeErrorHandlerAndOtherSinksStillRun) {
  auto failure = logging::callback_sink([](const auto &) {
    throw std::runtime_error("transport failed");
  });
  auto memory = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(2);
  auto logger = logging::make_logger("errors", {failure, memory});
  std::string error;
  logger->set_error_handler([&](const auto &message) {
    error = message;
  });
  logger->warn("still retained");
  EXPECT_NE(error.find("transport failed"), std::string::npos);
  ASSERT_EQ(memory->last_formatted().size(), 1);
}

TEST(LoggingIntegration, ConcurrentAndAsyncDeliveryUseNativeSinks) {
  std::atomic<int> count = 0;
  auto callback = logging::callback_sink([&](const auto &) {
    ++count;
  });
  auto logger = logging::make_logger("concurrent", {callback});
  std::vector<std::thread> workers;
  for (int i = 0; i < 4; ++i) {
    workers.emplace_back([&] {
      for (int j = 0; j < 50; ++j) {
        logger->info("record");
      }
    });
  }
  for (auto &worker : workers) {
    worker.join();
  }
  EXPECT_EQ(count, 200);
  std::string queued;
  auto async_sink = logging::callback_sink([&](const auto &text) {
    queued = text;
  });
  async_sink->set_formatter(std::make_unique<logging::Formatter>());
  {
    auto pool = std::make_shared<spdlog::details::thread_pool>(16, 1);
    auto async = std::make_shared<spdlog::async_logger>("async", async_sink, pool, spdlog::async_overflow_policy::block);
    async->log(logging::external_source(), spdlog::level::info, "queued\nsecond line");
    async->flush();
  }
  const auto origin = "[thread=" + std::to_string(spdlog::details::os::thread_id()) + "] [external] ";
  EXPECT_NE(queued.find(origin + "queued\n"), std::string::npos);
  EXPECT_NE(queued.find(origin + "second line\n"), std::string::npos);
  EXPECT_EQ(queued.find('\033'), std::string::npos);
}

TEST(LoggingIntegration, RejectsInvalidConfigurationAndSupportsPlainConsole) {
  EXPECT_THROW(static_cast<void>(logging::make_logger("test", {nullptr})), std::invalid_argument);
  EXPECT_THROW(static_cast<void>(logging::callback_sink({})), std::invalid_argument);
  EXPECT_THROW(static_cast<void>(logging::rolling_file_sink("unused.log", 0, 1)), std::invalid_argument);
  EXPECT_THROW(static_cast<void>(logging::rolling_file_sink("unused.log", 1, 0)), std::invalid_argument);
  EXPECT_THROW(static_cast<void>(logging::rolling_file_sink("unused.log", 1, 200001)), std::invalid_argument);
  EXPECT_NE(logging::console_sink(spdlog::color_mode::never), nullptr);
}
