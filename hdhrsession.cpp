/*
 * satip: hdhomerun session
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

#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include "hdhrsession.h"
#include "log.h"

hdhrSession::hdhrSession(int slot, int fe_type, vtunerOpt* settings, int& initok)
	:m_config(NULL), m_vtuner(NULL), m_control(NULL), m_stream(NULL),
	m_session_thread(0), m_running(false)
{
	DEBUG(MSG_MAIN, "Create HDHOMERUN SESSION (fe_type %d)\n", fe_type);

	m_wakeup_pipe[0] = -1;
	m_wakeup_pipe[1] = -1;
	if (pipe(m_wakeup_pipe) == 0)
	{
		fcntl(m_wakeup_pipe[0], F_SETFL, fcntl(m_wakeup_pipe[0], F_GETFL, 0) | O_NONBLOCK);
		fcntl(m_wakeup_pipe[1], F_SETFL, fcntl(m_wakeup_pipe[1], F_GETFL, 0) | O_NONBLOCK);
	}
	else
	{
		ERROR(MSG_MAIN, "wakeup pipe creation failed.\n");
		m_wakeup_pipe[0] = -1;
		m_wakeup_pipe[1] = -1;
	}

	m_config = new hdhrConfig(fe_type, settings);
	m_config->setWakeupFd(m_wakeup_pipe[1]);

	/* with more than one device the frontend name is all enigma2 shows of it */
	char backend_name[32];
	if (settings->m_hdhr_device_id)
		snprintf(backend_name, sizeof(backend_name), "HDHomeRun %08X", settings->m_hdhr_device_id);
	else
		snprintf(backend_name, sizeof(backend_name), "HDHomeRun");

	m_vtuner = new vtunerFrontend(m_config, backend_name, slot);
	if (!m_vtuner->isOpened())
		return;

	/* the udp socket is pointless when http is pinned, everything else may
	   still fall back to it */
	m_stream = new hdhrStream(m_vtuner->getVtunerFd(),
		settings->m_hdhr_transport != HDHR_TRANSPORT_HTTP);
	if (!m_stream->isOpened())
		return;

	m_control = new hdhrControl(m_config, settings, m_stream);
	m_vtuner->setStatusSource(m_control);

	initok = 1;
}

hdhrSession::~hdhrSession()
{
	DEBUG(MSG_MAIN, "Destruct HDHOMERUN SESSION.\n");
	stop();

	if (m_control)
		delete m_control;

	if (m_stream)
		delete m_stream;

	if (m_vtuner)
		delete m_vtuner;

	if (m_config)
		delete m_config;

	if (m_wakeup_pipe[0] != -1)
		close(m_wakeup_pipe[0]);

	if (m_wakeup_pipe[1] != -1)
		close(m_wakeup_pipe[1]);
}

void* hdhrSession::thread_wrapper(void* ptr)
{
	return ((hdhrSession*)ptr)->mainLoop();
}

void* hdhrSession::mainLoop()
{
	struct pollfd poll_fds[2];

	while (m_running)
	{
		m_control->handleStatus();

		poll_fds[0].fd = m_vtuner->getVtunerFd();
		poll_fds[0].events = POLLPRI;
		poll_fds[0].revents = 0;
		int poll_nfds = 1;

		int wakeup_slot = -1;
		if (m_wakeup_pipe[0] != -1)
		{
			wakeup_slot = poll_nfds;
			poll_fds[wakeup_slot].fd = m_wakeup_pipe[0];
			poll_fds[wakeup_slot].events = POLLIN;
			poll_fds[wakeup_slot].revents = 0;
			poll_nfds++;
		}

		int poll_ret = poll(poll_fds, poll_nfds, m_control->getPollTimeout());

		if (poll_ret == -1 && errno == EINTR)
			continue;

		if (poll_ret == -1)
		{
			ERROR(MSG_MAIN, "poll failed (%m)\n");
			break;
		}

		if (wakeup_slot != -1 && (poll_fds[wakeup_slot].revents & POLLIN))
		{
			char drain[64];
			while (read(m_wakeup_pipe[0], drain, sizeof(drain)) > 0)
				;
		}

		if (poll_fds[0].revents != 0)
			m_vtuner->vtunerEvent();
	}

	return NULL;
}

void hdhrSession::start()
{
	m_stream->run();
	run();
}

void hdhrSession::run()
{
	m_running = true;
	pthread_create(&m_session_thread, NULL, thread_wrapper, this);
}

void hdhrSession::stop()
{
	if (m_stream)
		m_stream->stop();

	m_running = false;

	if (m_config)
		m_config->wakeup(); /* do not wait for the poll timeout */
}

void hdhrSession::join()
{
	if (m_session_thread)
	{
		pthread_join(m_session_thread, NULL);
		DEBUG(MSG_MAIN, "HDHOMERUN session thread END.\n");
		m_session_thread = 0;
	}
}
