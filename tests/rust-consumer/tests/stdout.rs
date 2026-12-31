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
