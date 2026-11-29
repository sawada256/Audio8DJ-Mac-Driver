# Releasing

## English

This fork starts at `0.2.0` (upstream released `0.1.0`). Use `major.minor.patch` and document compatibility impact during 0.x development. Keep VERSION and CFBundleShortVersionString synchronized and increment CFBundleVersion for each release. CHANGELOG starts with this release.

Run `make release` and relevant sanitizers. Validate installation/removal, USB reconnect, recording/playback, DAW switching, rates, MIDI and login startup on hardware and record coverage. Update CHANGELOG, commit and create an annotated tag such as `v0.2.0`. Push source and tag to GitHub and attach the ZIP, unsigned.pkg and SHA256SUMS.txt from dist/ to its Release before directing users to download.

Generated build/ and dist/ are ignored by Git. Keep artifacts associated with their source tag. CI builds, tests and saves artifacts without publishing automatically. If adding Developer ID signing/notarization, update both the pipeline and installation guidance. Preserve third-party firmware notices in distributions.
