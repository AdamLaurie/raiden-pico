---
name: sync-before-work
description: Bring local git up to date against the REMOTE before starting new work and before committing/pushing, so you build on current code and don't clobber or duplicate changes merged while you were away. Always `git fetch` first — local branch refs and un-fetched `origin/*` refs go stale the moment someone merges a PR. Invoke at the start of a feature or branch, when resuming a branch after time away, before committing/pushing a batch, or whenever you need to know how your work relates to the live `main`. Complements version-bump (which fetches the remote to find main's live version).
---

# Sync against the remote before you work, and before you commit

Your local git refs are a snapshot from the last time you fetched. A merged PR —
someone else's, or your own from another machine or session — advances the remote
`main` (and other branches) **without touching any of your local refs**. Work from
a stale picture and you get the classic failures:

- You **rebuild something** that already landed on `main`, or write a feature on an
  out-of-date base and hit avoidable conflicts.
- You **miscompute a version bump** against a stale `main` (see [[version-bump]]).
- At push time you **clobber** a file that advanced on `main` because you never
  pulled the newer version in.

**Rule: `git fetch` first — always — then reason about the freshly-updated remote
refs, never the local branch or an `origin/*` you haven't fetched this session.**

## Step 1 — fetch, then see where you stand

```bash
git fetch origin --quiet

# What's on the live main that you DON'T have yet:
git log HEAD..origin/main --oneline

# The real file changes you're missing (empty = you're not missing any code):
git diff --stat "$(git merge-base HEAD origin/main)"..origin/main
```

- **Empty diff** → `main` has nothing you lack (any "N behind" is just a merge
  commit of your own branch, which adds no files). You're safe to continue.
- **Non-empty** → `main` moved under you. Go to Step 2 before writing/committing more.

## Step 2 — clobber check: does what you touch overlap what moved?

The danger is only real when the files **you changed** intersect the files that
**advanced on `main`**. Compute both sets and intersect:

```bash
MB="$(git merge-base HEAD origin/main)"
comm -12 \
  <(git diff --name-only "$MB"..origin/main | sort -u) \
  <({ git diff --name-only "$MB"..HEAD; git status --porcelain | awk '{print $2}'; } | sort -u)
```

- **No overlap** → you can commit without clobbering; still rebase soon to stay current.
- **Overlap** → do NOT commit on top of a stale base. **Rebase first** (Step 3) and
  resolve, so the newer upstream lines survive and yours apply on top of them.

## Step 3 — bring local up to date (rebase, don't merge)

Rebase onto the freshly-fetched `main` so history stays linear and your commits
replay on top of current code:

```bash
git rebase origin/main          # on a feature branch
# resolve conflicts, keeping BOTH the upstream change and your intent; then:
git rebase --continue
```

Prefer **rebase over merge** for keeping a feature current (merge only when the
branch is shared and rewriting history would hurt others). After any rebase that
touched firmware source, the binary changed → re-flash + retest before pushing
(see [[version-bump]]).

## Do this at these moments

- **Starting** a feature or a new branch — begin from current `main`, not last
  week's.
- **Resuming** a branch after time away (a long session, overnight, a context
  compaction) — refs you trust may be stale.
- **Before committing/pushing** a batch — the final gate: fetch, confirm no overlap
  with upstream moves, then commit.
- Whenever a decision depends on "what's on `main`" — the version baseline, whether
  a fix already landed, whether a file is current.

## Checklist

- [ ] `git fetch origin` run **this session** before reasoning about remote state.
- [ ] Checked `HEAD..origin/main` and the merge-base diff — know exactly what, if
      anything, you're missing.
- [ ] If `main` moved: intersected your changed files with the upstream-moved files;
      no silent clobber.
- [ ] If they overlap: rebased onto `origin/main` and resolved before committing.
- [ ] Firmware touched by a rebase → re-flashed + retested before push.

## When NOT to bother

- A quick read-only question that doesn't depend on remote state.
- You already fetched this session and nothing has merged since (you can see the
  refs are current) — don't re-fetch on a reflex every command.
