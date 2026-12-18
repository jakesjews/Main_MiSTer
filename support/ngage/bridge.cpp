// SPDX-License-Identifier: GPL-2.0-or-later
#include "bridge.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <future>
#include <list>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "bluez.h"

namespace
{
using namespace std::chrono_literals;
using Packet = std::vector<uint8_t>;
constexpr size_t MAX_PACKET = 520, MAX_CLIENTS = 8;
constexpr uint8_t CMD = 1, ACL = 2, EVT = 4;
constexpr uint8_t VERSION[] = {1, 0, 0, 1, 1, 0, 0, 0};
constexpr uint8_t FEATURES[] = {0xff, 0xff, 0x0f, 0, 0, 0, 0, 0};
constexpr uint8_t BUFFERS[] = {0x53, 1, 0x40, 8, 0, 8, 0};
static std::atomic<bool> stopped;
static std::atomic<NGageLink> link_state{NGageLink::Idle};
struct Cancelled
{
};

static int time_left(Clock::time_point end)
{
	auto left = end - Clock::now();
	auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(left);
	return ms.count() + (left > ms);
}

static int wait_for(int fd, short events, int ms)
{
	auto deadline = Clock::now() + std::chrono::milliseconds(ms);
	while (!stopped)
	{
		pollfd io{fd, events, 0};
		int left = time_left(deadline);
		if (left <= 0) return 0;
		int n = poll(&io, 1, std::min(40, left));
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 || (io.revents & (POLLERR | POLLHUP | POLLNVAL))) throw std::runtime_error("I/O error");
		if (n) return io.revents;
	}
	throw Cancelled{};
}

static int check(int result, const char *what)
{
	if (result < 0) throw std::system_error(errno, std::generic_category(), what);
	return result;
}

static void tcp_options(int fd)
{
	int yes = 1;
	check(setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes), "TCP_NODELAY");
}

static bool requested(int fd)
{
	int pins = 0;
	return ioctl(fd, TIOCMGET, &pins) == 0 && (pins & TIOCM_DSR);
}

struct File
{
	int fd;
	explicit File(int fd) : fd(fd) {}
	File(const File &) = delete;
	~File()
	{
		if (fd >= 0) close(fd);
	}
};

struct Serial : File
{
	termios saved{};

	Serial() : File(check(open("/dev/ttyS1", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC), "open UART"))
	{
		check(flock(fd, LOCK_EX | LOCK_NB), "lock UART");
		check(tcgetattr(fd, &saved), "read UART settings");
		auto raw = saved;
		cfmakeraw(&raw);
		raw.c_cflag &= ~CSTOPB;
		raw.c_cflag |= CREAD | CLOCAL | CRTSCTS;
		check(cfsetspeed(&raw, B230400), "UART speed");
		check(tcflush(fd, TCIFLUSH), "flush UART");
		check(tcsetattr(fd, TCSANOW, &raw), "configure UART");
	}

	~Serial() { tcsetattr(fd, TCSANOW, &saved); }
};

struct Phone
{
	int fd;
	unsigned id;
	File peer;
	btdev *controller = nullptr;
	Packet in, out;
	bool failed = false;

	Phone(int fd, unsigned id, bool accepted = false) : fd(fd), id(id), peer(accepted ? fd : -1) {}
	Phone(const Phone &) = delete;
	~Phone() { btdev_destroy(controller); }

	void fail(const char *why)
	{
		if (!failed) fprintf(stderr, "Player %u: %s\n", id, why);
		failed = true;
	}

	void queue(const uint8_t *data, size_t size)
	{
		if (out.size() + size > 65536) return fail("output queue full");
		if (size) out.insert(out.end(), data, data + size);
	}

	void reply(const Packet &packet)
	{
		if (packet.size() > MAX_PACKET) return fail("controller reply too large");
		out.push_back(packet.size() >> 8);
		out.push_back(packet.size() & 255);
		queue(packet.data(), packet.size());
	}

	static void send_h4(const iovec *iov, int count, void *cookie)
	{
		uint8_t kind = *static_cast<const uint8_t *>(iov[0].iov_base);
		if (kind != ACL && kind != EVT) return;
		Packet packet{kind, 0};
		for (int i = 1; i < count; ++i)
		{
			if (!iov[i].iov_len) continue;
			auto *p = static_cast<const uint8_t *>(iov[i].iov_base);
			packet.insert(packet.end(), p, p + iov[i].iov_len);
		}
		if (kind == EVT && packet.size() == 12 && packet[2] == 0x0c && !packet[4]) memcpy(packet.data() + 7, VERSION + 3, 5);
		if (kind == EVT && packet.size() == 15 && packet[2] == 0x0b && !packet[4]) memcpy(packet.data() + 7, FEATURES, 8);
		static_cast<Phone *>(cookie)->reply(packet);
	}

