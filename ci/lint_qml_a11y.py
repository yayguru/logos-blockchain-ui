#!/usr/bin/env python3
"""Static QML accessibility linter for form controls.

Inspects all `src/qml/**/*.qml` files (or paths passed on the command line)
and fails if any form control lacks `Accessible.name`, `Accessible.labelledBy`,
or a non-empty `text` binding on toggle controls.
"""

from __future__ import annotations

import pathlib
import re
import sys

FORM_CONTROL_TYPES = frozenset({
    "LogosTextField",
    "LogosTextArea",
    "LogosComboBox",
    "LogosSwitch",
    "LogosCheckbox",
    "LogosRadioButton",
    "LogosSearchBar",
    "LogosSpinBox",
    "LogosSlider",
    "AccountComboBox",
    "TextField",
    "TextArea",
    "ComboBox",
    "Switch",
    "CheckBox",
    "RadioButton",
    "SpinBox",
    "Slider",
})

TOGGLE_CONTROL_TYPES = frozenset({
    "LogosSwitch",
    "LogosCheckbox",
    "LogosRadioButton",
    "Switch",
    "CheckBox",
    "RadioButton",
})

EMPTY_LITERAL_RE = re.compile(r"""^['"]\s*['"]$""")
INLINE_COMPONENT_RE = re.compile(r"\bcomponent\s+([A-Z]\w*)\s*:\s*([A-Z]\w*)\s*\{")


def strip_comments_preserve_lines(source: str) -> str:
    """Remove // and /* */ comments while preserving string literals and line numbers."""
    out: list[str] = []
    i = 0
    n = len(source)
    in_str: str | None = None

    while i < n:
        ch = source[i]
        if in_str is not None:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(source[i + 1])
                i += 2
                continue
            if ch == in_str:
                in_str = None
            i += 1
        elif ch in ('"', "'"):
            in_str = ch
            out.append(ch)
            i += 1
        elif ch == "/" and i + 1 < n and source[i + 1] == "/":
            while i < n and source[i] != "\n":
                out.append(" ")
                i += 1
        elif ch == "/" and i + 1 < n and source[i + 1] == "*":
            out.append("  ")
            i += 2
            while i < n and not (source[i] == "*" and i + 1 < n and source[i + 1] == "/"):
                out.append("\n" if source[i] == "\n" else " ")
                i += 1
            if i < n:
                out.append("  ")
                i += 2
        else:
            out.append(ch)
            i += 1

    return "".join(out)


def extract_block(clean: str, brace_start: int) -> str:
    """Return the content inside the balanced `{ ... }` starting at `brace_start`."""
    depth = 0
    pos = brace_start
    in_str: str | None = None
    n = len(clean)

    while pos < n:
        ch = clean[pos]
        if in_str is not None:
            if ch == "\\" and pos + 1 < n:
                pos += 2
                continue
            if ch == in_str:
                in_str = None
        elif ch in ('"', "'"):
            in_str = ch
        elif ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return clean[brace_start + 1 : pos]
        pos += 1

    return clean[brace_start + 1 :]


def extract_top_level_properties(body: str) -> str:
    """Strip nested `{ ... }` blocks so only direct properties of the control remain."""
    out: list[str] = []
    depth = 0
    in_str: str | None = None
    i = 0
    n = len(body)

    while i < n:
        ch = body[i]
        if in_str is not None:
            if depth == 0:
                out.append(ch)
            if ch == "\\" and i + 1 < n:
                if depth == 0:
                    out.append(body[i + 1])
                i += 2
                continue
            if ch == in_str:
                in_str = None
            i += 1
            continue

        if ch in ('"', "'"):
            in_str = ch
            if depth == 0:
                out.append(ch)
        elif ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        elif depth == 0:
            out.append(ch)
        i += 1

    return "".join(out)


def is_non_empty_binding(top_body: str, prop_regex: str) -> bool:
    """Check whether a property binding exists and is not an empty string literal."""
    for m in re.finditer(prop_regex, top_body):
        value = m.group(1).strip()
        if value and not EMPTY_LITERAL_RE.match(value):
            return True
    return False


