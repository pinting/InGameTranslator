//! PP-OCRv5 text detection (DBNet) + recognition (SVTR/CTC) on ONNX Runtime.
//!
//! Pre/post-processing follows RapidOCR's defaults so results match the reference pipeline.

use std::path::Path;
use std::sync::{Mutex, OnceLock};

use anyhow::{anyhow, Context, Result};
use ort::session::{builder::GraphOptimizationLevel, Session};
use ort::value::Tensor;

use crate::image::Image;

/// One recognized line, in source image coordinates.
#[derive(Clone, Debug)]
pub struct TextBox {
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
    pub text: String,
    pub confidence: f32,
}

// Detection parameters (RapidOCR det defaults).
const DET_LIMIT_SIDE: usize = 736; // shorter side is upscaled to at least this
const DET_THRESH: f32 = 0.3;
const DET_BOX_THRESH: f32 = 0.5;
const DET_UNCLIP_RATIO: f32 = 1.6;
const DET_MIN_SIZE: f32 = 3.0;

// Recognition parameters (RapidOCR rec defaults).
const REC_HEIGHT: usize = 48;
const REC_MIN_WIDTH: usize = 320;
const REC_BATCH: usize = 6;

pub struct Ocr {
    det_max_side: usize,
    det: Mutex<Session>,
    rec: Recognizer,
    /// Larger recognizer that re-reads lines the small one is unsure about.
    fallback: Option<(Recognizer, f32)>,
}

/// Which models to use; the larger ones are optional downloads.
pub struct OcrOptions {
    pub threads: usize,
    pub det_max_side: usize,
    /// Use the server-size detector (slower, finds harder text).
    pub det_server: bool,
    /// Re-read lines below this confidence with the server-size recognizer, if installed.
    pub fallback_below: f32,
}

const DET_MOBILE: &str = "ch_PP-OCRv5_det_mobile.onnx";
const DET_SERVER: &str = "ch_PP-OCRv5_det_server.onnx";
const REC_SERVER: &str = "ch_PP-OCRv5_rec_server.onnx";

/// Recognition model for a source language (PP-OCRv5 ships per-script models).
pub fn rec_model_for(lang: &str) -> &'static str {
    const LATIN: &[&str] = &[
        "es", "fr", "de", "it", "pt", "nl", "pl", "cs", "sk", "sl", "hr", "ro", "hu", "sv", "da", "no", "fi", "et",
        "lv", "lt", "tr", "id", "ms", "vi", "ca", "eu", "gl", "ga", "cy", "is", "mt", "sq", "af", "sw", "tl", "la",
    ];
    let base = lang.split(['-', '_']).next().unwrap_or("").to_ascii_lowercase();
    if LATIN.contains(&base.as_str()) {
        return "latin_PP-OCRv5_rec_mobile.onnx";
    }
    match base.as_str() {
        "en" => "en_PP-OCRv5_rec_mobile.onnx",
        "ru" | "uk" | "be" => "eslav_PP-OCRv5_rec_mobile.onnx",
        "bg" | "sr" | "mk" | "kk" | "mn" => "cyrillic_PP-OCRv5_rec_mobile.onnx",
        "ar" | "fa" | "ur" => "arabic_PP-OCRv5_rec_mobile.onnx",
        "hi" | "mr" | "ne" => "devanagari_PP-OCRv5_rec_mobile.onnx",
        "el" => "el_PP-OCRv5_rec_mobile.onnx",
        "ko" => "korean_PP-OCRv5_rec_mobile.onnx",
        "ta" => "ta_PP-OCRv5_rec_mobile.onnx",
        "te" => "te_PP-OCRv5_rec_mobile.onnx",
        "th" => "th_PP-OCRv5_rec_mobile.onnx",
        _ => "ch_PP-OCRv5_rec_mobile.onnx", // Chinese/Japanese and fallback
    }
}

static RUNTIME: OnceLock<ort::environment::Environment> = OnceLock::new();

/// Loads the ONNX Runtime shared library; must run before any model is loaded.
pub fn init_runtime(library: &Path) -> Result<()> {
    let env = ort::init_from(library)
        .with_context(|| format!("loading ONNX Runtime from {}", library.display()))?
        .with_name("igt-server")
        .build()?;
    RUNTIME.set(env).map_err(|_| anyhow!("ONNX Runtime initialized twice"))
}

