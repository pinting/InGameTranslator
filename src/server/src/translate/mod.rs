//! Translation engines behind one interface, with a shared LRU cache.

mod llm;
mod marian;
mod online;

use std::collections::{HashMap, VecDeque};
use std::sync::Mutex;

use anyhow::Result;

pub use llm::{LlamaDevice, LlamaOptions, LlamaServer, OpenAiChat};
pub use marian::Marian;
pub use online::Google;

pub trait Translate: Send + Sync {
    fn name(&self) -> String;
    /// Translates every text; the output has the same length and order.
    fn translate(&self, texts: &[String]) -> Result<Vec<String>>;
}

/// HTTP client for the online engines.
pub(crate) fn http_agent(timeout: std::time::Duration) -> ureq::Agent {
    let config = ureq::Agent::config_builder().timeout_global(Some(timeout));
    #[cfg(windows)]
    let config = config.tls_config(ureq::tls::TlsConfig::builder().provider(ureq::tls::TlsProvider::NativeTls).build());
    config.build().into()
}

/// Wraps an engine with a bounded LRU cache: game text repeats a lot.
pub struct Cached {
    inner: Box<dyn Translate>,
    cache: Mutex<Lru>,
}

impl Cached {
    pub fn new(inner: Box<dyn Translate>) -> Cached {
        Cached { inner, cache: Mutex::new(Lru::new(2048)) }
    }

    pub fn name(&self) -> String {
        self.inner.name()
    }

    pub fn translate(&self, texts: &[String]) -> Result<Vec<String>> {
        let mut out: Vec<Option<String>> = {
            let mut cache = self.cache.lock().unwrap();
            texts.iter().map(|t| cache.get(t)).collect()
        };
        let mut missing: Vec<String> = Vec::new();
        for (text, slot) in texts.iter().zip(&out) {
            if slot.is_none() && !missing.contains(text) {
                missing.push(text.clone());
            }
        }
        if !missing.is_empty() {
            let translated = self.inner.translate(&missing)?;
            let mut cache = self.cache.lock().unwrap();
            for (src, dst) in missing.iter().zip(translated) {
                cache.put(src.clone(), dst);
            }
            for (text, slot) in texts.iter().zip(out.iter_mut()) {
                if slot.is_none() {
                    *slot = cache.get(text);
                }
            }
        }
        Ok(out.into_iter().map(Option::unwrap_or_default).collect())
    }
}

struct Lru {
    capacity: usize,
    map: HashMap<String, String>,
    order: VecDeque<String>, // least recently used first
}

impl Lru {
    fn new(capacity: usize) -> Lru {
        Lru { capacity, map: HashMap::new(), order: VecDeque::new() }
    }

    fn touch(&mut self, key: &str) {
        if let Some(pos) = self.order.iter().position(|k| k == key) {
            let k = self.order.remove(pos).unwrap();
            self.order.push_back(k);
        }
    }

    fn get(&mut self, key: &str) -> Option<String> {
        let value = self.map.get(key).cloned()?;
        self.touch(key);
        Some(value)
    }

    fn put(&mut self, key: String, value: String) {
        if self.map.insert(key.clone(), value).is_some() {
            self.touch(&key);
            return;
        }
        self.order.push_back(key);
        while self.order.len() > self.capacity {
            let old = self.order.pop_front().unwrap();
            self.map.remove(&old);
        }
    }
}

/// English name of a language code, for LLM prompts.
pub fn language_name(code: &str) -> String {
    const NAMES: &[(&str, &str)] = &[
        ("en", "English"), ("es", "Spanish"), ("fr", "French"), ("de", "German"), ("it", "Italian"),
        ("pt", "Portuguese"), ("ru", "Russian"), ("ja", "Japanese"), ("ko", "Korean"), ("zh", "Chinese"),
        ("zh-hant", "Traditional Chinese"), ("pl", "Polish"), ("cs", "Czech"), ("nl", "Dutch"), ("tr", "Turkish"),
        ("uk", "Ukrainian"), ("ar", "Arabic"), ("vi", "Vietnamese"), ("th", "Thai"), ("id", "Indonesian"),
        ("hi", "Hindi"), ("hu", "Hungarian"), ("sv", "Swedish"), ("ro", "Romanian"),
    ];
    let low = code.trim().to_ascii_lowercase();
    let short = low.split('-').next().unwrap_or("").to_owned();
    NAMES
        .iter()
        .find(|(c, _)| *c == low)
        .or_else(|| NAMES.iter().find(|(c, _)| *c == short))
        .map_or_else(|| code.to_owned(), |(_, name)| (*name).to_owned())
}

/// Tidies LLM output: strips code fences and wrapping quotes, and maps typographic punctuation
/// to ASCII so in-game fonts never show missing glyphs.
pub fn clean_llm_output(raw: &str) -> String {
    let mut text = raw.trim();
    if let Some(rest) = text.strip_prefix("```") {
        text = rest.split_once('\n').map_or("", |(_, body)| body);
        text = text.rsplit_once("```").map_or(text, |(body, _)| body).trim();
    }
    let mut text = text
        .replace(['\u{2018}', '\u{2019}'], "'")
        .replace(['\u{201c}', '\u{201d}'], "\"")
        .replace(['\u{2013}', '\u{2014}'], "-")
        .replace('\u{2026}', "...");
    let bytes = text.as_bytes();
    if bytes.len() >= 2 && bytes[0] == bytes[bytes.len() - 1] && matches!(bytes[0], b'"' | b'\'') {
        text = text[1..text.len() - 1].trim().to_owned();
    }
    text
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Upper(Mutex<usize>);
    impl Translate for Upper {
        fn name(&self) -> String {
            "upper".into()
        }
        fn translate(&self, texts: &[String]) -> Result<Vec<String>> {
            *self.0.lock().unwrap() += texts.len();
            Ok(texts.iter().map(|t| t.to_uppercase()).collect())
        }
    }

    #[test]
    fn cache_translates_each_text_once() {
        let cached = Cached::new(Box::new(Upper(Mutex::new(0))));
        let texts = vec!["a".to_string(), "b".into(), "a".into()];
        assert_eq!(cached.translate(&texts).unwrap(), ["A", "B", "A"]);
        assert_eq!(cached.translate(&texts[..1]).unwrap(), ["A"]);
    }

    #[test]
    fn lru_evicts_oldest() {
        let mut lru = Lru::new(2);
        lru.put("a".into(), "1".into());
        lru.put("b".into(), "2".into());
        assert!(lru.get("a").is_some());
        lru.put("c".into(), "3".into());
        assert!(lru.get("b").is_none());
        assert!(lru.get("a").is_some() && lru.get("c").is_some());
    }

    #[test]
    fn cleans_llm_output() {
        assert_eq!(clean_llm_output("\"It\u{2019}s fine\u{2026}\""), "It's fine...");
        assert_eq!(clean_llm_output("```\nHello\n```"), "Hello");
        assert_eq!(language_name("pt-BR"), "Portuguese");
        assert_eq!(language_name("xx"), "xx");
    }
}
