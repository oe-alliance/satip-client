/*
 * satip: hdhomerun transport stream receiver
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <fcntl.h>
#include <time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "hdhrstream.h"
#include "log.h"

/* a datagram is 7 * 188, but accept anything a device might send */
#define RECV_BUFFER_SIZE	(64 * 1024)
#define SOCKET_BUFFER_SIZE	(4 * 1024 * 1024)
/* ride out a stalled vtuner for about 200 ms, then drop the datagram */
#define WRITE_STALL_LIMIT	100
#define WRITE_STALL_WAIT_US	2000
/* http: how long to wait before retrying, and how stale data may get
   before the tuner counts as unlocked */
#define RETRY_WAIT_US		200000
#define DATA_TIMEOUT		2000

hdhrStream::hdhrStream(int vtuner_fd, bool open_udp)
	:m_vtuner_fd(vtuner_fd), m_socket(-1), m_port(0), m_thread(0),
	m_running(false), m_udp(open_udp), m_host_port(0), m_source_changed(false),
	m_http_socket(-1), m_last_data(0)
{
	pthread_mutex_init(&m_source_lock, NULL);

	/* nothing to announce when the url carries the tuning */
	if (m_udp)
		m_socket = openSocket();
}

hdhrStream::~hdhrStream()
{
	stop();
	pthread_mutex_destroy(&m_source_lock);

	if (m_socket >= 0)
	{
		close(m_socket);
		m_socket = -1;
	}
}

int hdhrStream::openSocket()
{
	int sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (sock < 0)
	{
		ERROR(MSG_NET, "cannot create the stream socket (%m)\n");
		return -1;
	}

	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = 0; /* let the kernel pick one */

	if (bind(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0)
	{
		ERROR(MSG_NET, "cannot bind the stream socket (%m)\n");
		close(sock);
		return -1;
	}

	socklen_t len = sizeof(addr);
	if (getsockname(sock, (struct sockaddr*)&addr, &len) < 0)
	{
		ERROR(MSG_NET, "cannot read back the stream port (%m)\n");
		close(sock);
		return -1;
	}
	m_port = ntohs(addr.sin_port);

	/* a full mux is 40-60 Mbit/s, a small buffer loses datagrams silently */
	int size = SOCKET_BUFFER_SIZE;
	if (setsockopt(sock, SOL_SOCKET, SO_RCVBUFFORCE, &size, sizeof(size)) < 0)
	{
		if (setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size)) < 0)
			DEBUG(MSG_NET, "cannot enlarge the receive buffer (%m)\n");
	}

	socklen_t sl = sizeof(size);
	if (!getsockopt(sock, SOL_SOCKET, SO_RCVBUF, &size, &sl))
		DEBUG(MSG_NET, "stream socket on port %d, receive buffer %d\n",
			m_port, size);

	return sock;
}

void* hdhrStream::thread_wrapper(void* ptr)
{
	return ((hdhrStream*)ptr)->receive();
}

static int64_t now_msec()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void hdhrStream::setSource(const std::string& host, int port, const std::string& path)
{
	pthread_mutex_lock(&m_source_lock);
	m_host = host;
	m_host_port = port;
	m_path = path;
	m_source_changed = true;
	pthread_mutex_unlock(&m_source_lock);
}

void hdhrStream::clearSource()
{
	setSource("", 0, "");
}

/* data seen recently, which is all the lock a http stream gives us */
bool hdhrStream::isReceiving()
{
	pthread_mutex_lock(&m_source_lock);
	int64_t last = m_last_data;
	pthread_mutex_unlock(&m_source_lock);

	return last && (now_msec() - last) < DATA_TIMEOUT;
}

int hdhrStream::openHttp(const std::string& host, int port, const std::string& path)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;

	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = inet_addr(host.c_str());

	if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0)
	{
		ERROR(MSG_NET, "cannot reach %s:%d (%m)\n", host.c_str(), port);
		close(fd);
		return -1;
	}

	char request[512];
	int len = snprintf(request, sizeof(request),
		"GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: satipclient\r\n\r\n",
		path.c_str(), host.c_str());

	if (write(fd, request, len) != len)
	{
		ERROR(MSG_NET, "cannot send the http request (%m)\n");
		close(fd);
		return -1;
	}

	/* the header is a few hundred bytes, read it one at a time to keep
		 the stream that follows byte exact */
	std::string header;
	while (header.find("\r\n\r\n") == std::string::npos)
	{
		char c;
		if (read(fd, &c, 1) != 1 || header.size() > 4096)
		{
			ERROR(MSG_NET, "no usable http response\n");
			close(fd);
			return -1;
		}
		header.push_back(c);
	}

	if (header.compare(9, 3, "200") != 0)
	{
		ERROR(MSG_NET, "http stream refused: %s\n",
			header.substr(0, header.find('\r')).c_str());
		close(fd);
		return -1;
	}

	INFO(MSG_NET, "streaming from http://%s:%d%s\n", host.c_str(), port, path.c_str());
	return fd;
}

