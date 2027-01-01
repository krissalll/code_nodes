"""Read the project's include and import edges without loading project code."""
import ast
import json
import os
import posixpath
import shutil
import re
import shlex
import subprocess
import sys
from pathlib import Path

extensions = (".c", ".h", ".cc", ".cpp", ".hpp", ".cxx", ".hh", ".hxx", ".cu", ".cuh", ".py")
excluded = {".git", ".hg", ".svn", ".venv", "venv", "__pycache__", "node_modules",
            ".cache", "external", "third_party", "build", "dist"}


# Keep the wire format independent of the host's path separator.
def relative(cwd, filename):
    target = os.path.join(cwd, filename)
    if os.name == "nt" and Path(target).drive.lower() != Path(root).drive.lower():
        return Path(target).as_posix()
    return Path(os.path.relpath(target, root)).as_posix()


# Resolve installed tools before entering the workspace, including on Windows.
os.environ["NoDefaultCurrentDirectoryInExePath"] = "1"
git_exe = shutil.which("git") or ""
ctags_exe = shutil.which("ctags") or shutil.which("uctags") or ""
warnings = []
skipped = 0


def deleted_files(patterns, env):
    # Raw diff supplies blob IDs and paths relative to this workspace. Read
    # only missing sources, never checking them out or running a diff driver.
    try:
        raw = subprocess.check_output(
            [git_exe, "diff", "--raw", "--relative", "--no-renames", "--no-abbrev", "-z",
             "--diff-filter=D", "HEAD", "--", *patterns], env=env, stderr=subprocess.DEVNULL)
    except (OSError, subprocess.CalledProcessError):
        return {}
    result = {}
    records = iter(raw.split(b"\0"))
    for info, name in zip(records, records):
        path = name.decode("utf8", "replace")
        if (info.startswith(b":100") and path.endswith(extensions)
                and not excluded.intersection(path.split("/")) and not os.path.lexists(path)):
            result[path] = info.split()[2]
    return result


def sources():
    env = os.environ.copy()
    env.pop("GIT_LITERAL_PATHSPECS", None)
    try:
        patterns = ["*" + ext for ext in extensions] + ["pyproject.toml", "*/pyproject.toml"]
        names = subprocess.check_output(
            [git_exe, "ls-files", "-z", "-co", "--exclude-standard", "--", *patterns],
            env=env, stderr=subprocess.DEVNULL).decode("utf8", "replace").split("\0")
    except (OSError, subprocess.CalledProcessError):
        names = []
        for parent, dirs, files in os.walk("."):
            dirs[:] = [d for d in dirs if d not in excluded]
            names.extend((Path(parent) / f).as_posix() for f in files
                         if f.endswith(extensions) or f == "pyproject.toml")
    else:
        deleted.update(deleted_files(patterns, env))
    global skipped
    for name in sorted(set(names) | deleted.keys()):
        if not name or excluded.intersection(name.split("/")):
            continue
        if name in deleted:
            yield name
            continue
        path = Path(name)
        try:
            if path.resolve() != path.absolute() or not path.is_file():
                continue
            yield name
        except (OSError, RuntimeError):
            skipped += 1


def project_names(directories):
    # A project's src, tests and tools all belong to the same parent.
    base = Path(root)
    if base.name.lower() == "src":
        base = base.parent
    names = {Path(): base.name}
    projects = {d.parent for d in directories if d.name.lower() == "src"}
    for directory in directories:
        if not directory.parts:
            continue
        names[directory] = names[directory.parent]
        if directory.name.lower() == "src":
            continue
        if (directory in projects or (directory / ".git").exists()
                or (directory / "pyproject.toml").is_file()):
            names[directory] = directory.name
    return names


def include_paths(database, result):
    # The compilation database supplies search order only. Never invoke its commands.
    if database.is_symlink() or not database.is_file():
        return
    try:
        if database.stat().st_size > 64 * 1024**2:
            raise ValueError()
        for row in json.loads(database.read_bytes()):
            cwd = row["directory"]
            source = relative(cwd, row["file"])
            if source not in files or database.parent not in Path(source).parents:
                continue
            args = row.get("arguments")
            if not args:
                command = row["command"]
                if os.name == "nt":
                    # Preserve Windows backslashes and quotes after a flag such as /I.
                    command = command.replace("\\", "\\\\")
                args = shlex.split(command)
            if not isinstance(args, list) or not all(isinstance(a, str) for a in args):
                raise ValueError()
            quote, user, system = [], [], []
            args = iter(args)
            for arg in args:
                for flag, group in (("-I", user), ("/I", user), ("-iquote", quote), ("-isystem", system)):
                    if arg.startswith(flag):
                        value = arg[len(flag):] or next(args, "")
                        group.append(relative(cwd, value))
                        break
            result[source] = (quote, user + system)
    except (OSError, ValueError, TypeError, KeyError, AttributeError):
        warnings.append(f"Could not read all include paths from {database}.")


