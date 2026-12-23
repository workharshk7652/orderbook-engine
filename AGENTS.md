# Engineering instructions

This is a personal portfolio project for HFT, quant developer and C++ systems interviews. Prioritize core correctness, simplicity, measurable performance and explanations the owner can defend.

## Scope

- Preserve working functionality. Fix genuine memory safety issues, data races and matching bugs. Avoid production exchange features, speculative abstractions, exhaustive edge cases and large refactors.
- Limit remaining work to essential measurement and instrumentation (6), focused parser, allocator, SPSC, cancellation and end-to-end benchmarks (7), then a README, performance report, three verified CV bullets and concise interview notes (8).
- Use practical statistics and documented workloads. Keep ASan, UBSan and TSan validation basic and separate. If tooling is unavailable or blocked, record the limitation and continue independent work. Limit retries and report significant blockers promptly.
- Read only the relevant instructions, roadmap section, latest development entry and files needed for the task. Check existing changes and reuse completed work after interruptions. Keep terminal output, explanations and summaries concise.

## Working style

- Improve this C++20 project incrementally. Prioritize correctness, simplicity, maintainability and then performance. Preserve existing behavior and architecture unless a change is justified.
- Follow local formatting and naming. Use simple code, meaningful names and sparse comments about invariants, ownership, synchronization or trade-offs. Avoid unnecessary abstractions, dependencies, boilerplate and unrelated cleanup.
- Check edge cases, object lifetimes, undefined behavior, thread safety and complexity. Explain important decisions in terms the owner can defend in an interview.
- Add focused regression tests. Never weaken tests to obtain a pass. Separate measured results from assumptions and complexity bounds. Never invent results or CV claims.

## One submodule per command

“Proceed”, “Continue” or “Next module” authorizes one submodule. Never chain modules without explicit instructions.

1. Inspect Git status and branch before editing. Identify the next roadmap item and briefly explain the approach.
2. Implement only that scope. Add focused tests as needed and run relevant checks and regression tests. Investigate failures within the agreed scope.
3. Review git diff and git diff --check. Update ROADMAP.md with decisions, commands, actual results, status and remaining issues. Require evidence for issue closure and every acceptance criterion before marking completion.
4. After each completed submodule append a concise interview-ready entry to DEVELOPMENT.md. Cover the objective, previous implementation, solution and rationale, technical takeaway and trade-offs, a small example where useful, actual test and benchmark results when available, and limitations. Never invent historical measurements.
5. Review the staged diff including both documents, run git diff --cached --check and create one focused commit. Push and verify as described below. If blocked, report the precise blocker, attempted commands, remaining work and uncommitted or unpushed changes.
6. Briefly report changes, measured results, limitations, commit and remote verification. Keep detailed reproduction commands in the roadmap. Stop and wait.

## Git workflow

- Work on correctness-and-performance. Preserve user changes and stage only intended files or hunks.
- Use short imperative commit messages. Exclude build products, credentials, temporary files, local configuration and unnecessary generated files.
- After successful validation, regular pushes to origin on correctness-and-performance are authorized without further confirmation. Check the live remote branch first. If it exists, verify its tip is an ancestor of HEAD. Stop on divergence.
- Run `git push origin HEAD:refs/heads/correctness-and-performance`. Compare the full hash from `git rev-parse HEAD` with `git ls-remote --exit-code origin refs/heads/correctness-and-performance`. Report a mismatch or failed lookup as unverified.
- Never discard user work, force push, rewrite history or merge into main. This authorization covers only the development branch.