pub fn load_session(path: &Path, threads: usize) -> Result<Session> {
    let wrap = |e: ort::Error<_>| anyhow!("{e}");
    let env = RUNTIME.get().ok_or_else(|| anyhow!("ONNX Runtime not initialized"))?;
    Session::builder(env)?
        .with_optimization_level(GraphOptimizationLevel::Level3)
        .map_err(wrap)?
        .with_intra_threads(threads)
        .map_err(wrap)?
        .commit_from_file(path)
        .with_context(|| format!("loading {}", path.display()))
}

impl Ocr {
    pub fn load(dir: &Path, lang: &str, opts: &OcrOptions) -> Result<Ocr> {
        let det_name = if opts.det_server && dir.join(DET_SERVER).exists() { DET_SERVER } else { DET_MOBILE };
        let rec_name = rec_model_for(lang);
        let cjk_or_latin = ["ch_", "en_", "latin_"].iter().any(|p| rec_name.starts_with(p));
        let fallback = if cjk_or_latin && opts.fallback_below > 0.0 && dir.join(REC_SERVER).exists() {
            Some((Recognizer::load(&dir.join(REC_SERVER), opts.threads)?, opts.fallback_below))
        } else {
            None
        };
        println!(
            "OCR models: {det_name}, {}{}",
            rec_model_for(lang),
            if fallback.is_some() { format!(" (fallback {REC_SERVER})") } else { String::new() }
        );
        Ok(Ocr {
            det_max_side: opts.det_max_side.max(320),
            det: Mutex::new(load_session(&dir.join(det_name), opts.threads)?),
            rec: Recognizer::load(&dir.join(rec_model_for(lang)), opts.threads)?,
            fallback,
        })
    }

    /// Detects and recognizes all text lines, sorted top-to-bottom, left-to-right.
    pub fn run(&self, img: &Image) -> Result<Vec<TextBox>> {
        let mut boxes = self.detect(img)?;
        boxes.sort_by_key(|b| (b.1, b.0));
        // Lines whose tops are within 10 px count as one row (RapidOCR's sort tolerance).
        for i in 1..boxes.len() {
            let mut j = i;
            while j > 0 && boxes[j].1.abs_diff(boxes[j - 1].1) < 10 && boxes[j].0 < boxes[j - 1].0 {
                boxes.swap(j, j - 1);
                j -= 1;
            }
        }
        let crops: Vec<Image> = boxes.iter().map(|&(x0, y0, x1, y1)| img.crop(x0, y0, x1, y1)).collect();
        let mut texts = self.rec.recognize(&crops)?;
        if let Some((fallback, below)) = &self.fallback {
            let unsure: Vec<usize> = (0..texts.len()).filter(|&i| texts[i].1 < *below).collect();
            if !unsure.is_empty() {
                let retry: Vec<Image> = unsure.iter().map(|&i| crops[i].clone()).collect();
                for (i, better) in unsure.into_iter().zip(fallback.recognize(&retry)?) {
                    if better.1 > texts[i].1 {
                        texts[i] = better;
                    }
                }
            }
        }
        Ok(boxes
            .into_iter()
            .zip(texts)
            .map(|((x0, y0, x1, y1), (text, confidence))| TextBox {
                x: x0 as i32,
                y: y0 as i32,
                w: (x1 - x0) as i32,
                h: (y1 - y0) as i32,
                text,
                confidence,
            })
            .collect())
    }

