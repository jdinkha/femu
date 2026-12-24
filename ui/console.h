#pragma once

// On Windows femu is built as a GUI-subsystem app, so double-clicking it
// doesn't open a console window - but that also means printf output goes
// nowhere by default. Call this before printing anything meant for a terminal
// (the --fps-test report, command-line usage errors):
//   - if stdout is already redirected to a pipe or file (e.g. `femu ... > report.txt`,
//     or piped in PowerShell), it is left alone and output goes there;
//   - otherwise femu attaches to the console of the shell that launched it,
//     if there is one, and points stdout/stderr at it.
// No-op on other platforms, where femu is an ordinary console-capable program.
void AttachToParentConsole();