void hdhrStream::closeHttp()
{
	if (m_http_socket < 0)
		return;

	close(m_http_socket);
	m_http_socket = -1;
}

void* hdhrStream::receive()
{
	unsigned char buffer[RECV_BUFFER_SIZE];

	while (m_running)
	{
		pthread_mutex_lock(&m_source_lock);
		std::string host = m_host;
		std::string path = m_path;
		int port = m_host_port;
		bool changed = m_source_changed;
		m_source_changed = false;
		pthread_mutex_unlock(&m_source_lock);

		if (changed)
			closeHttp();

		/* a http source takes over, the udp socket just stays quiet */
		int fd = m_socket;
		bool http = !path.empty();

		if (http)
		{
			if (m_http_socket < 0)
			{
				m_http_socket = openHttp(host, port, path);
				if (m_http_socket < 0)
				{
					usleep(RETRY_WAIT_US);
					continue;
				}
			}
			fd = m_http_socket;
		}
		else if (fd < 0)
		{
			usleep(RETRY_WAIT_US);
			continue;
		}

		struct pollfd fds;
		fds.fd = fd;
		fds.events = POLLIN;
		fds.revents = 0;

		int ret = poll(&fds, 1, 500);
		if (ret < 0)
		{
			if (errno == EINTR)
				continue;

			ERROR(MSG_NET, "stream poll failed (%m)\n");
			if (http)
			{
				closeHttp();
				continue;
			}
			break;
		}

		if (ret == 0 || !(fds.revents & POLLIN))
			continue;

		ssize_t rx = http ? read(fd, buffer, sizeof(buffer))
					  : recv(fd, buffer, sizeof(buffer), 0);
		if (rx <= 0)
		{
			if (rx < 0 && (errno == EINTR || errno == EAGAIN))
				continue;

			if (http)
			{
				WARN(MSG_NET, "http stream ended, reconnecting\n");
				closeHttp();
				continue;
			}

			ERROR(MSG_NET, "stream receive failed (%m)\n");
			break;
		}

		pthread_mutex_lock(&m_source_lock);
		m_last_data = now_msec();
		pthread_mutex_unlock(&m_source_lock);

		if (!writeToVtuner(buffer, rx))
			break;
	}

	closeHttp();
	DEBUG(MSG_NET, "stream receiver stopped\n");
	return NULL;
}

/* The fd is non-blocking (see run()) and poll() reports it writable
 * even while the demux is idle: ride out a stall, then drop the datagram. */
bool hdhrStream::writeToVtuner(unsigned char* buffer, ssize_t size)
{
	ssize_t written = 0;
	int stalled = 0;

	while (written < size)
	{
		if (!m_running)
			return false;

		ssize_t res = write(m_vtuner_fd, buffer + written, size - written);
		if (res > 0)
		{
			written += res;
			stalled = 0;
			continue;
		}

		if (res < 0 && errno == EINTR)
			continue;

		if (res < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		{
			if (++stalled > WRITE_STALL_LIMIT)
			{
				DEBUG(MSG_NET, "vtuner not taking data, dropped %d bytes\n",
					(int)(size - written));
				return true;
			}

			usleep(WRITE_STALL_WAIT_US);
			continue;
		}

		ERROR(MSG_NET, "write to vtuner failed (%m)\n");
		return false;
	}

	return true;
}

void hdhrStream::run()
{
	if (!isOpened() || m_running)
		return;

	/* see writeToVtuner() */
	int flags = fcntl(m_vtuner_fd, F_GETFL, 0);
	if (flags < 0 || fcntl(m_vtuner_fd, F_SETFL, flags | O_NONBLOCK) < 0)
		ERROR(MSG_NET, "cannot set the vtuner non-blocking (%m)\n");

	m_running = true;
	pthread_create(&m_thread, NULL, thread_wrapper, this);
}

void hdhrStream::stop()
{
	if (!m_running)
		return;

	m_running = false;
	if (m_thread)
	{
		pthread_join(m_thread, NULL);
		m_thread = 0;
	}
}
