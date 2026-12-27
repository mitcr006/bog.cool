#!/usr/bin/env python3
"""
Bog "Describe-a-Fidget" Generator + 3-Attempt Validator Repair Loop.

Loads the v2 system prompt pack, asks an LLM to compose a Bog Design v2 JSON
from a plain-English description, runs strict validation (validate_design.py),
and feeds actionable validator errors back into a repair loop for up to 3 fix
attempts.

Supports:
  - Gemini API (GEMINI_API_KEY, stdlib urllib — zero pip dependencies)
  - OpenAI-compatible API (OPENAI_API_KEY + optional OPENAI_BASE_URL)
  - Offline mock repair demo (--provider mock-repair) to verify & demonstrate
    the repair loop deterministically without external credentials.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.request
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Dict, List, Optional, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT_DIR = SCRIPT_DIR.parent
PROMPTS_DIR = ROOT_DIR / "prompts"

sys.path.insert(0, str(SCRIPT_DIR))
import validate_design  # noqa: E402

DEFAULT_MAX_REPAIRS = 3  # Up to 3 repair attempts after initial draft


@dataclass
class AttemptRecord:
    attempt: int
    raw_output: str
    valid: bool
    error_count: int
    feedback: str


@dataclass
class GenerationOutcome:
    success: bool
    design_json: Optional[str]
    attempts: List[AttemptRecord]
    final_result: Optional[validate_design.ValidationResult]


def load_system_prompt() -> str:
    return (PROMPTS_DIR / "system_prompt.md").read_text(encoding="utf-8")


def load_repair_template() -> str:
    text = (PROMPTS_DIR / "repair_prompt_template.md").read_text(encoding="utf-8")
    m = re.search(r"```text\n(.*?)\n```", text, re.S)
    if not m:
        raise RuntimeError("Could not locate ```text block in repair_prompt_template.md")
    return m.group(1)


def extract_json_payload(raw_text: str) -> str:
    """Strip accidental markdown code fences or leading/trailing prose safely."""
    s = raw_text.strip()
    fence = re.search(r"```(?:json)?\s*\n(.*?)\n```", s, re.S | re.I)
    if fence:
        return fence.group(1).strip()
    start = s.find("{")
    end = s.rfind("}")
    if start != -1 and end != -1 and end > start:
        return s[start : end + 1].strip()
    return s


def format_repair_message(user_idea: str, attempt: int, max_repairs: int, result: validate_design.ValidationResult) -> str:
    tmpl = load_repair_template()
    return (
        tmpl.replace("{{attempt}}", str(attempt))
        .replace("{{max_attempts}}", str(max_repairs))
        .replace("{{user_prompt}}", user_idea)
        .replace("{{validator_errors}}", result.format_for_llm())
    )


def run_generation_loop(
    user_idea: str,
    llm_fn: Callable[[str, List[Dict[str, str]]], str],
    max_repairs: int = DEFAULT_MAX_REPAIRS,
    slot: int = 0,
) -> GenerationOutcome:
    """
    Execute 1 initial generation + up to `max_repairs` validator-guided repair attempts.
    `llm_fn(system_prompt, messages)` receives role/content dicts and returns raw text.
    """
    system_prompt = load_system_prompt()
    messages: List[Dict[str, str]] = [
        {
            "role": "user",
            "content": (
                f'Create a Bog Design v2 JSON for slot {slot} matching this plain-English fidget idea:\n'
                f'"{user_idea}"\n'
                "Output ONLY the raw JSON object."
            ),
        }
    ]

    attempts: List[AttemptRecord] = []
    final_res: Optional[validate_design.ValidationResult] = None

    for attempt_idx in range(0, max_repairs + 1):
        raw = llm_fn(system_prompt, messages)
        candidate = extract_json_payload(raw)
        res = validate_design.validate_bytes(candidate.encode("utf-8"))
        final_res = res

        rec = AttemptRecord(
            attempt=attempt_idx,
            raw_output=candidate,
            valid=res.valid,
            error_count=len(res.errors),
            feedback=res.format_for_llm(),
        )
        attempts.append(rec)

        if res.valid:
            pretty = json.dumps(json.loads(candidate), indent=2) + "\n"
            return GenerationOutcome(
                success=True,
                design_json=pretty,
                attempts=attempts,
                final_result=res,
            )

        if attempt_idx < max_repairs:
            messages.append({"role": "assistant", "content": candidate})
            repair_msg = format_repair_message(user_idea, attempt_idx + 1, max_repairs, res)
            messages.append({"role": "user", "content": repair_msg})

    return GenerationOutcome(
        success=False,
        design_json=None,
        attempts=attempts,
        final_result=final_res,
    )


# ---------- Built-In LLM Providers (Stdlib Only) ----------

def make_gemini_caller(model: str = "gemini-2.5-flash") -> Callable[[str, List[Dict[str, str]]], str]:
    api_key = os.environ.get("GEMINI_API_KEY")
    if not api_key:
        raise RuntimeError("GEMINI_API_KEY environment variable is not set.")

    def _call(system_prompt: str, messages: List[Dict[str, str]]) -> str:
        url = f"https://generativelanguage.googleapis.com/v1beta/models/{model}:generateContent?key={api_key}"
        contents = [
            {
                "role": "model" if m["role"] == "assistant" else "user",
                "parts": [{"text": m["content"]}],
            }
            for m in messages
        ]
        payload = {
            "system_instruction": {"parts": [{"text": system_prompt}]},
            "contents": contents,
            "generationConfig": {
                "temperature": 0.4,
                "responseMimeType": "application/json",
            },
        }
        req = urllib.request.Request(
            url,
            data=json.dumps(payload).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=60) as resp:
            data = json.loads(resp.read().decode("utf-8"))
        return data["candidates"][0]["content"]["parts"][0]["text"]

    return _call


def make_openai_caller(model: str = "gpt-4o-mini") -> Callable[[str, List[Dict[str, str]]], str]:
    api_key = os.environ.get("OPENAI_API_KEY")
    if not api_key:
        raise RuntimeError("OPENAI_API_KEY environment variable is not set.")
    base_url = os.environ.get("OPENAI_BASE_URL", "https://api.openai.com/v1").rstrip("/")

    def _call(system_prompt: str, messages: List[Dict[str, str]]) -> str:
        url = f"{base_url}/chat/completions"
        payload = {
            "model": model,
            "temperature": 0.4,
            "response_format": {"type": "json_object"},
            "messages": [{"role": "system", "content": system_prompt}] + messages,
        }
        req = urllib.request.Request(
            url,
            data=json.dumps(payload).encode("utf-8"),
            headers={
                "Content-Type": "application/json",
                "Authorization": f"Bearer {api_key}",
            },
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=60) as resp:
            data = json.loads(resp.read().decode("utf-8"))
        return data["choices"][0]["message"]["content"]

    return _call


def make_mock_repair_caller() -> Callable[[str, List[Dict[str, str]]], str]:
    """
    Deterministic offline simulator that demonstrates a flawed initial LLM draft
    getting repaired step-by-step using validator feedback in 2 repair attempts.
    """
    draft_0_broken = {
        "bog_design_version": 2,
        "fidgets_v2": [
            {
                "slot": 0,
                "name": "Campfire Spark",
                "prompt": "a tiny campfire you poke to make sparks",
                "accent_color": "#FF6B1A",
                "score": 0,  # Intentional violation: GAME_MECHANIC_FORBIDDEN
                "stage": {
                    "background": {"type": "radial_gradient", "color": "#1C1008", "color_edge": "#070403"},
                    "rim": {"behavior": "absorb", "arena_radius_px": 200},
                },
                "physics": {"gravity_mode": "none", "damping": 0.15},
                "quiet_state": {
                    "meters": [{"id": "heat", "initial": 0.7, "decay_per_s": 0.05}]
                },
                "actors": [
                    {
                        "id": "flame",
                        "shape": "teardrop",
                        "style": "glow",
                        "color": "#FF6B1A",
                        "x": 0.0,
                        "y": 0.25,
                        "radius_px": 34,
                        "motion": "bob",
                        "meter_bindings": [
                            {"meter_id": "fire_level", "property": "scale", "at_min": 0.3, "at_max": 1.4}  # Wrong meter_id!
                        ],
                    }
                ],
                "particles": {
                    "budget": 99,  # Intentional violation: exceeds 64!
                    "emitters": [
                        {
                            "id": "sparks",
                            "shape": "circle",
                            "color_start": "#FFD166",
                            "color_end": "#FF4500",
                            "max_particles": 99,
                            "size_px_min": 2,
                            "size_px_max": 5,
                            "life_s_min": 0.4,
                            "life_s_max": 1.1,
                            "speed_px_s_min": 50,
                            "speed_px_s_max": 180,
                            "angle_deg": -90,
                            "spread_deg": 70,
                        }
                    ],
                },
                "face": {"mode": "none"},  # Intentional violation: face_react used while mode='none'
                "gestures": [
                    {
                        "type": "tap",
                        "target": "stage",
                        "actions": [
                            {"kind": "spawn_particles", "emitter_id": "sparks", "count": 12, "at": "touch"},
                            {"kind": "play_sound", "sound": "crackling_fire"},  # Invalid enum!
                            {"kind": "play_haptic", "effect": "rumble_big"},    # Invalid enum!
                            {"kind": "face_react", "expr": "happy", "hold_s": 1.5},
                        ],
                    }
                ],
            }
        ],
    }

    draft_1_partial = json.loads(json.dumps(draft_0_broken))
    f1 = draft_1_partial["fidgets_v2"][0]
    del f1["score"]
    f1["actors"][0]["meter_bindings"][0]["meter_id"] = "heat"
    f1["particles"]["budget"] = 36
    f1["particles"]["emitters"][0]["max_particles"] = 36
    f1["gestures"][0]["actions"][1]["sound"] = "spark"
    f1["gestures"][0]["actions"][2]["effect"] = "click"
    # Intentionally leaves face.mode == "none" to trigger a 2nd repair pass!

    draft_2_fixed = json.loads(json.dumps(draft_1_partial))
    draft_2_fixed["fidgets_v2"][0]["face"] = {
        "mode": "peek_top",
        "scale": 0.55,
        "default_expr": "content",
        "look_at": "primary_actor",
    }

    responses = [draft_0_broken, draft_1_partial, draft_2_fixed]
    call_count = {"n": 0}

    def _call(_system_prompt: str, _messages: List[Dict[str, str]]) -> str:
        idx = min(call_count["n"], len(responses) - 1)
        call_count["n"] += 1
        return json.dumps(responses[idx])

    return _call


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Generate & repair a Bog Design v2 JSON from plain English.")
    parser.add_argument("idea", help="Plain-English description of the fidget.")
    parser.add_argument(
        "--provider",
        choices=("gemini", "openai", "mock-repair"),
        default="mock-repair",
        help="LLM backend (default: mock-repair for offline demo).",
    )
    parser.add_argument("--model", help="Override LLM model name.")
    parser.add_argument("--slot", type=int, default=0, help="Target custom slot 0..7 (default: 0).")
    parser.add_argument("--max-repairs", type=int, default=DEFAULT_MAX_REPAIRS, help="Max repair attempts (default: 3).")
    parser.add_argument("-o", "--output", type=Path, help="Optional output file path for validated JSON.")
    args = parser.parse_args(argv)

    if args.provider == "gemini":
        caller = make_gemini_caller(args.model or "gemini-2.5-flash")
    elif args.provider == "openai":
        caller = make_openai_caller(args.model or "gpt-4o-mini")
    else:
        caller = make_mock_repair_caller()

    outcome = run_generation_loop(args.idea, caller, max_repairs=args.max_repairs, slot=args.slot)

    for rec in outcome.attempts:
        label = "Initial draft" if rec.attempt == 0 else f"Repair attempt {rec.attempt}/{args.max_repairs}"
        status = "PASS" if rec.valid else f"FAIL ({rec.error_count} errors)"
        print(f"[{label}] {status}", file=sys.stderr)
        if not rec.valid:
            print(rec.feedback, file=sys.stderr)
            print("", file=sys.stderr)

    if not outcome.success or not outcome.design_json:
        print(f"Failed to produce a valid design after {args.max_repairs} repair attempts.", file=sys.stderr)
        return 1

    if args.output:
        args.output.write_text(outcome.design_json, encoding="utf-8")
        print(f"Wrote validated design to {args.output}", file=sys.stderr)
    else:
        print(outcome.design_json)
    return 0


if __name__ == "__main__":
    sys.exit(main())
