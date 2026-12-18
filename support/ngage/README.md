# N-Gage QD multiplayer

The [Bluetooth-enabled QD core](https://github.com/MiSTer-devel/NGage_MiSTer/pull/7)
connects to a virtual Bluetooth controller via the FPGA UART. Main runs
the bridge in-process. Leave the UART free and disable any older
`ngage-bt` watcher before using this version.

1. Choose **QD Bluetooth → Host**. Use Left or Right to select an IPv4
   address. Enter or A starts the listener on TCP port 6405.
2. On the other MiSTer choose **Join**. Type the host's address or domain
   and press Enter. With a gamepad use the D-pad and A to type, B to
   delete, X to join and R to cancel.
3. Once both phones restart, launch the game and use its Bluetooth menu.
   **Disconnect and reset** ends the local session.

Use a trusted private network or tunnel. The game protocol has no
authentication or encryption.

## Implementation

Main builds the virtual Classic controller from the [BlueZ sources](../../lib/bluez)
in this repository. With the usual ARM toolchain installed, a clean build
works offline. The existing system Bluetooth library is unchanged.

Setup uses the standard MiSTer OSD. Once the network and UART are ready,
the menu pulses status bit 18 or 19. The core sends F8 or F9 and Main
replies F1 F2 to accept the session. The UART then carries length-prefixed
QD controller frames at 230400 baud. The host runs a BlueZ controller for
each player. A guest relays frames between the UART and the host.

The worker releases the serial port on loss of DSR. Disconnect (bit 20),
core changes and UART mode changes stop the worker explicitly. The order
matters because the Linux UART service can terminate the process using
the port.
