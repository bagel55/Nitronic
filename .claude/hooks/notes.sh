#!/usr/bin/env bash
# Claude Code hooks for this repo (wired in .claude/settings.json). They orient a session at start, offer the compact
# line at a natural break, keep forks out of a full context, and steer what a compaction keeps. Every hook fails
# open: on any error it prints nothing and exits 0, so a hook never blocks a session. Needs bash, git and jq.
#
#   notes.sh start        SessionStart (startup, resume, clear, compact): session id, handoff, Now.md rows, brief
#   notes.sh stop         Stop: past HINT_AT tokens (then every HINT_STEP), everything pushed, nothing writing the
#                         checkout: ask the session whether this is a natural break for the compact line
#   notes.sh fork         PreToolUse on Agent: refuse a fork past FORK_MAX (it copies the whole context)
#   notes.sh precompact   PreCompact: what the summary keeps
#   notes.sh postcompact  PostCompact: saves the summary under .git/notes-hooks/
#
# The session id comes from CLAUDE_CODE_REMOTE_SESSION_ID (cse_<x> is session_<x>, the id get_session gives).
# Per-session state lives in .git/notes-hooks/<session id>.json.
set -u
trap 'exit 0' ERR
command -v jq >/dev/null || exit 0

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
HINT_AT=120000
HINT_STEP=60000
FORK_MAX=220000
LINE="Good moment to \`/compact\`: everything's pushed."
CAP=9500

EVENT=$(cat 2>/dev/null || true)
[ -n "$EVENT" ] || EVENT='{}'
ev() { jq -r "$1 // empty" <<<"$EVENT" 2>/dev/null; }

sid() {
  local r=${CLAUDE_CODE_REMOTE_SESSION_ID:-}
  case $r in cse_*) echo "session_${r#cse_}" ;; *) echo "$r" ;; esac
}
SID=$(sid)
STATE_DIR="$ROOT/.git/notes-hooks"
STATE="$STATE_DIR/${SID:-local}.json"
state_get() { [ -f "$STATE" ] && jq -r "$1 // empty" "$STATE" 2>/dev/null; }
state_set() { mkdir -p "$STATE_DIR"; local cur='{}'; [ -f "$STATE" ] && cur=$(cat "$STATE"); jq "$1" <<<"$cur" > "$STATE.tmp" && mv "$STATE.tmp" "$STATE"; }

g() { timeout 8 git -C "$ROOT" "$@" 2>/dev/null; }
upstream() {  # the branch's upstream, else origin/<branch> (sessions push with `git push origin HEAD:main`)
  g rev-parse --abbrev-ref '@{upstream}' || { local b; b=$(g rev-parse --abbrev-ref HEAD) && g rev-parse -q --verify "origin/$b" >/dev/null && echo "origin/$b"; }
}

brief_path() {
  [ -n "$SID" ] && [ -f "$ROOT/Now.md" ] || return 0
  grep -F "$SID" "$ROOT/Now.md" | grep -o 'Briefs/[^`| ]*\.md' | head -1
}

brief_sections() {  # State, Settled, Handover of a brief, cut at $2 characters
  local f="$ROOT/$1" limit=${2:-6000}
  [ -f "$f" ] || return 0
  awk '/^## /{keep=($2=="State"||$2=="Settled"||$2=="Handover")} keep' "$f" | head -c "$limit"
}

context_tokens() {  # tokens in the last main-thread request, from the transcript's tail
  local t; t=$(ev .transcript_path)
  [ -f "$t" ] || return 0
  tail -c 4194304 "$t" | jq -Rn '
    [inputs | fromjson? | select(.type == "assistant" and (.isSidechain | not) and .message.model != "<synthetic>")
     | .message.usage // {} | ((.input_tokens // 0) + (.cache_read_input_tokens // 0) + (.cache_creation_input_tokens // 0))
     | select(. > 0)] | last // empty' 2>/dev/null
}

git_state() {
  local branch dirty ahead up
  branch=$(g rev-parse --abbrev-ref HEAD)
  dirty=$(g status --porcelain | wc -l)
  up=$(upstream)
  if [ -n "$up" ]; then ahead=$(g rev-list --count "$up..HEAD"); else ahead=; fi
  printf 'branch %s · %s files uncommitted · %s' "$branch" "$dirty" \
    "$([ -n "$up" ] && echo "$ahead commits not pushed to $up" || echo 'no upstream branch')"
  [ -f "$ROOT/.git/MERGE_HEAD" ] && printf ' · a merge in progress'
  echo
}

pushed() {
  [ -z "$(g status --porcelain)" ] || return 1
  local up; up=$(upstream) || return 1
  [ -n "$up" ] && [ "$(g rev-list --count "$up..HEAD")" = 0 ]
}

start() {
  local source; source=$(ev .source); source=${source:-startup}
  [ -n "$SID" ] && echo "Your session id is $SID."
  if [ -n "$SID" ] && [ -f "$ROOT/Handoffs/$SID.md" ]; then
    echo "A handoff waits for you: Handoffs/$SID.md. Read it before anything else (the hand-over skill)."
  elif [ -d "$ROOT/Handoffs" ] && [ -n "$(ls -A "$ROOT/Handoffs" 2>/dev/null)" ]; then
    echo "Handoffs waiting in Handoffs/: $(ls "$ROOT/Handoffs" | tr '\n' ' ')"
  fi
  if [ -n "$SID" ] && grep -qF "$SID" "$ROOT/Now.md" 2>/dev/null; then
    echo "Your work in Now.md:"; grep -F "$SID" "$ROOT/Now.md" | head -5
  fi
  case $source in compact|clear|resume)
    local b; b=$(brief_path)
    if [ -n "$b" ]; then
      local body; body=$(brief_sections "$b")
      [ -n "$body" ] && printf 'Your brief (%s) as you last pushed it:\n%s\n' "$b" "$body"
    fi ;;
  esac
  if [ "$source" = compact ]; then
    echo "You were just compacted. The messages after the summary are newer than it: where they differ, they win."
    echo "Git now: $(git_state)"
  fi
  if [ -z "$(ev .agent_id)" ]; then state_set 'del(.hint_at)'; fi
}

