## What and why

<!-- What this changes and why. Link the issue if there is one. -->

## Tested

<!-- What ran on a phone (model, GPU, driver, preset, numbers) and what did not. Host tests and checks you ran. -->

## Checklist

The rules are in [docs/DEVELOPMENT.md](https://github.com/PotatoRecomp/B4S-Android/blob/static-recomp/docs/DEVELOPMENT.md) §6 and §11.

- [ ] **No game data**, anywhere: no `.pkg`, `eboot.bin`, boot files, dumps, game art or screenshots used as
      references, and nothing made from the game's code. `python -I tools/app/check_no_game_art.py` passes.
- [ ] No file over 100 MB, no secrets or keys. Fetched trees (`third_party/`) are not committed: FEX changes go into
      `patches/fex/`, other dependencies through `tools/deps/fetch_deps.sh`.
- [ ] New behaviour sits behind an env flag, off by default, until it is measured on a phone. A default changes only
      after an A/B on a real phone, with an opt-out flag kept.
- [ ] Changes in files taken from other projects are marked `B4S:` with the date; their license headers are kept.
- [ ] One topic per commit, a plain summary line, measurements in the body.
- [ ] I agree that my contribution is licensed under GPL-2.0-or-later ([LICENSE](https://github.com/PotatoRecomp/B4S-Android/blob/static-recomp/LICENSE)), or under the license of
      the file I change if it has its own.
