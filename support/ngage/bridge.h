// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "ngage.h"

constexpr int NGAGE_PORT = 6405;

enum class NGageLink { Idle, Connecting, Ready, Failed };

void ngage_connect(bool host, const char *address);
NGageLink ngage_link();
