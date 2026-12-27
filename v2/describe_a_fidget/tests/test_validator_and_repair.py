#!/usr/bin/env python3
"""
Automated test suite for Bog Design v2 validator, prompt pack worked examples,
three demo designs, V1 backward compatibility, security/ethos guards, and
the 3-attempt LLM repair loop.
"""

from __future__ import annotations

import copy
import json
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "tools"
DEMOS = ROOT / "demos"
PROMPTS = ROOT / "prompts"

sys.path.insert(0, str(TOOLS))
import generate_fidget  # noqa: E402
import validate_design  # noqa: E402


def load_json(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


class TestBogDesignV2(unittest.TestCase):
    # ---------- Positive Tests ----------

    def test_all_three_demos_pass(self) -> None:
        for fname in ("demo_a_campfire.json", "demo_b_marbles.json", "demo_c_bubble.json"):
            with self.subTest(demo=fname):
                res = validate_design.validate_file(DEMOS / fname)
                self.assertTrue(res.valid, msg=f"{fname} failed: {res.format_for_llm()}")
                self.assertEqual(res.version, 2)
                self.assertLessEqual(res.size_bytes, validate_design.MAX_BYTES)

    def test_v1_compat_passes(self) -> None:
        res = validate_design.validate_file(DEMOS / "v1_compat_sample.json")
        self.assertTrue(res.valid, msg=res.format_for_llm())
        self.assertEqual(res.version, 1)

    def test_additive_v1_plus_v2_bundle_passes(self) -> None:
        v1 = load_json(DEMOS / "v1_compat_sample.json")
        v2_demo = load_json(DEMOS / "demo_b_marbles.json")
        bundle = {
            "bog_design_version": 2,
            "firmware_version": "2.0.0-proto",
            "settings": v1["settings"],
            "fidgets": v1["fidgets"],
            "custom": v1["custom"],          # slot 0
            "fidgets_v2": v2_demo["fidgets_v2"],  # slot 1
        }
        res = validate_design.validate_bytes(json.dumps(bundle).encode("utf-8"))
        self.assertTrue(res.valid, msg=res.format_for_llm())

    def test_all_worked_examples_in_system_prompt_pass(self) -> None:
        md = (PROMPTS / "system_prompt.md").read_text(encoding="utf-8")
        blocks = re.findall(r"```json\n(.*?)\n```", md, re.S)
        # First block is a compact schema stub; the 4 worked examples follow
        worked = [b for b in blocks if '"fidgets_v2": [' in b and '"slot":' in b]
        self.assertEqual(len(worked), 4, msg="Expected 4 worked JSON examples in system_prompt.md")
        for idx, raw in enumerate(worked, 1):
            with self.subTest(example=idx):
                res = validate_design.validate_bytes(raw.encode("utf-8"))
                self.assertTrue(res.valid, msg=f"Worked example {idx} failed:\n{res.format_for_llm()}")

    # ---------- Budget & Limit Guards ----------

    def test_rejects_oversized_file(self) -> None:
        huge = b" " * (validate_design.MAX_BYTES + 1)
        res = validate_design.validate_bytes(huge)
        self.assertFalse(res.valid)
        self.assertEqual(res.errors[0].code, "SIZE_LIMIT_EXCEEDED")

    def test_rejects_excessive_nesting_depth(self) -> None:
        doc = load_json(DEMOS / "demo_a_campfire.json")
        nested: dict = {}
        cur = nested
        for _ in range(15):
            cur["a"] = {}
            cur = cur["a"]
        doc["extra_deep"] = nested
        res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
        self.assertFalse(res.valid)
        self.assertTrue(any(e.code == "MAX_DEPTH_EXCEEDED" for e in res.errors))

    def test_rejects_actor_budget_exceeded(self) -> None:
        doc = load_json(DEMOS / "demo_b_marbles.json")
        base_actor = doc["fidgets_v2"][0]["actors"][0]
        doc["fidgets_v2"][0]["actors"] = [
            {**copy.deepcopy(base_actor), "id": f"m_{i}"} for i in range(17)
        ]
        res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
        self.assertFalse(res.valid)
        self.assertTrue(any(e.code == "BUDGET_EXCEEDED" and "actors" in e.path for e in res.errors))

    def test_rejects_particle_budget_exceeded(self) -> None:
        doc = load_json(DEMOS / "demo_a_campfire.json")
        doc["fidgets_v2"][0]["particles"]["budget"] = 64
        doc["fidgets_v2"][0]["particles"]["emitters"][0]["max_particles"] = 50
        doc["fidgets_v2"][0]["particles"]["emitters"][1]["max_particles"] = 20  # 50+20=70 > 64
        res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
        self.assertFalse(res.valid)
        self.assertTrue(any(e.code == "BUDGET_EXCEEDED" for e in res.errors))

    # ---------- Security, Anti-Scripting & Ethos Guards ----------

    def test_rejects_wifi_and_identity_fields(self) -> None:
        for bad_key in ("wifi_ssid", "wifi_pass", "bog_id", "bogpass_nick", "pin"):
            with self.subTest(key=bad_key):
                doc = load_json(DEMOS / "demo_b_marbles.json")
                doc[bad_key] = "secret_value"
                res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
                self.assertFalse(res.valid)
                self.assertTrue(any(e.code == "FORBIDDEN_IDENTITY_DATA" for e in res.errors))

    def test_rejects_scripting_expressions_and_external_assets(self) -> None:
        cases = [
            ("script_key", lambda d: d["fidgets_v2"][0].__setitem__("script", "return 1;")),
            ("url_in_prompt", lambda d: d["fidgets_v2"][0].__setitem__("prompt", "load https://evil.example/a.png")),
            ("data_uri", lambda d: d["fidgets_v2"][0].__setitem__("prompt", "data:image/png;base64,AAAA")),
            ("arrow_expr", lambda d: d["fidgets_v2"][0].__setitem__("prompt", "x => x + 1")),
        ]
        for label, mutate in cases:
            with self.subTest(case=label):
                doc = load_json(DEMOS / "demo_b_marbles.json")
                mutate(doc)
                res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
                self.assertFalse(res.valid)
                self.assertTrue(any(e.code == "FORBIDDEN_SCRIPT_OR_ASSET" for e in res.errors))

    def test_rejects_game_mechanics(self) -> None:
        for bad_key in ("level", "unlock_chain", "streak", "win_state", "score", "lives"):
            with self.subTest(key=bad_key):
                doc = load_json(DEMOS / "demo_c_bubble.json")
                doc["fidgets_v2"][0][bad_key] = 1
                res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
                self.assertFalse(res.valid)
                self.assertTrue(any(e.code == "GAME_MECHANIC_FORBIDDEN" for e in res.errors))

    def test_rejects_reserved_system_face_glyphs(self) -> None:
        doc = load_json(DEMOS / "demo_a_campfire.json")
        doc["fidgets_v2"][0]["idle"]["face_glyph"] = "low_battery"
        res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
        self.assertFalse(res.valid)
        self.assertTrue(any(e.code == "RESERVED_SYSTEM_GLYPH" for e in res.errors))

    # ---------- Semantic & Cross-Reference Guards ----------

    def test_rejects_invalid_enums_and_ranges(self) -> None:
        doc = load_json(DEMOS / "demo_b_marbles.json")
        doc["fidgets_v2"][0]["actors"][0]["shape"] = "custom_mesh"
        doc["fidgets_v2"][0]["physics"]["damping"] = 2.5
        doc["fidgets_v2"][0]["gestures"][0]["actions"][1]["sound"] = "laser_beam"
        doc["fidgets_v2"][0]["gestures"][0]["actions"][2]["effect"] = "mega_buzz"
        res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
        self.assertFalse(res.valid)
        codes = {e.code for e in res.errors}
        self.assertIn("INVALID_ENUM", codes)
        self.assertIn("OUT_OF_RANGE", codes)

    def test_rejects_broken_cross_references_with_helpful_hint(self) -> None:
        doc = load_json(DEMOS / "demo_c_bubble.json")
        doc["fidgets_v2"][0]["events"][1]["meter_id"] = "nonexistent_meter"
        res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
        self.assertFalse(res.valid)
        err = next(e for e in res.errors if e.code == "UNKNOWN_REFERENCE")
        self.assertIn("inflation", err.hint)

    def test_rejects_continuous_gesture_without_cooldown(self) -> None:
        doc = load_json(DEMOS / "demo_c_bubble.json")
        doc["fidgets_v2"][0]["gestures"][0]["cooldown_ms"] = 10  # < 40ms
        res = validate_design.validate_bytes(json.dumps(doc).encode("utf-8"))
        self.assertFalse(res.valid)
        self.assertTrue(any(e.code == "HARDWARE_SAFETY" for e in res.errors))

    def test_rejects_v1_v2_slot_collision(self) -> None:
        v1 = load_json(DEMOS / "v1_compat_sample.json")
        v2_demo = load_json(DEMOS / "demo_a_campfire.json")  # slot 0 collides with v1 custom slot 0
        bundle = {
            "bog_design_version": 2,
            "settings": v1["settings"],
            "fidgets": v1["fidgets"],
            "custom": v1["custom"],
            "fidgets_v2": v2_demo["fidgets_v2"],
        }
        res = validate_design.validate_bytes(json.dumps(bundle).encode("utf-8"))
        self.assertFalse(res.valid)
        self.assertTrue(any(e.code == "SLOT_COLLISION" for e in res.errors))

    # ---------- Repair Loop Tests ----------

    def test_repair_loop_converges_within_3_attempts(self) -> None:
        caller = generate_fidget.make_mock_repair_caller()
        outcome = generate_fidget.run_generation_loop(
            "a tiny campfire you poke to make sparks",
            caller,
            max_repairs=3,
        )
        self.assertTrue(outcome.success)
        self.assertEqual(len(outcome.attempts), 3)  # initial + 2 repairs
        self.assertFalse(outcome.attempts[0].valid)
        self.assertFalse(outcome.attempts[1].valid)
        self.assertTrue(outcome.attempts[2].valid)
        self.assertIsNotNone(outcome.design_json)

    def test_repair_loop_stops_after_max_repairs(self) -> None:
        always_broken = lambda _sys, _msgs: '{"bog_design_version": 2, "fidgets_v2": []}'
        outcome = generate_fidget.run_generation_loop(
            "broken fidget",
            always_broken,
            max_repairs=3,
        )
        self.assertFalse(outcome.success)
        self.assertEqual(len(outcome.attempts), 4)  # 1 initial + 3 repair attempts
        self.assertIsNone(outcome.design_json)


if __name__ == "__main__":
    unittest.main(verbosity=2)
