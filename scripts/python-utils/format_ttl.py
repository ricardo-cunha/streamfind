"""Format compact Turtle declarations without expanding prefixes or ``a``."""

from pathlib import Path
import re


REPO_ROOT = Path(__file__).resolve().parents[2]
CPP_ROOT = REPO_ROOT / "cpp"
LIST_PREDICATES = {
    "sf:has_column",
    "sf:has_input_port",
    "sf:has_output_port",
    "sf:has_parameter",
    "sf:has_property",
}
PREFIX_DECLARATION = re.compile(r"^\s*@prefix\s+([A-Za-z][A-Za-z0-9_-]*):")
PREFIXED_NAME = r"(?:{prefixes}):[^\s]+"
SUBJECT_LITERAL = re.compile(
    r'"""(?:\\.|[^\\])*?"""|\'\'\'(?:\\.|[^\\])*?\'\'\'|'
    r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
    re.DOTALL,
)
STREAMFIND_WORD = re.compile(r"\bstreamfind\b", re.IGNORECASE)
LEGACY_R_PACKAGE = re.compile(r"\bR\s+package\b", re.IGNORECASE)


def split_predicates(text):
    parts = []
    start = 0
    quoted = False
    escaped = False
    depth = 0
    for index, char in enumerate(text):
        if char == '"' and not escaped:
            quoted = not quoted
        elif not quoted and char in "([":
            depth += 1
        elif not quoted and char in ")]":
            depth -= 1
        if char == ";" and not quoted and depth == 0:
            parts.append(text[start:index].strip())
            start = index + 1
        escaped = char == "\\" and not escaped
    parts.append(text[start:].strip())
    return [part for part in parts if part]


def split_objects(text):
    parts = []
    start = 0
    quoted = False
    escaped = False
    depth = 0
    for index, char in enumerate(text):
        if char == '"' and not escaped:
            quoted = not quoted
        elif not quoted and char in "([":
            depth += 1
        elif not quoted and char in ")]":
            depth -= 1
        elif char == "," and not quoted and depth == 0:
            parts.append(text[start:index].strip())
            start = index + 1
        escaped = char == "\\" and not escaped
    parts.append(text[start:].strip())
    return [part for part in parts if part]


def format_predicate(predicate):
    name, objects = predicate.strip().split(None, 1)
    terminator = "." if objects.endswith(".") else ";"
    if objects.endswith((";", ".")):
        objects = objects[:-1].rstrip()
    values = split_objects(objects)
    if name not in LIST_PREDICATES or len(values) < 2:
        return [f"    {name} {objects} {terminator}"]
    return [f"    {name}"] + [
        f"        {value}{',' if index < len(values) - 1 else f' {terminator}'}"
        for index, value in enumerate(values)
    ]


def get_declared_prefixes(lines):
    """Return the prefixes declared by this Turtle document."""
    return {
        match.group(1)
        for line in lines
        if (match := PREFIX_DECLARATION.match(line)) is not None
    }


def is_subject_start(stripped, prefixes):
    """Return whether a line starts a subject declaration.

    Subject lines can be indented in hand-authored Turtle.  Predicate and
    object continuation lines must remain indented, so identify subjects by
    their prefixed name followed by a declaration predicate.
    """
    if not prefixes:
        return False
    prefix_pattern = "|".join(re.escape(prefix) for prefix in sorted(prefixes))
    return bool(
        re.match(
            rf"^{PREFIXED_NAME.format(prefixes=prefix_pattern)}\s+(?:a|[A-Za-z][A-Za-z0-9_-]*:)",
            stripped,
        )
    )


def is_subject_name(stripped, prefixes):
    if not prefixes:
        return False
    prefix_pattern = "|".join(re.escape(prefix) for prefix in sorted(prefixes))
    return bool(
        re.match(rf"^{PREFIXED_NAME.format(prefixes=prefix_pattern)}$", stripped)
    )


def normalize_branding(text):
    """Use lowercase streamfind in Turtle literals, except for the legacy R package."""
    def normalize_literal(match):
        literal = match.group(0)
        if LEGACY_R_PACKAGE.search(literal):
            return literal
        return STREAMFIND_WORD.sub("streamfind", literal)

    return SUBJECT_LITERAL.sub(normalize_literal, text)


def format_file(path):
    output = []
    lines = normalize_branding(path.read_text()).splitlines()
    prefixes = get_declared_prefixes(lines)
    index = 0
    while index < len(lines):
        line = lines[index]
        stripped = line.strip()
        predicate_name = stripped.split(None, 1)[0] if stripped else ""
        if not line[:1].isspace() and is_subject_name(stripped, prefixes):
            subject_start = index
            declaration = stripped
            index += 1
            while index < len(lines):
                declaration += " " + lines[index].strip()
                if declaration.endswith("."):
                    break
                index += 1
            if '"""' in declaration or "'''" in declaration:
                # Keep multiline SPARQL/query literals readable and intact.
                output.extend(lines[subject_start:index + 1])
                index += 1
                continue
            subject, predicates = declaration.split(None, 1)
            parts = split_predicates(predicates)
            output.append(subject)
            for part_index, predicate in enumerate(parts):
                if part_index < len(parts) - 1 and predicate.endswith("."):
                    predicate = predicate[:-1].rstrip() + " ;"
                output.extend(format_predicate(predicate))
            index += 1
            continue
        if predicate_name in LIST_PREDICATES:
            predicate = stripped
            index += 1
            while not predicate.endswith((";", ".")) and index < len(lines):
                predicate += " " + lines[index].strip()
                index += 1
            output.extend(format_predicate(predicate))
            continue
        if (
            not stripped
            or stripped.startswith("@prefix")
            or (line[:1].isspace() and not is_subject_start(stripped, prefixes))
            or ";" not in stripped
        ):
            output.append(line)
            index += 1
            continue
        subject, predicates = stripped.split(None, 1)
        parts = split_predicates(predicates)
        output.append(subject)
        for part_index, predicate in enumerate(parts):
            if part_index < len(parts) - 1 and predicate.endswith("."):
                predicate = predicate[:-1].rstrip() + " ;"
            output.extend(format_predicate(predicate))
        index += 1
    spaced = []
    for line in output:
        if line.startswith("  ") and not line.startswith("    "):
            line = "  " + line
        is_definition = bool(line) and not line[0].isspace() and not line.startswith("@prefix")
        if is_definition and spaced and spaced[-1] != "":
            spaced.append("")
        spaced.append(line)
    path.write_text("\n".join(spaced) + "\n")


def discover_ttl_files():
    """Find maintained Turtle files without hardcoding plugin directories."""
    semantic_dirs = sorted(path for path in CPP_ROOT.rglob("semantic") if path.is_dir())
    return sorted(path for directory in semantic_dirs for path in directory.rglob("*.ttl"))


def main():
    for path in discover_ttl_files():
        format_file(path)


if __name__ == "__main__":
    main()
