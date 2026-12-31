use std::{fs, process::Command};

#[test]
fn consumer_writes_the_same_plain_records_to_redirected_stdout_and_file() {
    let directory = tempfile::tempdir().unwrap();
    let output = Command::new(env!("CARGO_BIN_EXE_logging-consumer"))
        .current_dir(directory.path())
        .output()
        .unwrap();
    assert!(output.status.success(), "{:?}", output.stderr);
    let file = fs::read(directory.path().join("logs/application.log")).unwrap();
    assert_eq!(output.stdout, file);
    let text = String::from_utf8(file).unwrap();
    assert_eq!(text.matches("[INFO] [network] [thread=").count(), 2);
    assert_eq!(text.matches("src/main.rs:").count(), 2);
    assert!(!text.contains('\x1b'));
    assert!(text.ends_with("Ready\n"));
}

#[test]
fn consumer_rotates_in_the_opening_directory_after_changing_working_directory() {
    let original = tempfile::tempdir().unwrap();
    let other = tempfile::tempdir().unwrap();
    let unrelated = other.path().join("logs/application.log");
    fs::create_dir(unrelated.parent().unwrap()).unwrap();
    fs::write(&unrelated, b"unrelated").unwrap();
    let output = Command::new(env!("CARGO_BIN_EXE_logging-consumer"))
        .current_dir(original.path())
        .arg(other.path())
        .output()
        .unwrap();
    assert!(output.status.success(), "{:?}", output.stderr);
    assert_eq!(fs::read(&unrelated).unwrap(), b"unrelated");
    assert!(!unrelated.with_file_name("application.1.log").exists());
    let file = original.path().join("logs/application.log");
    assert!(fs::read_to_string(&file)
        .unwrap()
        .ends_with("After rotation\n"));
    let backup = file.with_file_name("application.1.log");
    assert!(fs::read_to_string(backup).unwrap().ends_with("Ready\n"));
}
