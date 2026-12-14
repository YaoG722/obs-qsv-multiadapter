# Contributing

For encoder issues, give the smallest reproducible example and describe what you expected. Include OBS and plugin versions, Windows build, GPU models and drivers, render GPU, selected encoder GPU, output type, resolution, frame rate, color format, scaling and encoder settings. Indicate which outputs fail when used separately or together. Relevant log lines around `obs-qsv-ma` and the first error usually help more than a long trace.

Review logs locally. Remove credentials, usernames, paths, hostnames, private scene names and URLs. For suspected vulnerabilities, use GitHub’s private reporting option when available. Otherwise, open an issue asking for a private contact and leave out technical details.

For proposals, describe the workload and limitation first. Discuss changes to device selection, format support or parameter behavior before implementation. Keep patches focused, preserve attribution and use [isolated builds and tests](docs/guides/build-and-test.md). Include the settings, hardware, observations and untested cases in your pull request. Distinguish CPU-only tests from real GPU runs. Compare performance on matching inputs and report differences in effective settings. See [current contracts](openspec/specs/) and [architecture](docs/architecture.md).
