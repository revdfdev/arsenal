# How BeRu Is Built

I want to say this plainly, so nobody has to guess or "find out".

## AI Writes Code Here, and So Do I

BeRu is built with agentic development. Some of the code I write myself. Some of it AI agents write, working from my design and under my direction. Much of the documentation is written with AI. I do not hide any of this, and I never have.

## The Design Is Mine

Every decision in BeRu is mine: what the language is for, the promise, safe over easy over fast, no garbage collector and no lifetime labels, `T?` with no forced unwrap, the three kinds of list, how tasks wait and share memory, how errors and crashes work, Colony, and every rule in [DESIGN.md](DESIGN.md). AI helps me explore options and write them down. It does not decide.

## I Can Answer for All of It

Whoever typed a line, I can explain it: what it does, why it is written that way, and what would break if it changed. Ask me about any part of the compiler, the runtime, the design or the docs, and I will answer it myself.

## This Is Not Vibecoding

Vibecoding means accepting code nobody understands or checks, because it seems to run. BeRu is built the opposite way:

- The design comes first, and is written down before the code.
- Every change goes through the test suite, and the test programs also run under AddressSanitizer, UBSan and ThreadSanitizer.
- The compiler is fuzzed with broken programs and tested with random programs whose answers are known.
- BeRu has been audited, and the audits found real bugs in it. Each one was fixed with a test so it cannot come back.
- Every known way to break the promise is listed in public in [BOUNDARIES.md](BOUNDARIES.md#known-breaks).
- Claims in the docs are limited to what a test or a measurement shows. So far all testing and auditing is our own; nobody outside has checked BeRu yet.

Agentic development is how much of the industry builds software now. What matters is the engineering around it: the design, the checking, and someone who understands and answers for the result. That is how BeRu is built.

## Judge the Work

Judge BeRu by what it does. Read the design, run the tests, try to break the promise. If you find a break, report it: it is fixed before anything else. That is a better test of this project than guessing who typed which line.

## For Contributors

You may use AI too. What I ask of you is in [CONTRIBUTING.md](CONTRIBUTING.md#using-ai): understand what you send and explain it in your own words.
