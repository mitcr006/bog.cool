#!/usr/bin/env python3
"""
Strict validator for Bog Design files (v1 backward-compatible + v2 Describe-a-Fidget).

Zero external dependencies (Python 3.10+ stdlib only).
Checks:
  - File size <= 256 KB (262,144 bytes) & JSON nesting depth <= 12
  - No Wi-Fi, credential, network, or BogPass/identity fields anywhere
  - No scripting, expressions, URLs, or external assets anywhere
  - Fidget, not game: rejects levels, unlock chains, streaks, scores, win/lose states
  - Exact schema compliance, closed enums, ranged numbers, and hardware resource budgets
  - Cross-reference integrity (actor IDs, emitter IDs, meter IDs, counter IDs, slots)
  - Actionable, structured error messages with path + hint for LLM repair loops
"""

from __future__ import annotations

import argparse
import json
import math
import re
import sys
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Set, Tuple

# ---------- Hard Constants & Hardware Budgets ----------

MAX_BYTES = 256 * 1024  # Matches BOG_DESIGN_MAX_BYTES in main/web/design_io.h
MAX_JSON_DEPTH = 12     # Matches MAX_JSON_DEPTH in main/web/design_io.c
MAX_CUSTOM_SLOTS = 8    # Matches BOG_MAX_CUSTOM in main/core/storage.h
MAX_FIDGETS_ID = 63     # Matches BOG_MAX_FIDGETS = 64

MAX_ACTORS = 16
MAX_PARTICLE_BUDGET = 64
MAX_EMITTERS = 4
MAX_METERS = 4
MAX_COUNTERS = 4
MAX_QUIET_TOTAL = 6
MAX_GESTURES = 12
MAX_EVENTS = 12
MAX_ACTIONS_PER_RULE = 8
MAX_BINDINGS_PER_ACTOR = 4
MIN_REPEAT_COOLDOWN_MS = 40

# ---------- Closed Enum Vocabularies (Directly from Bog V1 Firmware) ----------

SHAPES = (
    "circle", "ring", "ellipse", "rounded_rect", "square", "diamond",
    "triangle", "star", "heart", "capsule", "arc", "teardrop",
)
PARTICLE_SHAPES = ("circle", "ring", "diamond", "star", "square", "heart")
ACTOR_STYLES = ("solid", "outline", "glossy", "bubble", "glow")
ACTOR_MOTIONS = ("static", "dynamic", "spring_anchor", "orbit", "pendulum", "bob")
BG_TYPES = ("solid", "radial_gradient", "vignette")
RIM_BEHAVIORS = ("bounce", "wrap", "absorb", "pockets")
GRAVITY_MODES = ("none", "down", "tilt", "radial_in", "radial_out")
GESTURE_TYPES = ("tap", "drag", "flick", "hold", "shake", "tilt", "release")
CONTINUOUS_GESTURES = ("drag", "hold", "tilt")
EVENT_TRIGGERS = ("actor_collide", "rim_collide", "pocket_enter", "meter_gte", "meter_lte")
COLLISION_TRIGGERS = ("actor_collide", "rim_collide")
IDLE_MOTIONS = ("none", "gentle_breathe", "slow_drift", "flicker", "settle")
FACE_MODES = ("none", "peek_top", "overlay_top", "overlay_center", "overlay_bottom")
FACE_LOOK_MODES = ("none", "touch", "tilt", "primary_actor")
METER_DISPLAYS = ("none", "rim_arc", "soft_glow")
COUNTER_DISPLAYS = ("none", "subtle_dots", "corner_tally")
BINDING_CURVES = ("linear", "ease_in", "ease_out", "smoothstep")
IMPULSE_MODES = ("radial_out", "radial_in", "flick_vel", "scatter", "nudge_up", "wobble", "grab_drag")
SPAWN_AT_MODES = ("touch", "actor", "center", "collision")

# Exact HapticEffect names from main/core/haptics.c
HAPTIC_EFFECTS = (
    "none", "tick", "click", "clack", "pop", "double",
    "success", "error", "alarm", "heartbeat",
)

# Exact sfx_id_t names from main/audio/audio_engine.h + "silent"
SOUND_EFFECTS = (
    "silent", "click", "detent_clack", "detent_thunk", "ratchet_cw", "ratchet_ccw",
    "pop", "pluck", "boing", "bounce", "glass_crack", "zip_open", "zip_close",
    "spark", "zap", "ding", "giggle", "surprised", "yawn", "success", "error",
    "ready", "sand", "flame", "whir", "hum", "clack", "plink", "flap", "splat", "dizzy",
)

# Exact face_expr_t names from main/face/face_engine.h
FACE_EXPRS = (
    "neutral", "happy", "very_happy", "surprised", "angry", "annoyed", "sleepy",
    "dizzy", "star_eyes", "love_hearts", "thinking", "confused", "proud", "content",
)

# System glyphs (low_battery, met_bog) are reserved for firmware and forbidden in designs
FACE_GLYPHS = ("none", "zzz")
RESERVED_FACE_GLYPHS = ("low_battery", "met_bog")

METER_BINDING_RANGES: Dict[str, Tuple[float, float]] = {
    "scale": (0.0, 5.0),
    "alpha": (0.0, 255.0),
    "glow": (0.0, 100.0),
    "wobble": (0.0, 1.0),
    "color_mix": (0.0, 1.0),
    "y_offset_px": (-120.0, 120.0),
}

# ---------- Regex Patterns ----------

RE_HEX_COLOR = re.compile(r"^#[0-9A-Fa-f]{6}$")
RE_SLUG = re.compile(r"^[a-z][a-z0-9_-]{0,23}$")
RE_SAFE_NAME = re.compile(r"^[A-Za-z0-9 _'.,!?()-]{1,24}$")
RE_SAFE_PROMPT = re.compile(r"^[\x20-\x7E]{1,160}$")
RE_GESTURE_TARGET = re.compile(r"^(stage|any_actor|actor:[a-z][a-z0-9_-]{0,23})$")
RE_ACTOR_TARGET = re.compile(r"^(touched|all_dynamic|actor:[a-z][a-z0-9_-]{0,23})$")

# ---------- Security, Ethos & Anti-Scripting Denylists ----------

FORBIDDEN_IDENTITY_KEYS = {
    "wifi", "wifi_ssid", "wifi_pass", "ssid", "password", "passphrase", "psk",
    "bssid", "mac", "mac_address", "ip", "ip_address", "hostname", "network",
    "bog_id", "bogpass", "bogpass_nick", "bogpass_enabled", "nick", "nickname",
    "pin", "auth_pin", "token", "access_token", "secret", "api_key", "auth",
    "credentials", "serial", "serial_number", "device_id", "owner", "email",
    "user_id", "username", "account", "phone",
}

FORBIDDEN_SCRIPT_ASSET_KEYS = {
    "script", "scripts", "code", "js", "lua", "python", "eval", "exec",
    "expr", "expression", "formula", "fn", "func", "function", "callback",
    "handler", "wasm", "bytecode", "shader", "glsl", "svg", "image", "img",
    "sprite", "spritesheet", "texture", "bitmap", "audio_file", "sound_file",
    "wav", "mp3", "ogg", "font", "asset", "assets", "url", "uri", "href",
    "src", "endpoint", "webhook", "fetch", "http", "https",
}

FORBIDDEN_GAME_KEYS = {
    "level", "levels", "stage_next", "unlock", "unlocks", "unlock_chain",
    "unlock_at", "unlock_flags", "streak", "streaks", "streak_days", "win",
    "win_state", "win_condition", "lose", "lose_state", "fail_state",
    "game_over", "score", "scores", "highscore", "high_score", "leaderboard",
    "lives", "health_fail", "xp", "experience", "quest", "quests", "mission",
    "missions", "reward", "rewards", "achievement", "achievements", "badge",
    "badges", "currency", "coins", "points", "goal", "objective", "tier",
}

FORBIDDEN_STRING_PATTERNS = (
    (re.compile(r"https?://", re.I), "External URLs (http:// or https://) are forbidden in Bog designs."),
    (re.compile(r"\bdata:[a-z0-9/+.-]+;", re.I), "Embedded data: URIs / external assets are forbidden."),
    (re.compile(r"\bjavascript:", re.I), "JavaScript URIs are forbidden."),
    (re.compile(r"<\s*script\b", re.I), "Embedded script tags are forbidden."),
    (re.compile(r"\beval\s*\(", re.I), "eval() expressions are forbidden."),
    (re.compile(r"\bfunction\s*\(", re.I), "Inline functions are forbidden."),
    (re.compile(r"=>|\$\{"), "Expression / template syntax (=> or ${...}) is forbidden."),
)


@dataclass
class ValidationError:
    path: str
    code: str
    message: str
    hint: str


@dataclass
class ValidationResult:
    valid: bool
    version: Optional[int]
    size_bytes: int
    stats: Dict[str, Any]
    errors: List[ValidationError]

    def to_dict(self) -> Dict[str, Any]:
        return {
            "valid": self.valid,
            "version": self.version,
            "size_bytes": self.size_bytes,
            "stats": self.stats,
            "errors": [asdict(e) for e in self.errors],
        }

    def format_for_llm(self) -> str:
        if self.valid:
            return "VALID: 0 errors."
        lines = [f"INVALID ({len(self.errors)} error(s) found). Fix ALL items below and output ONLY the corrected JSON:"]
        for i, err in enumerate(self.errors, 1):
            lines.append(f"{i}. [{err.code}] at {err.path}: {err.message}")
            lines.append(f"   Fix: {err.hint}")
        return "\n".join(lines)


