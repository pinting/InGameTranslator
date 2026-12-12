//! The frame pipeline: OCR -> grouping -> noise filter -> translation -> dedup, plus the report.

use std::fs::OpenOptions;
use std::io::Write;
use std::path::PathBuf;
use std::sync::Mutex;
use std::time::Instant;

use anyhow::Result;
use serde::Serialize;

use crate::image::Image;
use crate::ocr::Ocr;
use crate::text::{group_lines, is_meaningful, Entry, Tracker};
use crate::translate::Cached;

pub struct Options {
    pub min_confidence: f32,
    pub group_lines: bool,
    pub filter_noise: bool,
    pub report: Option<PathBuf>,
}

#[derive(Clone, Default, Serialize)]
pub struct Stats {
    pub ocr_ms: f64,
    pub translate_ms: f64,
    pub total_ms: f64,
    pub engine: String,
}

pub struct Service {
    ocr: Ocr,
    translator: Cached,
    options: Options,
    tracker: Mutex<Tracker>,
    stats: Mutex<Stats>,
    frames: Mutex<()>, // one frame at a time: the models already use all cores
}

fn ms(since: Instant) -> f64 {
    (since.elapsed().as_secs_f64() * 10_000.0).round() / 10.0
}

impl Service {
    pub fn new(ocr: Ocr, translator: Cached, options: Options) -> Service {
        let stats = Stats { engine: translator.name(), ..Stats::default() };
        Service {
            ocr,
            translator,
            options,
            tracker: Mutex::default(),
            stats: Mutex::new(stats),
            frames: Mutex::new(()),
        }
    }

    pub fn engine(&self) -> String {
        self.translator.name()
    }

    pub fn stats(&self) -> Stats {
        self.stats.lock().unwrap().clone()
    }

    pub fn reset(&self) {
        self.tracker.lock().unwrap().reset();
    }

    pub fn process(&self, image: &Image) -> Result<(Vec<Entry>, Stats)> {
        let _frame = self.frames.lock().unwrap();
        let start = Instant::now();

        let mut entries: Vec<Entry> = self
            .ocr
            .run(image)?
            .into_iter()
            .filter(|b| b.confidence >= self.options.min_confidence && !b.text.trim().is_empty())
            .map(|b| Entry::new(b.x, b.y, b.w, b.h, b.text.trim()))
            .collect();
        let ocr_ms = ms(start);

        // Group before filtering, so short words inside sentences ("de", "la") survive.
        if self.options.group_lines {
            entries = group_lines(entries);
        }
        if self.options.filter_noise {
            entries.retain(|e| is_meaningful(&e.message));
        }

        let translate_start = Instant::now();
        let texts: Vec<String> = entries.iter().map(|e| e.message.clone()).collect();
        match self.translator.translate(&texts) {
            Ok(translations) => {
                for (entry, translation) in entries.iter_mut().zip(translations) {
                    if translation.chars().count() > 1 {
                        entry.translation = translation;
                    }
                }
            }
            Err(e) => eprintln!("Translation failed: {e:#}"),
        }
        let translate_ms = ms(translate_start);

        self.tracker.lock().unwrap().annotate(&mut entries);
        let stats = Stats { ocr_ms, translate_ms, total_ms: ms(start), engine: self.engine() };
        *self.stats.lock().unwrap() = stats.clone();

        let new: Vec<&Entry> = entries.iter().filter(|e| e.is_new).collect();
        for e in &new {
            println!("[NEW] {} -> {}", e.message, e.translation);
        }
        if let (Some(path), false) = (&self.options.report, new.is_empty()) {
            let appended = OpenOptions::new().create(true).append(true).open(path).and_then(|mut f| {
                new.iter().try_for_each(|e| write!(f, "{}\n{}\n\n", e.message, e.translation))
            });
            if let Err(e) = appended {
                eprintln!("Cannot append to {}: {e}", path.display());
            }
        }
        println!(
            "Frame {}x{} -> {} lines ({} new) | OCR={:.1}ms TR={:.1}ms Total={:.1}ms [{}]",
            image.width,
            image.height,
            entries.len(),
            new.len(),
            stats.ocr_ms,
            stats.translate_ms,
            stats.total_ms,
            stats.engine
        );
        Ok((entries, stats))
    }
}
