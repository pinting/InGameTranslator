//! Offline neural translation: Helsinki-NLP opus-mt (MarianMT) exported to ONNX, greedy decoding.
//!
//! Expects a directory with `encoder.onnx`, `decoder.onnx`, `decoder_with_past.onnx`,
//! `tokenizer.json` and `config.json`, as produced by `scripts/fetch_models.sh`.

use std::path::Path;
use std::sync::Mutex;

use anyhow::{anyhow, Context, Result};
use ort::session::{Session, SessionInputValue};
use ort::value::Tensor;
use tokenizers::Tokenizer;

use super::Translate;
use crate::ocr::load_session;

pub struct Marian {
    pair: String,
    encoder: Mutex<Session>,
    decoder: Mutex<Session>,
    decoder_past: Mutex<Session>,
    tokenizer: Tokenizer,
    start_id: i64,
    eos_id: i64,
    pad_id: i64,
}

const MAX_SOURCE_TOKENS: usize = 256;

impl Marian {
    pub fn load(dir: &Path, threads: usize) -> Result<Marian> {
        let config: serde_json::Value = serde_json::from_slice(
            &std::fs::read(dir.join("config.json")).with_context(|| format!("reading {}", dir.display()))?,
        )?;
        let id = |key: &str| config[key].as_i64().ok_or_else(|| anyhow!("config.json lacks {key}"));
        let tokenizer = load_tokenizer(&dir.join("tokenizer.json"))?;
        Ok(Marian {
            pair: dir.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default(),
            encoder: Mutex::new(load_session(&dir.join("encoder.onnx"), threads)?),
            decoder: Mutex::new(load_session(&dir.join("decoder.onnx"), threads)?),
            decoder_past: Mutex::new(load_session(&dir.join("decoder_with_past.onnx"), threads)?),
            tokenizer,
            start_id: id("decoder_start_token_id")?,
            eos_id: id("eos_token_id")?,
            pad_id: id("pad_token_id")?,
        })
    }

    fn translate_one(&self, text: &str) -> Result<String> {
        let encoding = self.tokenizer.encode(text, true).map_err(|e| anyhow!("tokenize: {e}"))?;
        let mut ids: Vec<i64> = encoding.get_ids().iter().map(|&i| i as i64).collect();
        if ids.len() > MAX_SOURCE_TOKENS {
            ids.truncate(MAX_SOURCE_TOKENS - 1);
            ids.push(self.eos_id);
        }
        let n = ids.len();

        let (hidden_shape, hidden) = {
            let mut encoder = self.encoder.lock().unwrap();
            let outputs = encoder.run(ort::inputs![
                "input_ids" => Tensor::from_array(([1usize, n], ids))?,
                "attention_mask" => Tensor::from_array(([1usize, n], vec![1i64; n]))?,
            ])?;
            let (shape, data) = outputs[0].try_extract_tensor::<f32>()?;
            (shape.iter().map(|&d| d as usize).collect::<Vec<_>>(), data.to_vec())
        };

        // Greedy decoding. The first step runs the plain decoder, which also returns the attention
        // key/value cache ("present.*"); later steps feed it back ("past_key_values.*") to the
        // with-past decoder, so each step only computes the newest token.
        let mut output = vec![self.start_id];
        let mut past: Vec<(String, (Vec<i64>, Vec<f32>))> = Vec::new();
        let max_len = (n * 3 / 2 + 10).min(512);
        while output.len() < max_len && !repeats_itself(&output) {
            let first = past.is_empty();
            let mut session = if first { self.decoder.lock().unwrap() } else { self.decoder_past.lock().unwrap() };
            let mut inputs: Vec<(String, SessionInputValue)> = Vec::new();
            for input in session.inputs() {
                let name = input.name().to_owned();
                let value: SessionInputValue = match name.as_str() {
                    "input_ids" if first => Tensor::from_array(([1usize, 1], vec![self.start_id]))?.into(),
                    "input_ids" => Tensor::from_array(([1usize, 1], vec![*output.last().unwrap()]))?.into(),
                    "encoder_attention_mask" => Tensor::from_array(([1usize, n], vec![1i64; n]))?.into(),
                    "encoder_hidden_states" => Tensor::from_array((hidden_shape.clone(), hidden.clone()))?.into(),
                    "use_cache_branch" => Tensor::from_array(([1usize], vec![!first]))?.into(),
                    other => {
                        let key = other.replacen("past_key_values", "present", 1);
                        let (_, (shape, data)) =
                            past.iter().find(|(k, _)| *k == key).ok_or_else(|| anyhow!("no cache for {other}"))?;
                        Tensor::from_array((shape.clone(), data.clone()))?.into()
                    }
                };
                inputs.push((name, value));
            }
            let output_names: Vec<String> = session.outputs().iter().map(|o| o.name().to_owned()).collect();
            let outputs = session.run(inputs)?;
            let (shape, logits) = outputs["logits"].try_extract_tensor::<f32>()?;
            let vocab = shape[2] as usize;
            let last = &logits[logits.len() - vocab..];
            let next = last
                .iter()
                .enumerate()
                .filter(|&(k, _)| k as i64 != self.pad_id) // never emit padding
                .max_by(|a, b| a.1.total_cmp(b.1))
                .map(|(k, _)| k as i64)
                .unwrap_or(self.eos_id);
            // Keep the cache: the with-past decoder returns only the self-attention part, the
            // cross-attention (encoder) part from the first step stays valid.
            let mut fresh = Vec::new();
            for name in output_names.iter().filter(|n| n.starts_with("present")) {
                let (shape, data) = outputs[name.as_str()].try_extract_tensor::<f32>()?;
                fresh.push((name.clone(), (shape.to_vec(), data.to_vec())));
            }
            drop(outputs);
            past.retain(|(k, _)| !fresh.iter().any(|(f, _)| f == k));
            past.extend(fresh);
            if next == self.eos_id {
                break;
            }
            output.push(next);
        }
        let ids: Vec<u32> = output[1..].iter().map(|&i| i as u32).collect();
        self.tokenizer.decode(&ids, true).map_err(|e| anyhow!("detokenize: {e}"))
    }
}

