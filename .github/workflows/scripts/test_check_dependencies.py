from __future__ import annotations

import contextlib
import importlib.util
import io
import tempfile
import unittest
from pathlib import Path
from unittest import mock


CHECKER_PATH = Path(__file__).with_name("check-dependencies.py")
SPEC = importlib.util.spec_from_file_location("check_dependencies", CHECKER_PATH)
assert SPEC is not None and SPEC.loader is not None
check_dependencies = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(check_dependencies)


def write_tree(root: Path, files: dict[str, str]) -> Path:
    for name, text in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
    return root / "src"


class ScanTest(unittest.TestCase):
    def test_edges_and_first_occurrence(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src = write_tree(
                Path(tmp),
                {
                    "src/input/a.cpp": '#include "server/server.h"\n#include "view/view.h"\n'
                    '#include "input/b.h"\n#include "wlr.h"\n#include <vector>\n',
                    "src/main.cpp": '#include "cli/x.h"\n',
                    "src/server/server.h": "",
                    "src/view/view.h": "",
                    "src/input/b.h": "",
                    "src/wlr.h": "",
                    "src/cli/x.h": "",
                },
            )
            edges, includers = check_dependencies.scan(src)
        self.assertEqual(edges.keys(), {("input", "server"), ("input", "view")})
        self.assertEqual(edges[("input", "server")], "src/input/a.cpp:1")
        self.assertEqual(includers, {"src/input/a.cpp"})

    def test_every_spelling_of_an_include_counts(self) -> None:
        for spelling in ('"server/server.h"', '"../server/server.h"', "<server/server.h>", '"./../server//server.h"'):
            with self.subTest(spelling), tempfile.TemporaryDirectory() as tmp:
                src = write_tree(Path(tmp), {"src/core/a.cpp": f"#include {spelling}\n", "src/server/server.h": ""})
                edges, includers = check_dependencies.scan(src)
            self.assertEqual(edges, {("core", "server"): "src/core/a.cpp:1"})
            self.assertEqual(includers, {"src/core/a.cpp"})

    def test_headers_outside_src_are_ignored(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src = write_tree(
                Path(tmp),
                {
                    "src/core/a.cpp": '#include <wlr/util/box.h>\n#include "../../include/x.h"\n#include <vector>\n',
                    "include/x.h": "",
                },
            )
            edges, _ = check_dependencies.scan(src)
        self.assertEqual(edges, {})

    def test_server_files_are_not_includers(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src = write_tree(Path(tmp), {"src/server/x.cpp": '#include "server/server.h"\n'})
            edges, includers = check_dependencies.scan(src)
        self.assertEqual(edges, {})
        self.assertEqual(includers, set())


class LayerTest(unittest.TestCase):
    def test_reports_upward_includes_only(self) -> None:
        edges = {
            ("view", "server"): "src/view/a.cpp:1",
            ("server", "view"): "src/server/a.cpp:1",
            ("view", "focus"): "src/view/a.cpp:2",
        }
        messages = check_dependencies.layer_violations(edges, {"view", "server", "focus"})
        self.assertEqual(len(messages), 1)
        self.assertTrue(messages[0].startswith("view -> server points to a higher layer (first at src/view/a.cpp:1)"))

    def test_reports_directories_without_a_layer(self) -> None:
        # Whether it includes others, is only included, or neither.
        for files in (
            {"src/widgets/a.cpp": '#include "core/a.h"\n', "src/core/a.h": ""},
            {"src/widgets/a.h": "", "src/core/a.cpp": '#include "widgets/a.h"\n'},
            {"src/widgets/a.h": ""},
        ):
            with self.subTest(files), tempfile.TemporaryDirectory() as tmp:
                src = write_tree(Path(tmp), files)
                messages = check_dependencies.layer_violations(
                    check_dependencies.scan(src)[0], check_dependencies.modules(src)
                )
            self.assertEqual(len(messages), 1)
            self.assertTrue(messages[0].startswith("src/widgets has no layer"))

    def test_update_records_no_violation(self) -> None:
        files = {"src/core/a.cpp": "#include <server/server.h>\n", "src/server/server.h": "", "baseline": "as it was"}
        with tempfile.TemporaryDirectory() as tmp:
            write_tree(Path(tmp), files)
            baseline = Path(tmp) / "baseline"
            with (
                mock.patch.object(check_dependencies, "ROOT", Path(tmp)),
                mock.patch.object(check_dependencies, "BASELINE_PATH", baseline),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                self.assertEqual(check_dependencies.main(["--update"]), 1)
            self.assertEqual(baseline.read_text(), "as it was")


class BaselineTest(unittest.TestCase):
    def test_compare_reports_new_and_stale(self) -> None:
        messages = check_dependencies.compare({("a", "b"): "src/a/x.cpp:3"}, {"src/a/y.cpp"}, {("a", "c")}, {"src/a/z.cpp"})
        self.assertEqual(len(messages), 4)
        self.assertTrue(any(m.startswith("new dependency: a -> b (first at src/a/x.cpp:3)") for m in messages))
        self.assertTrue(any(m.startswith("stale baseline entry: a -> c") for m in messages))
        self.assertTrue(any(m.startswith("new server/server.h includer: src/a/y.cpp") for m in messages))
        self.assertTrue(any(m.startswith("stale baseline entry: src/a/z.cpp") for m in messages))

    def test_matching_baseline_is_clean(self) -> None:
        self.assertEqual(check_dependencies.compare({("a", "b"): "x:1"}, {"y"}, {("a", "b")}, {"y"}), [])

    def test_baseline_round_trip(self) -> None:
        edges = {("cli", "config"), ("input", "server")}
        includers = {"src/input/cursor.cpp"}
        text = check_dependencies.format_baseline(edges, includers)
        self.assertEqual(check_dependencies.parse_baseline(text), (edges, includers))

    def test_parse_rejects_malformed(self) -> None:
        with self.assertRaises(ValueError):
            check_dependencies.parse_baseline("[modules]\ncli config\n")
        with self.assertRaises(ValueError):
            check_dependencies.parse_baseline("cli -> config\n")


if __name__ == "__main__":
    unittest.main()
