"""Spatial line grouping and fuzzy incremental deduplication for live game OCR feeds."""

from __future__ import annotations

from collections import deque
from difflib import SequenceMatcher
import re
from typing import Any, Deque, Dict, List


_NORM_RE = re.compile(r"[^\w]+", re.UNICODE)


def normalize_text(text: str) -> str:
    return _NORM_RE.sub(" ", text.lower()).strip()


def is_meaningful_text(text: str, min_chars: int = 3) -> bool:
    """Filters out noisy 1-2 character HUD artifacts (like '03', '05', 'S', 'D', '67')."""
    stripped = text.strip()
    if len(stripped) < min_chars:
        return False
    alpha_count = sum(1 for ch in stripped if ch.isalpha())
    return alpha_count >= 2


def group_multiline_blocks(entries: List[Dict[str, Any]], max_line_gap_ratio: float = 0.85) -> List[Dict[str, Any]]:
    """
    Merges adjacent lines belonging to the same subtitle or dialogue box (top-to-bottom)
    so translation sees complete sentences instead of fragmented half-lines.
    """
    if len(entries) <= 1:
        return entries

    # Sort top-to-bottom, then left-to-right
    sorted_entries = sorted(entries, key=lambda e: (e["y"], e["x"]))
    grouped: List[Dict[str, Any]] = []

    for cur in sorted_entries:
        merged = False
        for prev in reversed(grouped):
            avg_h = max(12.0, (prev["h"] + cur["h"]) * 0.5)
            vertical_gap = cur["y"] - (prev["y"] + prev["h"])
            same_row = abs(cur["y"] - prev["y"]) < avg_h * 0.55

            # Check horizontal alignment: overlapping X range or centered subtitle lines
            prev_cx = prev["x"] + prev["w"] * 0.5
            cur_cx = cur["x"] + cur["w"] * 0.5
            x_overlap = min(prev["x"] + prev["w"], cur["x"] + cur["w"]) - max(prev["x"], cur["x"])
            centered_together = abs(prev_cx - cur_cx) < max(prev["w"], cur["w"]) * 0.45

            if same_row:
                horiz_gap = cur["x"] - (prev["x"] + prev["w"])
                if -avg_h <= horiz_gap <= avg_h * 1.4:
                    prev["message"] = f"{prev['message']} {cur['message']}".strip()
                    x1 = min(prev["x"], cur["x"])
                    y1 = min(prev["y"], cur["y"])
                    x2 = max(prev["x"] + prev["w"], cur["x"] + cur["w"])
                    y2 = max(prev["y"] + prev["h"], cur["y"] + cur["h"])
                    prev["x"], prev["y"], prev["w"], prev["h"] = x1, y1, x2 - x1, y2 - y1
                    merged = True
                    break
            elif 0 <= vertical_gap <= avg_h * max_line_gap_ratio and (x_overlap > 0 or centered_together):
                # Avoid merging speaker name with huge font difference, otherwise combine subtitle lines
                height_ratio = max(prev["h"], cur["h"]) / max(1.0, min(prev["h"], cur["h"]))
                if height_ratio <= 1.65:
                    prev["message"] = f"{prev['message']} {cur['message']}".strip()
                    x1 = min(prev["x"], cur["x"])
                    y1 = min(prev["y"], cur["y"])
                    x2 = max(prev["x"] + prev["w"], cur["x"] + cur["w"])
                    y2 = max(prev["y"] + prev["h"], cur["y"] + cur["h"])
                    prev["x"], prev["y"], prev["w"], prev["h"] = x1, y1, x2 - x1, y2 - y1
                    merged = True
                    break

        if not merged:
            grouped.append(dict(cur))

    return grouped


class IncrementalTextTracker:
    """
    Tracks recently seen text pieces across continuous auto-scan frames and marks
    genuinely new text pieces (`is_new = True`) using fuzzy matching so OCR jitter
    (e.g. a trailing punctuation flicker) never spams the ImGui live feed.
    """

    def __init__(self, history_size: int = 40, similarity_threshold: float = 0.84):
        self.history_size = history_size
        self.similarity_threshold = similarity_threshold
        self._recent_norms: Deque[str] = deque(maxlen=history_size)
        self._next_id = 1

    def reset(self) -> None:
        self._recent_norms.clear()

    def _is_duplicate(self, norm: str) -> bool:
        if not norm:
            return True
        for prev in self._recent_norms:
            if norm == prev:
                return True
            if abs(len(norm) - len(prev)) <= max(4, int(max(len(norm), len(prev)) * 0.25)):
                if SequenceMatcher(None, norm, prev).ratio() >= self.similarity_threshold:
                    return True
        return False

    def annotate(self, entries: List[Dict[str, Any]]) -> List[Dict[str, Any]]:
        for entry in entries:
            norm = normalize_text(entry.get("message", ""))
            if not self._is_duplicate(norm):
                entry["is_new"] = True
                entry["id"] = self._next_id
                self._next_id += 1
                self._recent_norms.append(norm)
            else:
                entry["is_new"] = False
                entry["id"] = 0
        return entries
