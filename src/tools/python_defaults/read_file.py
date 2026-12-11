"""Read file contents with optional line range.

Thread-safe: true
Match: path
"""


def read_file(path: str, start_line: int = 1, end_line: int = None) -> dict:
    """Read file contents with optional line range. Use this to examine source code, configs, logs, or any text file. Prefer start_line/end_line for large files. Image files (.png, .jpg, .jpeg, .gif, .webp) are attached to the result so you can see them. Always read a file before editing it. Calls in the same batch run concurrently; put steps that depend on each other in separate turns.

    Args:
        path: Path to the file to read
        start_line: Starting line number (1-based, default: 1 for first line)
        end_line: Ending line number (1-based inclusive, default: None for end of file)

    Returns:
        Dictionary with content (line-numbered text), total_lines, and range;
        for an image, content describes it and image holds its path and mime_type
    """
    from pathlib import Path

    p = Path(path).resolve()

    if not p.exists():
        raise FileNotFoundError(f"File not found: {path}")

    if not p.is_file():
        raise ValueError(f"Not a file: {path}")

    image_types = {'.png': 'image/png', '.jpg': 'image/jpeg', '.jpeg': 'image/jpeg',
                   '.gif': 'image/gif', '.webp': 'image/webp'}
    mime = image_types.get(p.suffix.lower())
    if mime:
        size = p.stat().st_size
        max_image = 20 * 1024 * 1024
        if size > max_image:
            raise ValueError(f"Image too large (>{max_image} bytes): {path}")
        return {
            "success": True,
            "content": f"[image: {p.name}, {size} bytes, {mime}]",
            "image": {"path": str(p), "mime_type": mime}
        }

    # Check file size (1MB limit)
    max_size = 1024 * 1024
    if p.stat().st_size > max_size:
        raise ValueError(f"File too large (>{max_size} bytes): {path}")

    content = p.read_text(encoding='utf-8', errors='replace')

    all_lines = content.splitlines(keepends=True)
    total_lines = len(all_lines)

    # Apply line range if specified
    start = max(0, start_line - 1)  # Convert to 0-based
    end = end_line if end_line is not None else total_lines
    end = min(end, total_lines)
    selected = all_lines[start:end]

    # Build line-numbered content
    numbered = []
    for i, line in enumerate(selected, start=start + 1):
        # Strip trailing newline for consistent formatting, then re-add
        numbered.append(f"{i}: {line.rstrip(chr(10)).rstrip(chr(13))}")
    numbered_content = '\n'.join(numbered)
    if numbered:
        numbered_content += '\n'

    range_str = f"{start + 1}-{end}" if total_lines > 0 else "0-0"

    return {
        "success": True,
        "content": numbered_content,
        "total_lines": total_lines,
        "range": range_str
    }
