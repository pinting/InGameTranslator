//! Turning raw OCR lines into translatable entries: spatial grouping into sentences, noise
//! filtering, and fuzzy deduplication across consecutive frames.

use std::collections::VecDeque;

/// A piece of on-screen text, as sent to the client.
#[derive(Clone, Debug, PartialEq, serde::Serialize)]
pub struct Entry {
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
    pub message: String,
    pub translation: String,
    pub is_new: bool,
    pub id: u64,
}

impl Entry {
    pub fn new(x: i32, y: i32, w: i32, h: i32, message: impl Into<String>) -> Entry {
        Entry { x, y, w, h, message: message.into(), translation: String::new(), is_new: false, id: 0 }
    }

    fn center_y(&self) -> f32 {
        self.y as f32 + self.h as f32 * 0.5
    }

    fn center_x(&self) -> f32 {
        self.x as f32 + self.w as f32 * 0.5
    }

    fn right(&self) -> i32 {
        self.x + self.w
    }

    fn bottom(&self) -> i32 {
        self.y + self.h
    }

    /// Appends `other`'s text and grows the box to cover both.
    fn absorb(&mut self, other: &Entry) {
        self.message = format!("{} {}", self.message, other.message).trim().to_owned();
        let (x0, y0) = (self.x.min(other.x), self.y.min(other.y));
        let (x1, y1) = (self.right().max(other.right()), self.bottom().max(other.bottom()));
        (self.x, self.y, self.w, self.h) = (x0, y0, x1 - x0, y1 - y0);
    }
}

/// Typical line height used for spacing decisions (at least 12 px).
fn line_height(a: f32, b: f32) -> f32 {
    ((a + b) * 0.5).max(12.0)
}

/// "1. Yes" / "2) No": dialogue choices, which must stay separate entries.
fn starts_with_choice(text: &str) -> bool {
    let t = text.trim_start();
    let digits = t.chars().take_while(char::is_ascii_digit).count();
    let mut rest = t[digits..].chars();
    digits > 0 && matches!(rest.next(), Some('.' | ')')) && rest.next().is_some_and(char::is_whitespace)
}

/// Two-pass grouping: (1) join fragments on the same row into lines, (2) join vertically
/// adjacent lines of similar height into blocks, so translation sees whole sentences.
pub fn group_lines(entries: Vec<Entry>) -> Vec<Entry> {
    if entries.len() <= 1 {
        return entries;
    }

    // Pass 1: cluster by vertical center, then merge left-to-right neighbours.
    let mut by_y = entries;
    by_y.sort_by(|a, b| a.center_y().total_cmp(&b.center_y()).then(a.x.cmp(&b.x)));
    let mut rows: Vec<Vec<Entry>> = Vec::new();
    for item in by_y {
        let row = rows.iter_mut().rev().find(|row| {
            let r = &row[0];
            (item.center_y() - r.center_y()).abs() <= line_height(r.h as f32, item.h as f32) * 0.55
        });
        match row {
            Some(row) => row.push(item),
            None => rows.push(vec![item]),
        }
    }
    let mut lines: Vec<Entry> = Vec::new();
    for mut row in rows {
        row.sort_by_key(|e| e.x);
        for cur in row {
            if let Some(prev) = lines.last_mut() {
                let lh = line_height(prev.h as f32, cur.h as f32);
                let same_row = (cur.center_y() - prev.center_y()).abs() <= lh * 0.55;
                let gap = (cur.x - prev.right()) as f32;
                if same_row && (-lh..=lh * 2.5).contains(&gap) {
                    prev.absorb(&cur);
                    continue;
                }
            }
            lines.push(cur);
        }
    }

    // Pass 2: merge lines into blocks (paragraphs, multi-line subtitles).
    lines.sort_by_key(|e| (e.y, e.x));
    let mut blocks: Vec<(Entry, f32)> = Vec::new(); // (block, height of its last line)
    for cur in lines {
        let cur_h = cur.h as f32;
        if let Some((prev, prev_h)) = blocks.last_mut() {
            let lh = line_height(*prev_h, cur_h);
            let gap = (cur.y - prev.bottom()) as f32;
            let overlap = prev.right().min(cur.right()) - prev.x.max(cur.x);
            let aligned = overlap > 0
                || ((prev.x - cur.x).abs() as f32) <= lh * 1.5
                || (prev.center_x() - cur.center_x()).abs() <= prev.w.max(cur.w) as f32 * 0.45;
            let similar_height = prev_h.max(cur_h) / prev_h.min(cur_h).max(1.0) <= 1.35;
            if !starts_with_choice(&cur.message) && (-lh * 0.45..=lh * 0.55).contains(&gap) && aligned && similar_height
            {
                prev.absorb(&cur);
                *prev_h = cur_h;
                continue;
            }
        }
        blocks.push((cur, cur_h));
    }
    blocks.into_iter().map(|(e, _)| e).collect()
}

/// Filters HUD noise such as "03", "S" or "67": needs 3+ chars, 2 of them letters.
pub fn is_meaningful(text: &str) -> bool {
    let t = text.trim();
    t.chars().count() >= 3 && t.chars().filter(|c| c.is_alphabetic()).count() >= 2
}

