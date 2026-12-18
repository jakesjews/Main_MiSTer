# BlueZ virtual Bluetooth controller

The N-Gage bridge uses `btdev` from [BlueZ commit 7ee714c](https://github.com/bluez/bluez/tree/7ee714ce58a25b5c350294d80d34b7428ac50706).
This directory contains the emulator, its shared helpers and the headers
they include. The emulator uses its matching Bluetooth headers. Main
continues to use [libbluetooth](../bluetooth) for the system adapter.

When updating, keep the upstream directory layout and license notices.
The only source change is the struct tag `btdev_callback_data` in
`emulator/btdev.c` and `emulator/btdev.h`. The upstream tag has the same
name as the `btdev_callback` pointer typedef, which conflicts in C++.
