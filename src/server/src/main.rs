//! InGameTranslator server: receives captured game frames over HTTP, finds and recognizes the
//! text (PP-OCRv5), translates it, and returns positioned translations to the client overlay.
//!
//! Everything it needs sits next to the executable, so the folder can be copied anywhere:
//!
//!   igt-server[.exe]
//!   onnxruntime.dll | libonnxruntime.so
//!   models/ocr/...        PP-OCRv5 detection + recognition
//!   models/opus-mt/<src>-<dst>/...   offline translation models
//!   models/gguf/...       optional, for --translator llama

mod image;
mod ocr;
mod service;
mod text;
mod translate;

use std::path::{Path, PathBuf};
use std::sync::Arc;

use anyhow::{anyhow, bail, Result};
use clap::{Parser, ValueEnum};
use tiny_http::{Header, Method, Request, Response, Server};

use image::Image;
use service::{Options, Service};
use translate::{Cached, Google, LlamaDevice, LlamaServer, Marian, OpenAiChat, Translate};

#[derive(Clone, Copy, Debug, PartialEq, ValueEnum)]
enum Engine {
    /// Offline opus-mt (ONNX); falls back to online if the language pair is not installed
    Local,
    /// Google Translate web endpoint (needs internet)
    Online,
    /// External OpenAI-compatible chat API (Ollama, LM Studio, llama-server, ...)
    Llm,
    /// Bundled llama-server with a local GGUF model (default: HY-MT1.5-1.8B)
    Llama,
}

#[derive(Clone, Copy, Debug, PartialEq, ValueEnum)]
enum DetModel {
    Mobile,
    Server,
}

#[derive(Parser, Debug)]
#[command(version, about = "InGameTranslator OCR + translation server", args_override_self = true)]
struct Args {
    /// Settings file [default: igt-server.ini next to the executable, if present]
    #[arg(long)]
    config: Option<PathBuf>,
    #[arg(long, env = "IGT_SERVER_HOST", default_value = "0.0.0.0")]
    host: String,
    #[arg(long, env = "IGT_SERVER_PORT", default_value_t = 8888)]
    port: u16,
    /// Language of the game text (ISO 639-1)
    #[arg(long, env = "IGT_SOURCE_LANG", default_value = "es")]
    source_lang: String,
    /// Language to translate into
    #[arg(long, env = "IGT_DEST_LANG", default_value = "en")]
    dest_lang: String,
    #[arg(long, env = "IGT_TRANSLATOR", value_enum, default_value = "local")]
    translator: Engine,
    /// Model folder [default: the first `models` folder next to or above the executable]
    #[arg(long, env = "IGT_MODELS_DIR")]
    models_dir: Option<PathBuf>,
    /// ONNX Runtime library [default: next to the executable]
    #[arg(long, env = "ORT_DYLIB_PATH")]
    ort_lib: Option<PathBuf>,
    /// CPU threads per model (0 = automatic: up to 4, more mostly adds contention with the game)
    #[arg(long, env = "IGT_THREADS", default_value_t = 0)]
    threads: usize,
    /// Longest side the text detector works at: lower is faster, higher finds smaller text
    #[arg(long, default_value_t = 960)]
    det_max_side: usize,
    /// Text detector: mobile (fast) or server (slower, finds harder text; needs the download)
    #[arg(long, value_enum, default_value = "mobile")]
    det_model: DetModel,
    /// Re-read lines below this confidence with the larger server recognizer, when installed
    /// (0 = never)
    #[arg(long, default_value_t = 0.8)]
    fallback_below: f32,
    /// Drop OCR lines below this recognition confidence
    #[arg(long, default_value_t = 0.45)]
    min_confidence: f32,
    /// Keep line fragments separate instead of grouping them into sentences
    #[arg(long)]
    no_group_lines: bool,
    /// Keep short HUD noise such as "03" or "S"
    #[arg(long)]
    no_filter_noise: bool,
    /// Append each new line and its translation to this file ("" disables)
    #[arg(long, env = "IGT_REPORT", default_value = "report.txt")]
    report: String,
    #[arg(long, env = "IGT_LLM_URL", default_value = "http://127.0.0.1:11434/v1")]
    llm_url: String,
    #[arg(long, env = "IGT_LLM_MODEL", default_value = "qwen2.5:3b")]
    llm_model: String,
    /// GGUF model [default: models/gguf/HY-MT1.5-1.8B-Q4_K_M.gguf]
    #[arg(long, env = "IGT_LLAMA_MODEL")]
    llama_model: Option<PathBuf>,
    /// llama-server binary [default: llama/llama-server next to the executable, else PATH]
    #[arg(long, env = "IGT_LLAMA_SERVER_BIN")]
    llama_server: Option<PathBuf>,
    /// Where llama-server runs the model: auto (GPU if there is one), cpu or cuda; falls back to the CPU
    #[arg(long, env = "IGT_LLAMA_DEVICE", value_enum, default_value_t = LlamaDevice::Auto)]
    llama_device: LlamaDevice,
    /// Layers to offload to the GPU (-1 = all, 0 = CPU only)
    #[arg(long, env = "IGT_LLAMA_GPU_LAYERS", default_value_t = -1, allow_hyphen_values = true)]
    llama_gpu_layers: i32,
    #[arg(long, env = "IGT_LLAMA_CTX", default_value_t = 1024)]
    llama_ctx: u32,
}

