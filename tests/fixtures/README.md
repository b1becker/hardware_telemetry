# Filesystem fixtures

Each directory is a fake filesystem root.  Run the daemon against one with
`--root tests/fixtures/<name>`; the unit tests use them through
`RootedFileSystem`.  Nothing here is read from the build machine.

| Fixture | Origin |
|---|---|
| `raspberry_pi/` | Raspberry Pi 3 Model B Rev 1.2, transcribed from the on-device audit in `temp/results.txt` (kernel 6.18.50, aarch64). Serial number, MAC addresses and UUID are **sanitized** replacements. |
| `intel_nuc/` | **SYNTHETIC.** Modelled on a NUC8i5BEH (4 cores / 8 threads, DMI present) from public kernel ABI documentation. Not captured from real hardware; replace with a capture from the team's NUC once available. |

Special files (not part of a real Linux filesystem):

* `.fixture/uname_machine` - the `uname -m` value the daemon reports.
* `.fixture/commands/<name>_<args>.out` - recorded stdout of an allowlisted
  utility (e.g. `vcgencmd_get_throttled.out`). A missing file behaves like an
  uninstalled utility.
* `expected.json` - values the integration test asserts for this fixture.

Capturing a fixture from a real device: copy the files listed in
`docs/platform_support.md` preserving paths (sysfs symlinks must be recreated
as relative links), then sanitize serial numbers, MAC and UUIDs.
