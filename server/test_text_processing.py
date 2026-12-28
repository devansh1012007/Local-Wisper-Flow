"""Unit tests for the ProcessText mock opt-in contract."""

import unittest

from text_processing import MOCK_DISABLED_MESSAGE, process_text_result


class ProcessTextPolicyTests(unittest.TestCase):
    def test_disabled_mock_does_not_rewrite_user_text(self):
        with self.assertRaises(NotImplementedError) as raised:
            process_text_result("open my notes", allow_mock=False)
        self.assertEqual(str(raised.exception), MOCK_DISABLED_MESSAGE)

    def test_explicit_mock_opt_in_returns_marked_mock_response(self):
        self.assertEqual(
            process_text_result("open my notes", allow_mock=True),
            "Remote Processed: open my notes",
        )

    def test_empty_text_is_not_fabricated_when_mock_disabled(self):
        with self.assertRaises(NotImplementedError):
            process_text_result("", allow_mock=False)


if __name__ == "__main__":
    unittest.main()
