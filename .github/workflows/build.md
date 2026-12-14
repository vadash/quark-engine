# Engine builds

Build on the GitHub Actions Windows runner only. Start `Build` manually. Pushes and pull requests do not start it. Use one interactive run for the entire edit and build cycle. Ship the successful EXE and matching PDB from that run. Do not build again after copying the fixes back or pushing the source.

## Start from local PowerShell 7

Use the repo root. Choose a remote branch that contains the workflow. Keep the temporary SSH key outside the checkout.

```powershell
$ref = 'main'
$session = (New-Item -ItemType Directory -Path (Join-Path $env:TEMP (New-Guid))).FullName
$key = Join-Path $session 'id_ed25519'
$known = (Resolve-Path .github/upterm_known_hosts).Path
ssh-keygen -t ed25519 -N '' -f $key
$publicKey = (Get-Content -Raw "$key.pub").Trim()
gh workflow run build.yml --ref $ref -f interactive=true -f "ssh_public_key=$publicKey"
```

Use the run ID from the returned URL. After **Publish interactive session info** finishes, download the connection information. Join within 15 minutes. The interactive step lasts up to 120 minutes.

```powershell
$run = 123456789 # Replace with the dispatched run ID.
gh run download $run -n upterm-session -D $session
$info = Get-Content -Raw "$session/session.json" | ConvertFrom-Json
$target = "$($info.sessionId)@uptermd.upterm.dev"
$opts = @('-i', $key, '-o', "UserKnownHostsFile=$known", '-o', 'IdentitiesOnly=yes')
upterm join -i $key --known-hosts $known "ssh://$target"
```

Use `upterm join` for automatic reconnect. If Upterm is unavailable locally, run `ssh @opts $target` in a terminal and repeat it after a disconnect. Run long builds inside the shared shell. A one-shot `ssh host command` can stop when the connection drops. Use `~.` at the start of a line to detach and keep the shell alive.

## Send any local work before compiling

In the runner's Bash shell, run `cd "$(cygpath -u "$GITHUB_WORKSPACE")"` and `git rev-parse HEAD`. This SHA is the base. If the checkout already matches the desired source, skip this transfer.

For local changes or unpushed commits, use a second local PowerShell terminal with the same session variables, or detach and reconnect. Fetch the remote base if needed. Include only the intended paths. Use `git add -N` for new files before making the patch. Git's `--output` preserves legacy source encodings.

```powershell
$base = gh run view $run --json headSha --jq .headSha
git diff --binary --output="$session/input.patch" $base -- src
scp @opts "$session/input.patch" "${target}:input.patch"
```

On the runner, apply the patch with `git apply --index "$(cygpath -u "$USERPROFILE")/input.patch"`. This stages the incoming changes so the return patch contains only subsequent edits. Stop if the patch does not apply. Do not overwrite unrelated changes.

## Build, fix and return the changes

1. From the runner checkout root, run `./.github/build.cmd`. It builds DX11-AVX x64 incrementally. Edit the failing files on the runner over SSH, preserve their encoding, and repeat the command on the same runner until it succeeds. Keep fixes unstaged. Use `git add -N` for new source files.
2. Review `git status --short` and `git diff` on the runner. Export only intended changes with `git diff --binary --output="$(cygpath -u "$USERPROFILE")/fixes.patch" -- src`. Adjust paths if the fixes extend outside `src`. Skip the return transfer if there are no fixes.
3. Before ending the session, retrieve the patch locally. Apply it to the same working files sent to the runner. If it conflicts, reconcile the affected files while the runner is still available.

```powershell
scp @opts "${target}:fixes.patch" "$session/fixes.patch"
git apply --check "$session/fixes.patch" && git apply "$session/fixes.patch"
```

4. Once the fixes are local, run `exit 0` in the shared shell. The workflow uploads the last successful build directly. Any source edits after that build require a new build on the same runner before exit. The runner is temporary and SSH edits never sync automatically.
5. Download the matching pair with `gh run watch $run --exit-status && gh run download $run -n quark-engine-dx11-avx-x64 -D "$session/bin"`. Use these files for delivery. Commit, push or deploy only as requested. Remove the temporary key after the run.

Without a custom key, use the actor's registered GitHub SSH key and the connection details from the action log. The same build command and `exit 0` apply. For a manual build without SSH, use `gh workflow run build.yml --ref $ref`.
