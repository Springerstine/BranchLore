"""Host-side edits on in-memory snapshots, without filesystem or MCP access."""


def replace_exact(current: bytes, *, expected: bytes, old: str, new: str) -> bytes:
    """Return edited UTF-8 bytes only for an unchanged snapshot and one exact match."""
    if current != expected:
        raise ValueError("stale_snapshot")
    if not old:
        raise ValueError("empty_match")
    text = current.decode("utf-8")
    start = text.find(old)
    if start == -1:
        raise ValueError("match_not_found")
    # Start one character later so overlapping occurrences count too.
    if text.find(old, start + 1) != -1:
        raise ValueError("ambiguous_match")
    if old == new:
        raise ValueError("unchanged_replacement")
    return (text[:start] + new + text[start + len(old):]).encode("utf-8")
