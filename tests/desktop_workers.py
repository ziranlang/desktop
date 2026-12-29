"""Keep each test's home alive until its private desktop workers have exited."""
from contextlib import contextmanager
import ctypes
import os
import time


@contextmanager
def supervise_workers():
    # gvfsd-metadata can finish writing its journal after dbus-run-session exits.
    # Adopt orphaned workers from this fixture, never poll unrelated processes.
    PR_SET_CHILD_SUBREAPER = 36
    if ctypes.CDLL(None).prctl(PR_SET_CHILD_SUBREAPER, 1):
        raise RuntimeError('Cannot supervise private desktop test workers')
    try:
        yield
    finally:
        deadline = time.monotonic() + 5
        while True:
            try:
                if os.waitpid(-1, os.WNOHANG)[0]:
                    continue
            except ChildProcessError:
                break
            if time.monotonic() >= deadline:
                raise RuntimeError('Private desktop test workers did not exit')
            time.sleep(0.02)
