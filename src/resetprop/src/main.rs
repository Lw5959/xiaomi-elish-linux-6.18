// elish618_resetprop — 独立无 Magisk/无 Root 的 Android 系统属性工具
// 仅依赖开源 prop-rs-android 直接操作 Android 属性区，用于开机阶段设置只读与内存属性。

use anyhow::{Context, Result, bail};
use clap::Parser;
use clap::error::ErrorKind;
use prop_rs_android::resetprop::ResetProp;
use prop_rs_android::sys_prop;
use std::fmt;
use std::fs::File;
use std::io::{BufRead, BufReader};
use std::time::Duration;

#[derive(Debug)]
struct WaitTimeoutError {
    name: String,
}

impl fmt::Display for WaitTimeoutError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "timeout waiting for {}", self.name)
    }
}

impl std::error::Error for WaitTimeoutError {}

#[derive(Parser)]
#[command(
    name = "resetprop",
    version,
    about = "Standalone Android system property tool",
    disable_help_subcommand = true
)]
#[allow(clippy::struct_excessive_bools)]
struct Args {
    /// 绕过 property_service，直接写内存属性区（用于 ro.* 与不落盘覆写）
    #[arg(short = 'n', long = "skip-svc")]
    skip_svc: bool,

    /// 同步操作持久化属性存储（persist.*）
    #[arg(short = 'p', long = "persistent")]
    persistent: bool,

    /// 仅读取持久化属性存储
    #[arg(short = 'P')]
    persist_only: bool,

    /// 删除指定属性
    #[arg(short = 'd', long = "delete")]
    delete: bool,

    /// 输出详细日志
    #[arg(short = 'v', long = "verbose")]
    verbose: bool,

    /// 等待属性出现或变更
    #[arg(short = 'w', long = "wait")]
    wait: bool,

    /// --wait 超时秒数
    #[arg(long = "timeout", value_parser = parse_timeout)]
    timeout: Option<Duration>,

    /// 从属性文件批量导入
    #[arg(short = 'f', long = "file")]
    file: Option<String>,

    /// 重建属性区
    #[arg(short = 'c', long = "rebuild", alias = "compact")]
    rebuild: bool,

    /// 显示 SELinux 上下文
    #[arg(short = 'Z')]
    show_context: bool,

    /// 配合 -c 强制重建全部属性区
    #[arg(long = "force")]
    force: bool,

    #[arg(
        allow_hyphen_values = true,
        trailing_var_arg = true,
        num_args = 0..=2,
        hide = true,
    )]
    arguments: Vec<String>,
}

fn parse_timeout(s: &str) -> Result<Duration> {
    let timeout: f64 = s.parse()?;
    Ok(Duration::try_from_secs_f64(timeout)?)
}

impl Args {
    fn name(&self) -> Option<&String> {
        self.arguments.first()
    }

    fn value(&self) -> Option<&String> {
        self.arguments.get(1)
    }
}

fn run(args: &[String]) -> Result<()> {
    let cli = match Args::try_parse_from(args) {
        Ok(cli) => cli,
        Err(err) => {
            if matches!(
                err.kind(),
                ErrorKind::DisplayHelp | ErrorKind::DisplayVersion
            ) {
                err.print()?;
                return Ok(());
            }
            return Err(anyhow::anyhow!("{err}"));
        }
    };

    sys_prop::init().context("Failed to initialize system property API")?;

    let rp = ResetProp {
        skip_svc: cli.skip_svc,
        persistent: cli.persistent,
        persist_only: cli.persist_only,
        verbose: cli.verbose,
        show_context: cli.show_context,
        rebuild: false,
    };

    let special_modes = u8::from(cli.wait) + u8::from(cli.delete) + u8::from(cli.file.is_some());
    if special_modes > 1 {
        bail!("multiple operation modes detected");
    }
    if cli.rebuild && !(special_modes == 0 || cli.delete) {
        bail!("Only -d can be used with -c");
    }

    if cli.wait {
        let name = cli.name().context("--wait requires a property name")?;
        let ok = rp
            .wait(
                name,
                cli.value().map(std::string::String::as_str),
                cli.timeout,
            )
            .context("wait failed")?;
        if !ok {
            return Err(WaitTimeoutError {
                name: name.to_owned(),
            }
            .into());
        }
        return Ok(());
    }

    if let Some(path) = &cli.file {
        let file = File::open(path).with_context(|| format!("Failed to open {path}"))?;
        let reader = BufReader::new(file);
        if rp
            .load_props(reader.lines())
            .context("Failed to load properties from file")?
        {
            eprintln!("resetprop: warning: rebuild is needed!");
        }
        return Ok(());
    }

    if cli.delete {
        let name = cli.name().context("--delete requires a property name")?;
        let deleted = rp.delete(name).context("delete failed")?;
        if !deleted {
            bail!("{name} not found");
        }
        if !cli.rebuild {
            return Ok(());
        }
    }

    if cli.rebuild {
        if let Some(name) = cli.name() {
            let ctx = if cli.show_context || cli.delete {
                sys_prop::get_context(name)?
            } else {
                name.to_owned()
            };
            rp.rebuild(&ctx)?;
        } else if !rp.rebuild_all(cli.force)? {
            eprintln!("resetprop: rebuild_all failed");
            std::process::exit(1);
        }
        return Ok(());
    }

    match (cli.name(), cli.value()) {
        (Some(name), Some(value)) => {
            if rp
                .set(name, value)
                .with_context(|| format!("Failed to set {name}"))?
            {
                eprintln!("resetprop: warning: rebuild is needed!");
            }
        }
        (Some(name), None) => match rp.get(name) {
            Some(val) => println!("{val}"),
            None => bail!("{name} not found"),
        },
        (None, None) => {
            let props = rp.list_all().context("Failed to list properties")?;
            for (name, value) in &props {
                println!("[{name}]: [{value}]");
            }
        }
        (None, Some(_)) => bail!("property name is required"),
    }

    Ok(())
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if let Err(err) = run(&args) {
        let code = if err.downcast_ref::<WaitTimeoutError>().is_some() {
            2
        } else {
            1
        };
        eprintln!("resetprop: {err:#}");
        std::process::exit(code);
    }
}