fn exe_dir() -> PathBuf {
    std::env::current_exe().ok().and_then(|p| p.parent().map(Path::to_path_buf)).unwrap_or_default()
}

fn find_models_dir() -> Result<PathBuf> {
    exe_dir()
        .ancestors()
        .chain(std::env::current_dir().iter().map(PathBuf::as_path))
        .map(|dir| dir.join("models"))
        .find(|dir| dir.join("ocr").is_dir())
        .ok_or_else(|| anyhow!("no models folder found next to the executable (run scripts/fetch_models.sh)"))
}

fn find_ort_lib() -> PathBuf {
    let name = if cfg!(windows) { "onnxruntime.dll" } else { "libonnxruntime.so" };
    let local = exe_dir().join(name);
    if local.exists() {
        local
    } else {
        PathBuf::from(name) // let the system loader search
    }
}

fn find_llama_server() -> PathBuf {
    let name = if cfg!(windows) { "llama-server.exe" } else { "llama-server" };
    let bundled = exe_dir().join("llama").join(name);
    if bundled.exists() {
        bundled
    } else {
        PathBuf::from(name)
    }
}

fn create_translator(args: &Args, models: &Path, threads: usize) -> Result<Box<dyn Translate>> {
    let (src, dst) = (args.source_lang.as_str(), args.dest_lang.as_str());
    Ok(match args.translator {
        Engine::Local => {
            let dir = models.join("opus-mt").join(format!("{src}-{dst}"));
            if dir.join("encoder.onnx").exists() {
                Box::new(Marian::load(&dir, threads)?)
            } else {
                eprintln!("No offline model for {src}-{dst} in {}; using online translation", dir.display());
                Box::new(Google::new(src, dst))
            }
        }
        Engine::Online => Box::new(Google::new(src, dst)),
        Engine::Llm => Box::new(OpenAiChat::new(&args.llm_url, &args.llm_model, src, dst)),
        Engine::Llama => {
            let model = args.llama_model.clone().unwrap_or_else(|| models.join("gguf/HY-MT1.5-1.8B-Q4_K_M.gguf"));
            let binary = args.llama_server.clone().unwrap_or_else(find_llama_server);
            let mut opts = translate::LlamaOptions {
                binary: &binary,
                model: &model,
                device: args.llama_device,
                gpu_layers: args.llama_gpu_layers,
                context: args.llama_ctx,
                threads,
            };
            // A missing or unusable GPU must never keep the translator from starting.
            Box::new(match LlamaServer::start(&opts, dst) {
                Err(e) if !matches!(opts.device, LlamaDevice::Cpu) && e.to_string().starts_with("llama-server ") => {
                    eprintln!("llama-server failed on the GPU ({e:#}); using the CPU");
                    opts.device = LlamaDevice::Cpu;
                    LlamaServer::start(&opts, dst)?
                }
                started => started?,
            })
        }
    })
}

fn json_response(status: u16, body: &impl serde::Serialize) -> Response<std::io::Cursor<Vec<u8>>> {
    let header = Header::from_bytes("Content-Type", "application/json").unwrap();
    Response::from_data(serde_json::to_vec(body).unwrap_or_default()).with_status_code(status).with_header(header)
}

fn header<'a>(req: &'a Request, name: &'static str) -> Option<&'a str> {
    req.headers().iter().find(|h| h.field.equiv(name)).map(|h| h.value.as_str())
}

fn handle(mut req: Request, service: &Service, args: &Args) {
    let response = match (req.method(), req.url()) {
        (Method::Get, "/health") => json_response(
            200,
            &serde_json::json!({
                "status": "ok",
                "engine": service.engine(),
                "source_lang": args.source_lang,
                "dest_lang": args.dest_lang,
                "last_stats": service.stats(),
            }),
        ),
        (Method::Post, "/reset") => {
            service.reset();
            json_response(200, &serde_json::json!({"status": "reset"}))
        }
        (Method::Post, "/") => match process(&mut req, service) {
            Ok((entries, stats)) => {
                let mut r = json_response(200, &entries);
                for (name, value) in [
                    ("X-IGT-OCR-Ms", stats.ocr_ms.to_string()),
                    ("X-IGT-Translate-Ms", stats.translate_ms.to_string()),
                    ("X-IGT-Total-Ms", stats.total_ms.to_string()),
                    ("X-IGT-Engine", stats.engine),
                ] {
                    if let Ok(h) = Header::from_bytes(name, value) {
                        r.add_header(h);
                    }
                }
                r
            }
            Err(e) => {
                eprintln!("Bad frame: {e:#}");
                json_response(400, &serde_json::json!({"error": format!("{e:#}")}))
            }
        },
        _ => json_response(404, &serde_json::json!({"error": "not found"})),
    };
    let _ = req.respond(response);
}

