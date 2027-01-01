"""Run under dbus-run-session with a Wayland compositor and AT-SPI installed."""

import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

import gi

gi.require_version("Atspi", "2.0")
from gi.repository import Atspi, GLib


def descendants(node):
    yield node
    for index in range(node.get_child_count()):
        child = node.get_child_at_index(index)
        if child is not None:
            yield from descendants(child)


class Accessibility(unittest.TestCase):
    def wait_for(self, role, name):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            self.assertIsNone(self.process.poll())
            while GLib.MainContext.default().iteration(False):
                pass
            for node in descendants(Atspi.get_desktop(0)):
                if node.get_role() == role and node.get_name() == name:
                    return node
            time.sleep(0.1)
        self.fail(f"Missing accessible element {name}")

    def test_dashboard(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        home = Path(tmp.name)
        project = home / "project"
        (project / "node_modules").mkdir(parents=True)
        (project / "package.json").write_text("{}")
        Atspi.init()
        Atspi.get_desktop(0)
        self.process = subprocess.Popen(
            [desktop, project], env=dict(os.environ, HOME=str(home))
        )
        self.addCleanup(self.process.wait, 5)
        self.addCleanup(self.process.terminate)
        self.wait_for(Atspi.Role.APPLICATION, "DevSweep")
        self.wait_for(Atspi.Role.TABLE, "Storage resources")
        self.wait_for(Atspi.Role.ENTRY, "Target available GiB")
        self.wait_for(Atspi.Role.ENTRY, "Filter resources")
        review = self.wait_for(Atspi.Role.PUSH_BUTTON, "Review (0)")
        self.assertFalse(review.get_state_set().contains(Atspi.StateType.ENABLED))
        age = self.wait_for(Atspi.Role.PUSH_BUTTON, "Age filter")
        self.assertTrue(Atspi.Component.grab_focus(age))
        self.assertTrue(Atspi.Action.do_action(age, 0))
        self.wait_for(Atspi.Role.PUSH_BUTTON, "Show all ages")


if __name__ == "__main__":
    desktop = Path(sys.argv.pop(1)).resolve(strict=True)
    unittest.main()
