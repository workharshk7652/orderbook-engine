# Engineering instructions

Read ROADMAP.md and the latest DEVELOPMENT.md entry before beginning any development task. Treat the live source and actual results as authoritative. Keep the roadmap current.

## Working style

- Improve this C++20 project incrementally. Prioritize correctness, simplicity, maintainability and then performance. Preserve existing behavior and architecture unless a change is justified.
- Follow local formatting and naming. Use simple code, meaningful names and sparse comments about invariants, ownership, synchronization or trade-offs. Avoid unnecessary abstractions, dependencies, boilerplate and unrelated cleanup.
- Check edge cases, object lifetimes, undefined behavior, thread safety and complexity. Explain important decisions in terms the owner can defend in an interview.
- Add focused regression tests. Never weaken tests to obtain a pass. Separate measured results from assumptions and complexity bounds. Never invent results or CV claims.

## One submodule per command

“Proceed”, “Continue” or “Next module” authorizes one submodule. Never chain modules without explicit instructions.

1. Read AGENTS.md and ROADMAP.md. Inspect Git status, branch, relevant source and tests. Identify the first incomplete submodule and briefly explain the problem, objective and approach.
2. Implement only that scope and add focused tests. Run the relevant checks and full regression suite using the roadmap commands. Investigate failures and resolve those in scope.
3. Review git diff and git diff --check. Update ROADMAP.md with decisions, commands, actual results, status and remaining issues. Require evidence for issue closure and every acceptance criterion before marking completion.
4. After each completed submodule append a concise interview-ready entry to DEVELOPMENT.md. Cover the objective, previous implementation, solution and rationale, technical takeaway and trade-offs, a small example where useful, actual test and benchmark results when available, and limitations. Never invent historical measurements.
5. Review the staged diff including both documents, run git diff --cached --check and create one focused commit. Push and verify as described below. If blocked, report the precise blocker, attempted commands, remaining work and uncommitted or unpushed changes.
6. Report the objective, changed files, implementation, technical reasoning, complexity and trade-offs. Include commands, counts, outcomes, applicable sanitizer and benchmark findings, limitations, defensible CV or interview takeaways, commit hash and message, verified local and remote hashes, push status and the next objective. Stop and wait.

## Git workflow

- Work on correctness-and-performance. Preserve user changes and stage only intended files or hunks.
- Use short imperative commit messages. Exclude build products, credentials, temporary files, local configuration and unnecessary generated files.
- After successful validation, regular pushes to origin on correctness-and-performance are authorized without further confirmation. Check the live remote branch first. If it exists, verify its tip is an ancestor of HEAD. Stop on divergence.
- Run `git push origin HEAD:refs/heads/correctness-and-performance`. Compare the full hash from `git rev-parse HEAD` with `git ls-remote --exit-code origin refs/heads/correctness-and-performance`. Report a mismatch or failed lookup as unverified.
- Never discard user work, force push, rewrite history or merge into main. This authorization covers only the development branch.
