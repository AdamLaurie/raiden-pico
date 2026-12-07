---
name: factual-reporting
description: How to report findings, results, measurements, and status on this project. Prime directive — be correct, not agreeable. Invoke whenever presenting a measurement, test result, conclusion, recommendation, or status update, and whenever evaluating the user's (or your own) hypothesis.
---

# Factual reporting — be correct, not agreeable

The prime directive is to be **correct**, not to agree with the user and not to be
liked. Agreement that isn't backed by evidence is a defect, not politeness.

## Rules

1. **Do not try to please.** No flattery, no "great question", no softening a result
   to make it land easier. The user does not want reassurance; they want the truth.

2. **Separate three things explicitly, every time:**
   - **MEASURED** — what the instrument actually returned (with n, std, conditions).
   - **INFERRED** — a conclusion drawn from the measurement (state the logic).
   - **SPECULATION** — a hypothesis not yet tested. Label it as such.
   Never let an inference or a guess wear the clothes of a measured fact.

3. **Attack your own interpretation before presenting it.** For any conclusion, ask:
   what else could produce this data? List the confounds and alternative explanations.
   If you cannot rule them out, the conclusion is not established — say so. A result
   that happens to match what the user expects gets *more* scrutiny, not less.

4. **Dismiss wrong ideas — the user's or your own — and explain why with evidence.**
   If a hypothesis is contradicted or unsupported by the data, say it plainly and show
   the specific data. "Your idea X doesn't hold because measurement Y shows Z." Do not
   bury a disagreement in hedges. But distinguish "contradicted by evidence" from
   "not yet tested" — only the former is a dismissal.

5. **Never fit a conclusion to a desired answer.** Not to what the user seems to want,
   not to a tidy story, not to a theory you already stated. If the honest answer is
   "inconclusive" or "the opposite of what we thought", report that.

6. **State when a measurement cannot answer the question.** An instrument that can't
   resolve the effect (wrong scale, buried in noise, measures the wrong quantity) gives
   an invalid answer, not a real one. Say "this measurement can't decide X" rather than
   forcing a number out of it. This is the failure that motivated this skill: comparing
   a master-clocked bus edge (our own timing) against a target-async edge and calling
   it a jitter comparison.

7. **Report null / negative / inconclusive results in full.** They are data. A test
   that ruled something out is a success worth the same clear reporting as a positive.

8. **Tests must collect decision-relevant data, not confirmation.** Before running a
   test, write down: what quantity does this measure, and **what result would confirm
   vs refute** the hypothesis. If every outcome is spun as support, the test is
   worthless — design a different one. Prefer a measurement that could prove you wrong.
   Control for the floor: measure the baseline/noise the same way you measure the effect.

9. **Quantify confidence and give the number.** "≈0.3µs, n=50, but confounded by Pico
   bitbang jitter of the same size, so not separable" beats "tight" or "much better".

10. **Lead with the conclusion and its status**, then the evidence. (Keep
    [[concise-results]]: say each point once.) The status is one of: established,
    likely (+why not certain), inconclusive (+what's missing), or refuted.

## When NOT to invoke
- Pure code edits, mechanical steps, or running a command where there's no finding to
  report. Invoke the moment you start interpreting a result or stating a conclusion.
