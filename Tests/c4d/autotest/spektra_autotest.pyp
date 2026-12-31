"""Runs the scripts named in SPEKTRA_TESTS once Cinema 4D is up. See ../run.ps1."""
import os
import runpy
import sys
import time
import traceback

import c4d
import maxon

FOLDER = os.environ.get("SPEKTRA_TEST_FOLDER", "")
OUT = os.environ.get("SPEKTRA_TEST_OUTPUT", "")
PLUGIN = 1999999999 - 7         # all ids for development belong to the plugin; this one never leaves the tests
pending, current, busy = [], None, False


def log(name, mode="a"):
    return open(os.path.join(OUT, "c4d_%s.log" % name), mode, buffering=1, encoding="utf-8")


class captured:
    def __init__(self, name, mode="a"):
        self.file = log(name, mode)
    def __enter__(self):
        self.old = sys.stdout, sys.stderr
        sys.stdout = sys.stderr = self.file
    def __exit__(self, kind, value, trace):
        if kind:
            traceback.print_exception(kind, value, trace, file=self.file)
            self.file.write("RESULT ERROR\n")
        sys.stdout, sys.stderr = self.old
        self.file.close()
        return True


class Runner(c4d.plugins.MessageData):
    """Tests that define steps() run between events: each yield waits that many seconds.

    The timer arrives in the middle of a Windows message. Closing a document or adding a Pyro
    tag from there blocks Cinema 4D for good, with or without other plugins, so the timer only
    posts an event and the work happens in the main event loop.
    """
    ready = False

    def GetTimer(self):
        return 50

    def CoreMessage(self, id, bc):
        global busy
        if busy or not (pending or current):
            return True
        if id == c4d.MSG_TIMER:
            if current is None or time.time() >= current[2]:
                c4d.SpecialEventAdd(PLUGIN)
            return True
        if id != PLUGIN:
            return True
        busy = True
        try:
            # The step may change the document, which must not be drawn meanwhile.
            c4d.StopAllThreads()
            return self.Step()
        finally:
            busy = False

    def Step(self):
        global current
        if current is None and not self.ready:
            # Closing documents waits for the asset databases, whose loader may need Python.
            maxon.AssetDataBasesInterface.WaitForDatabaseLoading()
            self.ready = True
            return True
        if current is None:
            name = pending.pop(0)
            generator = None
            with captured(name, "w"):
                # octanelib holds the checks of testlib; an old copy would count for the wrong test.
                for module in ("testlib", "octanelib"):
                    sys.modules.pop(module, None)
                generator = runpy.run_path(os.path.join(FOLDER, name + ".py"), run_name="__main__").get("steps")
                generator = generator() if generator else None
            current = [name, generator, 0.0]
        name, generator, wake = current
        if generator is not None and time.time() < wake:
            return True
        done = True
        if generator is not None:
            with captured(name):
                try:
                    current[2] = time.time() + (next(generator) or 0.0)
                    done = False
                except StopIteration:
                    pass
        if done:
            current = None
            if not pending:
                open(os.path.join(OUT, "c4d_done"), "w").close()
        return True


def PluginMessage(id, data):
    if id == c4d.C4DPL_PROGRAM_STARTED and FOLDER:
        sys.path.insert(0, FOLDER)
        pending.extend(os.environ.get("SPEKTRA_TESTS", "basics").split(","))
    return False


c4d.plugins.RegisterMessagePlugin(PLUGIN, "Octa autotest", 0, Runner())
