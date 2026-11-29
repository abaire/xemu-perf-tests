# Notes for agents

## Adding a test suite

1. Add the `.cpp`/`.h` pair to the `perf_tests` library in `src/CMakeLists.txt`.
2. Include the header and add a `REG_TEST(...)` line in `RegisterSuites` in `src/main.cpp`. Keep both lists
   alphabetical.
3. Enable the suite in the runtime config so that hardware runs (calibration in particular) actually execute it. See
   below. Skipping this step means a calibration run silently re-calibrates only the previously enabled suites and
   `calibration.json` gets no entries for the new tests.

## Runtime config: `resources/xemu_perf_tests_config.json`

This file is gitignored, so it only exists locally and is not visible in diffs. If it is missing, create it from
`resources/sample-config.json`. Everything in `resources/` is bundled into the xiso at build time, so rebuild after
changing it.

The local config normally sets `"skip_tests_by_default": true`, so only the suites listed under `"test_suites"` run.
Whenever a new suite (or new tests in an existing suite) needs to be calibrated or measured on hardware, make sure that
suite is listed with `"skipped": false`:

```json
"test_suites": {
  "Lighting": {
    "skipped": false
  }
}
```

The key is the suite name passed to the `TestSuite` constructor (the name shown in the menu), not the class name.

A calibrate run keeps the baseline loads of tests that are not part of the run, so listing only the suites that need
calibrating does not discard the loads of the others.

## Calibration

Loads are calibrated only on real hardware (`"run_mode": "calibrate"`), never from xemu timings. `collect.sh` fetches
`results.txt` and `calibration.json` from the devkit and moves `calibration.json` into `resources/`, where it becomes the
bundled baseline. After collecting, check that `resources/calibration.json` has entries for the tests you meant to
calibrate.