# A suffix is usable only when it names exactly one file in this project.
def index_suffixes():
    result = {}
    for path in files:
        tail = path
        while "/" in tail:
            tail = tail.split("/", 1)[1]
            result[tail] = None if tail in result else path
    return result


def header(path, spelling, quoted):
    if os.name == "nt":
        spelling = spelling.replace("\\", "/")
    quote, common = search.get(path, ([], []))
    dirs = [posixpath.dirname(path), *quote] if quoted else []
    for directory in dirs + common:
        candidate = posixpath.normpath(posixpath.join(directory, spelling))
        if candidate in files:
            return candidate
    spelling = posixpath.normpath(spelling)
    if spelling in files:
        return spelling
    if quoted or "/" in spelling:
        return suffixes.get(spelling)


# Consume strings before looking for comments so that "//" inside a string stays intact.
lexeme = re.compile(r"""//[^\n]*|/\*[\s\S]*?(?:\*/|\Z)|"(?:\\[\s\S]|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'""")
include = re.compile(r'^[ \t]*#[ \t]*include[ \t]*(?:"([^"\n]+)"|<([^>\n]+)>)', re.M)
main = re.compile(r'\b(?:main|wmain|WinMain|wWinMain)\s*\([^;{}]*\)\s*\{')


def read_c(path, data, edges):
    text = data.decode("utf-8-sig", "replace")
    text = lexeme.sub(lambda m: " " + "\n" * m[0].count("\n") if m[0].startswith("/") else m[0], text)
    # Keep physical line numbers when a directive spans more than one line.
    text = re.sub(r"\\\r?\n", "\x01", text)
    pos, line = 0, 1
    for match in include.finditer(text.replace("\x01", " ")):
        line += text.count("\n", pos, match.start()) + text.count("\x01", pos, match.start())
        pos = match.start()
        target = header(path, match[1] or match[2], bool(match[1]))
        if target:
            edges.setdefault(target, line)
    clean = lexeme.sub(lambda m: "\n" * m[0].count("\n"), text.replace("\x01", "\n"))
    clean = re.sub(r'^[ \t]*#[^\n]*', '', clean, flags=re.M)
    entry = main.search(clean)
    return 1 + clean.count("\n", 0, entry.start()) if entry else 0


# Match external definitions to prototypes in headers the source actually includes.
# Send a single file list to Universal Ctags, without reading project options.
def implementations(rows, indexed):
    headers = (".h", ".hh", ".hpp", ".hxx", ".cuh")
    sources = (".c", ".cpp", ".cc", ".cxx", ".cu")
    candidates = [(path, link, rows[link[0]][0])
                  for path, _, _, links, _, _ in rows if path.endswith(sources)
                  for link in links if rows[link[0]][0].endswith(headers)]
    if not candidates:
        return
    paths = {name for source, _, header in candidates for name in (source, header)}
    names = [f"./{p}\n" for p in sorted(paths & indexed) if not any(c in p for c in "\t\r\n")]
    args = [ctags_exe, "--options=NONE", "--links=no", "--languages=C,C++",
            "--map-C++=+.cu", "--map-C++=+.cuh", "-h", "+" + "".join(headers),
            "--kinds-C=fp", "--kinds-C++=fp", "--extras=-F", "--fields=K", "--excmd=number",
            "--sort=no", "-f", "-", "-L", "-"]
    try:
        tags = subprocess.check_output(args, input="".join(names).encode(), stderr=subprocess.DEVNULL)
    except (OSError, subprocess.CalledProcessError):
        warnings.append("Install Universal Ctags to identify header implementations.")
        return
    symbols = {p: set() for p in paths}
    for record in tags.decode("utf8", "replace").splitlines():
        fields = record.split("\t")
        if len(fields) != 4:
            continue
        name, path, _, kind = fields
        path = path.replace(os.sep, "/").removeprefix("./")
        if path in symbols and kind == ("prototype" if path.endswith(headers) else "function"):
            symbols[path].add(name)
    for source, link, header in candidates:
        link[2] = not symbols[source].isdisjoint(symbols[header])


def module_file(name, parent=""):
    for tail in (name + ".py", name + "/__init__.py"):
        if parent:
            path = posixpath.normpath(posixpath.join(parent, tail))
            if path in files:
                return path
        elif tail in files:
            return tail
        elif suffixes.get(tail):
            return suffixes[tail]


