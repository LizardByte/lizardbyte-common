use std::io::Write;
use std::sync::Arc;
use std::time::{Duration, UNIX_EPOCH};

use spdlog::sink::{Sink, WriteSink};
use spdlog::{Level, LevelFilter};

use crate::logging::{self, Formatter, RollingWriter, Source, Thread};

#[test]
fn shared_golden_bytes() {
    let formatter = Formatter::new(
        "/workspace/project",
        vec!["secret".into(), "secret-long".into(), "".into()],
    );
    let time = UNIX_EPOCH + Duration::from_millis(123);
    let thread = Thread {
        id: Some(42),
        name: None,
    };
    let mut actual = String::new();
    for level in [
        Level::Trace,
        Level::Debug,
        Level::Info,
        Level::Warn,
        Level::Error,
        Level::Critical,
    ] {
        let (text, range) = formatter.render(
            time,
            level,
            "network",
            thread,
            Source::Location("/workspace/project/src/client.cpp", 42),
            "héllo",
        );
        assert_eq!(&text[range], level.as_str().to_ascii_uppercase());
        actual += &text;
    }
    actual += &formatter
        .render(
            time,
            Level::Info,
            "net]\n",
            thread,
            Source::Location("/workspace/project/src/client.cpp", 42),
            "secret-long\r\nnext\t\x1b[31m",
        )
        .0;
    actual += &formatter
        .render(
            time,
            Level::Info,
            "",
            Thread::default(),
            Source::Unknown,
            "metadata absent",
        )
        .0;
    actual += &formatter
        .render(
            time,
            Level::Error,
            "codec",
            thread,
            Source::External,
            "no source",
        )
        .0;
    actual += &formatter
        .render(
            time,
            Level::Warn,
            "codec",
            thread,
            Source::Location("/deps/codec.cpp", 9),
            "original source",
        )
        .0;
    assert_eq!(
        actual.as_bytes(),
        include_bytes!("../tests/fixtures/logging-format.txt")
    );
}

#[test]
fn empty_messages_and_trailing_newlines_are_preserved() {
    let formatter = Formatter::default();
    let time = UNIX_EPOCH + Duration::from_millis(123);
    let thread = Thread {
        id: None,
        name: Some("worker"),
    };
    let prefix = "1970-01-01T00:00:00.123Z [INFO] [app] [thread=?:worker] ";
    assert_eq!(
        formatter
            .render(time, Level::Info, "", thread, Source::Location("", 1), "")
            .0,
        format!("{prefix}\n")
    );
    assert_eq!(
        formatter
            .render(
                time,
                Level::Info,
                "",
                thread,
                Source::Location("unused", 0),
                "x\r"
            )
            .0,
        format!("{prefix}x\n{prefix}\n")
    );
}

#[test]
fn source_locations_keep_consumer_root() {
    for (file, root, expected) in [
        (
            "C:\\Projects\\App\\src\\main.rs",
            "c:/projects/app/",
            "src/main.rs",
        ),
        ("/app2/src/main.rs", "/app", "/app2/src/main.rs"),
        ("./src/main.rs", "/app", "src/main.rs"),
        ("/src/main.rs", "/", "src/main.rs"),
        ("", "", "unknown"),
    ] {
        assert_eq!(logging::source_path(file, root), expected);
    }
}

#[test]
fn rotation_preserves_exact_boundary_unicode_and_restart() {
    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("nested/application.log");
    let formatter = Formatter::default();
    let text = formatter
        .render(
            UNIX_EPOCH + Duration::from_millis(123),
            Level::Info,
            "test",
            Thread::default(),
            Source::Unknown,
            "é",
        )
        .0;
    for _ in 0..7 {
        let mut writer = RollingWriter::new(&path, text.len() as u64 * 2, 2).unwrap();
        writer.write_all(text.as_bytes()).unwrap();
        writer.flush().unwrap();
    }
    assert_eq!(std::fs::read(&path).unwrap(), text.as_bytes());
    assert_eq!(
        std::fs::read(path.with_file_name("application.1.log")).unwrap(),
        (text.clone() + &text).as_bytes()
    );
    assert_eq!(
        std::fs::read(path.with_file_name("application.2.log")).unwrap(),
        (text.clone() + &text).as_bytes()
    );
    assert!(!path.with_file_name("application.3.log").exists());
}