stop() {
  [ -z "$(ev .agent_id)" ] || return 0
  [ "$(ev .stop_hook_active)" = true ] && return 0
  local ctx last; ctx=$(context_tokens)
  [ -n "$ctx" ] && [ "$ctx" -ge "$HINT_AT" ] || return 0
  last=$(state_get .hint_at); last=${last:-0}
  [ "$ctx" -ge $((last + HINT_STEP)) ] || return 0
  if ev .last_assistant_message | grep -q 'Good moment to.*/compact'; then state_set ".hint_at = $ctx"; return 0; fi
  # Anything running that writes the checkout (a shell job, a monitor, a fork or worker) holds the offer back.
  jq -e '.background_tasks | type == "array"' <<<"$EVENT" >/dev/null 2>&1 || return 0
  jq -e '[.background_tasks[] | select(.type == "shell" or .type == "monitor" or (.type == "subagent" and
      ((.agent_type // "") | IN("scout","critic","skeptic","researcher","Explore","Plan","web-fetch","claude-code-guide") | not)))]
      | length == 0' <<<"$EVENT" >/dev/null 2>&1 || return 0
  pushed || return 0
  state_set ".hint_at = $ctx"
  local msg="Your context is at $((ctx / 1000))k, everything is committed and pushed and nothing that writes your checkout is running, so a compaction now would land between steps. If nothing your next step needs lives only in your context, bring your brief's State up to date (if you have a brief), commit and push it, then end your message with this as its very last line: $LINE
Otherwise end your turn as you were about to, without mentioning this; you'll be asked again once your context has grown another $((HINT_STEP / 1000))k."
  jq -n --arg m "$msg" '{hookSpecificOutput: {hookEventName: "Stop", additionalContext: $m}}'
}

fork() {
  [ -z "$(ev .agent_id)" ] || return 0
  [ "$(ev .tool_input.subagent_type)" = fork ] || return 0
  local ctx; ctx=$(context_tokens)
  [ -n "$ctx" ] && [ "$ctx" -ge "$FORK_MAX" ] || return 0
  local msg="Your context is at $((ctx / 1000))k. A fork starts with all of it and auto-compacts at the same threshold as you, so a build loop from here would compact mid-step and lose what it was forked to carry. Write the step into your brief's State and push; then either end your message with the compact line (\"$LINE\") and fork after the compaction, or give the step to a worker agent with a brief."
  jq -n --arg m "$msg" '{hookSpecificOutput: {hookEventName: "PreToolUse", permissionDecision: "deny", permissionDecisionReason: $m}}'
}

precompact() {
  local b body
  cat <<'EOF'
Additional instructions for this project. They refine the nine sections above; where they differ, follow these.

What the repo holds comes back by itself after this summary: CLAUDE.md, the brief (shown again right after), the notes and skills, the code, and the files most recently edited. A copy of any of it here goes stale and is trusted over the original, so this summary holds only pointers and what is written nowhere. Aim for 400-600 words; under a heading with nothing unwritten, write "none" or name the file that holds it.

1. Primary Request and Intent: the task in one line and its brief's path; then only the owner's asks and decisions not yet written in a named file, as the design they imply.
2. Key Technical Concepts: only facts learned this session that no file holds yet, each with the file it belongs in.
3. Files and Code Sections: paths only, never contents: changes not yet committed or pushed (the git state below), and scratch files outside git that matter, each with the command that remakes it.
4. Errors and fixes: only failures not yet written as a lesson.
5. Problem Solving: the open question in the current step, the leading hypothesis, what has been ruled out.
6. All user messages: only the owner's messages whose ask or decision isn't yet in a named file, one line each as what it asks or decides.
7. Pending Tasks: what was asked and is not in the brief's State; questions put to the owner and not answered.
8. Current Work: the step and the exact point within it.
9. Optional Next Step: the next concrete action.
Then a heading "Runs in flight": every agent, fork or background command still running: its id, what it answers, where its output lands. "None" if none.

Leave out file contents, web text, tool output, reasoning behind committed work, and talk about notes or process whose result is committed.
EOF
  echo
  echo "The checkout as this compaction starts: $(git_state)"
  b=$(brief_path)
  if [ -n "$b" ]; then
    body=$(brief_sections "$b" 5000)
    [ -n "$body" ] && printf '\nYour brief (%s) as last pushed, for reference only; record only what it is missing:\n%s\n' "$b" "$body"
  fi
}

postcompact() {
  local text; text=$(ev .compact_summary)
  [ -n "$text" ] || return 0
  mkdir -p "$STATE_DIR"
  printf '%s\n' "$text" > "$STATE_DIR/${SID:-local}-compact-$(date -u +%Y%m%dT%H%M%SZ).md"
}

case ${1:-} in
  start) start | head -c "$CAP" ;;
  stop) stop ;;
  fork) fork ;;
  precompact) precompact | head -c "$CAP" ;;
  postcompact) postcompact ;;
esac
exit 0
