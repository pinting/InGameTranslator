//! Google Translate's public web endpoint (no API key; needs internet).

use std::time::Duration;

use anyhow::{anyhow, Result};

use super::{http_agent, Translate};

pub struct Google {
    source: String,
    dest: String,
    agent: ureq::Agent,
}

impl Google {
    pub fn new(source: &str, dest: &str) -> Google {
        Google { source: source.to_owned(), dest: dest.to_owned(), agent: http_agent(Duration::from_secs(10)) }
    }

    fn translate_one(&self, text: &str) -> Result<String> {
        let body: serde_json::Value = self
            .agent
            .get("https://translate.googleapis.com/translate_a/single")
            .query("client", "gtx")
            .query("sl", &self.source)
            .query("tl", &self.dest)
            .query("dt", "t")
            .query("q", text)
            .call()?
            .body_mut()
            .read_json()?;
        // [[["translated", "original", ...], ...], ...]: one entry per sentence.
        let sentences = body[0].as_array().ok_or_else(|| anyhow!("unexpected response"))?;
        Ok(sentences.iter().filter_map(|s| s[0].as_str()).collect())
    }
}

impl Translate for Google {
    fn name(&self) -> String {
        "online(google)".into()
    }

    fn translate(&self, texts: &[String]) -> Result<Vec<String>> {
        texts.iter().map(|t| self.translate_one(t)).collect()
    }
}
