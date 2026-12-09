# Upstream research

All 12 mandatory GitHub repositories in sections 4A, 4C and 4D have local shallow clones and audited heads. Two related repositories, linked Quake II native sources and the OpenXPlay umbrella, were cloned independently. The exact Relay dependency on OpenXPlay Stream was fetched separately. The organization page, websites, and Gists are documented research sources.

| Area | Evidence | SyncPlay implication |
|---|---|---|
| Android receiver lineage | [DiPlay, xcertplay and OpenXPlay DiPlay](UPSTREAM_CARPLAY.md#diplay-and-upstream-xcertplay) | Cross-check wireless bootstrap, session and media behavior. Replace Android dependencies and retain authorized authentication boundaries. |
| Linux and portable receiver layers | [OpenXPlay Relay and Stream](UPSTREAM_CARPLAY.md#openxplay-relay-rust-receiver) | Primary selective-port evidence for the independent design. Separate protocol, radio/OS integration and receiver-to-viewer transport. |
| macOS development receiver | [PlayPort](UPSTREAM_CARPLAY.md#playport) | Independent receiver and browser comparison. Swift Bluetooth and JVM dependencies remain on a separate host. |
| App, presentation and legacy build | [QNX toolchain](QNX_TOOLCHAIN.md) and [Ford/FMods research](FORD_RESEARCH.md) | Native sample, legacy target alias and launcher conventions identify plausible test points. Actual target permissions, ABI and preemption are unresolved. |
| APIM configuration and firmware | [Four read-only research audits](FORD_RESEARCH.md#section-4d-repository-audit) | Useful hardware/reference evidence only. Firmware workflows and image materials remain outside SyncPlay. |

Download status, exact revisions, licensing, tested scope, and gating constraints are at [repository audit](../REPOSITORY_AUDIT.md). Optional dependency screening is in the [compatibility matrix](COMPATIBILITY_MATRIX.md#optional-candidate-dependencies).
