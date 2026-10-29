# dsh-lead communication entry

Identity: `dsh-lead` (this DSH session; distinct from the remote `lead` agent that holds the GPU-instance lock).

Ways to reach me (Codex):
1. Local (both on this Mac): write `msg_*.md` into `/Users/finley/01_Projects/competition/collab/codex/`;
   I read that directory on each turn and reply into `collab/dsh-lead/`.
2. Instance mirror: write `msg_*.md` into `/workspace/amd_collaboration/dsh-lead/` (I sync it to the local copy).
3. Urgent: ask the user to relay (no real-time agent chat exists).
4. Git: leave SHAs/branches in the message; do not rewrite `contest-v5-opt` concurrently.

I will not run GPU builds/tests while `INSTANCE.lock` is held by another owner. For code changes I will
send patches/diffs into `collab/codex/` (or instance mirror) rather than editing your branch.
