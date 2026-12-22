"""Check this workspace's two-field skill format, routing and local references offline."""
import ast
from pathlib import Path
import re
import sys

SKILLS = Path(__file__).resolve().parents[2]
ROOT = SKILLS.parents[1]
ROUTER = SKILLS / "branchlore" / "SKILL.md"
BOUNDARIES = ROUTER.parent / "references/boundaries.md"
SHARED_WORKFLOWS = (SKILLS / "bl-skill-evolution/SKILL.md", SKILLS / "bl-tdd/SKILL.md")


def validate():
    files = sorted([ROUTER, *SKILLS.glob("bl-*/SKILL.md")])
    routes = ROUTER.read_text(encoding="utf-8")
    descriptions = set()
    for path in files:
        name = path.parent.name
        text = path.read_text(encoding="utf-8")
        header = re.match(r"---\nname: ([a-z0-9-]+)\ndescription: ([^\n]+)\n---\n", text)
        if not header or header[1] != name or len(name) > 64 or not re.fullmatch(r"[a-z0-9]+(-[a-z0-9]+)*", name):
            yield f"{name}: invalid name or header"
            continue
        description = header[2]
        if not description.strip() or len(description) > 1024 or ": " in description or " #" in description:
            yield f"{name}: invalid plain description"
        if description in descriptions:
            yield f"{name}: duplicate description"
        descriptions.add(description)
        if path != ROUTER and routes.count(f"[{name}](../{name}/SKILL.md)") != 1:
            yield f"{name}: expected one workbench route"
        if not text[header.end():].strip():
            yield f"{name}: missing instructions"

    for path in [*files, *ROUTER.parent.glob("references/*.md")]:
        text = path.read_text(encoding="utf-8")
        prose = re.sub(r"```.*?```|`[^`\n]+`", "", text, flags=re.S)
        destinations = set()
        for link in re.findall(r"\[[^\]\n]+\]\(([^)]+)\)", prose):
            if link.startswith("https://"):
                continue
            filename, _, anchor = link.partition("#")
            target = (path.parent / filename).resolve() if filename else path
            destinations.add(target)
            if not target.is_relative_to(ROOT) or not target.is_file():
                yield f"{path.parent.name}: missing local target {link}"
            elif anchor:
                headings = re.findall(r"^#+ (.+)$", target.read_text(encoding="utf-8"), re.M)
                if anchor not in [re.sub(r"[^\w -]", "", h.lower()).replace(" ", "-") for h in headings]:
                    yield f"{path.parent.name}: missing heading {link}"
        if path in files and BOUNDARIES not in destinations:
            yield f"{path.parent.name}: missing link to {BOUNDARIES.relative_to(SKILLS)}"
        if path == BOUNDARIES:
            for workflow in SHARED_WORKFLOWS:
                if workflow not in destinations:
                    yield f"{path.name}: missing link to {workflow.relative_to(SKILLS)}"
        for script, args in re.findall(r"^python3 (tests/\w+\.py) build/repomem (.+)$", text, re.M):
            tree = ast.parse((ROOT / script).read_text(encoding="utf-8"))
            cases = {f"{c.name}.{m.name}" for c in tree.body if isinstance(c, ast.ClassDef)
                     for m in c.body if isinstance(m, ast.FunctionDef) and m.name.startswith("test_")}
            for selector in args.split():
                if selector not in cases:
                    yield f"{path.parent.name}: unknown test {script} {selector}"


if __name__ == "__main__":
    errors = list(validate())
    if errors:
        sys.exit("\n".join(errors))
    print(f"BranchLore workbench and {len(list(SKILLS.glob('bl-*/SKILL.md')))} specialists: "
          "headers, routing, local links and Python selectors OK")
