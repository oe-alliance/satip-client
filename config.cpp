/*
 * satip: tuning and pid config
 *
 * Copyright (C) 2014  mc.fishdish@gmail.com
 * DVB-C and DVB-T(2) support added by ferranti@topmail.net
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
#ifndef __uint32_t_defined
#include <stdint.h>
#endif
#include <unistd.h>
#include <sstream> // std::ostringstream

#include "config.h"
#include "log.h"
#include "option.h"
#include "psi.h"

std::string joinNumbers(const std::set<int>& values, bool hex)
{
	std::ostringstream oss;
	for (std::set<int>::const_iterator it = values.begin(); it != values.end(); ++it)
	{
		if (it != values.begin())
			oss << ',';

		if (hex)
		{
			char buf[16];
			snprintf(buf, sizeof(buf), "0x%04x", *it);
			oss << buf;
		}
		else
		{
			oss << *it;
		}
	}
	return oss.str();
}

tunerConfig::tunerConfig(int fe_type, vtunerOpt* settings):
	m_fe_type(fe_type),
	m_signal_source(1),
	m_pol(CONFIG_POL_HORIZONTAL),
	m_status(CONFIG_STATUS_CHANNEL_INVALID),
	m_pid_status(CONFIG_STATUS_PID_STATIONARY),
	m_tune_generation(0),
	m_lnb_voltage_onoff(CONFIG_LNB_OFF),
	m_settings(settings)
{
	m_psi = NULL;
	m_ca_dirty = false;
	m_raw_frequency = 0;
	m_wakeup_fd = -1;

	pthread_mutex_init(&m_ca_lock, NULL);

	for (int i = 0; i < MAX_PIDS; i++)
	{
		m_pid_list[i].status = PID_INVALID;
		m_pid_list[i].pid = -1;
	}

	clearProperty();

	/* keep this last, the parser reports its initial pid set to us right away */
	if (settings->m_ca_pids)
		m_psi = new satipPSI(this, settings->m_ca_emm, settings->m_ca_caids, settings->m_fe_number);
}

tunerConfig::~tunerConfig()
{
	DEBUG(MSG_MAIN,"Destruct tunerConfig.\n");

	if (m_psi)
		delete m_psi;

	pthread_mutex_destroy(&m_ca_lock);
}

void tunerConfig::clearProperty()
{
	/* clear frontend params */
	m_frequency = 0;
	m_symrate = 0;

	m_msys = SYS_UNDEFINED; /* USE DEFAULT */
	m_mtype = QPSK;
	m_fec = FEC_AUTO;
	m_rolloff = ROLLOFF_AUTO;
	m_pilot = PILOT_AUTO;

	m_transmode = TRANSMISSION_MODE_AUTO;
	m_guard_interval = GUARD_INTERVAL_AUTO;
	m_bandwidth = 0; /* AUTO */
	m_plpid = NO_STREAM_ID_FILTER;
	m_pls_code = 0;

	clearPidList();
	m_requested_pids.clear();

	/* retune, everything we derived from the old transponder is void */
	if (m_psi)
		m_psi->reset();
}

void tunerConfig::clearPidList()
{
	for (int i = 0; i < MAX_PIDS; i++)
	{
		m_pid_list[i].status = PID_INVALID;
	}
}

void tunerConfig::updatePidList(u16* new_pid_list)
{
	DEBUG(MSG_MAIN, "====================== updatePidList ======================\n");
	int new_pid = -1;
	int cur_pid = -1;
	int found = 0;

	for (int new_index = 0; new_index < MAX_PIDS; new_index++)
	{
		if (new_pid_list[new_index] >= 0x2000)
			continue;

		new_pid = new_pid_list[new_index];

		DEBUG(MSG_MAIN, "receive PID : %d\n", (int)new_pid);
	}

	/* add pid */
	for (int new_index = 0; new_index < MAX_PIDS; new_index++)
	{
		new_pid = (int)new_pid_list[new_index];

		if (new_pid >= 0x2000)
			continue;

		found = 0;
		for (int cur_index = 0; cur_index < MAX_PIDS; cur_index++)
		{
			if(m_pid_list[cur_index].pid == new_pid)
			{
				found = 1;
				switch(m_pid_list[cur_index].status)
				{
					case PID_ADD:
						DEBUG(MSG_MAIN, "ADD PID(already added) : %d\n", new_pid);
						break;

					case PID_DELETE:
						DEBUG(MSG_MAIN, "ADD PID : %d\n", new_pid);
						m_pid_list[cur_index].status = PID_VAILD;

					case PID_VAILD:
						DEBUG(MSG_MAIN, "ADD PID(already added) : %d\n", new_pid);
						break;

					case PID_INVALID:
						DEBUG(MSG_MAIN, "ADD PID : %d\n", new_pid);
						m_pid_list[cur_index].status = PID_ADD;
						break;

					default:
						break;
				}
				
			}
		}

		if (!found)
		{
			int cur_index = 0;
			for (; cur_index < MAX_PIDS; cur_index++)
			{
				if(m_pid_list[cur_index].status == PID_INVALID)
				{
					DEBUG(MSG_MAIN, "ADD PID : %d\n", new_pid);
					m_pid_list[cur_index].pid = new_pid;
					m_pid_list[cur_index].status = PID_ADD;
					break;
				}
			}

			if (cur_index == MAX_PIDS)
			{
				ERROR(MSG_MAIN, "NEW PID ADD FAILED, m_pid_list list is fullfilled..");
			}
		}
	}

	/* del pid */
	for (int cur_index = 0; cur_index < MAX_PIDS; cur_index++)
	{
		cur_pid = m_pid_list[cur_index].pid;

		if (cur_pid >= 0x2000)
			continue;
	
		found = 0;
		for (int new_index = 0; new_index < MAX_PIDS; new_index++)
		{
			new_pid = (int)new_pid_list[new_index];

			if (new_pid >= 0x2000)
				continue;

			if (cur_pid == new_pid)
			{
				found = 1;
				break;
			}
		}

		if (!found)
		{
			switch(m_pid_list[cur_index].status)
			{
				case PID_ADD:
					DEBUG(MSG_MAIN, "DELETE PID : %d\n", cur_pid);
					m_pid_list[cur_index].status = PID_INVALID;
					break;

				case PID_DELETE:
					break;

				case PID_VAILD:
					DEBUG(MSG_MAIN, "DELETE PID : %d\n", cur_pid);
					m_pid_list[cur_index].status = PID_DELETE;
					break;

				case PID_INVALID:
					break;

				default:
					break;
			}
		}
	}

	updatePidStatus();
	notifyPidList();

	DEBUG(MSG_MAIN, "====================== updatePidList END======================\n");

	return;
}

