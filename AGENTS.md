# Engineering instructions

Read ROADMAP.md before beginning any development task. Treat the live source and actual results as authoritative. Keep the roadmap current.

## Working style

- Improve this C++20 project incrementally. Prioritize correctness, simplicity, maintainability and then performance. Preserve existing behavior and architecture unless a change is justified.
- Follow local formatting and naming. Use simple code, meaningful names and sparse comments about invariants, ownership, synchronization or trade-offs. Avoid unnecessary abstractions, dependencies, boilerplate and unrelated cleanup.
- Check edge cases, object lifetimes, undefined behavior, thread safety and complexity. Explain important decisions in terms the owner can defend in an interview.
- Add focused regression tests. Never weaken tests to obtain a pass. Separate measured results from assumptions and complexity bounds. Never invent results or CV claims.

## One submodule per command

Start 1.4A only after the owner explicitly requests it with “Proceed with Module 1.4A”. Thereafter “Proceed”, “Continue” or “Next module” authorizes one submodule. Never chain modules without explicit instructions.

1. Read AGENTS.md and ROADMAP.md. Inspect Git status, branch, relevant source and tests. Identify the first incomplete submodule and briefly explain the problem, objective and approach.
2. Implement only that scope and add focused tests. Run the relevant checks and full regression suite using the roadmap commands. Investigate failures and resolve those in scope.
3. Review git diff and git diff --check. Update ROADMAP.md with decisions, commands, actual results, status and remaining issues. Require evidence for issue closure and every acceptance criterion before marking completion.
4. Review the staged diff including the roadmap, check whitespace and create one focused local commit for validated changes. If blocked, report the precise blocker, commands attempted, remaining work and uncommitted changes.
5. Report the objective, changed files, implementation, technical reasoning, complexity and trade-offs. Include commands, counts, outcomes, applicable sanitizer and benchmark findings, limitations, defensible CV or interview takeaways, commit hash and message, push status and the next objective. Stop and wait.

## Git workflow

- Work on correctness-and-performance. Preserve user changes and stage only intended files or hunks.
- Use short imperative commit messages. Exclude build products, credentials, temporary files, local configuration and unnecessary generated files.
- Never discard user work, rewrite history or force push. Ask before pushing or merging into main.
