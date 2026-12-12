---
name: show-work
description: "Use whenever you report built work to the owner: what to tell and show, how to show UI beside its references, what to say about what's still weak and what only their machine can confirm, and what never goes in a report."
---

# Showing work

The owner judges built work on their own desktop: what goes in and what stays is theirs. Make their judging easy and honest. They try things only on `bagel-desktop-nixos` (AMD GPU): never ask them to check, compare or report anything on the laptop, and leave the laptop's NVIDIA driver out of a diagnosis of what they saw. The laptop's config is still built before a `nixos` push, since `update` there would break otherwise.

## What a report holds

1. **How they'll see it:** "run `update`; the setting is in Settings → Desktop", or "`nix run .#devkit` from a checkout to try it in a window first". When work went to Nitronic `main`, the line `nitronic main pushed: <sha>`.
2. **UI beside its references:** screenshots of the built piece next to GNOME's and the reference desktop's, same size, as a file you send (SendUserFile) or a sheet. A picture beats a description.
3. **What changed,** in a few lines a user would care about: behaviours, not functions.
4. **What you saw work and what you couldn't try here:** the paths you drove, and what needs their hardware (a real GPU, a second monitor, the fingerprint reader), each with what to try.
5. **Fixes over GNOME and anything GNOME did that's now different,** each in a line.
6. **What you still think is weakest and how you'd fix it.** Your honest read and the critic's.
7. **Where you read past their words,** in a line, if you built what they meant rather than what they literally said.
8. **Questions** only where two readings would build different things; then what you need from them.

## When to show

UI work: show each critic round's result as it lands, not only when it's done, since a critic always finds something and done can recede while the owner's own asks get undone. Give every critic the brief's Settled list and the owner's latest asks.

Code work: when it's built, booted and pushed. A long piece of work gets one-line progress notes at real steps while it runs, then one report.

## What never goes in a report

- Pass counts, check lists, instrument readings: say what you saw work instead.
- A list of picks or an options sheet, unless they asked for options.
- Process narration (what you ran, how long it took).
- Their earlier words quoted back at them.
- Questions about the machinery (may I push, may I delete, which tool): those are yours.

## A model case

Weak: "Implemented the notifications service in C. All 4 unit tests pass, smoke test passes, boot check passes. Should I delete the old JS files?"

Strong: "Notifications now go through a C service. I sent a notification and closed it in a headless shell and both directions worked. Fix over GNOME: only the app that sent a notification can replace it. Not tried here: a real app's action buttons on your desktop; click one after `update`. nitronic main pushed: 8582e99."
