//! LLM translation over the OpenAI chat-completions API: either an external server (Ollama,
//! LM Studio, ...) or a bundled `llama-server` that this process starts with a local GGUF model.

use std::net::TcpListener;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use anyhow::{anyhow, bail, Context, Result};
use serde_json::json;

use super::{clean_llm_output, http_agent, language_name, Translate};

/// Batch translation through any OpenAI-compatible endpoint, one request per batch.
pub struct OpenAiChat {
    base_url: String,
    model: String,
    api_key: String,
    source: String,
    dest: String,
    agent: ureq::Agent,
}

fn chat(agent: &ureq::Agent, base_url: &str, api_key: &str, body: serde_json::Value) -> Result<String> {
    let response: serde_json::Value = agent
        .post(format!("{base_url}/chat/completions"))
        .header("Authorization", format!("Bearer {api_key}"))
        .send_json(body)?
        .body_mut()
        .read_json()?;
    response["choices"][0]["message"]["content"]
        .as_str()
        .map(str::to_owned)
        .ok_or_else(|| anyhow!("chat response without content"))
}

impl OpenAiChat {
    pub fn new(base_url: &str, model: &str, source: &str, dest: &str) -> OpenAiChat {
        OpenAiChat {
            base_url: base_url.trim_end_matches('/').to_owned(),
            model: model.to_owned(),
            api_key: std::env::var("IGT_LLM_API_KEY").unwrap_or_else(|_| "local".into()),
            source: source.to_owned(),
            dest: dest.to_owned(),
            agent: http_agent(Duration::from_secs(30)),
        }
    }
}

impl Translate for OpenAiChat {
    fn name(&self) -> String {
        format!("llm({})", self.model)
    }

    fn translate(&self, texts: &[String]) -> Result<Vec<String>> {
        let prompt = format!(
            "Translate each video game text line from {} to natural {}. Return ONLY a JSON array of translated \
             strings in the exact same order, with no commentary.\nInput JSON: {}",
            language_name(&self.source),
            language_name(&self.dest),
            serde_json::to_string(texts)?
        );
        let body = json!({"model": self.model, "temperature": 0.1, "messages": [{"role": "user", "content": prompt}]});
        let content = clean_llm_output(&chat(&self.agent, &self.base_url, &self.api_key, body)?);
        let parsed: Vec<serde_json::Value> = serde_json::from_str(&content).context("LLM did not return a JSON array")?;
        if parsed.len() != texts.len() {
            bail!("LLM returned {} lines for {}", parsed.len(), texts.len());
        }
        Ok(parsed
            .into_iter()
            .map(|v| v.as_str().map_or_else(|| v.to_string(), str::to_owned).trim().to_owned())
            .collect())
    }
}

/// A `llama-server` child process serving a GGUF model (default: Tencent HY-MT1.5, a dedicated
/// translation model), queried one line at a time with the model's own prompt template.
pub struct LlamaServer {
    child: Child,
    base_url: String,
    model_name: String,
    dest: String,
    agent: ureq::Agent,
}

#[derive(Clone, Copy, Debug, clap::ValueEnum)]
pub enum LlamaDevice {
    Auto,
    Cpu,
    Cuda,
}

pub struct LlamaOptions<'a> {
    pub binary: &'a Path,
    pub model: &'a Path,
    pub device: LlamaDevice,
    pub gpu_layers: i32,
    pub context: u32,
    pub threads: usize,
}

impl LlamaServer {
    pub fn start(opts: &LlamaOptions, dest: &str) -> Result<LlamaServer> {
        if !opts.model.is_file() {
            bail!("GGUF model not found: {} (run get-llama.bat, or scripts/fetch_models.sh --llama)", opts.model.display());
        }
        let port = TcpListener::bind("127.0.0.1:0")?.local_addr()?.port();
        let bin_dir: PathBuf = opts.binary.parent().map(Path::to_path_buf).unwrap_or_default();
        let gpu_layers = if opts.gpu_layers < 0 { 99 } else { opts.gpu_layers };
        let mut cmd = Command::new(opts.binary);
        cmd.args(["--host", "127.0.0.1", "--port", &port.to_string(), "--flash-attn", "auto"])
            .arg("--model")
            .arg(opts.model)
            .args(["--ctx-size", &opts.context.to_string()])
            .args(["--threads", &opts.threads.to_string()])
            .args(["--n-gpu-layers", &gpu_layers.to_string()])
            .stdout(Stdio::null())
            .stderr(Stdio::null());
        match opts.device {
            LlamaDevice::Auto => {}
            // "none" keeps a CUDA build off the GPU entirely.
            LlamaDevice::Cpu => {
                cmd.args(["--device", "none"]);
            }
            // Naming the device makes llama-server exit when CUDA is not usable.
            LlamaDevice::Cuda => {
                cmd.args(["--device", "CUDA0"]);
            }
        }
        // llama.cpp ships its backends as shared libraries next to the binary.
        let (var, sep) = if cfg!(windows) { ("PATH", ";") } else { ("LD_LIBRARY_PATH", ":") };
        let old = std::env::var(var).unwrap_or_default();
        cmd.env(var, if old.is_empty() { bin_dir.display().to_string() } else { format!("{}{sep}{old}", bin_dir.display()) });
        let child = cmd.spawn().with_context(|| format!("starting {}", opts.binary.display()))?;

        let mut server = LlamaServer {
            child,
            base_url: format!("http://127.0.0.1:{port}/v1"),
            model_name: opts.model.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default(),
            dest: dest.to_owned(),
            agent: http_agent(Duration::from_secs(60)),
        };
        server.wait_ready(port)?;
        Ok(server)
    }

    fn wait_ready(&mut self, port: u16) -> Result<()> {
        let probe = http_agent(Duration::from_secs(2));
        let deadline = Instant::now() + Duration::from_secs(180);
        while Instant::now() < deadline {
            if let Some(status) = self.child.try_wait()? {
                bail!("llama-server exited during startup ({status})");
            }
            if probe.get(format!("http://127.0.0.1:{port}/health")).call().is_ok() {
                return Ok(());
            }
            std::thread::sleep(Duration::from_millis(250));
        }
        bail!("llama-server did not become ready within 180 s")
    }

    fn prompt(&self, text: &str) -> serde_json::Value {
        let dest = language_name(&self.dest);
        if self.model_name.to_ascii_lowercase().contains("hy-mt") {
            // HY-MT's official template (no system prompt).
            let content = format!("Translate the following segment into {dest}, without additional explanation.\n\n{text}");
            json!([{"role": "user", "content": content}])
        } else {
            let system = format!(
                "You are a fast video game translator. Translate to natural {dest}. Output ONLY the translated text \
                 with no quotes or explanation."
            );
            json!([{"role": "system", "content": system}, {"role": "user", "content": text}])
        }
    }
}

impl Translate for LlamaServer {
    fn name(&self) -> String {
        format!("llama({})", self.model_name)
    }

    fn translate(&self, texts: &[String]) -> Result<Vec<String>> {
        texts
            .iter()
            .map(|text| {
                let body = json!({
                    "messages": self.prompt(text), "temperature": 0.1, "top_p": 0.6, "top_k": 20,
                    "repeat_penalty": 1.05, "max_tokens": 256, "stream": false,
                });
                Ok(clean_llm_output(&chat(&self.agent, &self.base_url, "local", body)?))
            })
            .collect()
    }
}

impl Drop for LlamaServer {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}
