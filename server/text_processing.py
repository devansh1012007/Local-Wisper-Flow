"""Safety policy for the gRPC server's text-processing stand-in.

The production remote LLM backend is not wired in. The only implementation in
this server is an explicitly opted-in mock; without opt-in, ProcessText must
fail with UNIMPLEMENTED instead of returning fabricated content.
"""

MOCK_DISABLED_MESSAGE = (
    "remote text processing is not configured on this server; "
    "set LWF_ALLOW_MOCK=1 only for synthetic tests"
)


def process_text_result(text: str, allow_mock: bool) -> str:
    """Return the mock result only when explicitly enabled.

    Raises:
        NotImplementedError: when the real backend is absent and mocking is
            not explicitly enabled.
    """
    if not allow_mock:
        raise NotImplementedError(MOCK_DISABLED_MESSAGE)
    return f"Remote Processed: {text}"