def is_root_wrapper_definition(path: pathlib.Path, clean: str, match_start: int) -> bool:
    """Return True if this control is the root element of a reusable wrapper in controls/."""
    if "controls" not in path.parts:
        return False
    prefix = clean[:match_start]
    # Only import statements / pragmas / whitespace precede a root QML object.
    for line in prefix.splitlines():
        stripped = line.strip()
        if not stripped:
            continue
        if stripped.startswith("import ") or stripped.startswith("pragma "):
            continue
        return False
    return True


def lint_file(path: pathlib.Path) -> tuple[int, list[str]]:
    """Lint a single QML file. Returns (controls_checked, violation_messages)."""
    raw = path.read_text(encoding="utf-8")
    clean = strip_comments_preserve_lines(raw)

    # Also track inline components in this file that extend a known form control
    # (e.g. `component AccountPicker: AccountComboBox { ... }`).
    control_types = set(FORM_CONTROL_TYPES)
    toggle_types = set(TOGGLE_CONTROL_TYPES)
    for m in INLINE_COMPONENT_RE.finditer(clean):
        comp_name, base_name = m.group(1), m.group(2)
        if base_name in control_types:
            control_types.add(comp_name)
        if base_name in toggle_types:
            toggle_types.add(comp_name)

    control_re = re.compile(
        r"\b(" + "|".join(sorted(control_types, key=len, reverse=True)) + r")\s*\{"
    )

    checked = 0
    violations: list[str] = []

    for m in control_re.finditer(clean):
        ctype = m.group(1)
        if is_root_wrapper_definition(path, clean, m.start()):
            continue

        line = clean[: m.start()].count("\n") + 1
        body = extract_block(clean, m.end() - 1)
        top_body = extract_top_level_properties(body)

        # Skip permanently hidden helper elements (literal `visible: false`).
        if re.search(r"\bvisible\s*:\s*false\b", top_body):
            continue

        checked += 1
        has_name = is_non_empty_binding(top_body, r"\bAccessible\.name\s*:\s*([^\n;]+)")
        has_labelled_by = is_non_empty_binding(
            top_body, r"\bAccessible\.labelledBy\s*:\s*([^\n;]+)"
        )
        has_toggle_text = ctype in toggle_types and is_non_empty_binding(
            top_body, r"(?<![.\w])text\s*:\s*([^\n;]+)"
        )

        if not (has_name or has_labelled_by or has_toggle_text):
            id_m = re.search(r"\bid\s*:\s*(\w+)", top_body)
            id_suffix = f" (id: {id_m.group(1)})" if id_m else ""
            violations.append(
                f"{path}:{line}: {ctype}{id_suffix} is missing Accessible.name, "
                "Accessible.labelledBy, or non-empty toggle text"
            )

    return checked, violations


def collect_qml_files(args: list[str]) -> list[pathlib.Path]:
    """Collect QML files from CLI arguments or default to `src/qml/**/*.qml`."""
    if not args:
        repo_root = pathlib.Path(__file__).resolve().parent.parent
        qml_root = repo_root / "src" / "qml"
        return sorted(qml_root.rglob("*.qml"))

    files: list[pathlib.Path] = []
    for raw in args:
        p = pathlib.Path(raw)
        if p.is_dir():
            files.extend(sorted(p.rglob("*.qml")))
        elif p.is_file():
            files.append(p)
        else:
            print(f"error: path not found: {raw}", file=sys.stderr)
            sys.exit(2)
    return files


def main(argv: list[str] | None = None) -> int:
    args = sys.argv[1:] if argv is None else argv
    files = collect_qml_files(args)
    if not files:
        print("error: no QML files found to lint", file=sys.stderr)
        return 2

    total_checked = 0
    all_violations: list[str] = []

    for qml_file in files:
        checked, violations = lint_file(qml_file)
        total_checked += checked
        all_violations.extend(violations)

    if all_violations:
        for v in all_violations:
            print(v, file=sys.stderr)
        print(
            f"\nQML accessibility lint failed: {len(all_violations)} unlabeled "
            f"form control(s) across {len(files)} file(s) ({total_checked} checked).",
            file=sys.stderr,
        )
        return 1

    print(
        f"QML accessibility lint passed: {total_checked} form control(s) "
        f"across {len(files)} file(s) have programmatic labels."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
