# Architecture

_Fill in once the idea is chosen._

## Processes

| Process | Owner | Priority | Responsibility | Talks to |
|---|---|---|---|---|
| `apps/...` | | | | |

## Diagram

```
[input] ──► [process A] ──message──► [process B] ──► [output]
```

## Messages and interfaces
Shared formats live in `common/` (for example `common/messages.h`). Agree on them first, so each person can build their half on their own.

## Failure handling
What happens if each process crashes or hangs? How is that detected, and how does the system recover?

## QNX features used
See the "QNX technologies used" table in the README.
