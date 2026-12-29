<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Repository workflow rules

When working in this repository, follow `docs/GITHUB_UPLOAD.md`.

## Required for every delivered change

1. Put source, patches, scripts, tests, and required Markdown documentation in Git on `main`; commit and push to `https://github.com/CalenJax/elden-unixnu-picker`.
2. Put real compiled UEFI artifacts in a GitHub Release for the same commit, with a new version tag, `SHA256SUMS`, and a ZIP bundle.
3. Run the real validation commands (including `scripts/verify_release.py --unixnu-efi` for UEFI artifacts). Record failures or `未执行`; never invent hashes or successful results.
4. Read back the pushed branch, release URL, asset list, and at least one downloaded artifact SHA-256 before reporting completion.
5. Never commit `.efi`, `.fd`, `.img`, `.bin`, `BOOT.BIN`, vendor firmware, Apple OS imagery, identity keys, cookies, tokens, or machine backups. These belong in a locally verified Release — never in source commits — and only genuinely buildable artifacts belong there.
6. Do not publish machine-specific install scripts that hardcode `/dev/disk2`, local usernames, or a previous-version upgrade path. Write portable instructions instead.
7. Keep upstream attribution and licensing in `LICENSE` and `NOTICE`; do not imply endorsement by upstream owners or vendors.

## Device safety

- Do not write a user's device unless the user explicitly requests it in the current task.
- If writing is requested, preserve `UniXNU.prev.efi`, macOS `BOOT.BIN`/`BOOT.PREV.BIN`, and `IDENTITY.BIN`; clear boot-guard attempts before a trial; readback wire-level hashes after writes.
- `fallback_timeout` stays 1..15 seconds for the Gunyah watchdog.

## Source and release split

- Git: source, patches, documentation, tests, scripts, diffs.
- Releases: verified compiled artifacts, config, SHA256SUMS, ZIP.

See `docs/GITHUB_UPLOAD.md` for exact commands and checklists.
