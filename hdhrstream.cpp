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

hdhrStream::hdhrStream(int vtuner_fd)
	:m_vtuner_fd(vtuner_fd), m_socket(-1), m_port(0), m_thread(0),
	m_running(false)
{
	m_socket = openSocket();
}

hdhrStream::~hdhrStream()
{
	stop();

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

void* hdhrStream::receive()
{
	unsigned char buffer[RECV_BUFFER_SIZE];

	while (m_running)
	{
		struct pollfd fds;
		fds.fd = m_socket;
		fds.events = POLLIN;
		fds.revents = 0;

		int ret = poll(&fds, 1, 500);
		if (ret < 0)
		{
			if (errno == EINTR)
				continue;

			ERROR(MSG_NET, "stream poll failed (%m)\n");
			break;
		}

		if (ret == 0 || !(fds.revents & POLLIN))
			continue;

		ssize_t rx = recv(m_socket, buffer, sizeof(buffer), 0);
		if (rx <= 0)
		{
			if (rx < 0 && (errno == EINTR || errno == EAGAIN))
				continue;

			ERROR(MSG_NET, "stream receive failed (%m)\n");
			break;
		}

		if (!writeToVtuner(buffer, rx))
			break;
	}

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
	if (m_socket < 0 || m_running)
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
