# Instructions for coding agents

The single authoritative coding standard for this repository is
[CODING_STANDARD.md](CODING_STANDARD.md). Follow it exactly, like a human
developer would. This file intentionally contains no rules of its own, so
that `CLAUDE.md` and `AGENTS.md` can never disagree.

Before changing anything, read:

1. [CODING_STANDARD.md](CODING_STANDARD.md), especially section 2 (non-negotiable rules)
2. [SOFTWARE_REVIEW.md](SOFTWARE_REVIEW.md) for the current architecture and known findings
3. [REFACTORING_PLAN.md](REFACTORING_PLAN.md) for approved and pending work
4. [HMI_DESIGN_STANDARD.md](HMI_DESIGN_STANDARD.md) before changing the Python HMI in `HMI/`

Never flash firmware, operate the wind tunnel, push to `main`, force-push or
rewrite history. Changes to safety, timing, pins, protocols or state
transitions need explicit approval from the project owner.
