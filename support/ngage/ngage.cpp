// SPDX-License-Identifier: GPL-2.0-or-later
#include <strings.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "bridge.h"
#include "../../input.h"
#include "../../osd.h"
#include "../../user_io.h"

namespace
{
constexpr char keys[] = "1234567890"
                        "abcdefghij"
                        "klmnopqrst"
                        "uvwxyz.-<>";

struct Setup
{
	bool host = false;
	std::vector<std::string> addresses;
	size_t index = 0;
	std::string target;
	int x = 0, y = 0;
};
Setup setup;

void local_addresses()
{
	ifaddrs *all;
	if (getifaddrs(&all)) return;
	for (auto *it = all; it; it = it->ifa_next)
	{
		if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET || !(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK))
			continue;

		auto *addr = reinterpret_cast<sockaddr_in *>(it->ifa_addr);
		uint32_t ip = ntohl(addr->sin_addr.s_addr);
		if (!ip || (ip >> 24) == 127) continue;
		char text[INET_ADDRSTRLEN];
		auto &list = setup.addresses;
		if (inet_ntop(AF_INET, &addr->sin_addr, text, sizeof text) && std::find(list.begin(), list.end(), text) == list.end())
			list.emplace_back(text);
	}
	freeifaddrs(all);
}

void draw(const char *message = "")
{
	char line[40];
	if (setup.host)
	{
		OsdWrite(3, "        Your address");
		if (setup.addresses.empty())
		{
			OsdWrite(5, "         No network");
		}
		else
		{
			const auto &ip = setup.addresses[setup.index];
			snprintf(line, sizeof line, "%*s< %s >", (25 - (int)ip.size()) / 2, "", ip.c_str());
			OsdWrite(5, line, 1);
			snprintf(line, sizeof line, "        TCP Port %d", NGAGE_PORT);
			OsdWrite(7, line);
			OsdWrite(13, "      Enter/A Confirm");
		}
		OsdWrite(14, "       Esc/B Cancel");
	}
	else
	{
		OsdWrite(1, " IP or domain");
		std::string text = setup.target + "_";
		if (text.size() > 52) text.erase(0, text.size() - 52);
		OsdWrite(2, (" " + text.substr(0, 26)).c_str());
		OsdWrite(3, text.size() > 26 ? (" " + text.substr(26)).c_str() : "");

		for (int row = 0; row < 4; row++)
		{
			std::string buttons = "    ";
			for (int col = 0; col < 10; col++)
			{
				bool selected = setup.y == row && setup.x == col;
				if (selected) buttons += '\f';
				buttons += keys[10 * row + col];
				if (selected) buttons += '\f';
				buttons += ' ';
			}
			OsdWrite(5 + row, buttons.c_str());
		}
		OsdWrite(10, "      A Type   B Delete");
		OsdWrite(13, "        Enter/X Join");
		OsdWrite(14, "        Esc/R Cancel");
	}
	OsdWrite(11, message);
}

bool edit(uint32_t key, int ascii)
{
	const bool select = key == KEY_ENTER || key == KEY_SPACE;
	if (select) ascii = keys[10 * setup.y + setup.x];
	else if (key == KEY_DOT || key == KEY_KPDOT) ascii = '.';
	else if (key == KEY_MINUS || key == KEY_KPMINUS) ascii = '-';
	else if (key >= KEY_KP7 && key <= KEY_KP0) ascii = "789 456 1230"[key - KEY_KP7];
	else if (ascii >= 'A' && ascii <= 'Z') ascii += 'a' - 'A';

	if (key == KEY_TAB || key == KEY_KPENTER || ascii == '>') return true;
	if (key == KEY_UP) setup.y = (setup.y + 3) % 4;
	else if (key == KEY_DOWN) setup.y = (setup.y + 1) % 4;
	else if (key == KEY_LEFT) setup.x = (setup.x + 9) % 10;
	else if (key == KEY_RIGHT) setup.x = (setup.x + 1) % 10;
	else if (key == KEY_BACKSPACE || key == KEY_BACK || ascii == '<')
	{
		if (!setup.target.empty()) setup.target.pop_back();
	}
	else if (ascii > ' ' && setup.target.size() < 253)
	{
		setup.target += char(ascii);
		if (!select)
		{
			setup.x = 9;
			setup.y = 3;
		}
	}
	return false;
}
}

char is_ngage()
{
	static int is_ngage_type = 0;
	if (!is_ngage_type && user_io_get_core_name(1)[0]) is_ngage_type = strcasecmp(user_io_get_core_name(1), "NGage") ? 2 : 1;
	return (is_ngage_type == 1);
}

void ngage_open(bool host)
{
	ngage_stop();
	setup = {};
	setup.host = host;
	if (host) local_addresses();
	OsdSetSize(16);
	OsdSetTitle(host ? "Host" : "Join");
	for (int i = 0; i < 16; i++) OsdWrite(i);
	draw();
}

bool ngage_menu(uint32_t key, int ascii, bool cancel)
{
	auto state = ngage_link();
	if (key == (KEY_BACK | UPSTROKE) && !setup.host && state == NGageLink::Idle) return false;
	if (cancel || (!setup.host && key == KEY_EQUAL))
	{
		ngage_stop();
		return true;
	}

	switch (state)
	{
	case NGageLink::Connecting: return false;
	case NGageLink::Ready:
	{
		const char *bit = setup.host ? "[18]" : "[19]";
		user_io_status_set(bit, 1);
		user_io_status_set(bit, 0);
		return true;
	}
	case NGageLink::Failed:
		ngage_stop();
		draw(setup.host ? "         Cannot host" : "       Cannot connect");
		return false;
	case NGageLink::Idle: break;
	}

	if (!key || (key & UPSTROKE)) return false;
	if (setup.host)
	{
		auto n = setup.addresses.size();
		if (!n) return false;
		if (key == KEY_LEFT) setup.index = (setup.index + n - 1) % n;
		if (key == KEY_RIGHT) setup.index = (setup.index + 1) % n;
		if (key != KEY_ENTER && key != KEY_KPENTER && key != KEY_SPACE && key != KEY_TAB)
		{
			draw();
			return false;
		}
	}
	else if (!edit(key, ascii) || setup.target.empty())
	{
		draw();
		return false;
	}

	if (GetUARTMode())
	{
		draw("         UART in use");
		return false;
	}
	draw(setup.host ? "         Starting..." : "        Connecting...");
	ngage_connect(setup.host, setup.host ? setup.addresses[setup.index].c_str() : setup.target.c_str());
	return false;
}