    /// Returns axis-aligned text boxes as (x0, y0, x1, y1) in image coordinates.
    fn detect(&self, img: &Image) -> Result<Vec<(usize, usize, usize, usize)>> {
        let (w, h) = (img.width, img.height);
        let mut ratio = if w.min(h) < DET_LIMIT_SIDE { DET_LIMIT_SIDE as f32 / w.min(h) as f32 } else { 1.0 };
        if (w.max(h) as f32 * ratio) > self.det_max_side as f32 {
            ratio = self.det_max_side as f32 / w.max(h) as f32;
        }
        let round32 = |v: f32| (((v / 32.0).round() as usize) * 32).max(32);
        let (rw, rh) = (round32(w as f32 * ratio), round32(h as f32 * ratio));
        let input = to_chw(&img.resize(rw, rh), rw);

        let mut det = self.det.lock().unwrap();
        let outputs = det.run(ort::inputs![Tensor::from_array(([1usize, 3, rh, rw], input))?])?;
        let (shape, pred) = outputs[0].try_extract_tensor::<f32>()?;
        let (ph, pw) = (shape[2] as usize, shape[3] as usize);

        // Binarize, then dilate with a 2x2 kernel (OpenCV anchors it at the top-left).
        let mut mask = vec![false; ph * pw];
        for y in 0..ph {
            for x in 0..pw {
                let hit = |yy: usize, xx: usize| pred[yy * pw + xx] > DET_THRESH;
                mask[y * pw + x] =
                    hit(y, x) || (x > 0 && hit(y, x - 1)) || (y > 0 && hit(y - 1, x)) || (x > 0 && y > 0 && hit(y - 1, x - 1));
            }
        }

        let (sx, sy) = (w as f32 / pw as f32, h as f32 / ph as f32);
        let mut boxes = Vec::new();
        for (x0, y0, x1, y1) in components(&mask, pw, ph) {
            let (bw, bh) = ((x1 - x0 + 1) as f32, (y1 - y0 + 1) as f32);
            if bw.min(bh) < DET_MIN_SIZE {
                continue;
            }
            let mut score = 0.0;
            for y in y0..=y1 {
                score += pred[y * pw + x0..=y * pw + x1].iter().sum::<f32>();
            }
            if score / (bw * bh) < DET_BOX_THRESH {
                continue;
            }
            // Unclip: grow the shrunk text kernel back by area * ratio / perimeter.
            let d = bw * bh * DET_UNCLIP_RATIO / (2.0 * (bw + bh));
            let (gw, gh) = (bw + 2.0 * d, bh + 2.0 * d);
            if gw.min(gh) < DET_MIN_SIZE + 2.0 {
                continue;
            }
            let fx0 = ((x0 as f32 - d) * sx).round().clamp(0.0, w as f32);
            let fy0 = ((y0 as f32 - d) * sy).round().clamp(0.0, h as f32);
            let fx1 = ((x1 as f32 + 1.0 + d) * sx).round().clamp(0.0, w as f32);
            let fy1 = ((y1 as f32 + 1.0 + d) * sy).round().clamp(0.0, h as f32);
            if fx1 - fx0 >= 4.0 && fy1 - fy0 >= 4.0 {
                boxes.push((fx0 as usize, fy0 as usize, fx1 as usize, fy1 as usize));
            }
        }
        Ok(boxes)
    }
}


/// A CTC text-line recognizer with its character dictionary.
struct Recognizer {
    session: Mutex<Session>,
    charset: Vec<String>,
}

impl Recognizer {
    fn load(path: &Path, threads: usize) -> Result<Recognizer> {
        let session = load_session(path, threads)?;
        // The character dictionary is embedded in the model's metadata.
        let chars = session
            .metadata()?
            .custom("character")
            .ok_or_else(|| anyhow!("{} lacks the 'character' metadata", path.display()))?;
        let mut charset = vec![String::new()]; // CTC blank
        charset.extend(chars.lines().map(str::to_owned));
        charset.push(" ".into());
        Ok(Recognizer { session: Mutex::new(session), charset })
    }

