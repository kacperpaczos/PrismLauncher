#!/usr/bin/env python3
"""Guard CLI task boundaries; behavioural tests establish runtime policy."""
import pathlib
import re
import sys

LEXEMES = re.compile(r'''"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|//[^\n]*|/\*[\s\S]*?\*/''')


def code_only(source):
    return LEXEMES.sub(lambda m: " " * len(m[0]), source)


def violations(path, source):
    source = code_only(source)
    errors = []
    if re.search(r"\b(?:setDefaultAskRetry|defaultAskRetry|s_defaultAskRetry)\b", source):
        errors.append("legacy global retry policy")
    if path.name in {"NetJob.cpp", "NetJob.h"} and "isHeadlessRun" in source:
        errors.append("process-wide headless fallback")
    if "cli" not in path.parts or path.suffix != ".cpp":
        return errors
    if path.name != "CommandUtils.cpp" and re.search(r"\bnew\s+NetJob\b|\b(?:makeShared|makeUnique|make_shared|make_unique)\s*<\s*NetJob\s*>|\bNetJob\s+\w+\s*[({]", source):
        errors.append("NetJob construction outside the CLI factory")
    if path.name == "TaskRunner.cpp":
        return errors
    if re.search(r"\brunTaskSync\s*\(|->\s*start\s*\(|&\s*\w*Task\s*::\s*start\b", source):
        errors.append("task launch bypasses the unattended boundary")
    for call in re.finditer(r"\b(\w+)\s*\.\s*start\s*\(", source):
        if path.name != "CommandUtils.cpp" or call[1] not in {"poll", "timeout"}:
            errors.append("direct start call")
    for call in re.finditer(r"(?:->|\.)\s*(?:resolve|reload|update)\s*\(", source):
        depth = 1
        end = call.end()
        while end < len(source) and depth:
            depth += (source[end] == "(") - (source[end] == ")")
            end += 1
        arguments = source[call.end():end - 1]
        if not depth == 0 or not re.search(r"(?:^|,)\s*true\s*$", arguments):
            errors.append("implicit operation policy")
    return errors


def self_test():
    path = pathlib.Path("launcher/cli/nested/Commands.cpp")
    for bad in ["task.start();", "task->start();", "QMetaObject::invokeMethod(t, &Task::start);",
                "profile->resolve(mode);", "model->update();", "new NetJob(name, network);", "makeShared<NetJob>(name, network);", "std::make_shared<NetJob>(name, network);"]:
        assert violations(path, bad), bad
    assert not violations(path, "// new NetJob(x);\n/* task.start(); */ model->update(true);")
    assert not violations(path, "profile->reload(mode, true);")
    assert not violations(path, 'auto text = "task.start(); new NetJob(name, network)";')


if __name__ == "__main__":
    self_test()
    root = pathlib.Path(sys.argv[1])
    paths = list((root / "launcher/cli").rglob("*"))
    paths += [root / "launcher/Application.cpp", root / "launcher/net/NetJob.cpp", root / "launcher/net/NetJob.h"]
    errors = [f"{path}: {error}" for path in paths if path.suffix in {".cpp", ".h"}
              for error in violations(path, path.read_text())]
    if errors:
        sys.exit("\n".join(errors))
    print("CLI operation boundaries checked; runtime retry policy is covered by NetJob tests")