fn process(req: &mut Request, service: &Service) -> Result<(Vec<text::Entry>, service::Stats)> {
    let dim = |name: &'static str| header(req, name).and_then(|v| v.trim().parse::<usize>().ok()).unwrap_or(0);
    let (width, height) = (dim("X-Image-Width"), dim("X-Image-Height"));
    let format = header(req, "X-Image-Format").map(str::to_owned);
    let mut body = Vec::with_capacity(req.body_length().unwrap_or(0));
    req.as_reader().read_to_end(&mut body)?;
    if body.is_empty() {
        bail!("empty request body");
    }
    let image = Image::decode(&body, width, height, format.as_deref())?;
    service.process(&image)
}

/// Reads `key = value` lines of an INI file ([sections] and ; # comments are ignored) and turns
/// them into command-line options, so the file and the command line share one definition.
fn ini_options(path: &Path) -> Result<Vec<String>> {
    let text = std::fs::read_to_string(path).map_err(|e| anyhow!("reading {}: {e}", path.display()))?;
    let mut options = Vec::new();
    for line in text.lines().map(str::trim) {
        if line.is_empty() || line.starts_with([';', '#', '[']) {
            continue;
        }
        let (key, value) = line.split_once('=').ok_or_else(|| anyhow!("{}: bad line '{line}'", path.display()))?;
        let key = key.trim().replace('_', "-");
        match value.trim().trim_matches('"') {
            "true" | "yes" | "on" => options.push(format!("--{key}")),
            "false" | "no" | "off" => {}
            value => options.push(format!("--{key}={value}")),
        }
    }
    Ok(options)
}

/// The command line, preceded by the settings file's options (so the command line wins).
fn arguments() -> Result<Vec<String>> {
    let cli: Vec<String> = std::env::args().collect();
    let explicit = cli.iter().position(|a| a == "--config").and_then(|i| cli.get(i + 1)).map(PathBuf::from).or_else(
        || cli.iter().find_map(|a| a.strip_prefix("--config=")).map(PathBuf::from),
    );
    let default = exe_dir().join("igt-server.ini");
    let file = match explicit {
        Some(path) => Some(path),
        None => default.is_file().then_some(default),
    };
    let mut args = vec![cli.first().cloned().unwrap_or_default()];
    if let Some(file) = &file {
        args.extend(ini_options(file)?);
    }
    args.extend(cli.into_iter().skip(1));
    Ok(args)
}

fn main() -> Result<()> {
    let args = Args::parse_from(arguments()?);
    let threads = match args.threads {
        0 => std::thread::available_parallelism().map_or(4, |n| n.get().min(4)),
        n => n,
    };
    let models = match &args.models_dir {
        Some(dir) => dir.clone(),
        None => find_models_dir()?,
    };
    let ort_lib = args.ort_lib.clone().unwrap_or_else(find_ort_lib);
    ocr::init_runtime(&ort_lib)?;

    let ocr_options = ocr::OcrOptions {
        threads,
        det_max_side: args.det_max_side,
        det_server: args.det_model == DetModel::Server,
        fallback_below: args.fallback_below,
    };
    let ocr = ocr::Ocr::load(&models.join("ocr"), &args.source_lang, &ocr_options)?;
    let translator = Cached::new(create_translator(&args, &models, threads)?);
    let options = Options {
        min_confidence: args.min_confidence,
        group_lines: !args.no_group_lines,
        filter_noise: !args.no_filter_noise,
        report: (!args.report.is_empty()).then(|| PathBuf::from(&args.report)),
    };
    let service = Arc::new(Service::new(ocr, translator, options));

    let server = Server::http((args.host.as_str(), args.port)).map_err(|e| anyhow!("binding port {}: {e}", args.port))?;
    println!(
        "InGameTranslator server listening on http://{}:{} ({} -> {}, OCR PP-OCRv5, translator {}, models {})",
        args.host,
        args.port,
        args.source_lang,
        args.dest_lang,
        service.engine(),
        models.display()
    );
    let args = Arc::new(args);
    for req in server.incoming_requests() {
        let (service, args) = (Arc::clone(&service), Arc::clone(&args));
        std::thread::spawn(move || handle(req, &service, &args));
    }
    Ok(())
}
