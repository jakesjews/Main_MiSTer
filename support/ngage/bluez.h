// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <sys/uio.h>
#include <chrono>
#include <cstdint>
#include <map>

extern "C"
{
#include "lib/bluez/emulator/btdev.h"
#include "lib/bluez/src/shared/timeout.h"
}

using Clock = std::chrono::steady_clock;
struct BlueTimer
{
	Clock::time_point due;
	std::chrono::milliseconds period;
	timeout_func_t run;
	void *arg;
	timeout_destroy_func_t destroy;
};

static std::map<unsigned, BlueTimer> timers;

unsigned timeout_add(unsigned ms, timeout_func_t run, void *arg, timeout_destroy_func_t destroy)
{
	static unsigned id = 0;
	auto period = std::chrono::milliseconds(ms);
	timers.emplace(++id, BlueTimer{Clock::now() + period, period, run, arg, destroy});
	return id;
}

void timeout_remove(unsigned id)
{
	auto it = timers.find(id);
	if (it == timers.end()) return;
	auto timer = it->second;
	timers.erase(it);
	if (timer.destroy) timer.destroy(timer.arg);
}

static void bluez_tick(Clock::time_point now)
{
	for (auto it = timers.begin(); it != timers.end();)
	{
		auto &timer = it->second;
		if (timer.due > now)
		{
			++it;
			continue;
		}
		auto current = it->first;
		timer.due = now + timer.period;
		if (!timer.run(timer.arg)) timeout_remove(current);
		it = timers.upper_bound(current);
	}
}

static int bluez_length(uint16_t op)
{
	switch (op)
	{
	case 0x0402:
	case 0x0c03:
	case 0x0c14:
	case 0x0c19:
	case 0x1009: return 0;
	case 0x0c1a: return 1;
	case 0x041b:
	case 0x041d:
	case 0x0804:
	case 0x0c16:
	case 0x0c18: return 2;
	case 0x0406:
	case 0x0c24: return 3;
	case 0x040f:
	case 0x080d:
	case 0x0c3a: return 4;
	case 0x0401: return 5;
	case 0x0409:
	case 0x040a: return 7;
	case 0x0419:
	case 0x0803: return 10;
	case 0x0405: return 13;
	case 0x0c13: return 248;
	default: return -1;
	}
}