/// Loads a tokenizer.json. Exports converted from SentencePiece without a character map carry
/// `"precompiled_charsmap": null`, which `tokenizers` rejects; SentencePiece's default
/// normalization for these models is NFKC, so that is substituted.
fn load_tokenizer(path: &Path) -> Result<Tokenizer> {
    let mut json: serde_json::Value =
        serde_json::from_slice(&std::fs::read(path).with_context(|| format!("reading {}", path.display()))?)?;
    let normalizer = &mut json["normalizer"];
    if normalizer["type"] == "Precompiled" && normalizer["precompiled_charsmap"].is_null() {
        *normalizer = serde_json::json!({"type": "NFKC"});
    }
    Tokenizer::from_bytes(serde_json::to_vec(&json)?).map_err(|e| anyhow!("{}: {e}", path.display()))
}

impl Translate for Marian {
    fn name(&self) -> String {
        format!("local(opus-mt-{})", self.pair)
    }

    fn translate(&self, texts: &[String]) -> Result<Vec<String>> {
        // Sentence by sentence: opus-mt tends to stop after the first sentence of a block.
        texts
            .iter()
            .map(|text| {
                let parts = split_sentences(text).into_iter().map(|s| self.translate_one(s));
                Ok(parts.collect::<Result<Vec<_>>>()?.iter().map(|s| s.trim()).collect::<Vec<_>>().join(" "))
            })
            .collect()
    }
}

/// Splits after sentence-ending punctuation that is followed by whitespace.
fn split_sentences(text: &str) -> Vec<&str> {
    let mut parts = Vec::new();
    let mut start = 0;
    let mut chars = text.char_indices().peekable();
    while let Some((i, c)) = chars.next() {
        let next_is_space = chars.peek().is_some_and(|&(_, n)| n.is_whitespace());
        if matches!(c, '.' | '!' | '?' | '\u{2026}') && next_is_space {
            let end = i + c.len_utf8();
            if !text[start..end].trim().is_empty() {
                parts.push(text[start..end].trim());
            }
            start = end;
        }
    }
    if !text[start..].trim().is_empty() {
        parts.push(text[start..].trim());
    }
    parts
}

/// Greedy decoding can loop (". . . ."): stop once the last token was emitted 4 times in a row
/// or the last 2-token pattern repeats 3 times.
fn repeats_itself(ids: &[i64]) -> bool {
    let n = ids.len();
    (n >= 4 && ids[n - 4..].iter().all(|&t| t == ids[n - 1]))
        || (n >= 6 && ids[n - 6..n - 4] == ids[n - 4..n - 2] && ids[n - 4..n - 2] == ids[n - 2..])
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn splits_sentences() {
        assert_eq!(split_sentences("Hola. ¿Qué tal? Bien...  Adiós"), ["Hola.", "¿Qué tal?", "Bien...", "Adiós"]);
        assert_eq!(split_sentences("v1.2 ok"), ["v1.2 ok"]);
    }

    #[test]
    fn detects_loops() {
        assert!(repeats_itself(&[5, 9, 9, 9, 9]));
        assert!(repeats_itself(&[1, 7, 8, 7, 8, 7, 8]));
        assert!(!repeats_itself(&[1, 2, 3, 4, 5, 6]));
    }
}
