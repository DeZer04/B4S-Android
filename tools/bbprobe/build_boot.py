"""Builds out/boot-linked.bin without the PC port's launcher and without PS4 firmware.

Runs our prepare.py, then the PC port's own scripts/link_modules.py (unchanged, from
the read-only clone) with only the modules the game ships: libc.prx and libSceFios2.prx.
Audio then goes through the PC port's HLE (runtime_ngs2.inc, runtime_ajm.c).

usage: python -I build_boot.py <game app0 dir> <pc port repo> <out dir>
"""
import sys
from pathlib import Path

here = Path(__file__).resolve().parent
game, repo, out = (Path(a) for a in sys.argv[1:4])
sys.path[:0] = [str(here), str(repo / 'scripts')]  # ours first: prepare, link_libc

import prepare  # noqa: E402
import link_modules  # noqa: E402

out.mkdir(parents=True, exist_ok=True)
prepare.prepare(game, out)
link_modules.link(game, out, ('libc.prx', 'libSceFios2.prx'))
