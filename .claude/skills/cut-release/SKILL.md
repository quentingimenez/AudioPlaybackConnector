---
name: cut-release
description: Cut a new release of AudioPlaybackConnector - pick the next version from the commits since the last release, bump the version in the .rc file, tag, push, let CI build the executable, then fill in the release notes. Use whenever the user asks for a release, a new version, a new tag, "publier", "sortir une version", "faire une release", "nouveau tag", or asks what the next version number should be, even if they do not say "release".
---

# Release

A release here is a git tag. Pushing any tag starts `.github/workflows/build.yaml`, which builds
the x64 executable and creates a **draft** GitHub release named after the tag, with
`AudioPlaybackConnector64.exe` and its `.sha256` attached. This skill decides the tag, prepares
the tree, pushes it, and finishes the draft.

Two things make this repository unusual, and both scripts below exist because of them:

- **It is a fork.** `gh` defaults to the parent repository, so every `gh` command needs
  `--repo <owner/name of origin>` (the script prints it as `repo`). The parent's tags are also
  present locally once its remote has been fetched, so "the highest tag" is not "our last
  release".
- **The version lives in a UTF-16 resource file**, `AudioPlaybackConnector.rc`, in four places.
  Ordinary text tools corrupt it or miss it.

Run the scripts with Windows PowerShell, from the repository root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .claude\skills\cut-release\scripts\next-version.ps1
```

## 1. Check the starting point

The tag must point at what is on GitHub, so before anything else:

- the current branch is `master`, the working tree is clean;
- `git fetch origin --tags`, then `master` equals `origin/master` (pull with `--ff-only` if
  it is behind; stop and ask if it has diverged or is ahead with commits the user did not
  mention).

Do not fetch tags from other remotes for this; it is not needed.

## 2. Work out the version

Run `next-version.ps1`. It only reads. Its JSON gives:

| Field | Meaning |
|---|---|
| `repo` | `owner/name` of origin, for `--repo` |
| `lastRelease` | highest-version release of this repository (drafts included) |
| `baseTag` | highest version among all known tags, parent's included; numbering starts here |
| `commits` | commits in `lastRelease..HEAD`, sorted: `breaking`, `feat`, `fix`, `other`, `unclassified` |
| `suggestedBump` | `major`, `minor`, `patch` or `none`, from the Conventional Commits ones only |
| `nextTagIfPatch` / `Minor` / `Major` | the tag for each choice |

The suggestion is a floor, not the answer. Commits merged from the parent repository do not
follow Conventional Commits and land in `unclassified`; read them. Raise the bump when one of
them adds something a user can see ("Add reconnect-on-approach" is a feature, so `minor`), and
treat a changed or removed setting, option or file location that breaks an existing install as
`major`. Commits that only touch CI, docs or the build do not justify a release on their own: if
nothing else changed, say so and ask whether a release is still wanted.

Numbering starts from `baseTag` rather than `lastRelease` so a new tag never reuses or sorts
below a version the parent already published. Tags are `vX.Y.Z`, three numbers.

Tell the user, in a few lines: the last release, what changed since (grouped, in plain words),
the bump you chose and why, and the resulting tag. Then wait for their go-ahead, unless they
already gave the version or said to release without asking. A pushed tag starts a build and
creates a release on GitHub, and a tag that others may have fetched should not be moved.

## 3. Bump, commit, tag

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .claude\skills\cut-release\scripts\set-rc-version.ps1 -Version X.Y.Z
```

It rewrites the four version fields (as `X,Y,Z,0` and `X.Y.Z.0`), keeps the file's encoding, and
fails if a field is missing or duplicated. Check with `git diff --stat` that only
`AudioPlaybackConnector.rc` changed; `git diff` itself shows a UTF-16 file as binary.

Commit on `master` as `chore(release): vX.Y.Z`, with no co-author line, then tag that commit:

```powershell
git tag -a vX.Y.Z -m "vX.Y.Z"
```

If the `.rc` already holds this version, there is nothing to commit; tag `HEAD`.

## 4. Push and follow the build

Push the commit first, then the tag, so the tag never points at a commit GitHub does not have:

```powershell
git push origin master
```

```powershell
git push origin vX.Y.Z
```

Find the run the tag started and wait for it in the background (a build takes a few minutes):

```powershell
gh run list --repo <repo> --workflow build.yaml --branch vX.Y.Z --event push --limit 1 --json databaseId,status,conclusion
```

```powershell
gh run watch <id> --repo <repo> --exit-status
```

If the build fails, read the failing step (`gh run view <id> --repo <repo> --log-failed`), fix
it on `master`, and release the next patch version. Do not delete or move the pushed tag unless
the user asks: a draft release and a tag that already exist are harmless, a rewritten tag is
confusing.

## 5. Finish the draft

When the run is green, the draft exists. Confirm both assets are attached:

```powershell
gh release view vX.Y.Z --repo <repo> --json isDraft,assets,url
```

Write the notes to a file and attach them:

```powershell
gh release edit vX.Y.Z --repo <repo> --notes-file <file>
```

Notes are for people who use the app, in English, not a commit dump:

```markdown
## What's new
- One line per user-visible feature, in plain words.

## Fixes
- One line per fix, saying what no longer goes wrong.

## Other changes
- Build, CI, translations: only what someone installing the app might care about.

**Full changelog**: https://github.com/<repo>/compare/<lastRelease>...vX.Y.Z
```

Leave out empty sections, internal refactors and anything about how the release was produced.

The release stays a draft, which only people with write access can see. Give the user its URL
and ask whether to publish it. Only on a yes:

```powershell
gh release edit vX.Y.Z --repo <repo> --draft=false --latest
```

## Report

End with: the tag, the commit it points at, the CI run and its result, the release URL, and
whether it is still a draft.