	void reset()
	{
		btdev_destroy(controller);
		controller = btdev_create(BTDEV_TYPE_BREDR20, id);
		if (!controller) return fail("could not create controller");
		const uint8_t addr[] = {uint8_t(id), uint8_t(id >> 8), uint8_t(id >> 16), 0x57, 0x60, 0};
		btdev_set_bdaddr(controller, addr);
		constexpr uint8_t phone_class[] = {CMD, 0x24, 12, 3, 4, 2, 0x40};
		btdev_receive_h4(controller, phone_class, sizeof phone_class);
		btdev_set_send_handler(controller, send_h4, this);
		reply({});
	}

	template<size_t N>
	void complete(const uint8_t *b, const uint8_t (&data)[N])
	{
		Packet result{EVT, 0, 14, uint8_t(4 + N), 1, b[2], b[3], 0};
		result.insert(result.end(), data, data + N);
		reply(result);
	}

	void transmit(uint8_t *b, size_t size)
	{
		if (!size) return reset();
		if (!controller || b[1]) return fail("missing reset or invalid CBUS prefix");
		if (b[0] == CMD && size == 5u + b[4])
		{
			uint16_t op = b[2] | b[3] << 8;
			if (!b[4])
			{
				switch (op)
				{
				case 0x1001: return complete(b, VERSION);
				case 0x1003: return complete(b, FEATURES);
				case 0x1005: return complete(b, BUFFERS);
				}
			}
			int len = bluez_length(op);
			if (len < 0) return reply({EVT, 0, 14, 4, 1, b[2], b[3], 1});
			if (b[4] != len) return fail("wrong command size");
			if (op == 0x0803 || op == 0x0804) return reply({EVT, 0, 15, 4, 0x0c, 1, b[2], b[3]});
			if (op == 0x080d) return reply({EVT, 0, 14, 6, 1, b[2], b[3], 0, b[5], b[6]});
		}
		else if (b[0] != ACL || size < 6 || size != 6u + b[4] + (b[5] << 8))
		{
			return fail("invalid HCI packet");
		}
		b[1] = b[0];
		btdev_receive_h4(controller, b + 1, size - 1);
	}

	void read_input(Phone *relay)
	{
		uint8_t bytes[4096];
		auto n = read(fd, bytes, sizeof bytes);
		if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
		if (n <= 0) return fail(n ? strerror(errno) : "disconnected");
		if (relay) return relay->queue(bytes, n);
		in.insert(in.end(), bytes, bytes + n);
		size_t pos = 0;
		while (in.size() - pos >= 2 && !failed)
		{
			size_t len = (in[pos] << 8) | in[pos + 1];
			if (len > MAX_PACKET || (len && len < 5)) return fail("invalid CBUS length");
			if (in.size() - pos < len + 2) break;
			transmit(in.data() + pos + 2, len);
			pos += len + 2;
		}
		in.erase(in.begin(), in.begin() + pos);
	}

	void flush()
	{
		if (out.empty() || failed) return;
		auto n = id == 1 ? write(fd, out.data(), out.size()) : send(fd, out.data(), out.size(), MSG_NOSIGNAL);
		if (n > 0) out.erase(out.begin(), out.begin() + n);
		else if (n < 0 && errno != EAGAIN && errno != EINTR) fail(strerror(errno));
	}
};

static sockaddr_in resolve(const std::string &name)
{
	addrinfo hints{}, *list = nullptr;
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(name.c_str(), nullptr, &hints, &list)) throw std::runtime_error("CHECK IP OR DOMAIN");
	auto addr = *reinterpret_cast<sockaddr_in *>(list->ai_addr);
	freeaddrinfo(list);
	if (addr.sin_addr.s_addr == INADDR_ANY) throw std::runtime_error("USE A SPECIFIC IP");
	addr.sin_port = htons(NGAGE_PORT);
	return addr;
}