/// Lowercases and collapses everything but word characters into single spaces.
pub fn normalize(text: &str) -> String {
    let lower = text.to_lowercase();
    let words: Vec<&str> = lower.split(|c: char| !(c.is_alphanumeric() || c == '_')).filter(|w| !w.is_empty()).collect();
    words.join(" ")
}

/// Python difflib's `SequenceMatcher(None, a, b).ratio()` (no junk heuristics: inputs are short).
pub fn similarity(a: &str, b: &str) -> f32 {
    let (a, b): (Vec<char>, Vec<char>) = (a.chars().collect(), b.chars().collect());
    if a.is_empty() && b.is_empty() {
        return 1.0;
    }
    fn matches(a: &[char], b: &[char]) -> usize {
        // Longest common substring, earliest in `a` then in `b` on ties (difflib's choice).
        let (mut best, mut best_i, mut best_j) = (0, 0, 0);
        let mut row = vec![0usize; b.len() + 1];
        for i in 0..a.len() {
            let mut diag = 0;
            for j in 0..b.len() {
                let up = row[j + 1];
                row[j + 1] = if a[i] == b[j] { diag + 1 } else { 0 };
                if row[j + 1] > best {
                    (best, best_i, best_j) = (row[j + 1], i + 1 - row[j + 1], j + 1 - row[j + 1]);
                }
                diag = up;
            }
        }
        if best == 0 {
            return 0;
        }
        best + matches(&a[..best_i], &b[..best_j]) + matches(&a[best_i + best..], &b[best_j + best..])
    }
    2.0 * matches(&a, &b) as f32 / (a.len() + b.len()) as f32
}

/// Marks entries whose text was not seen recently (`is_new`) and gives them ids, so OCR jitter
/// such as a flickering trailing period does not spam the client's feed.
pub struct Tracker {
    recent: VecDeque<String>,
    next_id: u64,
}

const HISTORY: usize = 40;
const SIMILARITY: f32 = 0.84;

impl Default for Tracker {
    fn default() -> Self {
        Tracker { recent: VecDeque::with_capacity(HISTORY), next_id: 1 }
    }
}

impl Tracker {
    pub fn reset(&mut self) {
        self.recent.clear();
    }

    fn is_duplicate(&self, norm: &str) -> bool {
        norm.is_empty()
            || self.recent.iter().any(|prev| {
                let (n, p) = (norm.chars().count(), prev.chars().count());
                norm == prev || (n.abs_diff(p) <= 4.max(n.max(p) / 4) && similarity(norm, prev) >= SIMILARITY)
            })
    }

    pub fn annotate(&mut self, entries: &mut [Entry]) {
        for entry in entries {
            let norm = normalize(&entry.message);
            entry.is_new = !self.is_duplicate(&norm);
            entry.id = 0;
            if entry.is_new {
                entry.id = self.next_id;
                self.next_id += 1;
                if self.recent.len() == HISTORY {
                    self.recent.pop_front();
                }
                self.recent.push_back(norm);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn similarity_matches_difflib() {
        assert_eq!(similarity("abcd", "abcd"), 1.0);
        assert!((similarity("hola mundo", "hola mundo.") - 20.0 / 21.0).abs() < 1e-6);
        // difflib: SequenceMatcher(None, "abxcd", "abcd").ratio() == 0.888...
        assert!((similarity("abxcd", "abcd") - 8.0 / 9.0).abs() < 1e-6);
        assert_eq!(similarity("abc", "xyz"), 0.0);
    }

    #[test]
    fn groups_fragments_and_lines() {
        let entries = vec![
            Entry::new(10, 10, 50, 20, "Hello"),
            Entry::new(70, 12, 60, 20, "there,"),
            Entry::new(10, 36, 120, 20, "general Kenobi"),
            Entry::new(10, 200, 80, 20, "1. Yes"),
            Entry::new(10, 224, 80, 20, "2. No"),
        ];
        let grouped = group_lines(entries);
        let texts: Vec<&str> = grouped.iter().map(|e| e.message.as_str()).collect();
        assert_eq!(texts, ["Hello there, general Kenobi", "1. Yes", "2. No"]);
        assert_eq!((grouped[0].x, grouped[0].y, grouped[0].w, grouped[0].h), (10, 10, 120, 46));
    }

    #[test]
    fn filters_noise() {
        assert!(!is_meaningful("03"));
        assert!(!is_meaningful("S 6"));
        assert!(is_meaningful("Vault"));
        assert_eq!(normalize("  Hola, MUNDO!! "), "hola mundo");
    }

    #[test]
    fn tracker_ignores_jitter() {
        let mut t = Tracker::default();
        let mut a = [Entry::new(0, 0, 1, 1, "Personal de Vault-Tec")];
        t.annotate(&mut a);
        assert!(a[0].is_new && a[0].id == 1);
        let mut b = [Entry::new(0, 0, 1, 1, "Personal de Vault-Tec.")];
        t.annotate(&mut b);
        assert!(!b[0].is_new && b[0].id == 0);
        t.reset();
        t.annotate(&mut b);
        assert!(b[0].is_new && b[0].id == 2);
    }
}
