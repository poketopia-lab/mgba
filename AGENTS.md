# Repository Operating Rules

## Upstream Safety

- Never push, open PRs, create issues, or post comments against upstream (`mgba-emu/mgba`) or third-party repositories. Keep `upstream` push disabled (`git remote set-url --push upstream DISABLED`).

## Multi-Session Parallel Work

Treat this repository as multi-session by default. Multiple agent or terminal sessions may work on it concurrently.

- Before editing or building, run `git worktree list` and `git status --short --branch`.
- Isolate concurrent work to one branch and one sibling `git worktree` (for example, `../mgba-poketopia-wt-<task>`). Never run `reset`, `checkout`, or `stash` against another session's dirty worktree.
- Assign shared files (`CMakeLists.txt`, common headers, public IPC/extension interfaces) to a single session; keep custom changes narrowly scoped.
- Parallel builds are allowed across separate worktrees (each worktree keeps its own `/build` directory, which is already gitignored). Divide `-j` by the number of concurrent sessions (for example, `-j8` each for 2 sessions).
- Separate runtime config, save data, sockets, and window/display state per session when possible; otherwise serialize runtime checks with `flock -w 300`.
- Keep each task wholly on WSL or Windows; do not mix both on the same checkout.
- Before integrating, pre-check with `git merge-tree --write-tree <branch-a> <branch-b>`. Integrate one branch at a time, rebase the next branch onto the updated target branch, re-run build/tests, and remove finished worktrees promptly (target 2-3 active worktrees).
- Fallback: if disk pressure, CPU contention, corrupted build artifacts, or runtime interference occurs, serialize builds and runtime checks with `flock -w 300`.