static void run(bool host, int net, Serial &uart)
{
	std::list<Phone> players;
	unsigned next = 1;
	players.emplace_back(uart.fd, next++);
	if (!host) players.emplace_back(net, next++);
	auto tick = Clock::now();
	auto next_check = tick;
	while (!stopped)
	{
		if (Clock::now() >= next_check)
		{
			if (!requested(uart.fd)) return;
			next_check = Clock::now() + 100ms;
		}
		pollfd fds[MAX_CLIENTS + 1]{{host ? net : -1, POLLIN, 0}};
		size_t count = 1;
		for (auto &p : players)
		{
			fds[count++] = {p.fd, short(POLLIN | (p.out.empty() ? 0 : POLLOUT)), 0};
		}
		int timeout = time_left(tick);
		if (poll(fds, count, host ? std::max(0, timeout) : 40) < 0)
		{
			if (errno == EINTR) continue;
			check(-1, "poll");
		}
		size_t i = 1;
		for (auto &p : players)
		{
			auto events = fds[i++].revents;
			if (events & POLLIN)
			{
				Phone *other = &p == &players.front() ? &players.back() : &players.front();
				p.read_input(host ? nullptr : other);
			}
			if (events & (POLLERR | POLLHUP | POLLNVAL)) p.fail("connection closed");
		}
		auto now = Clock::now();
		if (host && now >= tick) bluez_tick(now);
		for (auto &p : players) p.flush();
		if (now >= tick) tick = now + 5ms;
		if (players.front().failed || (!host && players.back().failed)) return;
		players.remove_if([](const Phone &p) { return p.failed; });

		if (fds[0].revents & POLLIN)
		{
			int fd = accept4(net, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
			if (fd < 0 && (errno == EINTR || errno == EAGAIN || errno == ECONNABORTED)) continue;
			check(fd, "accept");
			if (players.size() == MAX_CLIENTS)
			{
				close(fd);
			}
			else
			{
				players.emplace_back(fd, next++, true);
				tcp_options(fd);
			}
		}
	}
}

static void open_network(bool host, int fd, const std::string &name)
{
	sockaddr_in addr{};
	auto *sa = reinterpret_cast<sockaddr *>(&addr);
	if (host)
	{
		addr.sin_family = AF_INET;
		addr.sin_port = htons(NGAGE_PORT);
		if (inet_pton(AF_INET, name.c_str(), &addr.sin_addr) != 1) throw std::runtime_error("Invalid local address");
		int yes = 1;
		check(setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes), "SO_REUSEADDR");
		check(bind(fd, sa, sizeof addr), "bind");
		check(listen(fd, MAX_CLIENTS), "listen");
		return;
	}

	std::packaged_task<decltype(resolve)> dns(resolve);
	auto result = dns.get_future();
	std::thread(std::move(dns), name).detach();
	while (result.wait_for(40ms) != std::future_status::ready)
		if (stopped) throw Cancelled{};
	addr = result.get();
	tcp_options(fd);
	if (!connect(fd, sa, sizeof addr)) return;
	if (errno != EINPROGRESS || !wait_for(fd, POLLOUT, 5000)) throw std::runtime_error("Connection failed");
	int error;
	socklen_t len = sizeof error;
	check(getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len), "SO_ERROR");
	if (error) throw std::system_error(error, std::generic_category(), "connect");
}

static void session(bool host, const std::string &address)
{
	File net(check(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), "socket"));
	open_network(host, net.fd, address);
	if (stopped) return;
	Serial uart;
	link_state = NGageLink::Ready;

	uint8_t request;
	if (!wait_for(uart.fd, POLLIN, 2000) || read(uart.fd, &request, 1) != 1 || request != (host ? 0xf8 : 0xf9) ||
	    !requested(uart.fd))
		throw std::runtime_error("Missing Bluetooth request");
	constexpr uint8_t start[]{0xf1, 0xf2};
	if (!wait_for(uart.fd, POLLOUT, 500) || write(uart.fd, start, sizeof start) != sizeof start)
		throw std::runtime_error("Bluetooth handshake failed");
	run(host, net.fd, uart);
}

struct Bridge
{
	std::thread worker;
	~Bridge() { stop(); }
	void stop()
	{
		if (!worker.joinable()) return;
		stopped = true;
		worker.join();
	}
};
static Bridge bridge;

static void worker_main(bool host, const std::string &address)
{
	pthread_setname_np(pthread_self(), "NGage BT");
	try
	{
		session(host, address);
	}
	catch (const Cancelled &)
	{
	}
	catch (const std::exception &e)
	{
		fprintf(stderr, "NGage Bluetooth: %s\n", e.what());
	}
	bluez_tick(Clock::now() + 10s);
	link_state = NGageLink::Failed;
}
}

void ngage_stop()
{
	bridge.stop();
	link_state = NGageLink::Idle;
}

NGageLink ngage_link()
{
	return link_state;
}

void ngage_connect(bool host, const char *address)
{
	stopped = false;
	link_state = NGageLink::Connecting;
	try
	{
		bridge.worker = std::thread(worker_main, host, std::string(address));
	}
	catch (const std::exception &e)
	{
		link_state = NGageLink::Failed;
		fprintf(stderr, "NGage Bluetooth: %s\n", e.what());
	}
}