void tunerConfig::updatePidStatus()
{
	/* update PID status */
	int pid_changed = 0;
	for (int cur_index = 0; cur_index < MAX_PIDS; cur_index++)
	{
		if ((m_pid_list[cur_index].status == PID_ADD) || (m_pid_list[cur_index].status == PID_DELETE))
		{
			pid_changed = 1;
			break;
		}
	}

	if (pid_changed)
		m_pid_status = CONFIG_STATUS_PID_CHANGED;
	else
		m_pid_status = CONFIG_STATUS_PID_STATIONARY;
}

void tunerConfig::setVoltage(int voltage)
{
	m_lnb_voltage_onoff = CONFIG_LNB_ON;
	switch (voltage)
	{
		case SEC_VOLTAGE_13:
			m_pol = CONFIG_POL_VERTICAL;
			break;

		case SEC_VOLTAGE_18:
			m_pol = CONFIG_POL_HORIZONTAL;
			break;

		default: /*  SEC_VOLTAGE_OFF */
			m_lnb_voltage_onoff = CONFIG_LNB_OFF;
			m_status = CONFIG_STATUS_CHANNEL_INVALID;
			break;
	}
}

t_channel_status tunerConfig::getChannelStatus()
{
	return m_status;
}

void tunerConfig::setChannelChanged()
{
	m_tune_generation++;
	m_status = CONFIG_STATUS_CHANNEL_CHANGED;
}

void tunerConfig::setChannelRetry()
{
	m_status = CONFIG_STATUS_CHANNEL_CHANGED;
}

void tunerConfig::clearChannelChanged()
{
	if (m_status == CONFIG_STATUS_CHANNEL_CHANGED)
		m_status = CONFIG_STATUS_CHANNEL_STABLE;
}

t_pid_status tunerConfig::getPidStatus()
{
	if (m_pid_status == CONFIG_STATUS_PID_CHANGED)
		return CONFIG_STATUS_PID_CHANGED;

	t_pid_status status = CONFIG_STATUS_PID_STATIONARY;

	pthread_mutex_lock(&m_ca_lock);
	if (m_ca_dirty)
		status = CONFIG_STATUS_PID_CHANGED;
	pthread_mutex_unlock(&m_ca_lock);

	return status;
}

/* the pids the kernel (enigma2) asked for */
void tunerConfig::collectActivePids(std::set<int>& pids)
{
	for (int cur_index = 0; cur_index < MAX_PIDS; cur_index++)
	{
		if ((m_pid_list[cur_index].status == PID_ADD) || (m_pid_list[cur_index].status == PID_VAILD))
			pids.insert(m_pid_list[cur_index].pid);
	}
}

void tunerConfig::addCaPids(std::set<int>& pids)
{
	pthread_mutex_lock(&m_ca_lock);
	pids.insert(m_ca_pids.begin(), m_ca_pids.end());
	m_ca_dirty = false;
	pthread_mutex_unlock(&m_ca_lock);
}

void tunerConfig::commitPidStates()
{
	for (int cur_index = 0; cur_index < MAX_PIDS; cur_index++)
	{
		if (m_pid_list[cur_index].status == PID_ADD)
			m_pid_list[cur_index].status = PID_VAILD;

		else if (m_pid_list[cur_index].status == PID_DELETE)
			m_pid_list[cur_index].status = PID_INVALID;
	}
}

void tunerConfig::notifyPidList()
{
	if (!m_psi)
		return;

	std::set<int> pids;
	collectActivePids(pids);
	m_psi->setJoinedPids(pids);
}

void tunerConfig::setCaPids(const std::set<int>& pids)
{
	bool changed = false;

	pthread_mutex_lock(&m_ca_lock);
	if (pids != m_ca_pids)
	{
		m_ca_pids = pids;
		m_ca_dirty = true;
		changed = true;
	}
	pthread_mutex_unlock(&m_ca_lock);

	if (changed)
		wakeup();
}

/*
 * The psi parser reports from the rtp thread while the session thread can sit
 * in poll() until the next keep alive, which would delay the new pids by up to
 * a minute.
 */
void tunerConfig::wakeup()
{
	if (m_wakeup_fd < 0)
		return;

	char c = 1;
	if (write(m_wakeup_fd, &c, 1) < 0)
		DEBUG(MSG_MAIN, "wakeup write failed.\n");
}

