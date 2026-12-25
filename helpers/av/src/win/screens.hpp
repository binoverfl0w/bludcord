// Windows' own screen list, shared by the panel and the capture.
#pragma once
#include "win.hpp"

// The monitor numbered `number`, 1 being the leftmost; null when there are fewer.
HMONITOR screen_monitor(int number);
