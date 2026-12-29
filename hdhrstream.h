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

#ifndef _HDHRSTREAM_H_
#define _HDHRSTREAM_H_

#include <pthread.h>
#include <sys/types.h>

/* plain transport stream over udp, no rtp header, straight into the vtuner */
class hdhrStream
{
public:
	hdhrStream(int vtuner_fd);
	virtual ~hdhrStream();

	bool isOpened() { return m_socket >= 0; }
	int getPort() { return m_port; }

	void run();
	void stop();

private:
	int openSocket();
	void* receive();
	bool writeToVtuner(unsigned char* buffer, ssize_t size);
	static void* thread_wrapper(void* ptr);

	int m_vtuner_fd;
	int m_socket;
	int m_port;
	pthread_t m_thread;
	bool m_running;
};

#endif /* _HDHRSTREAM_H_ */
