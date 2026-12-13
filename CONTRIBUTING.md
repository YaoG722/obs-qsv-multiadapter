# Contributing

For recording issues, give the smallest reproducible example and describe what you expected. Include OBS and plugin versions, Windows build, GPU models and drivers, render GPU, selected encoder GPU, output type, resolution, frame rate, color format, scaling and encoder settings. Indicate whether recording and replay fail separately. Relevant log lines around `obs-qsv-ma` and the first error usually help more than a long trace.

Review logs locally. Remove credentials, usernames, paths, hostnames, private scene names and URLs. Never post secrets or sensitive vulnerability details in an issue. Use GitHub’s private vulnerability report option if available. Otherwise request a private contact without including details. See [SECURITY.md](SECURITY.md) before reporting a suspected vulnerability.

For proposals, describe the workload and limitation first. Discuss changes to device selection, format support or parameter behavior before implementation. Keep patches focused, preserve attribution and use [isolated builds and tests](docs/guides/build-and-test.md). Include the settings, hardware, observations and untested cases in your pull request. Distinguish CPU-only tests from real GPU runs. Compare performance on matching inputs and report differences in effective settings. See [current contracts](openspec/specs/) and [architecture](docs/architecture.md).
