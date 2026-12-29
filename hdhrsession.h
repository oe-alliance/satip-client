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

#ifndef _HDHRSESSION_H_
#define _HDHRSESSION_H_

#include <pthread.h>

#include "hdhrconfig.h"
#include "hdhrcontrol.h"
#include "hdhrstream.h"
#include "option.h"
#include "session.h"
#include "vtuner.h"

class hdhrSession : public Session
{
public:
	hdhrSession(int slot, int fe_type, vtunerOpt* settings, int& initok);
	virtual ~hdhrSession();

	void start();
	void run();
	void stop();
	void join();

private:
	void* mainLoop();
	static void* thread_wrapper(void* ptr);

	hdhrConfig* m_config;
	vtunerFrontend* m_vtuner;
	hdhrControl* m_control;
	hdhrStream* m_stream;

	pthread_t m_session_thread;
	bool m_running;
	int m_wakeup_pipe[2];
};

#endif /* _HDHRSESSION_H_ */