#[test]
fn unnamed_logger_keeps_facade_targets_and_native_category() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("bridge.log");
    let sink =
        logging::rolling_file_sink(&path, logging::MAX_BYTES, logging::BACKUP_COUNT).unwrap();
    let logger = logging::make_logger("", vec![sink], &Formatter::default()).unwrap();
    spdlog::init_log_crate_proxy().unwrap();
    spdlog::log_crate_proxy().set_logger(Some(logger.clone()));
    log::set_max_level(log::LevelFilter::Info);
    log::warn!(target: "player::video", "via log");
    spdlog::info!(logger: logger, "native");
    logger.flush();
    spdlog::log_crate_proxy().set_logger(None);
    let output = std::fs::read_to_string(path).unwrap();
    let lines: Vec<_> = output.lines().collect();
    assert_eq!(lines.len(), 2);
    assert!(lines[0].contains("[WARN] [player::video] [thread="));
    assert!(lines[0].ends_with("via log"));
    assert!(lines[1].contains("[INFO] [app] [thread="));
    assert!(lines[1].ends_with("native"));
}

#[test]
fn async_sink_retains_the_producer_thread_on_each_line() {
    use spdlog::sink::AsyncPoolSink;
    use spdlog::ThreadPool;

    let sync = WriteSink::builder()
        .target(Vec::<u8>::new())
        .build_arc()
        .unwrap();
    let queued = WriteSink::builder()
        .target(Vec::<u8>::new())
        .build_arc()
        .unwrap();
    let pool = ThreadPool::builder().build_arc().unwrap();
    let asynchronous = AsyncPoolSink::builder()
        .sink(queued.clone())
        .thread_pool(pool.clone())
        .build_arc()
        .unwrap();
    let logger = logging::make_logger(
        "worker",
        vec![sync.clone(), asynchronous],
        &Formatter::default(),
    )
    .unwrap();
    spdlog::info!(logger: logger, "first line\nsecond line");
    drop(logger);
    drop(pool);
    let output = String::from_utf8(queued.clone_target()).unwrap();
    assert_eq!(output.as_bytes(), sync.clone_target());
    assert_eq!(output.matches("[thread=").count(), 2);
    assert!(output.ends_with("second line\n"));
}

#[test]
fn oversized_records_remain_intact_without_empty_backups() {
    let directory = tempfile::tempdir().unwrap();
    for name in ["large.log", "noextension", ".hidden"] {
        let path = directory.path().join(name);
        let backup = match name {
            "large.log" => "large.1.log",
            "noextension" => "noextension.1",
            _ => ".hidden.1",
        };
        let mut writer = RollingWriter::new(&path, 1, 1).unwrap();
        writer.write_all(b"complete record").unwrap();
        assert!(!directory.path().join(backup).exists());
        writer.write_all(b"next").unwrap();
        drop(writer);
        assert_eq!(
            std::fs::read(directory.path().join(backup)).unwrap(),
            b"complete record"
        );
    }
}

#[test]
fn native_loggers_filter_share_sinks_and_capture_source() {
    let output = WriteSink::builder()
        .target(Vec::<u8>::new())
        .level_filter(LevelFilter::MoreSevereEqual(Level::Info))
        .build_arc()
        .unwrap();
    let warning = WriteSink::builder()
        .target(Vec::<u8>::new())
        .level_filter(LevelFilter::MoreSevereEqual(Level::Warn))
        .build_arc()
        .unwrap();
    let formatter = Formatter::new(env!("CARGO_MANIFEST_DIR"), vec!["secret".into()]);
    let first =
        logging::make_logger("first", vec![output.clone(), warning.clone()], &formatter).unwrap();
    let second =
        logging::make_logger("second", vec![output.clone(), warning.clone()], &formatter).unwrap();
    spdlog::debug!(logger: first, "ignored");
    spdlog::info!(logger: first, "hello");
    spdlog::warn!(logger: second, "secret");
    let text = output.with_target(|target| String::from_utf8(target.clone()).unwrap());
    assert!(!text.contains("ignored"));
    assert!(text.contains("[rust/tests.rs:"));
    let text = warning.with_target(|target| String::from_utf8(target.clone()).unwrap());
    assert_eq!(text.lines().count(), 1);
    assert!(text.contains("[second]") && text.contains("***"));
}