class BogDesignValidator:
    def __init__(self) -> None:
        self.errors: List[ValidationError] = []
        self.stats: Dict[str, Any] = {}

    def add_err(self, path: str, code: str, message: str, hint: str) -> None:
        self.errors.append(ValidationError(path=path, code=code, message=message, hint=hint))

    # ---------- Primitive Helpers ----------

    @staticmethod
    def _is_int(v: Any) -> bool:
        return isinstance(v, int) and not isinstance(v, bool)

    @staticmethod
    def _is_num(v: Any) -> bool:
        return (isinstance(v, (int, float)) and not isinstance(v, bool)
                and math.isfinite(float(v)))

    def _check_allowed_keys(self, obj: Dict[str, Any], allowed: Set[str], path: str) -> None:
        for k in obj.keys():
            if k not in allowed:
                kl = k.lower()
                if kl in FORBIDDEN_IDENTITY_KEYS or kl.startswith("wifi_") or kl.startswith("bogpass"):
                    self.add_err(
                        f"{path}.{k}", "FORBIDDEN_IDENTITY_DATA",
                        f"Key '{k}' is forbidden (Wi-Fi, credentials, and identity data are never allowed in designs).",
                        f"Remove '{k}' completely.",
                    )
                elif kl in FORBIDDEN_SCRIPT_ASSET_KEYS:
                    self.add_err(
                        f"{path}.{k}", "FORBIDDEN_SCRIPT_OR_ASSET",
                        f"Key '{k}' is forbidden (no scripting, expressions, or external assets allowed).",
                        f"Remove '{k}'. Express behaviour only with built-in enums and ranged numbers.",
                    )
                elif kl in FORBIDDEN_GAME_KEYS:
                    self.add_err(
                        f"{path}.{k}", "GAME_MECHANIC_FORBIDDEN",
                        f"Key '{k}' is forbidden (Bog is a fidget, not a game: no levels, unlocks, streaks, scores, or win states).",
                        f"Remove '{k}'. Use quiet_state meters/counters only for ambient sensory feedback.",
                    )
                else:
                    self.add_err(
                        f"{path}.{k}", "UNKNOWN_KEY",
                        f"Unknown property '{k}'.",
                        f"Remove '{k}'. Allowed keys here: {sorted(allowed)}.",
                    )

    def _req_enum(self, obj: Dict[str, Any], key: str, allowed: Sequence[str], path: str,
                  required: bool = True, default: Optional[str] = None) -> Optional[str]:
        if key not in obj:
            if required:
                self.add_err(
                    f"{path}.{key}", "MISSING_REQUIRED",
                    f"Missing required field '{key}'.",
                    f"Add '{key}' with one of: {list(allowed)}.",
                )
            return default
        val = obj[key]
        if not isinstance(val, str):
            self.add_err(
                f"{path}.{key}", "SCHEMA_TYPE_ERROR",
                f"Expected string enum for '{key}', got {type(val).__name__}.",
                f"Use one of: {list(allowed)}.",
            )
            return None
        if val not in allowed:
            if key in ("glyph", "face_glyph") and val in RESERVED_FACE_GLYPHS:
                self.add_err(
                    f"{path}.{key}", "RESERVED_SYSTEM_GLYPH",
                    f"Face glyph '{val}' is reserved for Bog firmware system status.",
                    f"Use one of the design-safe glyphs: {list(allowed)}.",
                )
            else:
                self.add_err(
                    f"{path}.{key}", "INVALID_ENUM",
                    f"Invalid value '{val}' for '{key}'.",
                    f"Choose one of: {list(allowed)}.",
                )
            return None
        return val

    def _req_int(self, obj: Dict[str, Any], key: str, lo: int, hi: int, path: str,
                 required: bool = True, default: Optional[int] = None) -> Optional[int]:
        if key not in obj:
            if required:
                self.add_err(
                    f"{path}.{key}", "MISSING_REQUIRED",
                    f"Missing required integer '{key}'.",
                    f"Add integer '{key}' in range [{lo}, {hi}].",
                )
            return default
        val = obj[key]
        if not self._is_int(val):
            self.add_err(
                f"{path}.{key}", "SCHEMA_TYPE_ERROR",
                f"Expected integer for '{key}', got {type(val).__name__} ({val!r}).",
                f"Set '{key}' to an integer in range [{lo}, {hi}].",
            )
            return None
        if val < lo or val > hi:
            self.add_err(
                f"{path}.{key}", "OUT_OF_RANGE",
                f"Value {val} for '{key}' is outside allowed range [{lo}, {hi}].",
                f"Clamp '{key}' to an integer between {lo} and {hi}.",
            )
            return None
        return int(val)

    def _req_num(self, obj: Dict[str, Any], key: str, lo: float, hi: float, path: str,
                 required: bool = True, default: Optional[float] = None) -> Optional[float]:
        if key not in obj:
            if required:
                self.add_err(
                    f"{path}.{key}", "MISSING_REQUIRED",
                    f"Missing required number '{key}'.",
                    f"Add number '{key}' in range [{lo}, {hi}].",
                )
            return default
        val = obj[key]
        if not self._is_num(val):
            self.add_err(
                f"{path}.{key}", "SCHEMA_TYPE_ERROR",
                f"Expected finite number for '{key}', got {type(val).__name__} ({val!r}).",
                f"Set '{key}' to a number between {lo} and {hi}.",
            )
            return None
        fval = float(val)
        if fval < lo or fval > hi:
            self.add_err(
                f"{path}.{key}", "OUT_OF_RANGE",
                f"Value {fval} for '{key}' is outside allowed range [{lo}, {hi}].",
                f"Set '{key}' between {lo} and {hi}.",
            )
            return None
        return fval

    def _req_bool(self, obj: Dict[str, Any], key: str, path: str,
                  required: bool = False, default: bool = False) -> bool:
        if key not in obj:
            if required:
                self.add_err(
                    f"{path}.{key}", "MISSING_REQUIRED",
                    f"Missing required boolean '{key}'.",
                    f"Add boolean '{key}': true or false.",
                )
            return default
        val = obj[key]
        if not isinstance(val, bool):
            self.add_err(
                f"{path}.{key}", "SCHEMA_TYPE_ERROR",
                f"Expected boolean for '{key}', got {type(val).__name__}.",
                f"Set '{key}' to true or false.",
            )
            return default
        return val

    def _req_hex(self, obj: Dict[str, Any], key: str, path: str, required: bool = True) -> Optional[str]:
        if key not in obj:
            if required:
                self.add_err(
                    f"{path}.{key}", "MISSING_REQUIRED",
                    f"Missing required hex color '{key}'.",
                    f"Add '{key}' as a 6-digit hex color like '#FF6B1A'.",
                )
            return None
        val = obj[key]
        if not isinstance(val, str) or not RE_HEX_COLOR.match(val):
            self.add_err(
                f"{path}.{key}", "INVALID_COLOR",
                f"Invalid hex color {val!r} for '{key}'.",
                f"Format '{key}' as '#RRGGBB' (e.g. '#35C74A').",
            )
            return None
        return val

    def _req_slug(self, obj: Dict[str, Any], key: str, path: str, required: bool = True) -> Optional[str]:
        if key not in obj:
            if required:
                self.add_err(
                    f"{path}.{key}", "MISSING_REQUIRED",
                    f"Missing required identifier '{key}'.",
                    f"Add lowercase slug '{key}' matching ^[a-z][a-z0-9_-]{{0,23}}$.",
                )
            return None
        val = obj[key]
        if not isinstance(val, str) or not RE_SLUG.match(val):
            self.add_err(
                f"{path}.{key}", "INVALID_ID",
                f"Invalid slug '{val}' for '{key}'.",
                f"Use 1-24 lowercase letters, digits, '_' or '-', starting with a letter.",
            )
            return None
        return val

    # ---------- Tree-Wide Safety Scans ----------

    def _scan_depth_and_payloads(self, node: Any, path: str, depth: int) -> None:
        if depth > MAX_JSON_DEPTH:
            self.add_err(
                path, "MAX_DEPTH_EXCEEDED",
                f"JSON nesting depth exceeded maximum of {MAX_JSON_DEPTH}.",
                f"Flatten the JSON structure so nesting depth stays <= {MAX_JSON_DEPTH}.",
            )
            return
        if isinstance(node, dict):
            for k, v in node.items():
                self._scan_depth_and_payloads(v, f"{path}.{k}", depth + 1)
        elif isinstance(node, list):
            for idx, item in enumerate(node):
                self._scan_depth_and_payloads(item, f"{path}[{idx}]", depth + 1)
        elif isinstance(node, str):
            for pat, reason in FORBIDDEN_STRING_PATTERNS:
                if pat.search(node):
                    self.add_err(
                        path, "FORBIDDEN_SCRIPT_OR_ASSET",
                        f"String value contains forbidden content: {reason}",
                        "Remove URLs, data URIs, scripts, or expressions; use plain text or built-in primitives only.",
                    )
                    break

    # ---------- V1 Sections (Shared by V1 and Additive V2) ----------

    def _validate_v1_settings(self, obj: Any, path: str) -> None:
        if not isinstance(obj, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'settings' must be a JSON object.", "Provide a valid V1 settings object.")
            return
        allowed = {"accent_idx", "brightness", "volume", "muted", "sleep_mode", "haptics_enabled", "haptics_intensity"}
        self._check_allowed_keys(obj, allowed, path)
        self._req_int(obj, "accent_idx", 0, 6, path, required=True)
        self._req_int(obj, "brightness", 15, 100, path, required=True)
        self._req_int(obj, "volume", 0, 100, path, required=True)
        self._req_bool(obj, "muted", path, required=False)
        self._req_int(obj, "sleep_mode", 0, 2, path, required=False)
        self._req_bool(obj, "haptics_enabled", path, required=False)
        self._req_int(obj, "haptics_intensity", 0, 100, path, required=False)

    def _validate_v1_fidgets(self, obj: Any, path: str) -> None:
        if not isinstance(obj, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'fidgets' must be a JSON object.", "Provide {'order': [...], 'enabled_ids': [...]}.")
            return
        self._check_allowed_keys(obj, {"order", "enabled_ids"}, path)
        for key in ("order", "enabled_ids"):
            if key not in obj:
                self.add_err(f"{path}.{key}", "MISSING_REQUIRED", f"Missing required '{key}' array.", f"Add '{key}' as an array of integer fidget IDs (0..63).")
                continue
            arr = obj[key]
            if not isinstance(arr, list):
                self.add_err(f"{path}.{key}", "SCHEMA_TYPE_ERROR", f"'{key}' must be an array.", f"Provide an array of integers (0..63) for '{key}'.")
                continue
            if len(arr) > 64:
                self.add_err(f"{path}.{key}", "BUDGET_EXCEEDED", f"'{key}' has {len(arr)} entries (max 64).", "Keep fidget ID arrays <= 64 items.")
            for i, fid in enumerate(arr):
                if not self._is_int(fid) or fid < 0 or fid > MAX_FIDGETS_ID:
                    self.add_err(f"{path}.{key}[{i}]", "OUT_OF_RANGE", f"Invalid fidget ID {fid!r}.", "Use integer canonical fidget IDs in range [0, 63].")

    def _validate_v1_custom(self, arr: Any, path: str) -> Set[int]:
        used_slots: Set[int] = set()
        if not isinstance(arr, list):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'custom' must be a JSON array.", "Provide an array of up to 8 V1 custom fidgets.")
            return used_slots
        if len(arr) > MAX_CUSTOM_SLOTS:
            self.add_err(path, "BUDGET_EXCEEDED", f"'custom' has {len(arr)} entries (max {MAX_CUSTOM_SLOTS}).", f"Keep at most {MAX_CUSTOM_SLOTS} custom fidget entries.")
        allowed = {
            "slot", "name", "prompt", "engine", "shape", "sound", "touch_mode",
            "color1", "color2", "bg_hex", "count", "speed", "size", "symmetry",
            "tilt_react", "glow", "haptic",
        }
        for i, entry in enumerate(arr):
            epath = f"{path}[{i}]"
            if not isinstance(entry, dict):
                self.add_err(epath, "SCHEMA_TYPE_ERROR", "Custom fidget entry must be an object.", "Use an object matching V1 custom fidget schema.")
                continue
            self._check_allowed_keys(entry, allowed, epath)
            slot = self._req_int(entry, "slot", 0, MAX_CUSTOM_SLOTS - 1, epath, required=False)
            if slot is not None:
                if slot in used_slots:
                    self.add_err(f"{epath}.slot", "DUPLICATE_SLOT", f"Duplicate V1 custom slot {slot}.", "Assign unique slot indices in 0..7.")
                used_slots.add(slot)
            name = entry.get("name")
            if not isinstance(name, str) or not (1 <= len(name) <= 15):
                self.add_err(f"{epath}.name", "SCHEMA_TYPE_ERROR", "V1 custom 'name' must be a string of 1..15 characters.", "Provide a concise 1..15 char name.")
            if "prompt" in entry and (not isinstance(entry["prompt"], str) or len(entry["prompt"]) > 63):
                self.add_err(f"{epath}.prompt", "SCHEMA_TYPE_ERROR", "V1 custom 'prompt' must be a string <= 63 chars.", "Shorten 'prompt' to <= 63 chars.")
            self._req_int(entry, "engine", 0, 7, epath, required=False)
            self._req_int(entry, "shape", 0, 4, epath, required=False)
            self._req_int(entry, "sound", 0, 6, epath, required=False)
            self._req_int(entry, "touch_mode", 0, 3, epath, required=False)
            for ck in ("color1", "color2", "bg_hex"):
                if ck in entry:
                    self._req_hex(entry, ck, epath, required=False)
            for nk in ("count", "speed", "size", "symmetry", "tilt_react", "glow"):
                self._req_int(entry, nk, 0, 255, epath, required=False)
            if "haptic" in entry:
                self._req_enum(entry, "haptic", HAPTIC_EFFECTS, epath, required=False)
        return used_slots

    # ---------- V2 Fidget Validation ----------

    def _validate_stage(self, stage: Any, path: str) -> str:
        if not isinstance(stage, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'stage' must be an object.", "Provide stage with 'background' and 'rim'.")
            return "bounce"
        self._check_allowed_keys(stage, {"background", "rim"}, path)

        bg = stage.get("background")
        if not isinstance(bg, dict):
            self.add_err(f"{path}.background", "MISSING_REQUIRED", "Missing or invalid 'stage.background' object.", "Add background: {'type': 'solid'|'radial_gradient'|'vignette', 'color': '#RRGGBB'}.")
        else:
            self._check_allowed_keys(bg, {"type", "color", "color_edge"}, f"{path}.background")
            self._req_enum(bg, "type", BG_TYPES, f"{path}.background", required=True)
            self._req_hex(bg, "color", f"{path}.background", required=True)
            self._req_hex(bg, "color_edge", f"{path}.background", required=False)

        rim = stage.get("rim")
        rim_behavior = "bounce"
        if not isinstance(rim, dict):
            self.add_err(f"{path}.rim", "MISSING_REQUIRED", "Missing or invalid 'stage.rim' object.", f"Add rim with 'behavior' in {list(RIM_BEHAVIORS)}.")
        else:
            rpath = f"{path}.rim"
            self._check_allowed_keys(
                rim,
                {"behavior", "arena_radius_px", "restitution", "pocket_count", "pocket_radius_px", "ring_color", "ring_alpha"},
                rpath,
            )
            rb = self._req_enum(rim, "behavior", RIM_BEHAVIORS, rpath, required=True)
            if rb:
                rim_behavior = rb
            self._req_int(rim, "arena_radius_px", 140, 210, rpath, required=False, default=202)
            self._req_num(rim, "restitution", 0.0, 1.0, rpath, required=False, default=0.75)
            pcount = self._req_int(rim, "pocket_count", 0, 8, rpath, required=False, default=0)
            self._req_int(rim, "pocket_radius_px", 12, 32, rpath, required=False, default=20)
            self._req_hex(rim, "ring_color", rpath, required=False)
            self._req_int(rim, "ring_alpha", 0, 255, rpath, required=False, default=60)
            if rim_behavior == "pockets" and (pcount is None or pcount < 1):
                self.add_err(
                    f"{rpath}.pocket_count", "SEMANTIC_ERROR",
                    "rim.behavior is 'pockets' but pocket_count is missing or 0.",
                    "Set rim.pocket_count to an integer between 1 and 8 (e.g. 6).",
                )
            elif rim_behavior != "pockets" and pcount is not None and pcount > 0:
                self.add_err(
                    f"{rpath}.pocket_count", "SEMANTIC_ERROR",
                    f"rim.pocket_count is {pcount} but rim.behavior is '{rim_behavior}' (not 'pockets').",
                    "Set rim.pocket_count to 0 (or omit it), or change rim.behavior to 'pockets'.",
                )
        return rim_behavior

    def _validate_physics(self, phys: Any, path: str) -> None:
        if not isinstance(phys, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'physics' must be an object.", "Provide physics with gravity_mode and damping.")
            return
        allowed = {
            "gravity_mode", "gravity_strength", "tilt_strength", "damping",
            "max_speed_px_s", "actor_collisions", "actor_restitution",
            "spring_stiffness", "spring_damping",
        }
        self._check_allowed_keys(phys, allowed, path)
        self._req_enum(phys, "gravity_mode", GRAVITY_MODES, path, required=True)
        self._req_num(phys, "gravity_strength", 0.0, 1.0, path, required=False, default=0.0)
        self._req_num(phys, "tilt_strength", 0.0, 1.0, path, required=False, default=0.0)
        self._req_num(phys, "damping", 0.0, 1.0, path, required=True)
        self._req_num(phys, "max_speed_px_s", 20.0, 1200.0, path, required=False, default=600.0)
        self._req_bool(phys, "actor_collisions", path, required=False, default=False)
        self._req_num(phys, "actor_restitution", 0.0, 1.0, path, required=False, default=0.85)
        self._req_num(phys, "spring_stiffness", 0.0, 1.0, path, required=False, default=0.5)
        self._req_num(phys, "spring_damping", 0.0, 1.0, path, required=False, default=0.4)

    def _validate_quiet_state(self, qs: Any, path: str) -> Tuple[Set[str], Set[str]]:
        meter_ids: Set[str] = set()
        counter_ids: Set[str] = set()
        if qs is None:
            return meter_ids, counter_ids
        if not isinstance(qs, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'quiet_state' must be an object.", "Use {'meters': [...], 'counters': [...]}.")
            return meter_ids, counter_ids
        self._check_allowed_keys(qs, {"meters", "counters"}, path)

        meters = qs.get("meters", [])
        if not isinstance(meters, list):
            self.add_err(f"{path}.meters", "SCHEMA_TYPE_ERROR", "'meters' must be an array.", "Provide a list of up to 4 meter objects.")
            meters = []
        elif len(meters) > MAX_METERS:
            self.add_err(f"{path}.meters", "BUDGET_EXCEEDED", f"{len(meters)} meters exceeds limit of {MAX_METERS}.", f"Reduce quiet_state.meters to <= {MAX_METERS}.")

        m_allowed = {"id", "initial", "min", "max", "decay_per_s", "recover_per_s", "rest_value", "display", "display_color"}
        for i, m in enumerate(meters):
            mpath = f"{path}.meters[{i}]"
            if not isinstance(m, dict):
                self.add_err(mpath, "SCHEMA_TYPE_ERROR", "Meter entry must be an object.", "Provide a valid QuietMeter object.")
                continue
            self._check_allowed_keys(m, m_allowed, mpath)
            mid = self._req_slug(m, "id", mpath, required=True)
            if mid:
                if mid in meter_ids:
                    self.add_err(f"{mpath}.id", "DUPLICATE_ID", f"Duplicate meter id '{mid}'.", "Give each meter a unique slug ID.")
                meter_ids.add(mid)
            mn = self._req_num(m, "min", 0.0, 1.0, mpath, required=False, default=0.0)
            mx = self._req_num(m, "max", 0.0, 1.0, mpath, required=False, default=1.0)
            init = self._req_num(m, "initial", 0.0, 1.0, mpath, required=True)
            self._req_num(m, "decay_per_s", 0.0, 1.0, mpath, required=False, default=0.0)
            self._req_num(m, "recover_per_s", 0.0, 1.0, mpath, required=False, default=0.0)
            rest = self._req_num(m, "rest_value", 0.0, 1.0, mpath, required=False, default=0.0)
            self._req_enum(m, "display", METER_DISPLAYS, mpath, required=False, default="none")
            self._req_hex(m, "display_color", mpath, required=False)
            if mn is not None and mx is not None:
                if mn >= mx:
                    self.add_err(f"{mpath}.min", "SEMANTIC_ERROR", f"meter.min ({mn}) must be strictly less than meter.max ({mx}).", "Set min < max (typically min=0.0, max=1.0).")
                else:
                    if init is not None and (init < mn or init > mx):
                        self.add_err(f"{mpath}.initial", "OUT_OF_RANGE", f"meter.initial ({init}) is outside [{mn}, {mx}].", f"Set initial between {mn} and {mx}.")
                    if rest is not None and (rest < mn or rest > mx):
                        self.add_err(f"{mpath}.rest_value", "OUT_OF_RANGE", f"meter.rest_value ({rest}) is outside [{mn}, {mx}].", f"Set rest_value between {mn} and {mx}.")

        counters = qs.get("counters", [])
        if not isinstance(counters, list):
            self.add_err(f"{path}.counters", "SCHEMA_TYPE_ERROR", "'counters' must be an array.", "Provide a list of up to 4 quiet counter objects.")
            counters = []
        elif len(counters) > MAX_COUNTERS:
            self.add_err(f"{path}.counters", "BUDGET_EXCEEDED", f"{len(counters)} counters exceeds limit of {MAX_COUNTERS}.", f"Reduce quiet_state.counters to <= {MAX_COUNTERS}.")

        c_allowed = {"id", "wrap_at", "display", "display_color"}
        for i, c in enumerate(counters):
            cpath = f"{path}.counters[{i}]"
            if not isinstance(c, dict):
                self.add_err(cpath, "SCHEMA_TYPE_ERROR", "Counter entry must be an object.", "Provide a valid QuietCounter object.")
                continue
            self._check_allowed_keys(c, c_allowed, cpath)
            cid = self._req_slug(c, "id", cpath, required=True)
            if cid:
                if cid in counter_ids or cid in meter_ids:
                    self.add_err(f"{cpath}.id", "DUPLICATE_ID", f"Duplicate quiet_state id '{cid}'.", "Ensure meter and counter IDs are unique.")
                counter_ids.add(cid)
            wrap = self._req_int(c, "wrap_at", 0, 24, cpath, required=False, default=0)
            if wrap is not None and 1 <= wrap <= 3:
                self.add_err(f"{cpath}.wrap_at", "OUT_OF_RANGE", f"wrap_at={wrap} is invalid.", "Use 0 (no wrap) or an integer in 4..24.")
            self._req_enum(c, "display", COUNTER_DISPLAYS, cpath, required=False, default="none")
            self._req_hex(c, "display_color", cpath, required=False)

        if len(meters) + len(counters) > MAX_QUIET_TOTAL:
            self.add_err(
                path, "BUDGET_EXCEEDED",
                f"Total quiet_state entries ({len(meters) + len(counters)}) exceeds limit of {MAX_QUIET_TOTAL}.",
                f"Keep len(meters) + len(counters) <= {MAX_QUIET_TOTAL}.",
            )
        return meter_ids, counter_ids

    def _validate_actors(self, actors: Any, path: str, meter_ids: Set[str]) -> Tuple[Set[str], int]:
        actor_ids: Set[str] = set()
        if not isinstance(actors, list):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'actors' must be an array.", "Provide 1..16 built-in shape actors.")
            return actor_ids, 0
        if len(actors) < 1:
            self.add_err(path, "MISSING_REQUIRED", "'actors' must contain at least 1 actor.", "Add at least one actor using built-in shapes.")
        if len(actors) > MAX_ACTORS:
            self.add_err(path, "BUDGET_EXCEEDED", f"Actor count {len(actors)} exceeds budget of {MAX_ACTORS}.", f"Reduce actors array to <= {MAX_ACTORS} items.")

        allowed = {
            "id", "shape", "style", "color", "color_alt", "alpha", "glow",
            "x", "y", "radius_px", "aspect", "rotation_deg", "layer",
            "motion", "collidable", "draggable", "mass",
            "motion_speed", "motion_amplitude_px", "meter_bindings",
        }
        for i, act in enumerate(actors):
            apath = f"{path}[{i}]"
            if not isinstance(act, dict):
                self.add_err(apath, "SCHEMA_TYPE_ERROR", "Actor must be an object.", "Provide a valid Actor object.")
                continue
            self._check_allowed_keys(act, allowed, apath)
            aid = self._req_slug(act, "id", apath, required=True)
            if aid:
                if aid in actor_ids:
                    self.add_err(f"{apath}.id", "DUPLICATE_ID", f"Duplicate actor id '{aid}'.", "Give every actor a unique slug ID.")
                actor_ids.add(aid)
            self._req_enum(act, "shape", SHAPES, apath, required=True)
            self._req_enum(act, "style", ACTOR_STYLES, apath, required=False, default="solid")
            self._req_hex(act, "color", apath, required=True)
            self._req_hex(act, "color_alt", apath, required=False)
            self._req_int(act, "alpha", 0, 255, apath, required=False, default=255)
            self._req_int(act, "glow", 0, 100, apath, required=False, default=0)
            self._req_num(act, "x", -1.0, 1.0, apath, required=True)
            self._req_num(act, "y", -1.0, 1.0, apath, required=True)
            self._req_num(act, "radius_px", 4.0, 120.0, apath, required=True)
            self._req_num(act, "aspect", 0.2, 5.0, apath, required=False, default=1.0)
            self._req_num(act, "rotation_deg", -180.0, 180.0, apath, required=False, default=0.0)
            self._req_int(act, "layer", 0, 7, apath, required=False, default=2)
            self._req_enum(act, "motion", ACTOR_MOTIONS, apath, required=True)
            self._req_bool(act, "collidable", apath, required=False, default=False)
            self._req_bool(act, "draggable", apath, required=False, default=False)
            self._req_num(act, "mass", 0.1, 10.0, apath, required=False, default=1.0)
            self._req_num(act, "motion_speed", 0.0, 4.0, apath, required=False, default=1.0)
            self._req_num(act, "motion_amplitude_px", 0.0, 80.0, apath, required=False, default=8.0)

            if "meter_bindings" in act:
                mbs = act["meter_bindings"]
                bpath = f"{apath}.meter_bindings"
                if not isinstance(mbs, list):
                    self.add_err(bpath, "SCHEMA_TYPE_ERROR", "'meter_bindings' must be an array.", "Provide up to 4 meter binding objects.")
                else:
                    if len(mbs) > MAX_BINDINGS_PER_ACTOR:
                        self.add_err(bpath, "BUDGET_EXCEEDED", f"{len(mbs)} meter_bindings exceeds max {MAX_BINDINGS_PER_ACTOR}.", f"Keep <= {MAX_BINDINGS_PER_ACTOR} meter_bindings per actor.")
                    for j, mb in enumerate(mbs):
                        mbp = f"{bpath}[{j}]"
                        if not isinstance(mb, dict):
                            self.add_err(mbp, "SCHEMA_TYPE_ERROR", "Meter binding must be an object.", "Provide {meter_id, property, at_min, at_max}.")
                            continue
                        self._check_allowed_keys(mb, {"meter_id", "property", "at_min", "at_max", "curve"}, mbp)
                        mid = self._req_slug(mb, "meter_id", mbp, required=True)
                        if mid and mid not in meter_ids:
                            self.add_err(
                                f"{mbp}.meter_id", "UNKNOWN_REFERENCE",
                                f"Meter '{mid}' is not declared in quiet_state.meters.",
                                f"Use one of the declared meters {sorted(meter_ids)} or declare '{mid}' in quiet_state.meters.",
                            )
                        prop = self._req_enum(mb, "property", tuple(METER_BINDING_RANGES.keys()), mbp, required=True)
                        self._req_enum(mb, "curve", BINDING_CURVES, mbp, required=False, default="linear")
                        if prop:
                            lo, hi = METER_BINDING_RANGES[prop]
                            self._req_num(mb, "at_min", lo, hi, mbp, required=True)
                            self._req_num(mb, "at_max", lo, hi, mbp, required=True)
                            if prop == "color_mix" and "color_alt" not in act:
                                self.add_err(
                                    f"{mbp}.property", "SEMANTIC_ERROR",
                                    "color_mix binding requires actor.color_alt to blend toward.",
                                    f"Add 'color_alt': '#RRGGBB' on actor '{aid or i}'.",
                                )
        return actor_ids, len(actors)

    def _validate_particles(self, parts: Any, path: str, actor_ids: Set[str], meter_ids: Set[str]) -> Tuple[Set[str], int]:
        emitter_ids: Set[str] = set()
        if parts is None:
            return emitter_ids, 0
        if not isinstance(parts, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'particles' must be an object.", "Provide {'budget': 0..64, 'emitters': [...]}.")
            return emitter_ids, 0
        self._check_allowed_keys(parts, {"budget", "emitters"}, path)
        budget = self._req_int(parts, "budget", 0, MAX_PARTICLE_BUDGET, path, required=True)
        emitters = parts.get("emitters")
        if not isinstance(emitters, list):
            self.add_err(f"{path}.emitters", "MISSING_REQUIRED", "'particles.emitters' must be an array.", "Provide an array of 0..4 particle emitters.")
            return emitter_ids, budget or 0
        if len(emitters) > MAX_EMITTERS:
            self.add_err(f"{path}.emitters", "BUDGET_EXCEEDED", f"{len(emitters)} emitters exceeds max {MAX_EMITTERS}.", f"Keep particles.emitters <= {MAX_EMITTERS}.")

        e_allowed = {
            "id", "shape", "color_start", "color_end", "max_particles",
            "size_px_min", "size_px_max", "life_s_min", "life_s_max",
            "speed_px_s_min", "speed_px_s_max", "angle_deg", "spread_deg",
            "gravity_y", "drag", "glow", "ambient_rate_per_s",
            "ambient_meter_id", "anchor_actor_id",
        }
        total_em_particles = 0
        for i, em in enumerate(emitters):
            epath = f"{path}.emitters[{i}]"
            if not isinstance(em, dict):
                self.add_err(epath, "SCHEMA_TYPE_ERROR", "Emitter must be an object.", "Provide a valid ParticleEmitter object.")
                continue
            self._check_allowed_keys(em, e_allowed, epath)
            eid = self._req_slug(em, "id", epath, required=True)
            if eid:
                if eid in emitter_ids:
                    self.add_err(f"{epath}.id", "DUPLICATE_ID", f"Duplicate emitter id '{eid}'.", "Use unique emitter IDs.")
                emitter_ids.add(eid)
            self._req_enum(em, "shape", PARTICLE_SHAPES, epath, required=True)
            self._req_hex(em, "color_start", epath, required=True)
            self._req_hex(em, "color_end", epath, required=True)
            mp = self._req_int(em, "max_particles", 1, MAX_PARTICLE_BUDGET, epath, required=True)
            if mp is not None:
                total_em_particles += mp
            smin = self._req_num(em, "size_px_min", 1.0, 16.0, epath, required=True)
            smax = self._req_num(em, "size_px_max", 1.0, 20.0, epath, required=True)
            if smin is not None and smax is not None and smin > smax:
                self.add_err(f"{epath}.size_px_min", "SEMANTIC_ERROR", f"size_px_min ({smin}) > size_px_max ({smax}).", "Ensure size_px_min <= size_px_max.")
            lmin = self._req_num(em, "life_s_min", 0.1, 4.0, epath, required=True)
            lmax = self._req_num(em, "life_s_max", 0.1, 5.0, epath, required=True)
            if lmin is not None and lmax is not None and lmin > lmax:
                self.add_err(f"{epath}.life_s_min", "SEMANTIC_ERROR", f"life_s_min ({lmin}) > life_s_max ({lmax}).", "Ensure life_s_min <= life_s_max.")
            vmin = self._req_num(em, "speed_px_s_min", 0.0, 400.0, epath, required=True)
            vmax = self._req_num(em, "speed_px_s_max", 0.0, 500.0, epath, required=True)
            if vmin is not None and vmax is not None and vmin > vmax:
                self.add_err(f"{epath}.speed_px_s_min", "SEMANTIC_ERROR", f"speed_px_s_min ({vmin}) > speed_px_s_max ({vmax}).", "Ensure speed_px_s_min <= speed_px_s_max.")
            self._req_num(em, "angle_deg", -180.0, 180.0, epath, required=True)
            self._req_num(em, "spread_deg", 0.0, 360.0, epath, required=True)
            self._req_num(em, "gravity_y", -1.0, 1.0, epath, required=False, default=0.0)
            self._req_num(em, "drag", 0.0, 1.0, epath, required=False, default=0.1)
            self._req_int(em, "glow", 0, 100, epath, required=False, default=40)
            self._req_num(em, "ambient_rate_per_s", 0.0, 20.0, epath, required=False, default=0.0)

            amid = self._req_slug(em, "ambient_meter_id", epath, required=False)
            if amid and amid not in meter_ids:
                self.add_err(
                    f"{epath}.ambient_meter_id", "UNKNOWN_REFERENCE",
                    f"Emitter references unknown meter '{amid}'.",
                    f"Use one of {sorted(meter_ids)} or declare '{amid}' in quiet_state.meters.",
                )
            aaid = self._req_slug(em, "anchor_actor_id", epath, required=False)
            if aaid and aaid not in actor_ids:
                self.add_err(
                    f"{epath}.anchor_actor_id", "UNKNOWN_REFERENCE",
                    f"Emitter references unknown actor '{aaid}'.",
                    f"Use one of {sorted(actor_ids)}.",
                )

        if budget is not None and total_em_particles > budget:
            self.add_err(
                f"{path}.emitters", "BUDGET_EXCEEDED",
                f"Sum of emitter max_particles ({total_em_particles}) exceeds particles.budget ({budget}).",
                f"Reduce emitter max_particles so their sum is <= {budget} (and <= {MAX_PARTICLE_BUDGET}).",
            )
        if total_em_particles > MAX_PARTICLE_BUDGET:
            self.add_err(
                f"{path}.budget", "BUDGET_EXCEEDED",
                f"Total emitter max_particles ({total_em_particles}) exceeds hard cap of {MAX_PARTICLE_BUDGET}.",
                f"Keep total particle cap <= {MAX_PARTICLE_BUDGET}.",
            )
        return emitter_ids, budget or 0

    def _validate_face(self, face: Any, path: str) -> str:
        if face is None:
            return "none"
        if not isinstance(face, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'face' must be an object.", "Provide {'mode': 'none'|'peek_top'|...}.")
            return "none"
        self._check_allowed_keys(face, {"mode", "scale", "default_expr", "look_at", "tint_color"}, path)
        mode = self._req_enum(face, "mode", FACE_MODES, path, required=True) or "none"
        self._req_num(face, "scale", 0.35, 1.0, path, required=False, default=0.55)
        self._req_enum(face, "default_expr", FACE_EXPRS, path, required=False, default="neutral")
        self._req_enum(face, "look_at", FACE_LOOK_MODES, path, required=False, default="touch")
        self._req_hex(face, "tint_color", path, required=False)
        return mode

    def _validate_action(
        self,
        act: Any,
        path: str,
        *,
        actor_ids: Set[str],
        emitter_ids: Set[str],
        meter_ids: Set[str],
        counter_ids: Set[str],
        face_mode: str,
        context_kind: str,     # "gesture" or "event"
        context_type: str,     # e.g., "tap", "hold", "actor_collide"
    ) -> Tuple[bool, bool]:
        """Returns (is_sensory_burst, is_continuous_meter) for cooldown safety checks."""
        if not isinstance(act, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "Action must be an object.", "Provide an action object with a valid 'kind'.")
            return False, False
        kinds = (
            "spawn_particles", "meter_delta", "meter_set", "increment_counter",
            "actor_impulse", "actor_respawn", "play_sound", "play_haptic", "face_react",
        )
        kind = self._req_enum(act, "kind", kinds, path, required=True)
        if not kind:
            return False, False

        if kind == "spawn_particles":
            self._check_allowed_keys(act, {"kind", "emitter_id", "count", "at", "actor_id"}, path)
            eid = self._req_slug(act, "emitter_id", path, required=True)
            if eid and eid not in emitter_ids:
                self.add_err(
                    f"{path}.emitter_id", "UNKNOWN_REFERENCE",
                    f"Unknown emitter_id '{eid}'.",
                    f"Use one of declared emitters {sorted(emitter_ids)} or declare '{eid}' under particles.emitters.",
                )
            self._req_int(act, "count", 1, 24, path, required=True)
            at = self._req_enum(act, "at", SPAWN_AT_MODES, path, required=False, default="touch")
            if at == "collision" and not (context_kind == "event" and context_type in COLLISION_TRIGGERS):
                self.add_err(
                    f"{path}.at", "SEMANTIC_ERROR",
                    "at='collision' is only valid inside actor_collide or rim_collide events.",
                    "Change 'at' to 'touch', 'actor', or 'center'.",
                )
            aid = self._req_slug(act, "actor_id", path, required=False)
            if aid and aid not in actor_ids:
                self.add_err(
                    f"{path}.actor_id", "UNKNOWN_REFERENCE",
                    f"Unknown actor_id '{aid}'.",
                    f"Use one of declared actors {sorted(actor_ids)}.",
                )
            return True, False

        if kind == "meter_delta":
            self._check_allowed_keys(act, {"kind", "meter_id", "delta", "continuous"}, path)
            mid = self._req_slug(act, "meter_id", path, required=True)
            if mid and mid not in meter_ids:
                self.add_err(
                    f"{path}.meter_id", "UNKNOWN_REFERENCE",
                    f"Unknown meter_id '{mid}'.",
                    f"Use one of declared meters {sorted(meter_ids)}.",
                )
            self._req_num(act, "delta", -1.0, 1.0, path, required=True)
            cont = self._req_bool(act, "continuous", path, required=False, default=False)
            if cont and not (context_kind == "gesture" and context_type in CONTINUOUS_GESTURES):
                self.add_err(
                    f"{path}.continuous", "SEMANTIC_ERROR",
                    f"continuous=true is only valid on continuous gestures {list(CONTINUOUS_GESTURES)}, not '{context_type}'.",
                    "Set continuous=false or move this action onto a hold/drag/tilt gesture.",
                )
            return False, cont

        if kind == "meter_set":
            self._check_allowed_keys(act, {"kind", "meter_id", "value"}, path)
            mid = self._req_slug(act, "meter_id", path, required=True)
            if mid and mid not in meter_ids:
                self.add_err(
                    f"{path}.meter_id", "UNKNOWN_REFERENCE",
                    f"Unknown meter_id '{mid}'.",
                    f"Use one of declared meters {sorted(meter_ids)}.",
                )
            self._req_num(act, "value", 0.0, 1.0, path, required=True)
            return False, False

        if kind == "increment_counter":
            self._check_allowed_keys(act, {"kind", "counter_id", "by"}, path)
            cid = self._req_slug(act, "counter_id", path, required=True)
            if cid and cid not in counter_ids:
                self.add_err(
                    f"{path}.counter_id", "UNKNOWN_REFERENCE",
                    f"Unknown counter_id '{cid}'.",
                    f"Use one of declared counters {sorted(counter_ids)} or declare '{cid}' in quiet_state.counters.",
                )
            self._req_int(act, "by", 1, 5, path, required=False, default=1)
            return False, False

        if kind == "actor_impulse":
            self._check_allowed_keys(act, {"kind", "target", "mode", "strength"}, path)
            tgt = act.get("target")
            if not isinstance(tgt, str) or not RE_ACTOR_TARGET.match(tgt):
                self.add_err(
                    f"{path}.target", "INVALID_TARGET",
                    f"Invalid actor_impulse target {tgt!r}.",
                    "Use 'touched', 'all_dynamic', or 'actor:<actor_id>'.",
                )
            elif tgt.startswith("actor:"):
                ref = tgt.split(":", 1)[1]
                if ref not in actor_ids:
                    self.add_err(
                        f"{path}.target", "UNKNOWN_REFERENCE",
                        f"Target references unknown actor '{ref}'.",
                        f"Use one of declared actors {sorted(actor_ids)}.",
                    )
            self._req_enum(act, "mode", IMPULSE_MODES, path, required=True)
            self._req_num(act, "strength", 0.0, 1.0, path, required=True)
            return False, False

        if kind == "actor_respawn":
            self._check_allowed_keys(act, {"kind", "target", "delay_s"}, path)
            tgt = act.get("target")
            if not isinstance(tgt, str) or not RE_ACTOR_TARGET.match(tgt):
                self.add_err(
                    f"{path}.target", "INVALID_TARGET",
                    f"Invalid actor_respawn target {tgt!r}.",
                    "Use 'touched', 'all_dynamic', or 'actor:<actor_id>'.",
                )
            elif tgt.startswith("actor:"):
                ref = tgt.split(":", 1)[1]
                if ref not in actor_ids:
                    self.add_err(
                        f"{path}.target", "UNKNOWN_REFERENCE",
                        f"Target references unknown actor '{ref}'.",
                        f"Use one of declared actors {sorted(actor_ids)}.",
                    )
            self._req_num(act, "delay_s", 0.0, 2.0, path, required=True)
            return False, False

        if kind == "play_sound":
            self._check_allowed_keys(
                act, {"kind", "sound", "pitch", "pitch_jitter", "volume", "scale_by_impact", "pitch_by_meter"}, path
            )
            snd = self._req_enum(act, "sound", SOUND_EFFECTS, path, required=True)
            self._req_num(act, "pitch", 0.5, 2.0, path, required=False, default=1.0)
            self._req_num(act, "pitch_jitter", 0.0, 0.4, path, required=False, default=0.0)
            self._req_num(act, "volume", 0.0, 1.0, path, required=False, default=0.7)
            sbi = self._req_bool(act, "scale_by_impact", path, required=False, default=False)
            if sbi and not (
                (context_kind == "event" and context_type in COLLISION_TRIGGERS)
                or (context_kind == "gesture" and context_type == "flick")
            ):
                self.add_err(
                    f"{path}.scale_by_impact", "SEMANTIC_ERROR",
                    "scale_by_impact=true is only meaningful on actor_collide, rim_collide, or flick.",
                    "Set scale_by_impact=false (or omit it).",
                )
            pbm = self._req_slug(act, "pitch_by_meter", path, required=False)
            if pbm and pbm not in meter_ids:
                self.add_err(
                    f"{path}.pitch_by_meter", "UNKNOWN_REFERENCE",
                    f"pitch_by_meter references unknown meter '{pbm}'.",
                    f"Use one of declared meters {sorted(meter_ids)}.",
                )
            return (snd != "silent"), False

        if kind == "play_haptic":
            self._check_allowed_keys(act, {"kind", "effect", "scale", "scale_by_impact"}, path)
            eff = self._req_enum(act, "effect", HAPTIC_EFFECTS, path, required=True)
            self._req_num(act, "scale", 0.15, 1.0, path, required=False, default=1.0)
            sbi = self._req_bool(act, "scale_by_impact", path, required=False, default=False)
            if sbi and not (
                (context_kind == "event" and context_type in COLLISION_TRIGGERS)
                or (context_kind == "gesture" and context_type == "flick")
            ):
                self.add_err(
                    f"{path}.scale_by_impact", "SEMANTIC_ERROR",
                    "scale_by_impact=true is only meaningful on actor_collide, rim_collide, or flick.",
                    "Set scale_by_impact=false (or omit it).",
                )
            return (eff != "none"), False

        if kind == "face_react":
            self._check_allowed_keys(act, {"kind", "expr", "hold_s", "glyph", "squash", "sparkles"}, path)
            self._req_enum(act, "expr", FACE_EXPRS, path, required=True)
            self._req_num(act, "hold_s", 0.3, 8.0, path, required=True)
            self._req_enum(act, "glyph", FACE_GLYPHS, path, required=False, default="none")
            self._req_num(act, "squash", 0.0, 1.0, path, required=False, default=0.0)
            self._req_bool(act, "sparkles", path, required=False, default=False)
            if face_mode == "none":
                self.add_err(
                    path, "SEMANTIC_ERROR",
                    "Action 'face_react' used while face.mode is 'none' (face is hidden).",
                    "Set face.mode to 'peek_top', 'overlay_top', 'overlay_center', or 'overlay_bottom', or remove face_react.",
                )
            return False, False

        return False, False

    def _validate_gestures(
        self,
        gestures: Any,
        path: str,
        *,
        actor_ids: Set[str],
        emitter_ids: Set[str],
        meter_ids: Set[str],
        counter_ids: Set[str],
        face_mode: str,
    ) -> None:
        if not isinstance(gestures, list):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'gestures' must be an array.", "Provide 1..12 gesture rules.")
            return
        if len(gestures) < 1:
            self.add_err(path, "MISSING_REQUIRED", "'gestures' must contain at least 1 gesture rule.", "Add at least one gesture (tap, drag, flick, hold, shake, or tilt).")
        if len(gestures) > MAX_GESTURES:
            self.add_err(path, "BUDGET_EXCEEDED", f"{len(gestures)} gestures exceeds max {MAX_GESTURES}.", f"Reduce gestures to <= {MAX_GESTURES}.")

        for i, g in enumerate(gestures):
            gpath = f"{path}[{i}]"
            if not isinstance(g, dict):
                self.add_err(gpath, "SCHEMA_TYPE_ERROR", "Gesture rule must be an object.", "Provide {type, actions}.")
                continue
            self._check_allowed_keys(g, {"type", "target", "cooldown_ms", "hold_min_s", "actions"}, gpath)
            gtype = self._req_enum(g, "type", GESTURE_TYPES, gpath, required=True) or "tap"
            tgt = g.get("target", "stage")
            if not isinstance(tgt, str) or not RE_GESTURE_TARGET.match(tgt):
                self.add_err(
                    f"{gpath}.target", "INVALID_TARGET",
                    f"Invalid gesture target {tgt!r}.",
                    "Use 'stage', 'any_actor', or 'actor:<actor_id>'.",
                )
            elif tgt.startswith("actor:"):
                ref = tgt.split(":", 1)[1]
                if ref not in actor_ids:
                    self.add_err(
                        f"{gpath}.target", "UNKNOWN_REFERENCE",
                        f"Gesture target references unknown actor '{ref}'.",
                        f"Use one of declared actors {sorted(actor_ids)}.",
                    )
            cd = self._req_int(g, "cooldown_ms", 0, 5000, gpath, required=False, default=0)
            self._req_num(g, "hold_min_s", 0.0, 5.0, gpath, required=False, default=0.0)

            actions = g.get("actions")
            if not isinstance(actions, list) or len(actions) < 1:
                self.add_err(f"{gpath}.actions", "MISSING_REQUIRED", "Gesture must have 1..8 actions.", "Add at least one action to 'actions'.")
                continue
            if len(actions) > MAX_ACTIONS_PER_RULE:
                self.add_err(f"{gpath}.actions", "BUDGET_EXCEEDED", f"{len(actions)} actions exceeds max {MAX_ACTIONS_PER_RULE}.", f"Keep <= {MAX_ACTIONS_PER_RULE} actions per gesture.")

            has_sensory = False
            for j, act in enumerate(actions):
                sens, _ = self._validate_action(
                    act, f"{gpath}.actions[{j}]",
                    actor_ids=actor_ids, emitter_ids=emitter_ids,
                    meter_ids=meter_ids, counter_ids=counter_ids,
                    face_mode=face_mode, context_kind="gesture", context_type=gtype,
                )
                has_sensory = has_sensory or sens

            if gtype in CONTINUOUS_GESTURES and has_sensory and (cd is None or cd < MIN_REPEAT_COOLDOWN_MS):
                self.add_err(
                    f"{gpath}.cooldown_ms", "HARDWARE_SAFETY",
                    f"Continuous gesture '{gtype}' emits sound/haptic/particles with cooldown_ms={cd} (< {MIN_REPEAT_COOLDOWN_MS} ms).",
                    f"Set cooldown_ms >= {MIN_REPEAT_COOLDOWN_MS} (e.g. 120) to protect Bog's 6-voice synth and haptic failsafe.",
                )

    def _validate_events(
        self,
        events: Any,
        path: str,
        *,
        rim_behavior: str,
        actor_ids: Set[str],
        emitter_ids: Set[str],
        meter_ids: Set[str],
        counter_ids: Set[str],
        face_mode: str,
    ) -> None:
        if events is None:
            return
        if not isinstance(events, list):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'events' must be an array.", "Provide 0..12 event rules.")
            return
        if len(events) > MAX_EVENTS:
            self.add_err(path, "BUDGET_EXCEEDED", f"{len(events)} events exceeds max {MAX_EVENTS}.", f"Reduce events to <= {MAX_EVENTS}.")

        allowed = {"trigger", "actor_id", "min_impact_speed", "meter_id", "threshold", "edge_only", "cooldown_ms", "actions"}
        for i, ev in enumerate(events):
            epath = f"{path}[{i}]"
            if not isinstance(ev, dict):
                self.add_err(epath, "SCHEMA_TYPE_ERROR", "Event rule must be an object.", "Provide {trigger, actions}.")
                continue
            self._check_allowed_keys(ev, allowed, epath)
            trig = self._req_enum(ev, "trigger", EVENT_TRIGGERS, epath, required=True) or "actor_collide"
            aid = self._req_slug(ev, "actor_id", epath, required=False)
            if aid and aid not in actor_ids:
                self.add_err(
                    f"{epath}.actor_id", "UNKNOWN_REFERENCE",
                    f"Event references unknown actor_id '{aid}'.",
                    f"Use one of declared actors {sorted(actor_ids)}.",
                )
            self._req_num(ev, "min_impact_speed", 10.0, 600.0, epath, required=False, default=40.0)
            mid = self._req_slug(ev, "meter_id", epath, required=(trig in ("meter_gte", "meter_lte")))
            if mid and mid not in meter_ids:
                self.add_err(
                    f"{epath}.meter_id", "UNKNOWN_REFERENCE",
                    f"Event references unknown meter_id '{mid}'.",
                    f"Use one of declared meters {sorted(meter_ids)}.",
                )
            self._req_num(ev, "threshold", 0.0, 1.0, epath, required=(trig in ("meter_gte", "meter_lte")))
            self._req_bool(ev, "edge_only", epath, required=False, default=True)
            self._req_int(ev, "cooldown_ms", MIN_REPEAT_COOLDOWN_MS, 10000, epath, required=False, default=100)

            if trig == "pocket_enter" and rim_behavior != "pockets":
                self.add_err(
                    f"{epath}.trigger", "SEMANTIC_ERROR",
                    f"Event trigger 'pocket_enter' requires stage.rim.behavior='pockets' (currently '{rim_behavior}').",
                    "Set stage.rim.behavior to 'pockets' with pocket_count 1..8, or remove this event.",
                )

            actions = ev.get("actions")
            if not isinstance(actions, list) or len(actions) < 1:
                self.add_err(f"{epath}.actions", "MISSING_REQUIRED", "Event must have 1..8 actions.", "Add at least one action.")
                continue
            if len(actions) > MAX_ACTIONS_PER_RULE:
                self.add_err(f"{epath}.actions", "BUDGET_EXCEEDED", f"{len(actions)} actions exceeds max {MAX_ACTIONS_PER_RULE}.", f"Keep <= {MAX_ACTIONS_PER_RULE} actions per event.")
            for j, act in enumerate(actions):
                self._validate_action(
                    act, f"{epath}.actions[{j}]",
                    actor_ids=actor_ids, emitter_ids=emitter_ids,
                    meter_ids=meter_ids, counter_ids=counter_ids,
                    face_mode=face_mode, context_kind="event", context_type=trig,
                )

    def _validate_idle(self, idle: Any, path: str, face_mode: str) -> None:
        if idle is None:
            return
        if not isinstance(idle, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "'idle' must be an object.", "Provide {after_s, ambient_motion, ...}.")
            return
        allowed = {"after_s", "ambient_motion", "ambient_strength", "face_expr", "face_glyph", "sound_on_enter", "dim_factor"}
        self._check_allowed_keys(idle, allowed, path)
        self._req_num(idle, "after_s", 2.0, 60.0, path, required=True)
        self._req_enum(idle, "ambient_motion", IDLE_MOTIONS, path, required=True)
        self._req_num(idle, "ambient_strength", 0.0, 1.0, path, required=False, default=0.4)
        fexpr = self._req_enum(idle, "face_expr", FACE_EXPRS, path, required=False)
        fglyph = self._req_enum(idle, "face_glyph", FACE_GLYPHS, path, required=False, default="none")
        self._req_enum(idle, "sound_on_enter", SOUND_EFFECTS, path, required=False, default="silent")
        self._req_num(idle, "dim_factor", 0.3, 1.0, path, required=False, default=1.0)
        if face_mode == "none" and (fexpr is not None or (fglyph is not None and fglyph != "none")):
            self.add_err(
                f"{path}.face_expr", "SEMANTIC_ERROR",
                "idle specifies face_expr/face_glyph while face.mode is 'none'.",
                "Enable face.mode (e.g. 'peek_top') or remove idle.face_expr/idle.face_glyph.",
            )

    def _validate_fidget_v2(self, f: Any, path: str, v1_slots: Set[int], v2_slots: Set[int]) -> Dict[str, Any]:
        summary: Dict[str, Any] = {}
        if not isinstance(f, dict):
            self.add_err(path, "SCHEMA_TYPE_ERROR", "fidgets_v2 item must be an object.", "Provide a valid FidgetV2 object.")
            return summary
        allowed = {
            "slot", "name", "prompt", "accent_color", "stage", "physics",
            "actors", "particles", "quiet_state", "face", "gestures", "events", "idle",
        }
        self._check_allowed_keys(f, allowed, path)

        slot = self._req_int(f, "slot", 0, MAX_CUSTOM_SLOTS - 1, path, required=True)
        if slot is not None:
            if slot in v2_slots:
                self.add_err(f"{path}.slot", "DUPLICATE_SLOT", f"Duplicate fidgets_v2 slot {slot}.", "Assign each fidget a unique slot in 0..7.")
            if slot in v1_slots:
                self.add_err(f"{path}.slot", "SLOT_COLLISION", f"Slot {slot} is already used by a V1 custom fidget.", "Choose a different slot in 0..7 not occupied by custom[].")
            v2_slots.add(slot)

        name = f.get("name")
        if not isinstance(name, str) or not RE_SAFE_NAME.match(name):
            self.add_err(f"{path}.name", "INVALID_NAME", f"Invalid name {name!r}.", "Provide 1-24 printable ASCII characters (letters, digits, spaces, basic punctuation).")

        prompt = f.get("prompt")
        if not isinstance(prompt, str) or not RE_SAFE_PROMPT.match(prompt):
            self.add_err(f"{path}.prompt", "INVALID_PROMPT", "Invalid or missing 'prompt'.", "Provide a 1-160 character printable ASCII plain-English description.")

        self._req_hex(f, "accent_color", path, required=True)

        rim_behavior = self._validate_stage(f.get("stage"), f"{path}.stage")
        self._validate_physics(f.get("physics"), f"{path}.physics")
        meter_ids, counter_ids = self._validate_quiet_state(f.get("quiet_state"), f"{path}.quiet_state")
        actor_ids, actor_count = self._validate_actors(f.get("actors"), f"{path}.actors", meter_ids)
        emitter_ids, particle_budget = self._validate_particles(f.get("particles"), f"{path}.particles", actor_ids, meter_ids)
        face_mode = self._validate_face(f.get("face"), f"{path}.face")
        self._validate_gestures(
            f.get("gestures"), f"{path}.gestures",
            actor_ids=actor_ids, emitter_ids=emitter_ids,
            meter_ids=meter_ids, counter_ids=counter_ids, face_mode=face_mode,
        )
        self._validate_events(
            f.get("events"), f"{path}.events",
            rim_behavior=rim_behavior,
            actor_ids=actor_ids, emitter_ids=emitter_ids,
            meter_ids=meter_ids, counter_ids=counter_ids, face_mode=face_mode,
        )
        self._validate_idle(f.get("idle"), f"{path}.idle", face_mode)

        summary = {
            "slot": slot,
            "name": name if isinstance(name, str) else "?",
            "actors": actor_count,
            "particle_budget": particle_budget,
            "meters": len(meter_ids),
            "counters": len(counter_ids),
            "gestures": len(f.get("gestures", [])) if isinstance(f.get("gestures"), list) else 0,
            "events": len(f.get("events", [])) if isinstance(f.get("events"), list) else 0,
            "face_mode": face_mode,
            "rim": rim_behavior,
        }
        return summary

    # ---------- Top-Level Entry Point ----------

    def validate_bytes(self, raw: bytes) -> ValidationResult:
        size_bytes = len(raw)
        if size_bytes == 0:
            self.add_err("$", "EMPTY_FILE", "Design file is empty.", "Provide a valid JSON object.")
            return ValidationResult(False, None, 0, {}, self.errors)
        if size_bytes > MAX_BYTES:
            self.add_err(
                "$", "SIZE_LIMIT_EXCEEDED",
                f"Design file is {size_bytes} bytes, exceeding the 256 KB ({MAX_BYTES} byte) hard limit.",
                "Shrink the JSON payload below 262,144 bytes.",
            )
            return ValidationResult(False, None, size_bytes, {}, self.errors)

        def _reject_dup_keys(pairs: List[Tuple[str, Any]]) -> Dict[str, Any]:
            d: Dict[str, Any] = {}
            for k, v in pairs:
                if k in d:
                    self.add_err(f"$.{k}", "DUPLICATE_JSON_KEY", f"Duplicate JSON key '{k}'.", "Remove duplicate keys from JSON objects.")
                d[k] = v
            return d

        def _reject_bad_const(val: str) -> Any:
            raise ValueError(f"Non-standard JSON numeric constant '{val}' is forbidden")

        try:
            text = raw.decode("utf-8")
            doc = json.loads(text, object_pairs_hook=_reject_dup_keys, parse_constant=_reject_bad_const)
        except UnicodeDecodeError as e:
            self.add_err("$", "INVALID_UTF8", f"File is not valid UTF-8: {e}", "Encode design JSON as UTF-8.")
            return ValidationResult(False, None, size_bytes, {}, self.errors)
        except (json.JSONDecodeError, ValueError) as e:
            self.add_err("$", "INVALID_JSON", f"Malformed JSON: {e}", "Output strictly valid RFC 8259 JSON with no trailing commas or comments.")
            return ValidationResult(False, None, size_bytes, {}, self.errors)

        if not isinstance(doc, dict):
            self.add_err("$", "SCHEMA_TYPE_ERROR", "Top-level JSON value must be an object.", "Wrap the design in a top-level JSON object {...}.")
            return ValidationResult(False, None, size_bytes, {}, self.errors)

        # Depth and string payload scan
        self._scan_depth_and_payloads(doc, "$", 0)

        # Version dispatch
        version = self._req_int(doc, "bog_design_version", 1, 2, "$", required=True)
        if version == 1:
            self._check_allowed_keys(doc, {"bog_design_version", "firmware_version", "settings", "fidgets", "custom"}, "$")
            if "firmware_version" in doc and (not isinstance(doc["firmware_version"], str) or len(doc["firmware_version"]) > 32):
                self.add_err("$.firmware_version", "SCHEMA_TYPE_ERROR", "'firmware_version' must be a string <= 32 chars.", "Shorten or omit 'firmware_version'.")
            if "settings" not in doc:
                self.add_err("$.settings", "MISSING_REQUIRED", "V1 design requires 'settings'.", "Add settings with accent_idx, brightness, volume.")
            else:
                self._validate_v1_settings(doc["settings"], "$.settings")
            if "fidgets" not in doc:
                self.add_err("$.fidgets", "MISSING_REQUIRED", "V1 design requires 'fidgets'.", "Add fidgets with order and enabled_ids.")
            else:
                self._validate_v1_fidgets(doc["fidgets"], "$.fidgets")
            v1_slots = self._validate_v1_custom(doc["custom"], "$.custom") if "custom" in doc else set()
            self.stats = {"v1_custom_count": len(v1_slots)}

        elif version == 2:
            self._check_allowed_keys(doc, {"bog_design_version", "firmware_version", "settings", "fidgets", "custom", "fidgets_v2"}, "$")
            if "firmware_version" in doc and (not isinstance(doc["firmware_version"], str) or len(doc["firmware_version"]) > 32):
                self.add_err("$.firmware_version", "SCHEMA_TYPE_ERROR", "'firmware_version' must be a string <= 32 chars.", "Shorten or omit 'firmware_version'.")
            if "settings" in doc:
                self._validate_v1_settings(doc["settings"], "$.settings")
            if "fidgets" in doc:
                self._validate_v1_fidgets(doc["fidgets"], "$.fidgets")
            v1_slots = self._validate_v1_custom(doc["custom"], "$.custom") if "custom" in doc else set()

            f2 = doc.get("fidgets_v2")
            f2_summaries: List[Dict[str, Any]] = []
            v2_slots: Set[int] = set()
            if not isinstance(f2, list) or len(f2) < 1:
                self.add_err("$.fidgets_v2", "MISSING_REQUIRED", "V2 design requires 'fidgets_v2' array with 1..8 entries.", "Add at least one FidgetV2 object inside 'fidgets_v2'.")
            else:
                if len(f2) > MAX_CUSTOM_SLOTS:
                    self.add_err("$.fidgets_v2", "BUDGET_EXCEEDED", f"fidgets_v2 has {len(f2)} entries (max {MAX_CUSTOM_SLOTS}).", f"Keep at most {MAX_CUSTOM_SLOTS} fidgets in fidgets_v2.")
                for i, item in enumerate(f2):
                    f2_summaries.append(self._validate_fidget_v2(item, f"$.fidgets_v2[{i}]", v1_slots, v2_slots))
            self.stats = {
                "v1_custom_count": len(v1_slots),
                "v2_fidget_count": len(f2_summaries),
                "fidgets_v2": f2_summaries,
            }

        return ValidationResult(
            valid=(len(self.errors) == 0),
            version=version,
            size_bytes=size_bytes,
            stats=self.stats,
            errors=self.errors,
        )


def validate_bytes(raw: bytes) -> ValidationResult:
    return BogDesignValidator().validate_bytes(raw)


def validate_file(path: Path) -> ValidationResult:
    return validate_bytes(path.read_bytes())


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Validate Bog v1/v2 design JSON files.")
    parser.add_argument("files", nargs="+", type=Path, help="One or more design JSON files (use '-' for stdin).")
    parser.add_argument("--json", action="store_true", help="Output structured JSON report.")
    parser.add_argument("--repair-prompt", action="store_true", help="Output LLM-ready repair feedback.")
    args = parser.parse_args(argv)

    all_ok = True
    reports = []
    for p in args.files:
        if str(p) == "-":
            res = validate_bytes(sys.stdin.buffer.read())
            label = "<stdin>"
        else:
            if not p.exists():
                print(f"ERROR: file not found: {p}", file=sys.stderr)
                return 2
            res = validate_file(p)
            label = str(p)
        if not res.valid:
            all_ok = False
        if args.json:
            d = res.to_dict()
            d["file"] = label
            reports.append(d)
        elif args.repair_prompt:
            print(f"=== {label} ===")
            print(res.format_for_llm())
        else:
            status = "PASS" if res.valid else "FAIL"
            print(f"[{status}] {label} (v{res.version}, {res.size_bytes} bytes)")
            if res.valid and res.version == 2:
                for fs in res.stats.get("fidgets_v2", []):
                    print(
                        f"       slot={fs['slot']} name={fs['name']!r} "
                        f"actors={fs['actors']}/{MAX_ACTORS} "
                        f"particles={fs['particle_budget']}/{MAX_PARTICLE_BUDGET} "
                        f"rim={fs['rim']} face={fs['face_mode']} "
                        f"gestures={fs['gestures']} events={fs['events']}"
                    )
            elif not res.valid:
                for err in res.errors:
                    print(f"  - [{err.code}] {err.path}: {err.message}")
                    print(f"    Hint: {err.hint}")

    if args.json:
        print(json.dumps(reports[0] if len(reports) == 1 else reports, indent=2))
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
