// Built-in self-test: this PC hosts and connects to itself over the loopback
// address, once per encoder and once with packets deliberately dropped, and
// writes what happened to selftest.txt next to the logs. It uses its own
// temporary settings and port, so it does not touch real hosting: no privacy
// mode, no locking, no sound, no input.
#pragma once
#include <string>

namespace td {
std::string SelfTestReportPath();
int RunSelfTest();  // entry point for --self-test
}  // namespace td
