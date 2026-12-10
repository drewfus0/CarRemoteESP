---
name: phase-notes
description: Record findings, test results, design changes or decisions in the project docs (docs/PHASE*.md, docs/NOTES.md, docs/DESIGN.md) and keep the README status and to-do list in step. Use when the user says to note, log, document or write up something, or after a test, release or design decision worth keeping.
---

# Phase notes

## Where things go
| What | File |
|---|---|
| Bring-up, AT/SIM/LTE/GNSS checks | `docs/PHASE0.md` |
| Cloud pipeline, Firebase, auth, page | `docs/PHASE1.md` |
| Power modes, sleep, sensors, PPK2 runs, trips | `docs/PHASE2.md` |
| Phase 2.5 items A1-A9 (LED, heat, debug, Wi-Fi, log, OTA) | `docs/PHASE2_5.md`, under the item's heading |
| Hardware/architecture choices | `docs/DESIGN.md` |
| The user's own ideas and revisions, and replies to them | `docs/NOTES.md` |
| Overall status, done / to-do | `README.md` (Status section) |

If it's unclear which file is right, ask.

## Style (match the existing docs)
- A dated heading: `## <What>: YYYY-MM-DD (<firmware version>, <setup>)`. Use absolute dates.
- Plain, short sentences. Figures with units. Say how it was measured.
- Lead with the result, then the cause, then what changed or what's next.
- Name the firmware version a fix landed in (e.g. "fixed in 0.17").
- In `NOTES.md`, the user's own notes stay as written. Add replies under them as
  "### Review of the <date> notes (Claude, <date>)", and never rewrite theirs.

## README
After adding a result, update `README.md`:
- Status heading date `## Status (YYYY-MM-DD)`.
- Move finished to-do items to **Done** (one line, with the version or date).
- Add new problems as `- [ ]` items under the right group.
- Add any new doc to the Documentation index.

## Then
Show the user the diff. Commit on `main` only if they ask (docs-only commits use the `docs:` prefix,
e.g. "docs: add README with status and doc index").