def imported(path, stmt):
    if isinstance(stmt, ast.Import):
        for alias in stmt.names:
            yield module_file(alias.name.replace(".", "/"))
        return
    parent = ""
    if stmt.level:
        parent = posixpath.dirname(path) or "."
        for _ in range(stmt.level - 1):
            if parent == ".":
                return
            parent = posixpath.dirname(parent) or "."
    module = (stmt.module or "").replace(".", "/")
    base = module_file(module, parent) if module else None
    for alias in stmt.names:
        submodule = posixpath.join(module, alias.name)
        yield module_file(submodule, parent) or base


def main_guard(stmt):
    if not isinstance(stmt, ast.If) or not isinstance(stmt.test, ast.Compare):
        return False
    test = stmt.test
    if len(test.ops) != 1 or not isinstance(test.ops[0], ast.Eq):
        return False
    pair = (test.left, test.comparators[0])
    return (any(isinstance(t, ast.Name) and t.id == "__name__" for t in pair)
            and any(isinstance(t, ast.Constant) and t.value == "__main__" for t in pair))


def read_python(path, data, edges):
    tree = ast.parse(data, filename=path)
    for stmt in ast.walk(tree):
        if not isinstance(stmt, (ast.Import, ast.ImportFrom)):
            continue
        for target in imported(path, stmt):
            if target:
                edges[target] = min(stmt.lineno, edges.get(target, stmt.lineno))
    for stmt in tree.body:
        if main_guard(stmt):
            return stmt.lineno
    if data.startswith(b"#!") or Path(path).name == "__main__.py":
        return 1
    for stmt in tree.body:
        if isinstance(stmt, ast.Expr) and isinstance(stmt.value, ast.Call):
            return stmt.lineno
    return 0


def scripts(manifest):
    try:
        import tomllib
        with open(manifest, "rb") as stream:
            project = tomllib.load(stream).get("project", {})
        for group in ("scripts", "gui-scripts"):
            for spec in project.get(group, {}).values():
                name = spec.partition(":")[0].strip().replace(".", "/")
                target = module_file(name, posixpath.dirname(manifest)) or module_file(name)
                if target:
                    entries.add(target)
    except (ImportError, OSError, ValueError, AttributeError):
        warnings.append("Could not read script targets from " + manifest)


def source_data(paths):
    # Batch deleted blobs through a single Git process, one source at a time.
    git = None
    try:
        for path in paths:
            if path not in deleted:
                try:
                    with open(path, "rb") as stream:
                        yield path, stream, os.fstat(stream.fileno()).st_size
                except OSError:
                    yield path, None, 0
                continue
            if git is None:
                git = subprocess.Popen([git_exe, "cat-file", "--batch"], stdin=subprocess.PIPE,
                                       stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            git.stdin.write(deleted[path] + b"\n")
            git.stdin.flush()
            info = git.stdout.readline().split()
            if len(info) != 3 or info[1] != b"blob":
                yield path, None, 0
                continue
            size = int(info[2])
            yield path, git.stdout, size
            git.stdout.read(1)
    finally:
        if git:
            git.stdin.close()
            git.stdout.close()
            git.wait()


if __name__ == "__main__":
    os.chdir(sys.argv[1])
    root = os.getcwd()
    deleted = {}
    paths = list(sources())
    files = {p: i for i, p in enumerate(p for p in paths if p.endswith(extensions))}
    suffixes = index_suffixes()
    parents = {parent for path in files for parent in Path(path).parents}
    directories = sorted(parents, key=lambda p: len(p.parts))
    projects = project_names(directories)
    # Read each database once. A closer one overrides the parent for its own sources.
    search = {}
    for directory in directories:
        include_paths(directory / "compile_commands.json", search)
    entries = set()
    for path in paths:
        if path.endswith("pyproject.toml"):
            scripts(path)

    # Each file has one identity, even when multiple sources include it or a cycle leads back.
    rows = []
    indexed = set()
    for path, stream, length in source_data(files):
        edges = {}
        entry = size = 0
        try:
            if stream is None:
                skipped += 1
            elif length > 4 * 1024**2:
                # Keep large generated sources on the map without building huge syntax trees.
                while length:
                    line = stream.readline(length)
                    if not line:
                        break
                    length -= len(line)
                    size += bool(line.strip())
                skipped += 1
            else:
                data = stream.read(length)
                size = sum(bool(line.strip()) for line in data.splitlines())
                reader = read_python if path.endswith(".py") else read_c
                entry = reader(path, data, edges)
                if reader == read_c and path not in deleted:
                    indexed.add(path)
        except (SyntaxError, ValueError, OSError, RecursionError):
            skipped += 1
        links = [[files[target], line, False] for target, line in edges.items() if target != path]
        rows.append([path, size, entry or int(path in entries), links,
                     projects[Path(path).parent], path in deleted])
    implementations(rows, indexed)
    if skipped:
        warnings.append(f"Could not index all links in {skipped} source file(s).")
    json.dump([" ".join(warnings), rows], sys.stdout, separators=(",", ":"))
