---
name: research
description: "Use when work rests on facts or craft you don't already hold (how GNOME or another desktop built something and why, a spec's exact contract, what outside software calls), before it starts, and whenever you look anything up on the web: how to research, which hosts answer scripts, and what never to do with downloads."
---

# Research

## What good research looks like

It changes what you build. The best source for what GNOME did is GNOME's own code, already in this repo (and in its history for what was deleted); the second is the merge request or issue where it was argued out. Specs (freedesktop, Wayland protocols, D-Bus interfaces) decide contracts; a blog post never does.

## Method

1. **Read the code first:** this repo, then upstream at gitlab.gnome.org for anything newer or never imported.
2. **Then the history:** the issue or merge request a comment or commit names; what users complained about.
3. **Then other desktops:** KDE, COSMIC and macOS for how they solved the same thing, from their source or docs.
4. **Search** with `WebSearch` in `standard` mode, several searches in one turn; `extended` for niche or recent facts. A summary is a lead, never a source: read the page.
5. **Look at screenshots yourself** for UI: an agent's account of an image doesn't teach your eye.
6. **Write it down where the work looks:** craft into the skill, sourced facts into its `references/`. Mark anything from memory as unchecked. Give the owner links when you cite something.

## The network

- gitlab.gnome.org serves raw files at `/<group>/<project>/-/raw/<branch>/<path>` and its API at `/api/v4/`; gitlab.freedesktop.org the same (Mesa, Wayland protocols, specs).
- raw.githubusercontent.com answers scripts (nixpkgs, COSMIC's repos, KDE's GitHub mirrors); github.com serves blobless and sparse clones.
- A host the network refuses shows as curl `CONNECT tunnel failed, response 403`: tell the owner the host once (they allow it in the environment's network settings) and use another source.
- Record new findings about hosts here, dated.

## Never

- Get round a site's check on scripts: use another source.
- Run downloads: a new empty scratchpad folder, scripts kept elsewhere, Python run with `-I`.
- Clone a whole repo to read it (`CLAUDE.md` → Hazards: the disk).
