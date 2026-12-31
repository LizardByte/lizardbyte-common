use lizardbyte_common::logging::{self, Formatter, BACKUP_COUNT, MAX_BYTES};
use spdlog::sink::SinkPropAccess;
use spdlog::{Level, LevelFilter};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let changed_directory = std::env::args_os().nth(1);
    let format = Formatter::new(env!("CARGO_MANIFEST_DIR"), vec![]);
    let console = logging::console_sink()?;
    console.set_level_filter(LevelFilter::MoreSevereEqual(Level::Info));
    let max_bytes = changed_directory.as_ref().map_or(MAX_BYTES, |_| 1);
    let file = logging::rolling_file_sink("logs/application.log", max_bytes, BACKUP_COUNT)?;
    file.set_level_filter(LevelFilter::MoreSevereEqual(Level::Debug));
    let logger = logging::make_logger("network", vec![console, file], &format)?;
    spdlog::info!(logger: logger, "Connected to {}\nReady", "server");
    if let Some(directory) = changed_directory {
        std::env::set_current_dir(directory)?;
        spdlog::info!(logger: logger, "After rotation");
    }
    logger.flush();
    Ok(())
}
