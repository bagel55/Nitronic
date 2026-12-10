---
name: hand-over
description: "Use when a task passes to another session (write a handoff), when you start a fresh conversation or have just been compacted and need to pick up where you left off, or when you find a handoff in Handoffs/."
---

# Handing over

A session's memory is its context; the repo carries everything lasting. A handoff carries only what the conversation knows and the repo doesn't, to the session that takes the task over. You can't `/clear` or `/compact` yourself; only the owner can.

## When

- Never ask the owner to `/clear` you: auto-compaction carries you, the Stop hook offers an earlier moment (`CLAUDE.md` → Sessions), and the hooks show you your brief afterwards. Keep its State, Settled and Handover true at every push.
- Write a handoff when the task passes to another session, or when the owner asks you to hand over.

## Writing a handoff

1. Put everything lasting where it lives first: the task's state in its brief (State, rewritten), what you learned in the skill, a feature's state in `ROADMAP.md` or `shell/PARITY.md`. The handoff points to these; it never repeats them.
2. Commit every change. Work that hasn't passed its checks never goes to `main`: commit it to a branch `wip/<task>` and push that, so a reclaimed container loses nothing, then list it in the handoff. Do the same whenever work pauses (a usage limit, a stop for peak hours, the owner's say). Picking up merges that branch's commit into the working tree and deletes the branch once the work lands on `main`.
3. Write `Handoffs/<your session id>.md` (from `get_session`; titles change, ids don't), under 40 lines, rewritten whole:
   - First line: `# <your title> (<session id>), <date>, at <commit>`.
   - The task: its brief and its row in `Now.md`.
   - What you were about to try, and why.
   - What you tried that failed and isn't a lesson yet.
   - Each question put to the owner that hasn't been answered.
   - Half-done work and where it lies.
   - What lives outside git and the command that remakes it (scratch build trees, store paths).
   - Anything still running, with its id.
   - The files to read first.
4. Merge `origin/main` and push.

## Picking up

The start hook (`.claude/hooks/notes.sh`) prints your session id and names your handoff if one waits.
1. `get_session` for your id and title; merge `origin/main`; `git status`.
2. Read `Handoffs/<your session id>.md` and what it points to, then `git log <its commit>..origin/main` on the task's files.
3. Check your row in `Now.md` still carries your id. If not, the task moved: fold the handoff's in-flight lines into the brief's Handover and delete the handoff.
4. Delete the handoff in the first commit that carries the task forward.
5. No handoff under your id: work from `Now.md` and the brief.

A handoff whose session is archived, or that has sat untouched for two days, is folded into its brief and deleted by whichever session finds it.
