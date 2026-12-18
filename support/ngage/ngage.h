// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdint.h>

enum { NGAGE_HOST = 18, NGAGE_JOIN, NGAGE_DISCONNECT };

char is_ngage();
void ngage_open(bool host);
bool ngage_menu(uint32_t key, int ascii, bool cancel);
void ngage_stop();
