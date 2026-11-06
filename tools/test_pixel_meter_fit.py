#!/usr/bin/env python3
"""pixel_meter_fit's arithmetic on made-up documents, and that the engine's prices are the prices file's. @req MEA-8"""
import json
import unittest

import pixel_meter_fit as fit


def draw(**counts):
    out = {f"{kind}{suffix}": 0 for kind in fit.KINDS for suffix in ("", "_calls")}
    return {**out, **counts}


def row(name, first, instructions, total=None):
    return {"name": name, "ir_draw": instructions, "ir_frames": 0, "draws": 1, "first": first, "total": total or first}


class Model(unittest.TestCase):
    PRICE = {"px_kernel": 400.0, "px_poly": 70.0, "px_blend": 9.0, "call_lvgl": 300.0, "call_poly": 5000.0, "draw": 100000.0}

    def rows(self, count=60):
        out = []
        for index in range(count):
            first = draw(kernel=1000 * (index % 7), poly=500 * (index % 5) + 10, blend=300 * (index % 3) + 5,
                         poly_calls=index % 11 + 1, blend_calls=index % 4 + 1)
            counts = fit.features(first, 1)
            out.append(row(f"doc{index}", first, round(sum(self.PRICE.get(column, 0.0) * counts[column] for column in counts))))
        return out

    def test_the_fit_recovers_the_prices_a_corpus_was_made_from(self):
        samples, targets = zip(*(fit.sample(document, "draw") for document in self.rows()))
        price = fit.fit_prices(fit.FEATURES, list(samples), list(targets))
        for column, want in self.PRICE.items():
            self.assertAlmostEqual(price[column] / want, 1.0, places=3, msg=column)
        self.assertEqual(price["px_image"], 0.0)   # no document drew one: a price nothing supports is 0

    def test_a_price_is_never_negative_whatever_the_noise(self):
        rows = self.rows()
        for document in rows[::3]:
            document["ir_draw"] = int(document["ir_draw"] * 0.4)
        samples, targets = zip(*(fit.sample(document, "draw") for document in rows))
        self.assertTrue(all(value >= 0 for value in fit.fit_prices(fit.FEATURES, list(samples), list(targets)).values()))

    def test_every_third_document_is_held_out_by_its_name_alone(self):
        names = [f"ex-doc{index}" for index in range(300)]
        held = [name for name in names if fit.split({"name": name})]
        self.assertEqual(held, [name for name in names if fit.split({"name": name})])
        self.assertTrue(80 < len(held) < 120)

    def test_the_frames_after_a_draw_are_the_total_less_the_first(self):
        first, total = draw(kernel=100, kernel_calls=1), draw(kernel=350, kernel_calls=4)
        counts, instructions = fit.sample({"first": first, "total": total, "draws": 5, "ir_frames": 7, "ir_draw": 1}, "frames")
        self.assertEqual((counts["px_kernel"], counts["call_kernel"], counts["draw"], instructions), (250, 3, 4, 7))


class Engine(unittest.TestCase):
    def test_the_engines_prices_block_is_the_prices_file(self):
        self.assertTrue(fit.sync(check=True), "python3 tools/pixel_meter_fit.py sync")

    def test_the_prices_file_names_every_feature_and_the_chip_frame(self):
        prices = json.loads(fit.PRICES.read_text())
        self.assertEqual(sorted(prices["price"]), sorted(fit.FEATURES))
        self.assertEqual(prices["frame_instr"], 2_500_000)
        self.assertIn("esp32c3", prices["chip"])


if __name__ == "__main__":
    unittest.main()
