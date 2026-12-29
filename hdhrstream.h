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
#include <stdint.h>
#include <string>
#include <sys/types.h>

/* Plain transport stream into the vtuner, no rtp header: either to a udp
 * port we announce, or pulled from the device over http. */
class hdhrStream
{
public:
	hdhrStream(int vtuner_fd, bool open_udp);
	virtual ~hdhrStream();

	bool isOpened() { return m_socket >= 0 || !m_udp; }
	int getPort() { return m_port; }

	void run();
	void stop();

	/* http only: what to fetch, changed on every retune */
	void setSource(const std::string& host, int port, const std::string& path);
	void clearSource();
	bool isReceiving();

private:
	int openSocket();
	void* receive();
	int openHttp(const std::string& host, int port, const std::string& path);
	void closeHttp();
	bool writeToVtuner(unsigned char* buffer, ssize_t size);
	static void* thread_wrapper(void* ptr);

	int m_vtuner_fd;
	int m_socket;
	int m_port;
	pthread_t m_thread;
	bool m_running;

	/* the session thread writes the source, the receiver reads it */
	bool m_udp;
	pthread_mutex_t m_source_lock;
	std::string m_host;
	std::string m_path;
	int m_host_port;
	bool m_source_changed;
	int m_http_socket;
	int64_t m_last_data;
};

#endif /* _HDHRSTREAM_H_ */
