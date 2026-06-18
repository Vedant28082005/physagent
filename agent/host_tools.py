"""
Host PC tools (sandboxed file ops).

Every path is resolved against WORKSPACE_DIR and verified to stay inside it
(no `..`, no symlink escape, no absolute paths outside the workspace).
Shell execution is intentionally NOT exposed.

Cross-platform: uses pathlib everywhere; webbrowser/subprocess for `host_open`
fall back to the right OS handler automatically.
"""
import csv
import json
import platform
import subprocess
import webbrowser
from pathlib import Path
from typing import Any, Iterable

# Re-use the workspace path resolved in agent.py
from agent import WORKSPACE_DIR


# ── Sandbox ────────────────────────────────────────────────────────────────────

class WorkspaceError(Exception):
    pass


def _ensure_workspace() -> Path:
    WORKSPACE_DIR.mkdir(parents=True, exist_ok=True)
    return WORKSPACE_DIR


def _safe_path(rel: str) -> Path:
    """
    Resolve `rel` against the workspace and ensure the result is *inside* it.
    Raises WorkspaceError on any escape attempt.
    """
    if not rel:
        raise WorkspaceError("empty filename")
    workspace = _ensure_workspace().resolve()
    # Strip leading separators so callers can pass "logs/foo.csv" or "/logs/foo.csv"
    candidate = (workspace / rel.lstrip("/\\")).resolve()
    try:
        candidate.relative_to(workspace)
    except ValueError:
        raise WorkspaceError(
            f"path '{rel}' escapes workspace {workspace}"
        )
    return candidate


# ── Tools ──────────────────────────────────────────────────────────────────────

def host_save_csv(filename: str, headers: Iterable[str],
                    rows: Iterable[Iterable[Any]]) -> dict:
    """Append rows to a CSV (writes header if the file is new)."""
    path     = _safe_path(filename)
    path.parent.mkdir(parents=True, exist_ok=True)
    new_file = not path.exists()
    with path.open("a", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        if new_file:
            w.writerow(list(headers))
        for row in rows:
            w.writerow(list(row))
    return {"success": True, "path": str(path), "bytes": path.stat().st_size, "appended": True}


def host_save_json(filename: str, data: Any) -> dict:
    """Write a JSON document (pretty-printed, overwrites)."""
    path = _safe_path(filename)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False),
                    encoding="utf-8")
    return {"success": True, "path": str(path), "bytes": path.stat().st_size}


def host_save_text(filename: str, content: str, append: bool = False) -> dict:
    """Write or append plain text / markdown."""
    path = _safe_path(filename)
    path.parent.mkdir(parents=True, exist_ok=True)
    mode = "a" if append else "w"
    with path.open(mode, encoding="utf-8") as f:
        f.write(content)
    return {"success": True, "path": str(path), "bytes": path.stat().st_size,
            "mode": "appended" if append else "wrote"}


def host_read_file(filename: str, max_bytes: int = 1_048_576) -> dict:
    """Read a UTF-8 file (capped at 1 MB by default)."""
    path = _safe_path(filename)
    if not path.exists():
        return {"success": False, "error": f"file not found: {filename}"}
    size = path.stat().st_size
    if size > max_bytes:
        return {"success": False,
                "error": f"file too large ({size} > {max_bytes}); pass max_bytes"}
    content = path.read_text(encoding="utf-8", errors="replace")
    return {"success": True, "path": str(path),
            "bytes": size, "content": content}


def host_list_files(pattern: str = "**/*") -> dict:
    """List files in the workspace matching `pattern` (glob)."""
    workspace = _ensure_workspace().resolve()
    # Defang absolute and parent-escape patterns
    pattern = pattern.lstrip("/\\").replace("..", "")
    files = []
    for p in sorted(workspace.glob(pattern)):
        if not p.is_file():
            continue
        try:
            rel = str(p.relative_to(workspace)).replace("\\", "/")
        except ValueError:
            continue
        files.append({"path": rel, "bytes": p.stat().st_size})
    return {"success": True, "workspace": str(workspace),
            "count": len(files), "files": files}


def host_open(target: str) -> dict:
    """
    Open a URL or a workspace file with the OS default application.
    URLs always allowed; file paths must be inside the workspace.
    """
    if target.startswith(("http://", "https://", "file://")):
        webbrowser.open(target)
        return {"success": True, "opened": target, "kind": "url"}

    # Local file path → sandbox check
    path = _safe_path(target)
    if not path.exists():
        return {"success": False, "error": f"file not found: {target}"}

    system = platform.system()
    try:
        if system == "Windows":
            # os.startfile is Windows-only and the right way to "Open"
            import os as _os
            _os.startfile(str(path))      # type: ignore[attr-defined]
        elif system == "Darwin":
            subprocess.Popen(["open", str(path)])
        else:                              # Linux / BSD
            subprocess.Popen(["xdg-open", str(path)])
    except Exception as e:
        return {"success": False, "error": str(e)}
    return {"success": True, "opened": str(path), "kind": "file"}


def host_workspace_info() -> dict:
    """Report the workspace path so the user knows where files land."""
    workspace = _ensure_workspace().resolve()
    return {"success": True,
            "workspace": str(workspace),
            "platform":  platform.system(),
            "home":      str(Path.home())}
