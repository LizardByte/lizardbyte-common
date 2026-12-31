use lizardbyte_common::logging::{self, Formatter, BACKUP_COUNT, MAX_BYTES};
use spdlog::sink::SinkPropAccess;
use spdlog::{Level, LevelFilter};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let format = Formatter::new(env!("CARGO_MANIFEST_DIR"), vec![]);
    let console = logging::console_sink()?;
    console.set_level_filter(LevelFilter::MoreSevereEqual(Level::Info));
    let file = logging::rolling_file_sink("logs/application.log", MAX_BYTES, BACKUP_COUNT)?;
    file.set_level_filter(LevelFilter::MoreSevereEqual(Level::Debug));
    let logger = logging::make_logger("network", vec![console, file], &format)?;
    spdlog::info!(logger: logger, "Connected to {}\nReady", "server");
    logger.flush();
    Ok(())
}