    /// CTC recognition of line crops, batched by aspect ratio.
    pub fn recognize(&self, crops: &[Image]) -> Result<Vec<(String, f32)>> {
        let mut order: Vec<usize> = (0..crops.len()).collect();
        let aspect = |i: usize| crops[i].width as f32 / crops[i].height.max(1) as f32;
        order.sort_by(|&a, &b| aspect(a).total_cmp(&aspect(b)));

        let mut results = vec![(String::new(), 0.0f32); crops.len()];
        let mut rec = self.session.lock().unwrap();
        for batch in order.chunks(REC_BATCH) {
            let max_ratio = batch.iter().map(|&i| aspect(i)).fold(REC_MIN_WIDTH as f32 / REC_HEIGHT as f32, f32::max);
            let width = (REC_HEIGHT as f32 * max_ratio) as usize;
            let mut input = vec![0f32; batch.len() * 3 * REC_HEIGHT * width];
            for (n, &i) in batch.iter().enumerate() {
                let rw = ((REC_HEIGHT as f32 * aspect(i)).ceil() as usize).clamp(1, width);
                let resized = crops[i].resize(rw, REC_HEIGHT);
                let plane = &mut input[n * 3 * REC_HEIGHT * width..][..3 * REC_HEIGHT * width];
                for y in 0..REC_HEIGHT {
                    for x in 0..rw {
                        for c in 0..3 {
                            plane[(c * REC_HEIGHT + y) * width + x] = normalize(resized.data[(y * rw + x) * 3 + c]);
                        }
                    }
                }
            }
            let outputs = rec.run(ort::inputs![Tensor::from_array(([batch.len(), 3, REC_HEIGHT, width], input))?])?;
            let (shape, probs) = outputs[0].try_extract_tensor::<f32>()?;
            let (steps, classes) = (shape[1] as usize, shape[2] as usize);
            for (n, &i) in batch.iter().enumerate() {
                results[i] = self.ctc_decode(&probs[n * steps * classes..][..steps * classes], classes);
            }
        }
        Ok(results)
    }

    /// Greedy CTC: argmax per step, collapse repeats, drop blanks. Confidence = mean max prob.
    fn ctc_decode(&self, probs: &[f32], classes: usize) -> (String, f32) {
        let (mut text, mut total, mut count, mut prev) = (String::new(), 0.0, 0, 0usize);
        for step in probs.chunks_exact(classes) {
            let (best, p) = step.iter().enumerate().fold((0, f32::MIN), |m, (k, &v)| if v > m.1 { (k, v) } else { m });
            if best != 0 && best != prev {
                if let Some(ch) = self.charset.get(best) {
                    text.push_str(ch);
                    total += p;
                    count += 1;
                }
            }
            prev = best;
        }
        (text, if count > 0 { total / count as f32 } else { 0.0 })
    }
}

fn normalize(v: u8) -> f32 {
    (v as f32 / 255.0 - 0.5) / 0.5
}

/// HWC BGR u8 -> CHW f32 normalized to [-1, 1].
fn to_chw(img: &Image, width: usize) -> Vec<f32> {
    let plane = img.width * img.height;
    let mut out = vec![0f32; 3 * plane];
    for (p, px) in img.data.chunks_exact(3).enumerate() {
        for c in 0..3 {
            out[c * plane + p] = normalize(px[c]);
        }
    }
    debug_assert_eq!(img.width, width);
    out
}

/// Bounding boxes (inclusive) of the 8-connected components of `mask`.
fn components(mask: &[bool], w: usize, h: usize) -> Vec<(usize, usize, usize, usize)> {
    let mut seen = vec![false; mask.len()];
    let mut stack = Vec::new();
    let mut boxes = Vec::new();
    for start in 0..mask.len() {
        if !mask[start] || seen[start] {
            continue;
        }
        seen[start] = true;
        stack.push(start);
        let (mut x0, mut y0, mut x1, mut y1) = (usize::MAX, usize::MAX, 0, 0);
        while let Some(p) = stack.pop() {
            let (x, y) = (p % w, p / w);
            (x0, y0, x1, y1) = (x0.min(x), y0.min(y), x1.max(x), y1.max(y));
            for ny in y.saturating_sub(1)..=(y + 1).min(h - 1) {
                for nx in x.saturating_sub(1)..=(x + 1).min(w - 1) {
                    let q = ny * w + nx;
                    if mask[q] && !seen[q] {
                        seen[q] = true;
                        stack.push(q);
                    }
                }
            }
        }
        boxes.push((x0, y0, x1, y1));
    }
    boxes
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_components() {
        #[rustfmt::skip]
        let mask = [
            true, true, false, false,
            false, true, false, true,
            false, false, false, true,
        ];
        let mut c = components(&mask, 4, 3);
        c.sort();
        assert_eq!(c, vec![(0, 0, 1, 1), (3, 1, 3, 2)]);
    }

    #[test]
    fn picks_rec_models() {
        assert!(rec_model_for("en").starts_with("en_"));
        assert!(rec_model_for("es").starts_with("latin_"));
        assert!(rec_model_for("pt-BR").starts_with("latin_"));
        assert!(rec_model_for("ja").starts_with("ch_"));
    }
}
