"""Format maintained Turtle declarations without changing their RDF meaning.

Use --check to report pending changes and --validate to compare RDF graphs
with rdflib installed in the repository virtual environment.
"""

import argparse
from pathlib import Path
import re
import sys


REPO_ROOT = Path(__file__).resolve().parents[2]
LIST_PREDICATES = {
    "sf:has_column", "sf:has_input_port", "sf:has_output_port",
    "sf:has_parameter", "sf:has_property",
}
PREDICATE_PRIORITY = {"a": 0, "skos:prefLabel": 1, "skos:definition": 2}
SUBJECT = re.compile(r"^(?:[A-Za-z][\w-]*:[\w.-]+|<[^>]+>)\s+")


def scan(text):
    """Mask literals and IRIs, and record top-level separators and comments."""
    masked = list(text)
    separators = []
    comments = []
    depth = 0
    index = 0
    while index < len(text):
        char = text[index]
        if char in "\"'" or char == "<":
            start = index
            if char == "<":
                end = text.find(">", index + 1)
                if end < 0:
                    raise ValueError("Unterminated IRI")
                index = end + 1
            else:
                delimiter = char * 3 if text.startswith(char * 3, index) else char
                index += len(delimiter)
                while index < len(text):
                    if text[index] == "\\":
                        index += 2
                    elif text.startswith(delimiter, index):
                        index += len(delimiter)
                        break
                    else:
                        index += 1
                else:
                    raise ValueError("Unterminated literal")
            for position in range(start, min(index, len(text))):
                masked[position] = "~"
            continue
        if char == "#":
            comments.append(index)
            end = text.find("\n", index)
            end = len(text) if end < 0 else end
            for position in range(index, end):
                masked[position] = "~"
            index = end
            continue
        if char in "([":
            depth += 1
        elif char in ")]":
            depth -= 1
            if depth < 0:
                raise ValueError("Unbalanced Turtle brackets")
        elif depth == 0 and char in ";,.":
            separators.append((index, char))
        index += 1
    if depth:
        raise ValueError("Unbalanced Turtle brackets")
    return "".join(masked), separators, comments


def compact(text):
    """Normalize whitespace outside literals and IRIs only."""
    masked, _, _ = scan(text)
    result = []
    pending = False
    for index, char in enumerate(text):
        if char.isspace() and masked[index].isspace():
            pending = True
        else:
            if pending and result:
                result.append(" ")
            result.append(char)
            pending = False
    return "".join(result)


def format_block(block):
    """Format one named declaration, leaving complex blocks intact."""
    stripped = block.strip()
    if not SUBJECT.match(stripped) or '"""' in stripped or "'''" in stripped:
        return block
    try:
        masked, separators, comments = scan(stripped)
    except ValueError:
        return block
    if comments or "[" in masked or not masked.endswith("."):
        return block
    # A terminating dot followed by whitespace indicates another statement.
    if any(char == "." and pos < len(masked) - 1 and masked[pos + 1].isspace()
           for pos, char in separators):
        return block
    match = SUBJECT.match(stripped)
    subject = match.group().strip()
    body = stripped[match.end():-1].strip()
    _, separators, _ = scan(body)
    boundaries = [pos for pos, char in separators if char == ";"]
    predicates = []
    start = 0
    for end in [*boundaries, len(body)]:
        part = body[start:end].strip()
        start = end + 1
        if not part:
            continue
        words = part.split(None, 1)
        if len(words) != 2:
            return block
        name, objects = words
        _, object_separators, _ = scan(objects)
        commas = [pos for pos, char in object_separators if char == ","]
        values = []
        cursor = 0
        for pos in [*commas, len(objects)]:
            values.append(compact(objects[cursor:pos]))
            cursor = pos + 1
        predicates.append((name, values))
    if not predicates:
        return block
    predicates.sort(key=lambda item: PREDICATE_PRIORITY.get(item[0], 3))
    lines = [subject]
    for index, (name, values) in enumerate(predicates):
        terminator = "." if index == len(predicates) - 1 else ";"
        if name in LIST_PREDICATES and len(values) > 1:
            lines.append(f"    {name}")
            lines.extend(f"        {value}{',' if i < len(values) - 1 else ' ' + terminator}"
                         for i, value in enumerate(values))
        else:
            lines.append(f"    {name} {', '.join(values)} {terminator}")
    return "\n".join(lines)


def format_text(text):
    """Keep multiline literals together when separating declaration blocks."""
    try:
        masked, _, _ = scan(text)
    except ValueError:
        return text
    # Only split at blank lines outside protected literals.
    boundaries = [match for match in re.finditer(r"\n[ \t]*\n", text)
                  if masked[match.start():match.end()] == match.group()]
    parts = []
    start = 0
    for match in boundaries:
        parts.append(format_block(text[start:match.start()]))
        parts.append("\n\n")
        start = match.end()
    parts.append(format_block(text[start:]))
    return "".join(parts).rstrip() + "\n"


def discover_ttl_files():
    """Find only project-owned core and plugin semantic resources."""
    core = REPO_ROOT / "cpp" / "core" / "semantic"
    plugins = REPO_ROOT / "cpp" / "plugins"
    directories = [core, *sorted(plugins.glob("*/semantic"))]
    return sorted(path for directory in directories for path in directory.rglob("*.ttl"))


def validate_graph(path, original, formatted):
    try:
        from rdflib import Graph
        from rdflib.compare import isomorphic
    except ImportError as error:
        raise RuntimeError("--validate requires rdflib in the repository .venv") from error
    before = Graph().parse(data=original, format="turtle", publicID=path.as_uri())
    after = Graph().parse(data=formatted, format="turtle", publicID=path.as_uri())
    if not isomorphic(before, after):
        raise ValueError(f"RDF graph changed: {path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Report unformatted files without writing")
    parser.add_argument("--validate", action="store_true", help="Verify RDF graph equivalence before writing")
    args = parser.parse_args()
    changes = []
    try:
        for path in discover_ttl_files():
            original = path.read_text(encoding="utf-8")
            formatted = format_text(original)
            if args.validate:
                validate_graph(path, original, formatted)
            if original != formatted:
                changes.append((path, formatted))
    except (ValueError, RuntimeError, SyntaxError) as error:
        print(error, file=sys.stderr)
        return 2
    for path, formatted in changes:
        print(path.relative_to(REPO_ROOT))
        if not args.check:
            path.write_text(formatted, encoding="utf-8", newline="\n")
    print(f"{len(changes)} file(s) {'need formatting' if args.check else 'formatted'}.")
    return int(args.check and bool(changes))


if __name__ == "__main__":
    sys.exit(main())
