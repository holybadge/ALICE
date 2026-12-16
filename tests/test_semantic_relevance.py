import unittest

from scripts.check_semantic_relevance import check_case


class SemanticRelevanceTest(unittest.TestCase):
    def test_only_top_k_counts(self):
        case = {"expectedImageIds": ["b", "c"]}
        hits = [{"image": {"imageId": key}} for key in ("a", "c", "b")]
        self.assertFalse(check_case(case, hits, 1)["passed"])
        self.assertEqual(check_case(case, hits, 2)["rank"], 2)
        self.assertFalse(check_case(case, [], 5)["passed"])

    def test_missing_labels_are_not_success(self):
        with self.assertRaises(ValueError):
            check_case({"expectedImageIds": []}, [], 1)
