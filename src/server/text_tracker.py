"""Spatial line grouping and fuzzy incremental deduplication for live game OCR feeds."""

from __future__ import annotations

import re
from collections import deque
from difflib import SequenceMatcher
from typing import Any

_NORM_RE = re.compile(r"[^\w]+", re.UNICODE)
_CHOICE_PREFIX_RE = re.compile(r"^\s*\d+[.)]\s+")


def normalize_text(text: str) -> str:
    return _NORM_RE.sub(" ", text.lower()).strip()


def is_meaningful_text(text: str, min_chars: int = 3) -> bool:
    """Filters out noisy 1-2 character HUD artifacts (like '03', '05', 'S', 'D', '67')."""
    stripped = text.strip()
    if len(stripped) < min_chars:
        return False
    alpha_count = sum(1 for ch in stripped if ch.isalpha())
    return alpha_count >= 2


def group_multiline_blocks(
    entries: list[dict[str, Any]], max_line_gap_ratio: float = 0.55
) -> list[dict[str, Any]]:
    """
    2-pass spatial grouping:
      Pass 1: Assemble horizontal word/phrase fragments on the same row (left-to-right)
              into complete single lines.
      Pass 2: Merge vertically adjacent lines that belong to the same subtitle/dialogue block
              so translation sees full sentences instead of broken fragments.
    """
    if len(entries) <= 1:
        return entries

    # Pass 1: Horizontal line assembly (bucket by vertical center, then sort left-to-right)
    by_y = sorted(entries, key=lambda e: (e["y"] + e["h"] * 0.5, e["x"]))
    row_clusters: list[list[dict[str, Any]]] = []
    for item in by_y:
        cy = item["y"] + item["h"] * 0.5
        placed = False
        for cluster in reversed(row_clusters):
            ref = cluster[0]
            ref_cy = ref["y"] + ref["h"] * 0.5
            avg_h = max(12.0, (ref["h"] + item["h"]) * 0.5)
            if abs(cy - ref_cy) <= avg_h * 0.55:
                cluster.append(item)
                placed = True
                break
        if not placed:
            row_clusters.append([item])

    lines: list[dict[str, Any]] = []
    for cluster in row_clusters:
        cluster.sort(key=lambda e: e["x"])
        for cur in cluster:
            if lines:
                prev = lines[-1]
                avg_h = max(12.0, (prev["h"] + cur["h"]) * 0.5)
                same_row = abs((cur["y"] + cur["h"] * 0.5) - (prev["y"] + prev["h"] * 0.5)) <= avg_h * 0.55
                horiz_gap = cur["x"] - (prev["x"] + prev["w"])
                if same_row and -avg_h <= horiz_gap <= avg_h * 2.5:
                    prev["message"] = f"{prev['message']} {cur['message']}".strip()
                    x1 = min(prev["x"], cur["x"])
                    y1 = min(prev["y"], cur["y"])
                    x2 = max(prev["x"] + prev["w"], cur["x"] + cur["w"])
                    y2 = max(prev["y"] + prev["h"], cur["y"] + cur["h"])
                    prev["x"], prev["y"], prev["w"], prev["h"] = x1, y1, x2 - x1, y2 - y1
                    continue
            lines.append(dict(cur))

    # Pass 2: Vertical paragraph/subtitle merging across assembled full lines
    lines.sort(key=lambda e: (e["y"], e["x"]))
    grouped: list[dict[str, Any]] = []
    for cur in lines:
        merged = False
        if grouped:
            prev = grouped[-1]
            prev_line_h = float(prev.get("_line_h", prev["h"]))
            cur_line_h = float(cur["h"])
            avg_h = max(12.0, (prev_line_h + cur_line_h) * 0.5)
            vertical_gap = cur["y"] - (prev["y"] + prev["h"])
            prev_cx = prev["x"] + prev["w"] * 0.5
            cur_cx = cur["x"] + cur["w"] * 0.5
            x_overlap = min(prev["x"] + prev["w"], cur["x"] + cur["w"]) - max(prev["x"], cur["x"])
            left_aligned = abs(prev["x"] - cur["x"]) <= avg_h * 1.5
            centered_together = abs(prev_cx - cur_cx) <= max(prev["w"], cur["w"]) * 0.45

            starts_choice = bool(_CHOICE_PREFIX_RE.match(cur["message"]))
            if (
                not starts_choice
                and -avg_h * 0.45 <= vertical_gap <= avg_h * max_line_gap_ratio
                and (x_overlap > 0 or left_aligned or centered_together)
            ):
                height_ratio = max(prev_line_h, cur_line_h) / max(1.0, min(prev_line_h, cur_line_h))
                if height_ratio <= 1.35:
                    prev["message"] = f"{prev['message']} {cur['message']}".strip()
                    x1 = min(prev["x"], cur["x"])
                    y1 = min(prev["y"], cur["y"])
                    x2 = max(prev["x"] + prev["w"], cur["x"] + cur["w"])
                    y2 = max(prev["y"] + prev["h"], cur["y"] + cur["h"])
                    prev["x"], prev["y"], prev["w"], prev["h"] = x1, y1, x2 - x1, y2 - y1
                    prev["_line_h"] = cur_line_h
                    merged = True
        if not merged:
            item_copy = dict(cur)
            item_copy["_line_h"] = float(cur["h"])
            grouped.append(item_copy)

    for g in grouped:
        g.pop("_line_h", None)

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
        self._recent_norms: deque[str] = deque(maxlen=history_size)
        self._next_id = 1

    def reset(self) -> None:
        self._recent_norms.clear()

    def _is_duplicate(self, norm: str) -> bool:
        if not norm:
            return True
        for prev in self._recent_norms:
            if norm == prev:
                return True
            if (
                abs(len(norm) - len(prev)) <= max(4, int(max(len(norm), len(prev)) * 0.25))
                and SequenceMatcher(None, norm, prev).ratio() >= self.similarity_threshold
            ):
                return True
        return False

    def annotate(self, entries: list[dict[str, Any]]) -> list[dict[str, Any]]:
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