#[test]
fn native_writer_reports_transport_errors_and_continues_fanout() {
    struct FailingWriter;
    impl Write for FailingWriter {
        fn write(&mut self, _: &[u8]) -> std::io::Result<usize> {
            Err(std::io::Error::other("transport failed"))
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }
    let failed = WriteSink::builder()
        .target(FailingWriter)
        .build_arc()
        .unwrap();
    let memory = WriteSink::builder()
        .target(Vec::<u8>::new())
        .build_arc()
        .unwrap();
    let logger = logging::make_logger(
        "errors",
        vec![failed, memory.clone()],
        &Formatter::default(),
    )
    .unwrap();
    let errors = Arc::new(std::sync::atomic::AtomicUsize::new(0));
    let captured = errors.clone();
    logger.set_error_handler(move |_| {
        captured.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    });
    spdlog::warn!(logger: logger, "still delivered");
    assert_eq!(errors.load(std::sync::atomic::Ordering::Relaxed), 1);
    assert!(memory
        .with_target(|target| String::from_utf8(target.clone()).unwrap())
        .contains("still delivered"));
}

#[test]
fn native_sinks_serialize_concurrent_records() {
    let memory = WriteSink::builder()
        .target(Vec::<u8>::new())
        .build_arc()
        .unwrap();
    let logger =
        logging::make_logger("workers", vec![memory.clone()], &Formatter::default()).unwrap();
    let threads: Vec<_> = (0..4)
        .map(|_| {
            let logger = logger.clone();
            std::thread::spawn(move || {
                for _ in 0..25 {
                    spdlog::info!(logger: logger, "record");
                }
            })
        })
        .collect();
    for thread in threads {
        thread.join().unwrap();
    }
    assert_eq!(
        memory
            .with_target(|target| String::from_utf8(target.clone()).unwrap())
            .lines()
            .count(),
        100
    );
}

#[test]
fn invalid_limits_and_open_failures_are_reported() {
    for (size, count) in [(0, 1), (1, 0), (1, 200001)] {
        assert!(RollingWriter::new("unused.log", size, count).is_err());
    }
    let directory = tempfile::tempdir().unwrap();
    assert!(RollingWriter::new(directory.path(), 10, 1).is_err());
    let sink = logging::rolling_file_sink(directory.path().join("valid.log"), 10, 1).unwrap();
    sink.flush().unwrap();
    assert!(logging::console_sink().is_ok());
}

#[test]
fn invalid_paths_and_blocked_parent_directories_return_errors() {
    assert!(RollingWriter::new("", 10, 1).is_err());
    let directory = tempfile::tempdir().unwrap();
    let root = directory.path().ancestors().last().unwrap();
    assert_eq!(
        RollingWriter::new(root, 10, 1).err().unwrap().kind(),
        std::io::ErrorKind::InvalidInput
    );
    let parent = directory.path().join("not-a-directory");
    std::fs::write(&parent, b"keep this file").unwrap();
    assert!(RollingWriter::new(parent.join("app.log"), 10, 1).is_err());
    assert_eq!(std::fs::read(parent).unwrap(), b"keep this file");
}

#[cfg(unix)]
#[test]
fn reports_errors_when_checking_the_rotation_path() {
    use std::fs;

    let directory = tempfile::tempdir().unwrap();
    let filename = "a".repeat(255);
    let path = directory.path().join(&filename);
    fs::write(&path, b"existing log").unwrap();
    let stage = directory.path().join(format!("{filename}.rotation"));
    let expected = fs::symlink_metadata(stage).unwrap_err();
    assert_ne!(expected.kind(), std::io::ErrorKind::NotFound);

    let error = RollingWriter::new(&path, 1, 1).err().unwrap();
    assert_eq!(error.raw_os_error(), expected.raw_os_error());
    assert_eq!(fs::read(path).unwrap(), b"existing log");
}

#[test]
fn failed_rotation_preserves_records_and_recovers_after_the_obstruction_is_removed() {
    let directory = tempfile::tempdir().unwrap();
    for count in [1, logging::BACKUP_COUNT] {
        let parent = directory.path().join(count.to_string());
        let path = parent.join("recovery.log");
        let backup = parent.join("recovery.1.log");
        let mut writer = RollingWriter::new(&path, 3, count).unwrap();
        writer.write_all(b"one").unwrap();
        std::fs::create_dir(&backup).unwrap();
        std::fs::write(backup.join("keep"), b"occupied").unwrap();

        assert!(writer.write_all(b"two").is_err());
        assert_eq!(std::fs::read(&path).unwrap(), b"one");
        assert_eq!(std::fs::read(backup.join("keep")).unwrap(), b"occupied");
        assert!(!parent.join("recovery.2.log").exists());
        std::fs::remove_file(backup.join("keep")).unwrap();
        std::fs::remove_dir(&backup).unwrap();

        writer.write_all(b"two").unwrap();
        writer.flush().unwrap();
        assert_eq!(std::fs::read(backup).unwrap(), b"one");
        assert_eq!(std::fs::read(path).unwrap(), b"two");
    }
}

#[cfg(windows)]
#[test]
fn locked_active_and_backup_files_preserve_history_across_retries() {
    use std::fs::{self, OpenOptions};
    use std::os::windows::fs::OpenOptionsExt;

    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("app.log");
    let backups: Vec<_> = (1..=5)
        .map(|index| directory.path().join(format!("app.{index}.log")))
        .collect();
    for (index, backup) in backups.iter().enumerate() {
        fs::write(backup, index.to_string()).unwrap();
    }
    let mut writer = RollingWriter::new(&path, 1, logging::BACKUP_COUNT).unwrap();
    writer.write_all(b"first").unwrap();
    let reader = |path: &std::path::Path| {
        OpenOptions::new()
            .read(true)
            .share_mode(3)
            .open(path)
            .unwrap()
    };
    {
        let _reader = reader(&path);
        for _ in &backups {
            assert!(writer.write_all(b"blocked").is_err());
        }
        assert_eq!(fs::read(&path).unwrap(), b"first");
        for (index, backup) in backups.iter().enumerate() {
            assert_eq!(fs::read_to_string(backup).unwrap(), index.to_string());
        }
    }
    {
        let _reader = reader(&backups[2]);
        assert!(writer.write_all(b"blocked backup").is_err());
        writer.flush().unwrap();
        assert!(writer.write_all(b"still blocked").is_err());
    }
    writer.write_all(b"recovered").unwrap();
    assert_eq!(fs::read(&backups[0]).unwrap(), b"first");
    for (index, backup) in backups.iter().skip(1).enumerate() {
        assert_eq!(fs::read_to_string(backup).unwrap(), index.to_string());
    }
    assert_eq!(fs::read(&path).unwrap(), b"recovered");
    assert!(!directory.path().join("app.log.rotation").exists());
}

#[test]
fn opens_and_finishes_both_interrupted_rotation_phases() {
    use std::fs;

    for publishing in [false, true] {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("app.log");
        let stage = directory.path().join("app.log.rotation");
        fs::create_dir(&stage).unwrap();
        let second = directory.path().join("app.2.log");
        if publishing {
            fs::write(stage.join("ready"), b"active").unwrap();
            fs::write(&second, b"newer").unwrap();
            fs::write(stage.join("2"), b"older").unwrap();
        } else {
            fs::write(stage.join("0"), b"active").unwrap();
            fs::write(stage.join("1"), b"newer").unwrap();
            fs::write(&second, b"older").unwrap();
        }
        drop(RollingWriter::new(path, 20, 3).unwrap());
        assert_eq!(
            fs::read(directory.path().join("app.1.log")).unwrap(),
            b"active"
        );
        assert_eq!(fs::read(&second).unwrap(), b"newer");
        assert_eq!(
            fs::read(directory.path().join("app.3.log")).unwrap(),
            b"older"
        );
        assert!(!stage.exists());
    }
}

#[test]
fn cleans_up_after_an_interrupted_rotation_that_published_all_backups() {
    use std::fs;

    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("app.log");
    let stage = directory.path().join("app.log.rotation");
    let backup = directory.path().join("app.1.log");
    fs::create_dir(&stage).unwrap();
    fs::write(&backup, b"prior active log").unwrap();

    let mut writer = RollingWriter::new(&path, 1, 1).unwrap();
    writer.write_all(b"new active log").unwrap();
    assert_eq!(fs::read(path).unwrap(), b"new active log");
    assert_eq!(fs::read(backup).unwrap(), b"prior active log");
    assert!(!stage.exists());
}

#[test]
fn rejects_conflicts_in_rotation_staging_without_overwriting_files() {
    use std::fs;

    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("app.log");
    let stage = directory.path().join("app.log.rotation");
    fs::write(&stage, b"unrelated").unwrap();
    assert!(RollingWriter::new(&path, 1, 1).is_err());
    assert_eq!(fs::read(&stage).unwrap(), b"unrelated");
    fs::remove_file(&stage).unwrap();
    fs::create_dir(&stage).unwrap();
    fs::write(stage.join("0"), b"active").unwrap();
    fs::write(stage.join("1"), b"already staged").unwrap();
    let backup = directory.path().join("app.1.log");
    fs::write(&backup, b"unexpected").unwrap();
    assert!(RollingWriter::new(&path, 1, 1).is_err());
    assert_eq!(fs::read(stage.join("1")).unwrap(), b"already staged");
    assert_eq!(fs::read(backup).unwrap(), b"unexpected");
}

#[test]
fn pending_rotation_keeps_the_active_log_when_its_backup_slot_is_occupied() {
    use std::fs;

    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("app.log");
    let backup = directory.path().join("app.1.log");
    let stage = directory.path().join("app.log.rotation");
    fs::create_dir(&stage).unwrap();
    fs::write(stage.join("ready"), b"prior active log").unwrap();
    fs::write(&backup, b"unexpected").unwrap();

    let error = RollingWriter::new(&path, 1, 1).err().unwrap();
    assert_eq!(error.kind(), std::io::ErrorKind::AlreadyExists);
    assert_eq!(fs::read(stage.join("ready")).unwrap(), b"prior active log");
    assert_eq!(fs::read(&backup).unwrap(), b"unexpected");
    assert!(!path.exists());

    fs::remove_file(&backup).unwrap();
    let mut writer = RollingWriter::new(&path, 1, 1).unwrap();
    writer.write_all(b"new active log").unwrap();
    assert_eq!(fs::read(backup).unwrap(), b"prior active log");
    assert_eq!(fs::read(path).unwrap(), b"new active log");
    assert!(!stage.exists());
}

#[test]
fn preserves_all_files_when_the_active_log_conflicts_with_staging() {
    use std::fs;

    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("app.log");
    let backup = directory.path().join("app.1.log");
    let stage = directory.path().join("app.log.rotation");
    fs::write(&path, b"active").unwrap();
    fs::write(&backup, b"history").unwrap();
    fs::create_dir(&stage).unwrap();
    fs::write(stage.join("0"), b"conflicting active").unwrap();

    assert!(RollingWriter::new(&path, 1, 1).is_err());
    assert_eq!(fs::read(path).unwrap(), b"active");
    assert_eq!(fs::read(backup).unwrap(), b"history");
    assert_eq!(fs::read(stage.join("0")).unwrap(), b"conflicting active");
}

#[test]
fn an_open_writer_keeps_history_when_its_staging_directory_is_occupied() {
    use std::fs;

    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("app.log");
    let stage = directory.path().join("app.log.rotation");
    let mut writer = RollingWriter::new(&path, 1, logging::BACKUP_COUNT).unwrap();
    writer.write_all(b"first").unwrap();
    fs::create_dir(&stage).unwrap();
    fs::write(stage.join("unrelated"), b"keep").unwrap();
    assert!(writer.write_all(b"blocked").is_err());
    writer.flush().unwrap();
    assert_eq!(fs::read(&path).unwrap(), b"first");
    assert_eq!(fs::read(stage.join("unrelated")).unwrap(), b"keep");
    let backup = directory.path().join("app.1.log");
    assert!(!backup.exists());
    fs::remove_file(stage.join("unrelated")).unwrap();
    // An empty staging directory also remains when the active rename is blocked.
    writer.write_all(b"recovered").unwrap();
    assert_eq!(fs::read(backup).unwrap(), b"first");
    assert_eq!(fs::read(path).unwrap(), b"recovered");
    assert!(!stage.exists());
}
